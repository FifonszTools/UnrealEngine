// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using EpicGames.Core;
using EpicGames.Perforce;
using EpicGames.Perforce.Managed;
using Microsoft.Extensions.Logging;
using Microsoft.Extensions.Logging.Abstractions;
using Microsoft.Win32.SafeHandles;
using UnrealGameSync.P4X;

[assembly: InternalsVisibleTo("UnrealGameSyncShared.Tests")]

namespace UnrealGameSync
{
	/// <summary>
	/// Coordinates reuse of files already synced by other local branch enlistments on this
	/// machine, matched by Perforce digest, to avoid re-fetching byte-identical revisions from
	/// the server. Opt-in via UserSettings.CrossBranchCache* (see UserSettings.cs).
	/// </summary>
	public static class CrossBranchFileCache
	{
		/// <summary>
		/// Upper limit of <see cref="GetDefaultFileThreads"/>
		/// </summary>
		public const int MaxDefaultFileThreads = 16;

		/// <summary>
		/// Files checked, copied or linked at once when UserSettings.CrossBranchCacheFileThreads is 0: half the logical
		/// processors, up to <see cref="MaxDefaultFileThreads"/>. Checking a file is hashing it, which runs on one core at about
		/// 300 to 450 MB/s, so files handled one at a time are limited by that rather than by the disk.
		/// </summary>
		public static int GetDefaultFileThreads() => Math.Clamp(Environment.ProcessorCount / 2, 1, MaxDefaultFileThreads);

		/// <summary>
		/// Files handled at once for a UserSettings.CrossBranchCacheFileThreads value: 0 or less is the default
		/// </summary>
		public static int GetFileThreads(int fileThreads) => (fileThreads > 0) ? Math.Min(fileThreads, 64) : GetDefaultFileThreads();

		/// <summary>
		/// Finds candidate sibling workspace roots to search for reusable files: other local
		/// branch enlistments on this machine, sourced from UGS's own recent/open project list
		/// plus any user-configured extra roots, excluding the current workspace.
		///
		/// A sibling is only useful if it has previously synced something with this feature
		/// enabled (i.e. it has a populated FileHashCache) -- branches are discovered via the
		/// nearest ancestor directory containing a .ugs folder, rather than resolving the full
		/// Perforce client view, to avoid a server round-trip per candidate on every sync.
		/// </summary>
		public static IReadOnlyList<DirectoryReference> GetCandidateSiblingRoots(UserSettings settings, DirectoryReference currentRootDir)
		{
			// Not p4x virtual workspaces (see P4XWorkspace): p4x syncs them without updating their cache, and reading a file through the
			// mount can make p4x fetch it
			return GetCandidateSiblingRoots(settings.RecentProjects.Concat(settings.OpenProjects), settings.CrossBranchCacheExtraRoots, currentRootDir)
				.Where(x => P4XWorkspace.Find(x, String.Empty, NullLogger.Instance) == null)
				.ToList();
		}

		/// <summary>
		/// Core logic for <see cref="GetCandidateSiblingRoots(UserSettings, DirectoryReference)"/>,
		/// taking plain inputs instead of a <see cref="UserSettings"/> instance so it's directly
		/// testable (UserSettings has a heavy constructor tied to on-disk config parsing).
		/// </summary>
		internal static IReadOnlyList<DirectoryReference> GetCandidateSiblingRoots(IEnumerable<UserSelectedProjectSettings> projects, IEnumerable<string> extraRoots, DirectoryReference currentRootDir)
		{
			HashSet<DirectoryReference> roots = new HashSet<DirectoryReference>();

			foreach (UserSelectedProjectSettings project in projects)
			{
				// LocalPath is populated for both UserSelectedProjectType.Client (the normal case --
				// opened via a Perforce client) and .Local (opened via a raw local path with no
				// client context) -- it's the presence of LocalPath that matters here, not Type.
				// An earlier version of this check required Type == Local, which never matches a
				// project opened the ordinary way and made sibling discovery silently find nothing.
				if (project.LocalPath != null)
				{
					try
					{
						DirectoryReference? root = FindEnlistmentRoot(new FileReference(project.LocalPath));
						if (root != null)
						{
							roots.Add(root);
						}
					}
					catch (ArgumentException)
					{
						// LocalPath comes from the same hand-editable UGS config file as extraRoots
						// below; a malformed or non-normalized entry must not abort TryCreate (and with
						// it, the whole sync) any more than a malformed extra root does.
					}
				}
			}

			foreach (string extraRoot in extraRoots)
			{
				try
				{
					DirectoryReference dir = new DirectoryReference(extraRoot);
					if (DirectoryReference.Exists(dir))
					{
						roots.Add(dir);
					}
				}
				catch (ArgumentException)
				{
					// Malformed user-entered path; ignore it rather than failing the whole sync.
				}
			}

			roots.Remove(currentRootDir);

			return roots.ToList();
		}

		/// <summary>
		/// Walks up from a local file (e.g. a .uproject path from the recent projects list)
		/// looking for the enlistment root -- the first ancestor directory containing a .ugs
		/// folder written by a previous sync.
		/// </summary>
		static DirectoryReference? FindEnlistmentRoot(FileReference projectFile)
		{
			for (DirectoryReference? dir = projectFile.Directory; dir != null; dir = dir.ParentDirectory)
			{
				if (DirectoryReference.Exists(DirectoryReference.Combine(dir, ".ugs")))
				{
					return dir;
				}
			}
			return null;
		}

		/// <summary>
		/// Opens the persisted FileHashCache of each candidate sibling root for lookup (read-only; a
		/// sibling's cache is only ever written by its own workspace). A version 3 cache is searched
		/// in place rather than loaded (see <see cref="FileHashCache.OpenForLookup"/>); the caller
		/// closes them when it's done with them.
		/// </summary>
		public static List<FileHashCache> LoadSiblingCaches(IReadOnlyList<DirectoryReference> siblingRoots)
		{
			List<FileHashCache> caches = new List<FileHashCache>(siblingRoots.Count);
			foreach (DirectoryReference root in siblingRoots)
			{
				caches.Add(FileHashCache.OpenForLookup(root));
			}
			return caches;
		}

		/// <summary>
		/// Finds the first sibling file matching the given digest and expected size. Only checks
		/// on-disk existence and length -- the caller must still re-hash the file's contents
		/// after copying it, to guard against a stale cache entry or a sibling that's mid-sync.
		/// </summary>
		public static FileReference? TryFindCandidate(IReadOnlyList<FileHashCache> siblingCaches, Md5Hash digest, long expectedSize)
			=> TryFindCandidate(siblingCaches, digest, expectedSize, exactLength: true);

		/// <summary>
		/// As above. <paramref name="exactLength"/> is false for a text file on a client that writes CRLF: its
		/// <paramref name="expectedSize"/> (Perforce's) is that of its LF form, so its length on disk is larger by
		/// one byte per line, and only the recorded size can be checked here, with the length on disk no more than twice it (a file
		/// of nothing but line ends), so that a much larger file a stale entry names isn't copied before its digest is checked.
		/// </summary>
		public static FileReference? TryFindCandidate(IReadOnlyList<FileHashCache> siblingCaches, Md5Hash digest, long expectedSize, bool exactLength)
		{
			foreach (FileHashCache cache in siblingCaches)
			{
				foreach ((FileReference path, long size) in cache.GetCandidatesForDigest(digest))
				{
					if (size != expectedSize)
					{
						continue;
					}

					FileInfo info = path.ToFileInfo();
					if (info.Exists && (exactLength ? info.Length == expectedSize : (info.Length >= expectedSize && info.Length <= 2 * expectedSize)))
					{
						return path;
					}
				}
			}
			return null;
		}

		/// <summary>
		/// Set in a cache entry's type modifiers (<see cref="FileHashCacheEntry.TypeModifiers"/>) for a text revision. No FileTypeModifiers
		/// value uses this bit, so code that tests modifier flags is unaffected by it. Whether a revision is text decides how its bytes on
		/// disk relate to its digest, which the sibling-revision lookup can't otherwise tell (see TryFindSiblingRevision). It is the top bit,
		/// which makes the recorded value negative: UGS builds from before it was added take negative modifiers for unknown and leave such
		/// entries out of their sibling-revision lookup, so they don't take a sibling's text file without checking its line endings either.
		/// </summary>
		internal const FileTypeModifiers TextRevision = (FileTypeModifiers)Int32.MinValue;

		/// <summary>
		/// The type modifiers to record for a revision of this type: its modifiers, and <see cref="TextRevision"/> if it isn't binary
		/// </summary>
		internal static FileTypeModifiers GetRecordedModifiers(FileType fileType)
		{
			return (fileType.Base == FileTypeBase.Binary) ? fileType.Modifiers : (fileType.Modifiers | TextRevision);
		}

		/// <summary>
		/// Whether a cache entry's type modifiers mark a text revision (see <see cref="TextRevision"/>); false when they are unknown (-1)
		/// </summary>
		internal static bool IsTextRevision(int typeModifiers)
		{
			return typeModifiers != -1 && (typeModifiers & (int)TextRevision) != 0;
		}

		/// <summary>
		/// Whether a revision of this type can be matched by its Perforce digest, and if so whether the digest
		/// describes the bytes on disk exactly or with CRLF line endings turned back into LF (see
		/// <see cref="ContentDigest"/>). Binary files are always eligible. Text files are, without keyword expansion
		/// (whose bytes on disk Perforce rewrites), only when <paramref name="textMode"/> says how this client writes
		/// them.
		/// </summary>
		internal static bool IsEligibleType(FileType fileType, CrossBranchTextMode textMode, out bool crlfToLf)
		{
			crlfToLf = false;
			// +m: the revision's timestamp is part of it, and reusing or keeping a file sets only its bytes. FileType.Modifiers covers the
			// low byte only and leaves the bit out, so it is read from the encoded type.
			if ((fileType.Encoded & (uint)FileTypeModifiers.Modtime) != 0)
			{
				return false;
			}
			if (fileType.Base == FileTypeBase.Binary)
			{
				return true;
			}
			if (fileType.Base != FileTypeBase.Text || textMode == CrossBranchTextMode.None
				|| fileType.Modifiers.HasFlag(FileTypeModifiers.KeywordExpansion) || fileType.Modifiers.HasFlag(FileTypeModifiers.KeywordExpansionOld))
			{
				return false;
			}
			crlfToLf = textMode == CrossBranchTextMode.CrlfOnDisk;
			return true;
		}

		/// <summary>
		/// Whether a lookup response with an error of this severity (null without one) failed: anything worse than a warning, such as the "no such file(s)" an empty folder or a missing
		/// revision gives. A dropped connection gives a failed response rather than an exception.
		/// </summary>
		internal static bool IsFailedResponse(PerforceSeverityCode? severity)
		{
			return severity >= PerforceSeverityCode.Failed;
		}

		/// <summary>
		/// How a client with these line endings writes text files on this platform, as far as matching them by
		/// digest goes
		/// </summary>
		internal static CrossBranchTextMode GetTextMode(ClientLineEndings lineEndings, bool isWindows)
		{
			return lineEndings switch
			{
				ClientLineEndings.Local => isWindows ? CrossBranchTextMode.CrlfOnDisk : CrossBranchTextMode.Exact,
				ClientLineEndings.Windows => CrossBranchTextMode.CrlfOnDisk,
				// share writes LF, like unix; it only differs in what it accepts on submit
				ClientLineEndings.Unix or ClientLineEndings.Share => CrossBranchTextMode.Exact,
				_ => CrossBranchTextMode.None,
			};
		}

		/// <summary>
		/// How often <see cref="KeepAliveAsync"/> runs a command on the caller's connection
		/// </summary>
		public static readonly TimeSpan KeepAliveInterval = TimeSpan.FromMinutes(1);

		/// <summary>
		/// How long a <see cref="KeepAliveAsync"/> command may take before it is cancelled
		/// </summary>
		public static readonly TimeSpan KeepAliveCommandTimeout = TimeSpan.FromMinutes(2);

		/// <summary>
		/// Runs a small command (client -o) on <paramref name="perforce"/> every <paramref name="interval"/> until <paramref name="stop"/> is
		/// cancelled. The cache works on connections of its own, so the caller's connection sits idle for as long as the cache takes, which
		/// on a stream switch can be over an hour, and a server or proxy may close a connection left idle that long. The caller's next
		/// command then fails (WSAECONNRESET), and with it the sync. Nothing else may use <paramref name="perforce"/> until the returned task
		/// completes. A command in progress is not cancelled by <paramref name="stop"/>, since cancelling a command can drop the connection;
		/// it is cancelled after <paramref name="commandTimeout"/>, so that a stalled connection can't hold up the sync, and by
		/// <paramref name="cancellationToken"/> (the sync's). Never throws.
		/// </summary>
		/// <returns>False if a command was cancelled after <paramref name="commandTimeout"/>, threw (what a lost connection, or one that
		/// sent no response, gives), or left the connection dropped (<see cref="IPerforceConnectionStatus.IsDropped"/>), or if the server
		/// returned an error on a connection that can't report whether it was dropped. Each can leave a connection whose commands fail or
		/// return nothing (see <see cref="ReopenableConnection"/>), so the caller must not go on using it. True otherwise, including when
		/// the server returned an error on a connection that reports it wasn't dropped.</returns>
		public static async Task<bool> KeepAliveAsync(IPerforceConnection perforce, TimeSpan interval, TimeSpan commandTimeout, ILogger logger, CancellationToken stop, CancellationToken cancellationToken)
		{
			bool loggedError = false;
			try
			{
				for (; ; )
				{
					await Task.Delay(interval, stop);
					using CancellationTokenSource commandCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
					commandCts.CancelAfter(commandTimeout);
					PerforceResponse<ClientRecord> response;
					try
					{
						response = await perforce.TryGetClientAsync(perforce.Settings.ClientName, commandCts.Token);
					}
					catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
					{
						logger.LogWarning("Cross-branch cache: the main Perforce connection didn't answer within {Seconds} seconds while it waited; the command was cancelled.", commandTimeout.TotalSeconds);
						return false;
					}
					// The native client reports whether a command dropped the connection; without that, an error can't be told from a
					// connection lost meanwhile, so it counts as one
					IPerforceConnectionStatus? status = perforce as IPerforceConnectionStatus;
					if (status != null && status.IsDropped)
					{
						logger.LogWarning("Cross-branch cache: the main Perforce connection was dropped while it waited.");
						return false;
					}
					if (!response.Succeeded)
					{
						if (status == null)
						{
							logger.LogWarning("Cross-branch cache: the main Perforce connection returned an error while it waited ({Error}).", response.Error);
							return false;
						}
						if (!loggedError)
						{
							logger.LogWarning("Cross-branch cache: the main Perforce connection returned an error while it waited ({Error}); it is still connected, so it is still kept alive.", response.Error);
							loggedError = true;
						}
					}
				}
			}
			catch (OperationCanceledException)
			{
			}
			catch (Exception ex)
			{
				logger.LogWarning(ex, "Cross-branch cache: the main Perforce connection failed while it waited.");
				return false;
			}
			return true;
		}

		/// <summary>
		/// Identifies the server being synced from, for <see cref="FileHashCache.HashDepotFile"/>, or returns null
		/// if it can't be found out. Without it no depot path is recorded or matched, which only costs the lookups
		/// that a match would have saved. Like every other Perforce command here it has a time limit, and so runs
		/// on a connection that can be dropped: the sync connection has no hang monitor.
		/// </summary>
		/// <param name="connection">Connection to ask on; reset if the query times out or fails</param>
		/// <param name="timeout">Longest the query may take</param>
		/// <param name="cancellationToken">Cancels the query</param>
		/// <returns>The server's identity, or null if it could not be found out</returns>
		internal static async Task<string?> TryGetServerIdAsync(ReopenableConnection connection, TimeSpan timeout, CancellationToken cancellationToken)
		{
			using CancellationTokenSource infoCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
			infoCts.CancelAfter(timeout);
			try
			{
				IPerforceConnection perforce = await connection.GetAsync(infoCts.Token);
				PerforceResponse<InfoRecord> response = await perforce.TryGetInfoAsync(InfoOptions.ShortOutput, infoCts.Token);
				if (response.Succeeded && !String.IsNullOrEmpty(response.Data.ServerAddress))
				{
					return $"{response.Data.ServerId}|{response.Data.ServerAddress}";
				}
			}
			catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
			{
				connection.Reset();
			}
			catch (PerforceException)
			{
				connection.Reset();
			}
			return null;
		}

		/// <summary>
		/// How long a single directory chunk's fstat scan may run before BackfillAsync gives up on
		/// it and moves on. A single fstat spanning millions of files has no built-in timeout, so a
		/// silent network interruption (VPN drop, laptop sleep) partway through can otherwise hang
		/// indefinitely; chunking bounds the damage to one chunk instead of the whole scan.
		/// </summary>
		static readonly TimeSpan BackfillChunkTimeout = TimeSpan.FromMinutes(20);

		/// <summary>
		/// The least time between two saves of the cache by BackfillAsync, which saves between directory chunks.
		/// A save rewrites the whole file, so saving after every chunk costs more and more as the cache grows.
		/// </summary>
		static readonly TimeSpan BackfillSaveInterval = TimeSpan.FromSeconds(30);

		/// <summary>
		/// Populates this workspace's FileHashCache for every file it already has synced (its
		/// have-list), without touching any file content. Needed because a branch that's already
		/// fully up to date never syncs anything on its next sync, so the incremental recording
		/// done by CrossBranchSyncSession.ResolveCandidatesAsync never runs for it -- without this,
		/// an already-synced branch could never serve as a source for its siblings. Safe to run at
		/// any time (e.g. right after enabling the feature, or via an explicit rebuild action), and
		/// safe to re-run (existing entries are simply overwritten with the same values).
		///
		/// Scans one directory chunk at a time (see <see cref="GetBackfillChunksAsync"/>) rather than
		/// a single fstat spanning the whole workspace: this bounds how much progress a stalled
		/// connection can lose (see <see cref="BackfillChunkTimeout"/>), persists the cache after
		/// every chunk so a killed/restarted run doesn't lose everything, and gives much finer-grained
		/// progress than one opaque multi-million-file command would.
		///
		/// Uses the same best-effort binary-type filter as the per-sync path rather than re-hashing
		/// every local file (which would cost as much local I/O as this feature is meant to avoid) --
		/// correctness is still guaranteed on the consuming side, since any copy made from an entry
		/// recorded here is digest-verified before being trusted (see CrossBranchSyncSession).
		/// </summary>
		public static Task<int> BackfillAsync(IPerforceConnection perforce, ProjectInfo project, int minFileSize, ILogger logger, Action<int>? onProgress, CancellationToken cancellationToken)
			=> BackfillAsync(perforce, project, minFileSize, includeText: false, logger, onProgress, cancellationToken);

		/// <summary>
		/// As above, also recording text files without keyword expansion when <paramref name="includeText"/> is set
		/// (see UserSettings.CrossBranchCacheIncludeText). Only the depot digest is recorded, as for binary files: a
		/// sibling reusing one checks the bytes it gets against it, line endings included.
		/// </summary>
		public static async Task<int> BackfillAsync(IPerforceConnection perforce, ProjectInfo project, int minFileSize, bool includeText, ILogger logger, Action<int>? onProgress, CancellationToken cancellationToken)
		{
			// Backfill reads every file it records, and reading a file through the mount of a p4x virtual workspace can make p4x fetch it
			if (P4XWorkspace.Find(project.LocalRootPath, project.ClientName, logger) != null)
			{
				logger.LogWarning("Cross-branch cache backfill: {Root} is a p4x virtual workspace, whose files p4x fetches when they're read, so it isn't scanned.", project.LocalRootPath);
				return 0;
			}

			FileHashCache cache = FileHashCache.Load(project.LocalRootPath);
			int count = 0;
			int skippedChunks = 0;
			// Text files found by this scan: recorded with the depot's size, which CRLF line endings make shorter than the file on disk, so
			// the stale-entry check at the end must not take the difference for a change
			HashSet<string> textPaths = new HashSet<string>(FileHashCache.PathComparer);
			System.Diagnostics.Stopwatch saveTimer = System.Diagnostics.Stopwatch.StartNew();

			// Its own connection rather than the caller's, since a chunk that times out drops the
			// connection it ran on, and replaced after each timeout or failure so that the chunks after
			// it are still scanned (see ReopenableConnection).
			using ReopenableConnection connection = new ReopenableConnection(perforce);

			string? serverId = await TryGetServerIdAsync(connection, BackfillChunkTimeout, cancellationToken);

			List<string> chunkSpecs = await GetBackfillChunksAsync(connection, project.ClientRootPath, logger, cancellationToken);
			logger.LogInformation("Cross-branch cache backfill: scanning {Count} directory chunks under {Root}...", chunkSpecs.Count, project.ClientRootPath);

			for (int chunkIdx = 0; chunkIdx < chunkSpecs.Count; chunkIdx++)
			{
				string chunkSpec = chunkSpecs[chunkIdx];
				int countBeforeChunk = count;

				PerforceError? chunkError = null;
				bool chunkSkipped = false;

				// A failure the server reports partway through is retried once on a new connection, since the old one is
				// usually what failed. A timeout or exception isn't: it already cost the whole wait, and the next chunk gets a
				// new connection anyway.
				for (int attempt = 0; attempt < 2; attempt++)
				{
					count = countBeforeChunk;
					chunkError = null;

					using CancellationTokenSource chunkCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
					chunkCts.CancelAfter(BackfillChunkTimeout);

					try
					{
						// #have (not just -Ol/-Rh) is required so digest/fileSize describe the revision
						// this workspace actually has on disk, not the depot's head revision (which can
						// differ).
						// Restrict the response to only the fields actually read below -- fstat has to
						// gather (and the client has to parse/transfer) every field it returns, so limiting
						// it to what this loop uses cuts real time off a scan that can cover millions of
						// files.
						// Inside the chunk's timeout, which also stops a stalled attempt to open a connection
						IPerforceConnection perforceForChunk = await connection.GetAsync(chunkCts.Token);
						await foreach (PerforceResponse<FStatRecord> response in perforceForChunk.TryFStatAsync(-1, -1, null, "depotFile,clientFile,digest,fileSize,headType,headRev,haveRev", -1, FStatOptions.OnlyHave | FStatOptions.IncludeFileSizes, $"{chunkSpec}#have", chunkCts.Token))
						{
							if (!response.Succeeded)
							{
								// An empty chunk reports "no such file(s)" as a warning. Anything worse, such as a dropped connection,
								// comes back here rather than as an exception and leaves the rest of the chunk unscanned.
								if (response.Error != null && response.Error.Severity >= PerforceSeverityCode.Failed)
								{
									chunkError ??= response.Error;
								}
								continue;
							}

							FStatRecord record = response.Data;
							// Note: fstat populates ClientFile ("clientFile"), not Path ("path") -- the
							// latter is never set by this command and would silently discard every
							// record if checked.
							if (record.ClientFile == null || record.Digest == null || record.HeadType == null || record.FileSize < minFileSize)
							{
								continue;
							}

							// Text files are recorded whatever this client's line endings: the depot digest is the same for
							// every client, and a sibling reusing the file checks what it gets for its own line endings.
							if (!FileType.TryParse(Encoding.UTF8.GetBytes(record.HeadType), out FileType fileType)
								|| !IsEligibleType(fileType, includeText ? CrossBranchTextMode.Exact : CrossBranchTextMode.None, out _))
							{
								continue;
							}

							Md5Hash digest;
							try
							{
								digest = Md5Hash.Parse(record.Digest);
							}
							catch (FormatException)
							{
								continue;
							}

							string relativePath;
							try
							{
								relativePath = PerforceUtils.GetClientRelativePath(project.LocalRootPath, new FileReference(record.ClientFile));
							}
							catch (PathTooLongException)
							{
								continue;
							}
							catch (ArgumentException)
							{
								// Not actually under the workspace root (unusual client view); skip it.
								continue;
							}

							// headType is only known to describe the synced revision when that is the head revision
							ulong depotFileHash = (serverId != null && record.DepotFile != null) ? FileHashCache.HashDepotFile(serverId, record.DepotFile) : 0;
							int typeModifiers = (record.HaveRevision == record.HeadRevision) ? (int)GetRecordedModifiers(fileType) : -1;
							// An entry whose type isn't known may be a text revision (the head revision's type says nothing about an older one), so
							// it is checked like a text one: a CRLF file is longer on disk than recorded, and isn't stale for it
							if (fileType.Base != FileTypeBase.Binary || typeModifiers == -1)
							{
								textPaths.Add(relativePath);
							}
							cache.Update(relativePath, digest, record.HaveRevision, record.FileSize, DateTime.UtcNow, depotFileHash, typeModifiers);
							count++;
						}
					}
					catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
					{
						connection.Reset();
						chunkSkipped = true;
						logger.LogWarning("Cross-branch cache backfill: timed out scanning {Chunk} after {Minutes} minutes; skipping it for now (already-recorded files are unaffected).", chunkSpec, BackfillChunkTimeout.TotalMinutes);
					}
					catch (PerforceException ex)
					{
						// A hard connection/protocol failure (e.g. the server or a proxy refusing/dropping
						// the TCP connection, or the local OS running out of socket resources) throws this
						// immediately rather than hanging, so the timeout above never triggers and never
						// catches it. Confirmed in production: a WSAENOBUFS TCP failure from this exact call
						// propagated uncaught and aborted an entire sync. This is still the same best-effort
						// feature that must never fail the whole backfill over one chunk.
						connection.Reset();
						chunkSkipped = true;
						logger.LogWarning(ex, "Cross-branch cache backfill: Perforce error scanning {Chunk}; skipping it for now (already-recorded files are unaffected).", chunkSpec);
					}

					if (chunkError == null || chunkSkipped)
					{
						break;
					}
					connection.Reset();
					if (attempt == 0)
					{
						logger.LogWarning("Cross-branch cache backfill: Perforce reported an error scanning {Chunk} ({Error}); scanning it again on a new connection.", chunkSpec, chunkError);
					}
				}
				if (chunkError != null && !chunkSkipped)
				{
					chunkSkipped = true;
					logger.LogWarning("Cross-branch cache backfill: Perforce reported an error scanning {Chunk} again ({Error}); skipping the rest of it for now (already-recorded files are unaffected).", chunkSpec, chunkError);
				}
				if (chunkSkipped)
				{
					skippedChunks++;
				}

				if (saveTimer.Elapsed >= BackfillSaveInterval)
				{
					cache.Save();
					saveTimer.Restart();
				}
				onProgress?.Invoke(count);
				logger.LogInformation("Cross-branch cache backfill [{Idx}/{Total}]: {Added:N0} files added, {Count:N0} so far ({Chunk})", chunkIdx + 1, chunkSpecs.Count, count - countBeforeChunk, count, chunkSpec);
			}
			if (skippedChunks > 0)
			{
				logger.LogWarning("Cross-branch cache backfill: {Skipped} of {Total} chunks weren't fully scanned (see the warnings above); running it again records the rest.", skippedChunks, chunkSpecs.Count);
			}

			// A full backfill is the one place a real per-entry existence/size check is cheap
			// enough to justify (see FileHashCache.PruneMissingOrChanged) -- otherwise the cache
			// only ever grows, since a normal sync's incremental recording has no way to tell
			// "not touched this run" apart from "no longer valid".
			int pruneThreads = GetDefaultFileThreads();
			logger.LogInformation("Cross-branch cache backfill: checking the {Count:N0} recorded files are still on disk, {Threads} at a time...", cache.Count, pruneThreads);
			// An entry of unknown type may be a text revision too, whether or not its chunk was scanned this time
			int prunedCount = cache.PruneMissingOrChanged(pruneThreads, entry => entry.TypeModifiers == -1 || textPaths.Contains(entry.RelativePath) || IsTextRevision(entry.TypeModifiers));
			cache.Save();
			if (prunedCount > 0)
			{
				logger.LogInformation("Cross-branch cache backfill: removed {PrunedCount:N0} stale entries (file deleted, moved, or changed size).", prunedCount);
			}

			return count;
		}

		/// <summary>
		/// Splits the workspace's have-list into per-directory scan chunks for <see cref="BackfillAsync(IPerforceConnection, ProjectInfo, int, bool, ILogger, Action{int}?, CancellationToken)"/>:
		/// loose files directly under the client root, then for each top-level directory either its
		/// own loose-files chunk plus one recursive chunk per second-level subdirectory (if it has
		/// any), or one recursive chunk for the whole directory (if it's already a leaf). Two levels
		/// is a pragmatic fixed depth -- enough to turn one giant scan into dozens of independently
		/// timed-out/checkpointed pieces without a fully general recursive tree walk.
		/// </summary>
		static async Task<List<string>> GetBackfillChunksAsync(ReopenableConnection connection, string clientRootPath, ILogger logger, CancellationToken cancellationToken)
		{
			List<string> chunks = new List<string> { $"{clientRootPath}/*" };

			// Null means "the command never completed at all" (timeout or a hard PerforceException) --
			// deliberately distinct from a non-null PerforceResponseList<DirsRecord> with zero entries,
			// which is how a genuinely empty (no matching directories) result is represented, and for
			// which .Succeeded is (correctly) vacuously true via this.All(...). Returning an empty list
			// to mean "failed" would have made a hard connection failure indistinguishable from a
			// legitimate empty result -- the !response.Succeeded fallback below would never trigger.
			async Task<PerforceResponseList<DirsRecord>?> TryGetDirsWithTimeoutAsync(string spec)
			{
				// Same reasoning as every timeout elsewhere in this class: the sync connection runs
				// with EnableHangMonitor = false, so a stalled connection here would otherwise hang
				// indefinitely with no feedback, ahead of (and unprotected by) BackfillAsync's own
				// per-chunk timeout below.
				using CancellationTokenSource dirsCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
				dirsCts.CancelAfter(BackfillChunkTimeout);
				try
				{
					IPerforceConnection perforce = await connection.GetAsync(dirsCts.Token);
					return await perforce.TryGetDirsAsync(DirsOptions.OnlyHave, null, spec, dirsCts.Token);
				}
				catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
				{
					// The timeout dropped the connection; without a new one, every later listing would
					// come back empty, as if there were no directories, rather than failing
					connection.Reset();
					logger.LogWarning("Cross-branch cache backfill: listing directories under {Spec} timed out after {Minutes} minutes.", spec, BackfillChunkTimeout.TotalMinutes);
					return null;
				}
				catch (PerforceException ex)
				{
					// See the same catch in BackfillAsync's fstat loop: a hard connection failure
					// throws immediately rather than hanging, so it isn't caught by the timeout above.
					connection.Reset();
					logger.LogWarning(ex, "Cross-branch cache backfill: Perforce error listing directories under {Spec}.", spec);
					return null;
				}
			}

			PerforceResponseList<DirsRecord>? topDirsResponse = await TryGetDirsWithTimeoutAsync($"{clientRootPath}/*");
			if (topDirsResponse == null || !topDirsResponse.Succeeded)
			{
				// Can't enumerate top-level directories at all (e.g. a dropped connection, or the
				// timeout above) -- fall back to one chunk covering the whole workspace rather than
				// throwing and aborting the backfill outright; BackfillAsync's own per-chunk timeout
				// still protects this from hanging if the connection is still bad.
				logger.LogWarning("Cross-branch cache backfill: couldn't list top-level directories under {Root} ({Error}); scanning the whole workspace as one chunk instead.", clientRootPath, topDirsResponse?.FirstError);
				chunks.Add($"{clientRootPath}/...");
				return chunks;
			}

			foreach (DirsRecord topDir in topDirsResponse.Data)
			{
				PerforceResponseList<DirsRecord>? subDirsResponse = await TryGetDirsWithTimeoutAsync($"{topDir.Dir}/*");
				if (subDirsResponse == null || !subDirsResponse.Succeeded)
				{
					logger.LogWarning("Cross-branch cache backfill: couldn't list subdirectories under {Dir} ({Error}); scanning it as a single chunk instead.", topDir.Dir, subDirsResponse?.FirstError);
					chunks.Add($"{topDir.Dir}/...");
					continue;
				}

				List<DirsRecord> subDirs = subDirsResponse.Data;
				if (subDirs.Count > 0)
				{
					chunks.Add($"{topDir.Dir}/*");
					chunks.AddRange(subDirs.Select(subDir => $"{subDir.Dir}/..."));
				}
				else
				{
					chunks.Add($"{topDir.Dir}/...");
				}
			}

			return chunks;
		}
	}

	/// <summary>
	/// A candidate file that may be satisfiable from a sibling branch instead of the server.
	/// </summary>
	public readonly record struct CrossBranchCandidate(string DepotFile, string RelativePath, long Size, int Revision);

	/// <summary>
	/// How this client's text files relate to their Perforce digest, which is of the depot form (LF line endings)
	/// </summary>
	public enum CrossBranchTextMode
	{
		/// <summary>
		/// Text files aren't matched by digest
		/// </summary>
		None,

		/// <summary>
		/// The client writes LF, so a text file's bytes on disk are its depot form and match the digest exactly
		/// </summary>
		Exact,

		/// <summary>
		/// The client writes CRLF (LineEnd local on Windows, or win): the digest matches the bytes on disk with each CRLF
		/// turned back into LF
		/// </summary>
		CrlfOnDisk,
	}

	/// <summary>
	/// Computes a Perforce digest from a file's bytes as they're read, so a copy is verified in the same pass that writes it
	/// rather than by reading it back. With <c>crlfToLf</c> it hashes the bytes as Perforce stores a text file, each CRLF as
	/// LF, and notes any LF with no CR before it: Perforce writes none on a CRLF client, so such a file isn't what a sync
	/// would have put there even though its digest matches. That is what a text file from a sibling with LF line endings
	/// (LineEnd unix or share, which a workspace in Lore mode uses) looks like.
	/// </summary>
	internal sealed class ContentDigest : IDisposable
	{
		static readonly byte[] s_cr = { (byte)'\r' };

		readonly IncrementalHash _hash = IncrementalHash.CreateHash(HashAlgorithmName.MD5);
		readonly bool _crlfToLf;
		bool _pendingCr;

		/// <summary>
		/// Whether an LF without a CR before it has been seen (only tracked with crlfToLf)
		/// </summary>
		public bool HasBareLf { get; private set; }

		public ContentDigest(bool crlfToLf)
		{
			_crlfToLf = crlfToLf;
		}

		public void Append(ReadOnlySpan<byte> data)
		{
			if (!_crlfToLf)
			{
				_hash.AppendData(data);
				return;
			}

			// Runs of bytes are hashed as they are; a CR is held back until the next byte shows whether it starts a CRLF,
			// which may be in the next call
			int runStart = 0;
			for (int idx = 0; idx < data.Length; idx++)
			{
				byte value = data[idx];
				if (_pendingCr)
				{
					_pendingCr = false;
					if (value == (byte)'\n')
					{
						// CRLF: the held CR is dropped, and the LF starts the next run
						continue;
					}
					_hash.AppendData(s_cr);
				}

				if (value == (byte)'\r')
				{
					_hash.AppendData(data.Slice(runStart, idx - runStart));
					_pendingCr = true;
					runStart = idx + 1;
				}
				else if (value == (byte)'\n')
				{
					HasBareLf = true;
				}
			}
			_hash.AppendData(data.Slice(runStart));
		}

		public Md5Hash Finish()
		{
			if (_pendingCr)
			{
				_pendingCr = false;
				_hash.AppendData(s_cr);
			}
			return new Md5Hash(_hash.GetHashAndReset());
		}

		/// <summary>
		/// Whether what was appended matches the digest, line endings included
		/// </summary>
		public bool Matches(Md5Hash expectedDigest) => Finish() == expectedDigest && !(_crlfToLf && HasBareLf);

		/// <summary>
		/// Reads a whole file and returns whether it matches the digest (see <see cref="Matches"/>)
		/// </summary>
		public static async Task<bool> FileMatchesAsync(FileReference file, Md5Hash expectedDigest, bool crlfToLf, CancellationToken cancellationToken)
		{
			using ContentDigest digest = new ContentDigest(crlfToLf);
			byte[] buffer = new byte[CopyBufferSize];
			using FileStream stream = FileReference.Open(file, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete);
			int read;
			while ((read = await stream.ReadAsync(buffer, cancellationToken)) > 0)
			{
				digest.Append(buffer.AsSpan(0, read));
			}
			return digest.Matches(expectedDigest);
		}

		internal const int CopyBufferSize = 1024 * 1024;

		public void Dispose() => _hash.Dispose();
	}

	/// <summary>
	/// What a sibling's cache recorded for the exact depot revision a candidate needs
	/// </summary>
	/// <param name="Digest">Digest recorded for the revision</param>
	/// <param name="Modifiers">Perforce type modifiers of the revision</param>
	/// <param name="Source">The sibling's copy of the file</param>
	readonly record struct SiblingRevision(Md5Hash Digest, FileTypeModifiers Modifiers, FileReference Source);

	/// <summary>
	/// Drives cross-branch file reuse for a single sync operation: batches digest lookups,
	/// resolves candidates against sibling FileHashCaches, copies and verifies matches, and
	/// tracks what still needs to be flagged as synced (have-table only) in Perforce.
	/// </summary>
	public sealed class CrossBranchSyncSession
	{
		/// <summary>
		/// Candidates looked up per Perforce round trip, unless UserSettings.CrossBranchCacheBatchSize says otherwise
		/// </summary>
		public const int DefaultBatchSize = 200;

		/// <summary>
		/// Appended to a target's path to name the temp file its copy is written to
		/// </summary>
		const string TempFileSuffix = ".ugstmp";

		/// <summary>
		/// How long a single batch's fstat lookup may run before giving up on it and falling back
		/// to the normal sync path for those files. The main sync connection disables HangMonitor
		/// entirely, so without this a stalled connection would hang silently and indefinitely.
		/// </summary>
		static readonly TimeSpan BatchTimeout = TimeSpan.FromMinutes(5);

		readonly FileHashCache _localCache;
		readonly IReadOnlyList<FileHashCache> _siblingCaches;
		readonly int _batchSize;
		readonly int _fileThreads;
		readonly bool _adoptExisting;
		readonly bool _includeText;
		CrossBranchTextMode _textMode = CrossBranchTextMode.None;
		int _resolvedCount;
		int _adoptedCount;

		/// <summary>
		/// The server being synced from (see <see cref="CrossBranchFileCache.TryGetServerIdAsync"/>), or null if unknown
		/// </summary>
		string? _serverId;

		/// <summary>
		/// Directories known to exist, so that each one is only created once per sync
		/// </summary>
		readonly ConcurrentDictionary<string, bool> _knownDirectories = new ConcurrentDictionary<string, bool>(FileHashCache.PathComparer);

		/// <summary>
		/// Minimum file size to consider for cross-branch reuse
		/// </summary>
		public int MinFileSize { get; }

		/// <summary>
		/// Number of files resolved locally so far this sync
		/// </summary>
		public int ResolvedCount => _resolvedCount;

		/// <summary>
		/// Total bytes resolved locally so far this sync (i.e. not fetched from the server)
		/// </summary>
		public long ResolvedBytes { get; private set; }

		/// <summary>
		/// Of <see cref="ResolvedCount"/>, the files that already held the right bytes and were only flagged synced
		/// (see UserSettings.CrossBranchCacheAdoptExisting)
		/// </summary>
		public int AdoptedCount => _adoptedCount;

		/// <summary>
		/// Of <see cref="ResolvedBytes"/>, the bytes of <see cref="AdoptedCount"/>
		/// </summary>
		public long AdoptedBytes { get; private set; }

		private CrossBranchSyncSession(FileHashCache localCache, IReadOnlyList<FileHashCache> siblingCaches, int minFileSize, int batchSize, int fileThreads, bool adoptExisting, bool includeText)
		{
			_localCache = localCache;
			_siblingCaches = siblingCaches;
			MinFileSize = minFileSize;
			_batchSize = Math.Max(1, batchSize);
			_fileThreads = CrossBranchFileCache.GetFileThreads(fileThreads);
			_adoptExisting = adoptExisting;
			_includeText = includeText;
		}

		/// <summary>
		/// Creates a session for the given project if the feature is enabled, or returns null
		/// if disabled (the common case; this feature is opt-in and off by default).
		/// </summary>
		public static CrossBranchSyncSession? TryCreate(UserSettings? settings, ProjectInfo project)
		{
			if (settings == null || !settings.CrossBranchCacheEnabled)
			{
				return null;
			}

			IReadOnlyList<DirectoryReference> siblingRoots = CrossBranchFileCache.GetCandidateSiblingRoots(settings, project.LocalRootPath);
			FileHashCache localCache = FileHashCache.Load(project.LocalRootPath);
			List<FileHashCache> siblingCaches = CrossBranchFileCache.LoadSiblingCaches(siblingRoots);
			return new CrossBranchSyncSession(localCache, siblingCaches, settings.CrossBranchCacheMinFileSize, settings.CrossBranchCacheBatchSize, settings.CrossBranchCacheFileThreads, settings.CrossBranchCacheAdoptExisting, settings.CrossBranchCacheIncludeText);
		}

		/// <summary>
		/// Attempts to resolve each candidate from a sibling branch instead of the server. Files
		/// copied and digest-verified are flagged synced (have-table only) per batch, and added to
		/// <paramref name="resolvedRelativePaths"/> only once that batch's flag succeeds, so the caller
		/// can exclude them from the normal sync tree. <paramref name="onInstalling"/> is called with
		/// each target before it is modified, whether or not it ends up resolved, from the worker tasks
		/// concurrently, so it must be thread-safe.
		///
		/// This does one fstat round-trip per batch of candidates (<see cref="DefaultBatchSize"/>, or
		/// UserSettings.CrossBranchCacheBatchSize), so for a large
		/// candidate set (e.g. the first sync of a fresh/far-behind branch can easily produce
		/// hundreds of thousands of candidates for a single large sync path like Engine/...) this
		/// would be an enormous number of sequential server round-trips before the real transfer
		/// even begins. To keep that bounded, batches are distributed across <paramref name="numThreads"/>
		/// concurrent Perforce connections -- the same pattern the real file transfer already uses
		/// (see SyncFileRevisions/StaticSyncWorker) -- rather than run one at a time.
		/// <paramref name="onProgress"/> lets the caller show that it's still working rather than
		/// appearing to hang.
		/// </summary>
		public Task ResolveCandidatesAsync(IPerforceConnection perforce, ProjectInfo project, IReadOnlyList<CrossBranchCandidate> candidates, HashSet<string> resolvedRelativePaths, Action<FileReference>? onInstalling, ILogger logger, Action<int, int>? onProgress, int numThreads, CancellationToken cancellationToken)
			=> ResolveCandidatesAsync(perforce, project, candidates, 0, resolvedRelativePaths, onInstalling, logger, onProgress, numThreads, cancellationToken);

		/// <summary>
		/// As above. With <paramref name="changeNumber"/>, the changelist being synced to, digests and types are first looked up a
		/// whole depot subtree or folder at a time at that changelist (see <see cref="PrefetchByFolderAsync"/>), which is far
		/// faster than per-file specs; candidates it doesn't cover are looked up per file as before.
		/// </summary>
		public async Task ResolveCandidatesAsync(IPerforceConnection perforce, ProjectInfo project, IReadOnlyList<CrossBranchCandidate> candidates, int changeNumber, HashSet<string> resolvedRelativePaths, Action<FileReference>? onInstalling, ILogger logger, Action<int, int>? onProgress, int numThreads, CancellationToken cancellationToken)
		{
			if (candidates.Count == 0)
			{
				return;
			}

			if (_serverId == null)
			{
				// Not the caller's connection: it goes on to run the main sync, and a timeout would drop it
				using ReopenableConnection infoConnection = new ReopenableConnection(perforce);
				_serverId = await CrossBranchFileCache.TryGetServerIdAsync(infoConnection, BatchTimeout, cancellationToken);
			}

			// Named once here, so that the line for each reused file only needs the file
			if (_siblingCaches.Count > 0)
			{
				logger.LogInformation("Cross-branch cache: reusing files from {Roots}", String.Join(", ", _siblingCaches.Select(x => x.RootDir.FullName)));
			}

			IReadOnlyDictionary<string, PrefetchedRevision> prefetched = (changeNumber > 0)
				? await PrefetchByFolderAsync(perforce, candidates, changeNumber, numThreads, logger, cancellationToken)
				: new Dictionary<string, PrefetchedRevision>(StringComparer.Ordinal);

			// Note: this still runs the fstat batches (and records digests locally) even when there
			// are no known sibling roots yet -- otherwise a machine's first/only branch could never
			// self-populate a cache for a second branch enlistment to discover later.

			if (_includeText)
			{
				_textMode = await GetClientTextModeAsync(perforce, logger, cancellationToken);
			}

			ConcurrentQueue<List<CrossBranchCandidate>> batchQueue = new ConcurrentQueue<List<CrossBranchCandidate>>();
			for (int batchStart = 0; batchStart < candidates.Count; batchStart += _batchSize)
			{
				batchQueue.Enqueue(candidates.Skip(batchStart).Take(_batchSize).ToList());
			}

			int totalBatches = batchQueue.Count;
			int completedBatches = 0;
			object updateLock = new object();
			int numWorkers = Math.Max(Math.Min(totalBatches, numThreads), 1);

			// Checking a file means hashing it, on one core, and copies are disk bound, not connection bound, so they get more
			// threads than the Perforce workers: _fileThreads across all batches (UserSettings.CrossBranchCacheFileThreads),
			// and never fewer than the workers, so that no connection waits for a slot
			using SemaphoreSlim copyGate = new SemaphoreSlim(Math.Max(numWorkers, _fileThreads));

			async Task RunWorkerAsync()
			{
				// Each worker has its own connection, and never uses the caller's: the caller goes on to
				// run the main sync on it, and a batch that times out drops the connection it ran on (see
				// ReopenableConnection). For the same reason the worker opens a new connection after a
				// timeout or failure instead of carrying on with the old one, which would make every later
				// batch return nothing at once.
				//
				// Circuit breaker: a persistent connection failure (VPN drop, sleep/wake -- the exact
				// scenario BatchTimeout exists for) would otherwise make every remaining batch on this
				// worker individually stall for the full BatchTimeout before being skipped, one
				// after another -- with thousands of batches possible for a large candidate set, that
				// could stall resolution for hours instead of falling back to the normal sync path
				// promptly. After a couple of consecutive timeouts, stop drawing more batches from the
				// shared queue on this worker; any batches left unprocessed when every worker has
				// done this simply never get a cross-branch lookup and fall through to the normal sync,
				// same as any other cache miss -- this feature is an optimization, never required for
				// correctness.
				const int MaxConsecutiveTimeouts = 2;
				int consecutiveTimeouts = 0;

				using ReopenableConnection workerConnection = new ReopenableConnection(perforce);
				while (batchQueue.TryDequeue(out List<CrossBranchCandidate>? batch))
				{
					// Opened only once there is a batch for it, so idle workers open no connection. Opening
					// one gets the same time limit as a batch, since it is most likely to stall right after a
					// timeout. A worker that can't open one stops; its batch falls through to the normal sync,
					// like any other cache miss, and the other workers carry on.
					IPerforceConnection batchConnection;
					try
					{
						using CancellationTokenSource connectCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
						connectCts.CancelAfter(BatchTimeout);
						batchConnection = await workerConnection.GetAsync(connectCts.Token);
					}
					catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
					{
						logger.LogWarning("Cross-branch cache: opening a Perforce connection timed out after {Minutes} minutes; stopping this worker, and falling back to syncing its files from Perforce normally.", BatchTimeout.TotalMinutes);
						return;
					}
					catch (PerforceException ex)
					{
						logger.LogWarning(ex, "Cross-branch cache: couldn't open a Perforce connection; stopping this worker, and falling back to syncing its files from Perforce normally.");
						return;
					}

					bool timedOut = await ResolveBatchAsync(batchConnection, project, batch, prefetched, resolvedRelativePaths, onInstalling, updateLock, copyGate, logger, cancellationToken);

					int done = Interlocked.Increment(ref completedBatches);
					onProgress?.Invoke(Math.Min(done * _batchSize, candidates.Count), candidates.Count);

					if (timedOut)
					{
						workerConnection.Reset();

						consecutiveTimeouts++;
						if (consecutiveTimeouts >= MaxConsecutiveTimeouts)
						{
							logger.LogWarning("Cross-branch cache: stopping this worker after {Count} consecutive batch timeouts; remaining batches will go to other workers, or fall through to the normal sync path if none are left.", consecutiveTimeouts);
							return;
						}
					}
					else
					{
						consecutiveTimeouts = 0;
					}
				}
			}

			// Every worker disposes its own connection before its task completes, so there is nothing
			// left to clean up here.
			List<Task> workerTasks = new List<Task>();
			for (int workerIdx = 0; workerIdx < numWorkers; workerIdx++)
			{
				workerTasks.Add(Task.Run(RunWorkerAsync, cancellationToken));
			}
			await Task.WhenAll(workerTasks);

			onProgress?.Invoke(candidates.Count, candidates.Count);
		}

		/// <summary>
		/// Folders with fewer candidates than this are looked up per file: a folder lookup lists every file in the folder,
		/// and a folder with many files and a handful of candidates would cost more that way than per file
		/// </summary>
		internal const int FolderLookupMinCandidates = 8;

		/// <summary>
		/// Folder specs per fstat call in <see cref="PrefetchByFolderAsync"/>
		/// </summary>
		const int FoldersPerLookup = 50;

		/// <summary>
		/// Syncs with fewer candidates than this don't look for subtrees to look up whole: the folder and per-file lookups are
		/// quick at that size, and choosing subtrees costs a few server calls of its own
		/// </summary>
		internal const int SubtreeLookupMinCandidates = 5000;

		/// <summary>
		/// A subtree is looked up whole if at least one of every this many of its files is a candidate. Measured on a large
		/// depot, a per-file spec costs about 11 ms for fstat and 3 ms for files, and each record of a subtree spec about
		/// 0.01 ms for either, so a subtree costs less even with several hundred files per candidate; this keeps a margin.
		/// </summary>
		internal const int SubtreeMaxFilesPerCandidate = 500;

		/// <summary>
		/// Largest subtree looked up in one spec (about 10 seconds of records); a larger one is split into its subfolders,
		/// so the work spreads across connections and stays well inside <see cref="BatchTimeout"/>
		/// </summary>
		internal const int SubtreeMaxFiles = 1_000_000;

		/// <summary>
		/// Folders with fewer candidates than this aren't considered as subtrees, and are left to the folder and per-file lookups
		/// </summary>
		internal const int SubtreeMinCandidates = 64;

		/// <summary>
		/// Subtree specs per 'sizes -s' call while choosing subtrees
		/// </summary>
		const int SubtreesPerSizesCall = 200;

		internal static string GetDepotFolder(string depotFile)
		{
			int slash = depotFile.LastIndexOf('/');
			return (slash > 0) ? depotFile.Substring(0, slash) : depotFile;
		}

		/// <summary>
		/// The folders worth looking up whole: those with at least <see cref="FolderLookupMinCandidates"/> candidates
		/// </summary>
		internal static List<string> GetLookupFolders(IEnumerable<CrossBranchCandidate> candidates)
		{
			return candidates.GroupBy(c => GetDepotFolder(c.DepotFile), StringComparer.Ordinal)
				.Where(g => g.Count() >= FolderLookupMinCandidates)
				.Select(g => g.Key)
				.ToList();
		}

		/// <summary>
		/// The depot subtrees worth looking up whole ('&lt;folder&gt;/...'), and how many files each has. Starts from the folder
		/// holding every candidate and works down: a folder is taken if it has no more than <see cref="SubtreeMaxFiles"/> files
		/// and no more than <see cref="SubtreeMaxFilesPerCandidate"/> per candidate under it, and otherwise its subfolders with
		/// at least <see cref="SubtreeMinCandidates"/> candidates are tried in turn. <paramref name="getFileCounts"/> gives the
		/// number of files under each of a list of folders ('sizes -s'), or null if it can't, which ends the search with what
		/// it has. After a stream switch or a full resync nearly every file is a candidate, mostly in one-file-per-actor
		/// folders that the folder lookup can't take, and this finds subtrees for almost all of them.
		/// </summary>
		internal static async Task<List<(string Folder, int Files)>> ChooseSubtreesAsync(IReadOnlyList<CrossBranchCandidate> candidates, Func<IReadOnlyList<string>, Task<IReadOnlyDictionary<string, int>?>> getFileCounts)
		{
			List<(string Folder, int Files)> chosen = new List<(string Folder, int Files)>();
			if (candidates.Count < SubtreeLookupMinCandidates)
			{
				return chosen;
			}

			// Candidates under each folder, at every depth, and the subfolders of each that hold any
			Dictionary<string, int> counts = new Dictionary<string, int>(StringComparer.Ordinal);
			foreach (CrossBranchCandidate candidate in candidates)
			{
				string folder = GetDepotFolder(candidate.DepotFile);
				counts[folder] = counts.GetValueOrDefault(folder) + 1;
			}
			Dictionary<string, List<string>> subfolders = new Dictionary<string, List<string>>(StringComparer.Ordinal);
			foreach ((string folder, int count) in counts.ToList())
			{
				string child = folder;
				bool newChild = true;
				for (int slash = child.LastIndexOf('/'); slash > 1; slash = child.LastIndexOf('/'))
				{
					string parent = child.Substring(0, slash);
					if (newChild)
					{
						if (!subfolders.TryGetValue(parent, out List<string>? list))
						{
							list = new List<string>();
							subfolders.Add(parent, list);
						}
						list.Add(child);
					}
					newChild = !counts.ContainsKey(parent);
					counts[parent] = counts.GetValueOrDefault(parent) + count;
					child = parent;
				}
			}

			// The folder holding every candidate: from each depot's root, down while one subfolder holds them all. A depot root
			// itself ('//depot') covers every stream in it, so it's never asked about.
			List<string> frontier = new List<string>();
			foreach (string root in counts.Keys.Where(x => x.LastIndexOf('/') == 1))
			{
				string folder = root;
				while (subfolders.TryGetValue(folder, out List<string>? list) && list.Count == 1 && counts[list[0]] == counts[folder])
				{
					folder = list[0];
				}
				if (folder == root)
				{
					frontier.AddRange(subfolders.GetValueOrDefault(folder) ?? new List<string>());
				}
				else
				{
					frontier.Add(folder);
				}
			}
			frontier.RemoveAll(x => counts[x] < SubtreeMinCandidates);

			while (frontier.Count > 0)
			{
				IReadOnlyDictionary<string, int>? files = await getFileCounts(frontier);
				if (files == null)
				{
					break;
				}

				List<string> next = new List<string>();
				foreach (string folder in frontier)
				{
					if (files.TryGetValue(folder, out int numFiles) && numFiles > 0 && numFiles <= SubtreeMaxFiles && numFiles <= (long)counts[folder] * SubtreeMaxFilesPerCandidate)
					{
						chosen.Add((folder, numFiles));
					}
					else if (subfolders.TryGetValue(folder, out List<string>? list))
					{
						next.AddRange(list.Where(x => counts[x] >= SubtreeMinCandidates));
					}
				}
				frontier = next;
			}
			return chosen;
		}

		/// <summary>
		/// Whether <paramref name="depotFile"/> is under one of <paramref name="folders"/>
		/// </summary>
		internal static bool IsUnderAny(string depotFile, IReadOnlySet<string> folders)
		{
			for (int slash = depotFile.LastIndexOf('/'); slash > 1; slash = depotFile.LastIndexOf('/', slash - 1))
			{
				if (folders.Contains(depotFile.Substring(0, slash)))
				{
					return true;
				}
			}
			return false;
		}

		/// <summary>
		/// One result of 'sizes -s': the spec, as given, and how many files it covers
		/// </summary>
		internal sealed class SubtreeSizeRecord
		{
			[PerforceTag("path")]
			public string Path { get; set; } = String.Empty;

			[PerforceTag("fileCount")]
			public int FileCount { get; set; }
		}

		/// <summary>
		/// The number of files under each of <paramref name="folders"/> at <paramref name="changeNumber"/> ('sizes -s
		/// &lt;folder&gt;/...@&lt;change&gt;', <see cref="SubtreesPerSizesCall"/> folders a call, across up to
		/// <paramref name="numThreads"/> connections of its own), or null if any call fails or times out
		/// </summary>
		static async Task<IReadOnlyDictionary<string, int>?> GetSubtreeFileCountsAsync(IPerforceConnection perforce, IReadOnlyList<string> folders, int changeNumber, int numThreads, ILogger logger, CancellationToken cancellationToken)
		{
			string suffix = $"/...@{changeNumber}";
			ConcurrentDictionary<string, int> counts = new ConcurrentDictionary<string, int>(StringComparer.Ordinal);
			ConcurrentQueue<List<string>> queue = new ConcurrentQueue<List<string>>();
			for (int idx = 0; idx < folders.Count; idx += SubtreesPerSizesCall)
			{
				queue.Enqueue(folders.Skip(idx).Take(SubtreesPerSizesCall).Select(x => x + suffix).ToList());
			}

			bool failed = false;
			async Task RunWorkerAsync()
			{
				using ReopenableConnection connection = new ReopenableConnection(perforce);
				while (!Volatile.Read(ref failed) && queue.TryDequeue(out List<string>? specs))
				{
					try
					{
						using CancellationTokenSource cts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
						cts.CancelAfter(BatchTimeout);
						IPerforceConnection sizesConnection = await connection.GetAsync(cts.Token);
						await foreach (PerforceResponse<SubtreeSizeRecord> response in sizesConnection.StreamCommandAsync<SubtreeSizeRecord>("sizes", new[] { "-s" }, specs, null, cts.Token))
						{
							if (response.Succeeded && response.Data.Path.EndsWith(suffix, StringComparison.Ordinal))
							{
								counts[response.Data.Path.Substring(0, response.Data.Path.Length - suffix.Length)] = response.Data.FileCount;
							}
						}
					}
					catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
					{
						logger.LogWarning("Cross-branch cache: counting files to look up by subtree timed out after {Minutes} minutes; looking files up by folder or one by one instead.", BatchTimeout.TotalMinutes);
						Volatile.Write(ref failed, true);
					}
					catch (PerforceException ex)
					{
						logger.LogWarning(ex, "Cross-branch cache: counting files to look up by subtree failed; looking files up by folder or one by one instead.");
						Volatile.Write(ref failed, true);
					}
				}
			}

			List<Task> workers = new List<Task>();
			for (int idx = 0; idx < Math.Max(1, Math.Min(numThreads, queue.Count)); idx++)
			{
				workers.Add(Task.Run(RunWorkerAsync, cancellationToken));
			}
			await Task.WhenAll(workers);
			return failed ? null : counts;
		}

		/// <summary>
		/// What a subtree or folder lookup found for a candidate: its revision's digest (16 bytes rather than a 32 character
		/// string, since a full resync finds millions) and size, and its type (null if the type lookup didn't return it, in
		/// which case the batch looks it up per file)
		/// </summary>
		internal readonly record struct PrefetchedRevision(Md5Hash Digest, long FileSize, string? Type);

		/// <summary>
		/// Looks up digests, sizes and types for the candidates in subtrees and folders with enough of them, so that they need
		/// no per-file lookup: 'fstat -Ol' and 'files' of '&lt;folder&gt;/...@&lt;change&gt;' for each subtree chosen by
		/// <see cref="ChooseSubtreesAsync"/>, then of '&lt;folder&gt;/*@&lt;change&gt;' for each folder with enough of the
		/// candidates left. Perforce answers these far faster than the same files as separate specs: measured on a large depot,
		/// a per-file spec costs about 11 ms for fstat and 3 ms for files, and each record of a folder or subtree spec about
		/// 0.01 ms; 5,000 candidates in 239 folders took 3 seconds by folder against 47 per file. A record is only kept if its
		/// revision at that changelist is the candidate's; everything else, and every lookup that fails or times out, simply
		/// leaves those candidates to the per-file lookup. Runs across up to <paramref name="numThreads"/> connections of its
		/// own, like the batches.
		/// </summary>
		static async Task<IReadOnlyDictionary<string, PrefetchedRevision>> PrefetchByFolderAsync(IPerforceConnection perforce, IReadOnlyList<CrossBranchCandidate> candidates, int changeNumber, int numThreads, ILogger logger, CancellationToken cancellationToken)
		{
			ConcurrentDictionary<string, PrefetchedRevision> found = new ConcurrentDictionary<string, PrefetchedRevision>(StringComparer.Ordinal);

			List<(string Folder, int Files)> subtrees = await ChooseSubtreesAsync(candidates, folders => GetSubtreeFileCountsAsync(perforce, folders, changeNumber, numThreads, logger, cancellationToken));
			HashSet<string> subtreeFolders = new HashSet<string>(subtrees.Select(x => x.Folder), StringComparer.Ordinal);
			List<string> folders = GetLookupFolders((subtreeFolders.Count > 0) ? candidates.Where(c => !IsUnderAny(c.DepotFile, subtreeFolders)) : candidates);
			if (subtrees.Count == 0 && folders.Count == 0)
			{
				return found;
			}

			Dictionary<string, CrossBranchCandidate> wanted = new Dictionary<string, CrossBranchCandidate>(StringComparer.Ordinal);
			foreach (CrossBranchCandidate candidate in candidates)
			{
				wanted[candidate.DepotFile] = candidate;
			}

			// Largest subtrees first, so the connections finish together
			ConcurrentQueue<List<string>> queue = new ConcurrentQueue<List<string>>();
			foreach ((string folder, int _) in subtrees.OrderByDescending(x => x.Files))
			{
				queue.Enqueue(new List<string> { $"{folder}/...@{changeNumber}" });
			}
			for (int idx = 0; idx < folders.Count; idx += FoldersPerLookup)
			{
				queue.Enqueue(folders.Skip(idx).Take(FoldersPerLookup).Select(x => $"{x}/*@{changeNumber}").ToList());
			}

			if (subtrees.Count > 0)
			{
				logger.LogInformation("Cross-branch cache: looking up {Subtrees:N0} subtrees ({Files:N0} files) and {Folders:N0} folders...", subtrees.Count, subtrees.Sum(x => (long)x.Files), folders.Count);
			}
			else
			{
				logger.LogInformation("Cross-branch cache: looking up {Count:N0} folders...", folders.Count);
			}

			// A few dozen types cover a whole depot; each is kept once
			ConcurrentDictionary<string, string> typeNames = new ConcurrentDictionary<string, string>(StringComparer.Ordinal);
			async Task RunWorkerAsync()
			{
				// As for the batch workers (see ResolveCandidatesAsync): after two lookups in a row time out or fail, the connection is most
				// likely gone for a while, and every further one would wait out the timeout too. The lookups this worker leaves undone fall
				// to the per-file lookup.
				const int MaxConsecutiveFailures = 2;
				int consecutiveFailures = 0;
				using ReopenableConnection connection = new ReopenableConnection(perforce);
				while (consecutiveFailures < MaxConsecutiveFailures && queue.TryDequeue(out List<string>? specs))
				{
					try
					{
						using CancellationTokenSource cts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
						cts.CancelAfter(BatchTimeout);
						IPerforceConnection lookupConnection = await connection.GetAsync(cts.Token);

						// The type of each candidate's revision first (fstat's headType is the type at the depot's head, not at this
						// revision), then its digest and size
						Dictionary<string, string> types = new Dictionary<string, string>(StringComparer.Ordinal);
						bool lookupFailed = false;
						await foreach (PerforceResponse<FilesRecord> response in lookupConnection.StreamCommandAsync<FilesRecord>("files", Array.Empty<string>(), specs, null, cts.Token))
						{
							lookupFailed |= CrossBranchFileCache.IsFailedResponse(response.Error?.Severity);
							FilesRecord record = response.Succeeded ? response.Data : null!;
							if (record != null && record.DepotFile != null && record.Type != null && wanted.TryGetValue(record.DepotFile, out CrossBranchCandidate candidate) && record.Revision == candidate.Revision)
							{
								types[candidate.DepotFile] = typeNames.GetOrAdd(record.Type, record.Type);
							}
						}
						await foreach (PerforceResponse<FStatRecord> response in lookupConnection.TryFStatAsync(-1, -1, null, "depotFile,digest,fileSize,headRev", -1, FStatOptions.IncludeFileSizes, specs, cts.Token))
						{
							lookupFailed |= CrossBranchFileCache.IsFailedResponse(response.Error?.Severity);
							FStatRecord record = response.Succeeded ? response.Data : null!;
							if (record != null && record.DepotFile != null && record.Digest != null && wanted.TryGetValue(record.DepotFile, out CrossBranchCandidate candidate) && record.HeadRevision == candidate.Revision)
							{
								try
						{
							found[candidate.DepotFile] = new PrefetchedRevision(Md5Hash.Parse(record.Digest), record.FileSize, types.GetValueOrDefault(candidate.DepotFile));
						}
						catch (FormatException)
						{
							// Left to the per-file lookup, like any other record this can't use
						}
							}
						}
						if (lookupFailed)
						{
							// What a dropped connection gives rather than an exception: the records that came are kept, and the connection is
							// opened again for the next lookup
							logger.LogWarning("Cross-branch cache: a folder or subtree lookup failed; the files it didn't find will be looked up one by one.");
							connection.Reset();
							consecutiveFailures++;
						}
						else
						{
							consecutiveFailures = 0;
						}
					}
					catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
					{
						logger.LogWarning("Cross-branch cache: a folder or subtree lookup timed out after {Minutes} minutes; those files will be looked up one by one.", BatchTimeout.TotalMinutes);
						connection.Reset();
						consecutiveFailures++;
					}
					catch (PerforceException ex)
					{
						logger.LogWarning(ex, "Cross-branch cache: a folder or subtree lookup failed; those files will be looked up one by one.");
						connection.Reset();
						consecutiveFailures++;
					}
				}
				if (consecutiveFailures >= MaxConsecutiveFailures)
				{
					logger.LogWarning("Cross-branch cache: {Count} folder or subtree lookups in a row timed out or failed; this connection is stopping, and the lookups it leaves are done one file at a time.", consecutiveFailures);
				}
			}

			List<Task> workers = new List<Task>();
			for (int idx = 0; idx < Math.Max(1, Math.Min(numThreads, queue.Count)); idx++)
			{
				workers.Add(Task.Run(RunWorkerAsync, cancellationToken));
			}
			await Task.WhenAll(workers);
			logger.LogInformation("Cross-branch cache: found {Count:N0} of {Total:N0} files by subtree or folder.", found.Count, candidates.Count);
			return found;
		}

		/// <summary>
		/// How this client writes text files (see <see cref="CrossBranchTextMode"/>), from its LineEnd option. Read on a
		/// connection of its own, for the same reason as the batches' (see ReopenableConnection); if it can't be read, text
		/// files are simply left to the normal sync.
		/// </summary>
		static async Task<CrossBranchTextMode> GetClientTextModeAsync(IPerforceConnection perforce, ILogger logger, CancellationToken cancellationToken)
		{
			try
			{
				using ReopenableConnection connection = new ReopenableConnection(perforce);
				using CancellationTokenSource cts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
				cts.CancelAfter(BatchTimeout);
				IPerforceConnection clientConnection = await connection.GetAsync(cts.Token);
				PerforceResponse<ClientRecord> response = await clientConnection.TryGetClientAsync(perforce.Settings.ClientName, cts.Token);
				if (response.Succeeded)
				{
					CrossBranchTextMode textMode = CrossBranchFileCache.GetTextMode(response.Data.LineEnd, OperatingSystem.IsWindows());
					logger.LogInformation("Cross-branch cache: text files {Included} (client LineEnd {LineEnd}).", textMode == CrossBranchTextMode.None ? "are not reused" : "are reused too", response.Data.LineEnd);
					return textMode;
				}
			}
			catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
			{
			}
			catch (PerforceException)
			{
			}
			logger.LogWarning("Cross-branch cache: couldn't read this client's line endings; text files will be synced from Perforce normally.");
			return CrossBranchTextMode.None;
		}

		/// <summary>
		/// Resolves a single batch of candidates on the given connection: one fstat round-trip,
		/// then per-candidate digest/type checks and (on a sibling hit) copy+verify. Safe to run
		/// concurrently across batches on different connections -- shared in-memory state
		/// (<see cref="_localCache"/>, the resolved count, <see cref="ResolvedBytes"/>,
		/// and the caller's <paramref name="resolvedRelativePaths"/>) is only ever touched under
		/// <paramref name="updateLock"/>; the file copy/verify itself (the expensive part) runs
		/// outside the lock since it touches a different file per candidate.
		/// </summary>
		/// <returns>
		/// True if a Perforce command for this batch timed out (see <see cref="BatchTimeout"/>) or failed
		/// -- callers use this to replace the worker's connection, which a timeout drops, and to detect
		/// a connection problem that persists (VPN drop, sleep/wake) and stop feeding the worker more
		/// batches, rather than let every remaining batch stall for the full timeout one after another.
		/// </returns>
		async Task<bool> ResolveBatchAsync(IPerforceConnection perforce, ProjectInfo project, List<CrossBranchCandidate> batch, IReadOnlyDictionary<string, PrefetchedRevision> prefetched, HashSet<string> resolvedRelativePaths, Action<FileReference>? onInstalling, object updateLock, SemaphoreSlim copyGate, ILogger logger, CancellationToken cancellationToken)
		{
			// Batches run concurrently across worker connections, so there's no meaningful single
			// "batch N of M" sequence to report here (see ResolveCandidatesAsync's onProgress for
			// the overall running total instead) -- this just proves the log isn't silent.
			logger.LogInformation("Cross-branch cache: checking a batch of {Count} files...", batch.Count);

			// A sibling that has the same depot file at the same revision already recorded what the server
			// would answer (digest and type), so those candidates need no lookup. The copy is still verified
			// against that digest.
			//
			// The sibling's cache is trusted here by design: it belongs to another workspace of the same user,
			// and not asking Perforce for what is cached locally is the point. The accepted gap is a file
			// obliterated and added again with the same revision number and size, which matches a stale entry.
			// Candidates the subtree and folder lookups found already have Perforce's digest and type, so they
			// go the normal way instead: there is no lookup left to save, and the gap doesn't arise.
			Dictionary<string, SiblingRevision> siblingRevisions = new Dictionary<string, SiblingRevision>(StringComparer.Ordinal);
			List<CrossBranchCandidate> lookupCandidates = [];
			foreach (CrossBranchCandidate candidate in batch)
			{
				// A file named like a temp file is left to the normal sync: its path is where the copy of the
				// file next to it keeps its temp file, and the two copies would run at the same time
				if (candidate.RelativePath.EndsWith(TempFileSuffix, StringComparison.OrdinalIgnoreCase))
				{
					continue;
				}

				if (!prefetched.ContainsKey(candidate.DepotFile) && TryFindSiblingRevision(candidate, out SiblingRevision siblingRevision))
				{
					siblingRevisions[candidate.DepotFile] = siblingRevision;
				}
				else
				{
					lookupCandidates.Add(candidate);
				}
			}

			// '#' selects a specific revision number; '@' would select "as of this changelist
			// number" instead, which is a different (and on this depot's scale, essentially
			// always wrong) thing. DepotFile comes back from the server already in escaped form
			// (e.g. a real '#' in a filename arrives as '%23'), so it's used as-is here -- same as
			// every other pre-existing use of DepotFile in this codebase (e.g. WorkspaceUpdate.cs's
			// ResolveAsync(..., unresolvedFile.DepotFile, ...)); escaping it again would double-escape
			// and break the spec for exactly the files with special characters that need it most.
			List<string> fstatSpecs = lookupCandidates.Select(c => $"{c.DepotFile}#{c.Revision}").ToList();

			// Ordinal, not OrdinalIgnoreCase: depot paths are a server-side Perforce namespace, always
			// case-sensitive on a case-sensitive server regardless of this client's platform (unlike
			// FileHashCache.PathComparer's workspace-relative paths, which follow the local filesystem's
			// case sensitivity). Two depot paths differing only by case are different files with
			// different digests; treating them as the same dictionary key would let one candidate's
			// record silently evict the other's, so its digest gets checked against the wrong file --
			// and since that same (wrong) digest is what TryCopyAndVerifyAsync verifies the copy
			// against, the mismatch would go completely undetected if the two files' sizes happen to
			// match.
			Dictionary<string, FStatRecord> depotFileToRecord = new Dictionary<string, FStatRecord>(StringComparer.Ordinal);
			// fstat's headType is documented as the type at the depot's actual head revision, not the
			// revision pinned in the spec ('-Ol' is what makes fileSize/digest per-revision -- there's
			// no equivalent for type). 'p4 files' on the same revision-pinned specs, by contrast,
			// returns "the file type after this change" for that exact revision. If a file's type
			// changed between the candidate's revision and head (e.g. gained +x, or lost/gained
			// keyword expansion), using headType here would make the binary-only filter, the
			// AlwaysWritable/read-only decision, and the executable-bit decision below all reason
			// about the wrong revision's type.
			Dictionary<string, string> depotFileToType = new Dictionary<string, string>(StringComparer.Ordinal);
			bool timedOut = false;
			if (lookupCandidates.Count > 0)
			{
				try
				{
					// The normal sync connection disables HangMonitor entirely (see
					// WorkspaceUpdate.ExecuteAsync), so without a timeout here a stalled connection
					// (VPN drop, sleep/wake) would hang this batch -- and the whole sync -- silently
					// and indefinitely, with zero feedback in the log.
					using CancellationTokenSource batchCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
					batchCts.CancelAfter(BatchTimeout);

					// Candidates the subtree and folder lookups already found (see PrefetchByFolderAsync) need no fstat or files of
					// their own
					foreach (CrossBranchCandidate candidate in lookupCandidates)
					{
						if (prefetched.TryGetValue(candidate.DepotFile, out PrefetchedRevision prefetchedRevision))
						{
							depotFileToRecord[candidate.DepotFile] = new FStatRecord { DepotFile = candidate.DepotFile, Digest = prefetchedRevision.Digest.ToString(), FileSize = prefetchedRevision.FileSize };
							if (prefetchedRevision.Type != null)
							{
								depotFileToType[candidate.DepotFile] = prefetchedRevision.Type;
							}
						}
					}
					List<string> perFileSpecs = lookupCandidates.Where(c => !depotFileToRecord.ContainsKey(c.DepotFile)).Select(c => $"{c.DepotFile}#{c.Revision}").ToList();
					bool lookupFailed = false;

					// Restrict the response to only the fields actually read below -- a real win here,
					// since this runs once per batch (see BatchSize) across the whole candidate set.
					if (perFileSpecs.Count > 0)
					{
						await foreach (PerforceResponse<FStatRecord> response in perforce.TryFStatAsync(-1, -1, null, "depotFile,digest,fileSize", -1, FStatOptions.IncludeFileSizes, perFileSpecs, batchCts.Token))
						{
							if (response.Succeeded && response.Data.DepotFile != null && response.Data.Digest != null)
							{
								depotFileToRecord[response.Data.DepotFile] = response.Data;
							}
							else if (CrossBranchFileCache.IsFailedResponse(response.Error?.Severity))
							{
								lookupFailed = true;
							}
						}
					}

					List<string> typeSpecs = (depotFileToType.Count == 0) ? fstatSpecs : lookupCandidates.Where(c => !depotFileToType.ContainsKey(c.DepotFile)).Select(c => $"{c.DepotFile}#{c.Revision}").ToList();
					PerforceResponseList<FilesRecord> filesResponses = (typeSpecs.Count > 0) ? await perforce.TryFilesAsync(FilesOptions.None, typeSpecs, batchCts.Token) : new PerforceResponseList<FilesRecord>();
					foreach (PerforceResponse<FilesRecord> response in filesResponses)
					{
						// Same null guard as the fstat loop just above: a succeeded response can still
						// carry a null record field, whatever the declared (non-nullable) property type
						// claims -- an unguarded index-set here would throw ArgumentNullException on a
						// null DepotFile (null dictionary key), and an unguarded lookup later would throw
						// the same on a null Type passed to Encoding.UTF8.GetBytes.
						if (response.Succeeded && response.Data.DepotFile != null && response.Data.Type != null)
						{
							depotFileToType[response.Data.DepotFile] = response.Data.Type;
						}
						else if (CrossBranchFileCache.IsFailedResponse(response.Error?.Severity))
						{
							lookupFailed = true;
						}
					}

					// A failed response, rather than the "no such file(s)" warning, is what a dropped connection gives (see BackfillAsync).
					// The whole batch goes to the normal sync, the files the subtree and folder lookups found included: flagging them
					// synced on such a connection could return nothing and pass for a success.
					if (lookupFailed)
					{
						timedOut = true;
						logger.LogWarning("Cross-branch cache: Perforce failed to look up some of a batch of {Count} files; syncing the batch from Perforce normally.", lookupCandidates.Count);
					}
				}
				catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
				{
					// This batch's candidates simply fall through to the normal sync path below,
					// same as any other cache miss.
					timedOut = true;
					logger.LogWarning("Cross-branch cache lookup timed out after {Minutes} minutes for a batch of {Count} files; falling back to syncing them from Perforce normally.", BatchTimeout.TotalMinutes, lookupCandidates.Count);
				}
				catch (PerforceException ex)
				{
					// A hard connection/protocol failure (e.g. a dropped TCP connection, or the OS running
					// out of socket resources -- confirmed in production via a WSAENOBUFS failure from this
					// exact fstat/files call) throws immediately rather than hanging, so it isn't caught by
					// the timeout above. Left uncaught, this previously faulted the worker task and, via
					// Task.WhenAll in ResolveCandidatesAsync, aborted the entire sync -- for a feature whose
					// whole point is to be a best-effort optimization that's never required for a sync to
					// succeed. Treat it the same as a timeout: this batch's candidates fall through to the
					// normal sync path, and the worker's own circuit breaker (see RunWorkerAsync) can still
					// abandon a connection that keeps failing this way.
					timedOut = true;
					logger.LogWarning(ex, "Cross-branch cache: Perforce error resolving a batch of {Count} files; falling back to syncing them from Perforce normally.", lookupCandidates.Count);
				}
			}

			// A lookup that timed out or failed has dropped this connection, and a command on a dropped
			// connection can return nothing without reporting an error. Flagging files on it could then pass
			// for a success, so the whole batch is left to the normal sync, sibling matches included.
			if (timedOut)
			{
				return true;
			}

			// Resolved files are flagged synced (have-table only, via FlagBatchSyncedAsync below) as soon as
			// this batch finishes, rather than accumulated across the whole session and flagged at the end.
			async Task<CandidateResult> TryResolveCandidateAsync(CrossBranchCandidate candidate)
			{
				Md5Hash digest;
				FileTypeModifiers modifiers;
				bool crlfToLf = false;
				FileReference? source = null;
				if (siblingRevisions.TryGetValue(candidate.DepotFile, out SiblingRevision siblingRevision))
				{
					// Text revisions never come this way (see TryFindSiblingRevision), so this is a binary file,
					// whose bytes match the digest exactly
					digest = siblingRevision.Digest;
					modifiers = siblingRevision.Modifiers;
					source = siblingRevision.Source;
				}
				else
				{
					if (!depotFileToRecord.TryGetValue(candidate.DepotFile, out FStatRecord? record))
					{
						return CandidateResult.None;
					}

					// Sanity check the fstat result actually describes the revision we asked for --
					// guards against any future filespec mistake silently mismatching a digest to
					// the wrong revision's size.
					if (record.FileSize != candidate.Size)
					{
						return CandidateResult.None;
					}

					// Best-effort filter: skip types where the depot digest may not match the bytes
					// that end up on disk (keyword expansion, and line-ending translation unless this
					// client's is known; see IsEligibleType). This is only an efficiency filter -- the
					// digest check on the bytes themselves, below, is what actually guarantees
					// correctness, regardless of type.
					if (!depotFileToType.TryGetValue(candidate.DepotFile, out string? typeString)
						|| !FileType.TryParse(Encoding.UTF8.GetBytes(typeString), out FileType fileType)
						|| !CrossBranchFileCache.IsEligibleType(fileType, _textMode, out crlfToLf))
					{
						return CandidateResult.None;
					}

					try
					{
						digest = Md5Hash.Parse(record.Digest!);
					}
					catch (FormatException)
					{
						return CandidateResult.None;
					}
					modifiers = CrossBranchFileCache.GetRecordedModifiers(fileType);
				}

				FileReference target = FileReference.Combine(project.LocalRootPath, candidate.RelativePath);
				ulong depotFileHash = (_serverId != null) ? FileHashCache.HashDepotFile(_serverId, candidate.DepotFile) : 0;

				// A file already holding this revision's bytes (most of a workspace after a stream switch, whose have
				// table names the old stream's files) needs no transfer at all, only flagging synced. +w files are
				// writable by design, so a read-only check can't tell them from edits; and off Windows the executable
				// bit can't be confirmed without the copy path's handling, so those are left to it, and so are files executable on
				// disk for a revision that isn't, since keeping a file keeps its permissions. (+m files never get here, see
				// IsEligibleType.)
				if (_adoptExisting
					&& !modifiers.HasFlag(FileTypeModifiers.AlwaysWritable)
					&& (OperatingSystem.IsWindows() || (!modifiers.HasFlag(FileTypeModifiers.Executable) && !IsExecutableOnDisk(target)))
					&& await TryAdoptAsync(target, digest, candidate.Size, crlfToLf, cancellationToken))
				{
					lock (updateLock)
					{
						_localCache.Update(candidate.RelativePath, digest, candidate.Revision, candidate.Size, DateTime.UtcNow, depotFileHash, (int)modifiers);
					}

					// Nothing on disk changes, but the have table is about to, which is what the caller tracks
					onInstalling?.Invoke(target);
					logger.LogInformation("Kept {File}, which already holds this revision", target);
					return CandidateResult.Adopted;
				}

				// Record the digest for this candidate regardless of whether a sibling copy is
				// found below -- we already know it from this fstat batch, so this workspace's
				// own cache builds up incrementally even for files it fetches normally, letting
				// it serve as a source for sibling branches later. The (approximate) timestamp
				// is only used for logging/diagnostics, never for matching -- Digest and Size are
				// what TryFindCandidate actually checks.
				lock (updateLock)
				{
					_localCache.Update(candidate.RelativePath, digest, candidate.Revision, candidate.Size, DateTime.UtcNow, depotFileHash, (int)modifiers);
				}
				// Outside the lock, which every batch worker shares: the sibling caches are only read during a sync
				source ??= CrossBranchFileCache.TryFindCandidate(_siblingCaches, digest, candidate.Size, exactLength: !crlfToLf);

				if (source == null)
				{
					return CandidateResult.None;
				}

				// Read-only is applied to the copy before it is moved into place, unless the type is always writable
				bool makeReadOnly = !modifiers.HasFlag(FileTypeModifiers.AlwaysWritable);
				if (!CopyAndVerify(source, target, digest, candidate.Size, makeReadOnly, crlfToLf))
				{
					return CandidateResult.None;
				}

				// A raw stream copy doesn't preserve the source file's Unix executable bit (unlike a
				// real p4 sync, which sets it per the depot type map). Without this, a binary+x file
				// (e.g. a prebuilt tool/dylib) copied cross-branch would pass digest verification and
				// get marked synced, yet be silently non-executable -- and since the have-table now
				// matches, a normal sync would never notice or re-fetch it to fix that. If setting the
				// bit fails (e.g. GetFileMode itself fails), don't trust this copy as resolved -- leave
				// it out of resolvedRelativePaths so it falls through to the normal sync path below,
				// which sets permissions correctly via Perforce's own typemap-aware transfer.
				if (modifiers.HasFlag(FileTypeModifiers.Executable) && !ApplyExecutableBit(target))
				{
					logger.LogWarning("Could not set the executable bit on {RelativePath} after copying it from {Source}; falling back to a normal Perforce sync for this file.", candidate.RelativePath, source);
					return CandidateResult.None;
				}

				// Its own write time, so that a later backfill sees the file unchanged
				lock (updateLock)
				{
					_localCache.Update(candidate.RelativePath, digest, candidate.Revision, candidate.Size, target.ToFileInfo().LastWriteTimeUtc, depotFileHash, (int)modifiers);
				}

				// One short line per file, like the lines Perforce prints for the files it syncs
				logger.LogInformation("Reused {File}", target);
				return CandidateResult.Copied;
			}

			// Synchronous on purpose: each candidate is already checked on a pool thread of its own (see below), so the async
			// wrapper's Task.Run would only add a hop
			bool CopyAndVerify(FileReference source, FileReference target, Md5Hash digest, long size, bool makeReadOnly, bool crlfToLf)
				=> TryCopyAndVerify(source, target, digest, onInstalling, cancellationToken, size, makeReadOnly, _knownDirectories, crlfToLf);

			// Checks and copies fan out over the pool, bounded by copyGate across all batches, while this batch keeps its one
			// connection. Each check hashes a file, on one core.
			CandidateResult[] results = new CandidateResult[batch.Count];
			List<Task> copyTasks = new List<Task>(batch.Count);
			try
			{
				for (int idx = 0; idx < batch.Count; idx++)
				{
					await copyGate.WaitAsync(cancellationToken);
					int candidateIdx = idx;
					// No token here: a task that never started would never release the gate
					copyTasks.Add(Task.Run(async () =>
					{
						try
						{
							cancellationToken.ThrowIfCancellationRequested();
							results[candidateIdx] = await TryResolveCandidateAsync(batch[candidateIdx]);
						}
						finally
						{
							copyGate.Release();
						}
					}, CancellationToken.None));
				}
			}
			finally
			{
				await Task.WhenAll(copyTasks);
			}

			List<CrossBranchCandidate> resolvedInBatch = batch.Where((_, idx) => results[idx] != CandidateResult.None).ToList();

			if (resolvedInBatch.Count > 0)
			{
				// Only publish as resolved once the whole batch is flagged; otherwise it falls through to the normal sync
				(bool flagged, bool flagTimedOut) = await FlagBatchSyncedAsync(perforce, resolvedInBatch, logger, cancellationToken);
				timedOut |= flagTimedOut;
				if (flagged)
				{
					lock (updateLock)
					{
						for (int idx = 0; idx < batch.Count; idx++)
						{
							if (results[idx] == CandidateResult.None)
							{
								continue;
							}
							CrossBranchCandidate resolved = batch[idx];
							_resolvedCount++;
							ResolvedBytes += resolved.Size;
							resolvedRelativePaths.Add(resolved.RelativePath);
							if (results[idx] == CandidateResult.Adopted)
							{
								_adoptedCount++;
								AdoptedBytes += resolved.Size;
							}
						}
					}
				}
			}

			return timedOut;
		}

		/// <summary>
		/// What became of one candidate in <see cref="ResolveBatchAsync"/>
		/// </summary>
		enum CandidateResult
		{
			/// <summary>
			/// Left to the normal sync
			/// </summary>
			None,

			/// <summary>
			/// Copied from a sibling
			/// </summary>
			Copied,

			/// <summary>
			/// Already held the revision's bytes, so only flagged synced
			/// </summary>
			Adopted,
		}

		/// <summary>
		/// Looks for a sibling that recorded the candidate's exact depot file and revision, with its type, and
		/// still has a file of the right size on disk, so that a sibling that lost the file does not hide one that
		/// still has it. Sibling caches are never modified, so this takes no lock.
		/// </summary>
		/// <param name="candidate">The file to look for</param>
		/// <param name="siblingRevision">What the sibling recorded, and its copy of the file</param>
		/// <returns>True if a sibling has the revision; false if none does or the server is unknown</returns>
		bool TryFindSiblingRevision(CrossBranchCandidate candidate, out SiblingRevision siblingRevision)
		{
			if (_serverId == null)
			{
				siblingRevision = default;
				return false;
			}

			ulong depotFileHash = FileHashCache.HashDepotFile(_serverId, candidate.DepotFile);
			foreach (FileHashCache cache in _siblingCaches)
			{
				// Negative modifiers are unknown (-1) or mark a text revision (see CrossBranchFileCache.TextRevision). A text revision's bytes
				// depend on how each client writes line endings, which only the normal lookup checks: an LF sibling's copy matches the digest
				// exactly, and would be flagged synced in a workspace that writes CRLF.
				FileHashCacheEntry? entry = cache.TryGetEntry(candidate.RelativePath);
				if (entry == null || entry.DepotFileHash != depotFileHash || entry.TypeModifiers < 0 || entry.Revision != candidate.Revision || entry.Length != candidate.Size)
				{
					continue;
				}

				FileReference source;
				try
				{
					source = FileReference.Combine(cache.RootDir, entry.RelativePath);
				}
				catch (Exception ex) when (ex is ArgumentException or NotSupportedException)
				{
					// Corrupt path in the cache (see FileHashCache.GetCandidatesForDigest)
					continue;
				}

				FileInfo info = source.ToFileInfo();
				if (info.Exists && info.Length == candidate.Size)
				{
					siblingRevision = new SiblingRevision(entry.Digest, (FileTypeModifiers)entry.TypeModifiers, source);
					return true;
				}
			}

			siblingRevision = default;
			return false;
		}

		/// <summary>
		/// Returns false if the executable bit could not be applied (e.g. reading the current mode
		/// failed) -- callers must not trust the copy as resolved in that case. Windows has no
		/// executable-bit concept, so there's nothing to do there and this always succeeds.
		/// </summary>
		static bool ApplyExecutableBit(FileReference target)
		{
			const int ExecuteMask = 0b_001_001_001;
			if (RuntimeInformation.IsOSPlatform(OSPlatform.Linux))
			{
				int mode = FileUtils.GetFileMode_Linux(target.FullName);
				if (mode < 0)
				{
					return false;
				}
				FileUtils.SetFileMode_Linux(target.FullName, (ushort)(mode | ExecuteMask));
			}
			else if (RuntimeInformation.IsOSPlatform(OSPlatform.OSX))
			{
				int mode = FileUtils.GetFileMode_Mac(target.FullName);
				if (mode < 0)
				{
					return false;
				}
				FileUtils.SetFileMode_Mac(target.FullName, (ushort)(mode | ExecuteMask));
			}
			return true;
		}

		internal static Task<bool> TryCopyAndVerifyAsync(FileReference source, FileReference target, Md5Hash expectedDigest, CancellationToken cancellationToken)
			=> TryCopyAndVerifyAsync(source, target, expectedDigest, null, cancellationToken);

		internal static Task<bool> TryCopyAndVerifyAsync(FileReference source, FileReference target, Md5Hash expectedDigest, Action<FileReference>? onInstalling, CancellationToken cancellationToken)
			=> TryCopyAndVerifyAsync(source, target, expectedDigest, crlfToLf: false, onInstalling, cancellationToken);

		internal static Task<bool> TryCopyAndVerifyAsync(FileReference source, FileReference target, Md5Hash expectedDigest, bool crlfToLf, Action<FileReference>? onInstalling, CancellationToken cancellationToken)
			=> Task.Run(() => TryCopyAndVerify(source, target, expectedDigest, onInstalling, cancellationToken, crlfToLf: crlfToLf), cancellationToken);

		/// <summary>
		/// Size of the buffer a file is copied through, and of each read and write
		/// </summary>
		const int CopyBufferSize = 1024 * 1024;

		/// <summary>
		/// Alignment of the buffer, and of every read and write but the last, for unbuffered I/O. A multiple of
		/// both 512 byte and 4 KB sector sizes.
		/// </summary>
		const int CopyAlignment = 4096;

		/// <summary>
		/// FILE_FLAG_NO_BUFFERING, which FileOptions has no name for. Copies bypass the system file cache:
		/// pushing this much data through it from many threads at once contends on the memory manager's
		/// standby page lists, and evicts everything else from the cache.
		/// </summary>
		const FileOptions NoBuffering = (FileOptions)0x20000000;

		/// <summary>
		/// Files smaller than this are copied through the file cache. There is too little of their data to
		/// contend on it, and an unbuffered copy costs them an extra call to trim the padded last write.
		/// </summary>
		const long UnbufferedMinSize = 64 * 1024;

		/// <summary>
		/// Options for the copy's file handles: unbuffered where the platform supports it
		/// </summary>
		static readonly FileOptions s_copyOptions = RuntimeInformation.IsOSPlatform(OSPlatform.Windows) ? NoBuffering : FileOptions.None;

		/// <summary>
		/// Pinned copy buffers, kept for reuse; never more of them than concurrent copies
		/// </summary>
		static readonly ConcurrentBag<byte[]> s_copyBuffers = new ConcurrentBag<byte[]>();

		/// <summary>
		/// Copies <paramref name="source"/> over <paramref name="target"/> if its content matches <paramref name="expectedDigest"/>
		/// (as a text file with CRLF line endings, with <paramref name="crlfToLf"/>; see <see cref="ContentDigest"/>).
		/// Small files are dominated by file system calls, not data, so this makes as few of them as it can.
		/// </summary>
		/// <param name="source">The sibling's copy of the file</param>
		/// <param name="target">Where to install the file</param>
		/// <param name="expectedDigest">Digest the copied bytes must have</param>
		/// <param name="onInstalling">Called with the target before it is changed</param>
		/// <param name="cancellationToken">Cancels the copy</param>
		/// <param name="sizeHint">Expected size of the file, or -1 if unknown; picks cached or unbuffered I/O</param>
		/// <param name="makeReadOnly">Whether the installed file should be read-only</param>
		/// <param name="knownDirectories">Directories that already exist, added to as they are created</param>
		/// <param name="crlfToLf">Whether the digest is of the file with each CRLF turned back into LF</param>
		/// <returns>True if the target was installed; false if the copy failed or did not match the digest, or the target is writable</returns>
		internal static bool TryCopyAndVerify(FileReference source, FileReference target, Md5Hash expectedDigest, Action<FileReference>? onInstalling, CancellationToken cancellationToken, long sizeHint = -1, bool makeReadOnly = false, ConcurrentDictionary<string, bool>? knownDirectories = null, bool crlfToLf = false)
		{
			bool wroteTempFile = false;
			FileReference tempFile = new FileReference($"{target.FullName}{TempFileSuffix}");
			try
			{
				// Recorded only once it exists, so that another thread never skips a directory still being created
				if (knownDirectories == null || !knownDirectories.ContainsKey(target.Directory.FullName))
				{
					DirectoryReference.CreateDirectory(target.Directory);
					knownDirectories?.TryAdd(target.Directory.FullName, true);
				}

				// One query answers both whether the target exists and what its attributes are
				FileInfo targetInfo = target.ToFileInfo();
				bool targetExists = targetInfo.Exists;
				if (targetExists)
				{
					// A writable target is either open for edit (should already have been excluded
					// upstream) or a file the user modified outside of Perforce -- either way, don't
					// silently clobber it. UGS's normal sync path has its own clobber-detection/prompt
					// flow for exactly this case; fall through to it instead.
					if (!targetInfo.Attributes.HasFlag(FileAttributes.ReadOnly))
					{
						return false;
					}
				}

				// FileShare.Delete: this feature's whole premise is reading files out of a sibling
				// branch that may itself be mid-sync (see TryFindCandidate's caller). p4 sync replaces
				// a file by writing a temp file and renaming over the target -- without Delete sharing,
				// holding this handle open for the duration of a multi-GB copy would make that rename
				// fail with a sharing violation in the sibling's own sync, for as long as we're reading.
				//
				// The digest is computed from the bytes as they are copied, in large chunks: rereading
				// the temp file to hash it doubled the read volume, in 4 KB reads.
				long bytesCopied = 0;
				long tempLength;
				bool matches;
				bool unbuffered = s_copyOptions.HasFlag(NoBuffering) && (sizeHint < 0 || sizeHint >= UnbufferedMinSize);
				FileOptions copyOptions = unbuffered ? NoBuffering : FileOptions.None;
				if (!s_copyBuffers.TryTake(out byte[]? buffer))
				{
					// Pinned so that the aligned offset into it stays valid
					buffer = GC.AllocateUninitializedArray<byte>(CopyBufferSize + CopyAlignment, pinned: true);
				}
				try
				{
					int bufferOffset = (int)((CopyAlignment - (Marshal.UnsafeAddrOfPinnedArrayElement(buffer, 0).ToInt64() % CopyAlignment)) % CopyAlignment);

					// Plain handles with explicit offsets, not FileStream: it keeps a file position, and syncs it
					// to the handle whenever the handle is used directly, which an unbuffered handle rejects when
					// the position is not a whole number of sectors
					using SafeFileHandle sourceHandle = File.OpenHandle(source.FullName, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete, FileOptions.SequentialScan | copyOptions);

					using SafeFileHandle tempHandle = File.OpenHandle(tempFile.FullName, FileMode.Create, FileAccess.Write, FileShare.None, copyOptions);
					wroteTempFile = true;
					using ContentDigest hasher = new ContentDigest(crlfToLf);
					for (; ; )
					{
						cancellationToken.ThrowIfCancellationRequested();
						int bytesRead = RandomAccess.Read(sourceHandle, buffer.AsSpan(bufferOffset, CopyBufferSize), bytesCopied);
						if (bytesRead == 0)
						{
							break;
						}
						hasher.Append(buffer.AsSpan(bufferOffset, bytesRead));

						// An unbuffered write must be a whole number of sectors, so the last one is padded and
						// the file cut back to its real length
						int bytesToWrite = bytesRead;
						if (unbuffered && (bytesRead % CopyAlignment) != 0)
						{
							bytesToWrite = bytesRead + CopyAlignment - (bytesRead % CopyAlignment);
							Array.Clear(buffer, bufferOffset + bytesRead, bytesToWrite - bytesRead);
						}
						RandomAccess.Write(tempHandle, buffer.AsSpan(bufferOffset, bytesToWrite), bytesCopied);
						bytesCopied += bytesRead;
						if (bytesToWrite != bytesRead)
						{
							RandomAccess.SetLength(tempHandle, bytesCopied);
							break;
						}
					}
					matches = hasher.Matches(expectedDigest);

					// A short read that was not the end of the file would have ended the loop early
					if (bytesCopied != RandomAccess.GetLength(sourceHandle))
					{
						matches = false;
					}

					// Both through the open handle, which is cheaper than going back to the file by path
					tempLength = RandomAccess.GetLength(tempHandle);
					if (makeReadOnly && matches && tempLength == bytesCopied)
					{
						File.SetAttributes(tempHandle, FileAttributes.ReadOnly);
					}
				}
				finally
				{
					s_copyBuffers.Add(buffer);
				}

				// The length check stands in for the reread: it catches a short or truncated temp file.
				if (!matches || tempLength != bytesCopied)
				{
					CleanUpTempFile();
					return false;
				}

				// Report before the first change to the target, so post-sync tooling hears about it even if the batch isn't resolved
				onInstalling?.Invoke(target);

				// Copy into a fresh temp file and move it into place, rather than truncating/rewriting
				// an existing target in place: the target path may be an NTFS hardlink to the same
				// file in another workspace on this machine -- a real, already-tooled-around scenario
				// in this ecosystem (see the "touch-peers" comment on SyncedFiles in WorkspaceUpdate.cs).
				// Rewriting a hardlinked file's data in place modifies the shared inode, silently
				// corrupting every other workspace's copy of that file too -- and since their own have-
				// tables/caches never recorded this sync, none of their own digest checks would ever
				// catch it.
				//
				// Read-only belongs to the file, not to one name of it, so clearing it here to replace
				// the target (as this used to, and as Windows p4 sync does before its own DeleteFile)
				// would make every other workspace's name for that file writable too, for touch-peers to
				// find and repair. NativeFileOps replaces the target without touching the attribute, or,
				// where Windows can't, falls back to clearing it only for a target with no other names. A
				// target it can't replace either way is left for the normal sync.
				if (!NativeFileOps.ReplaceKeepingPeersReadOnly(tempFile, target))
				{
					CleanUpTempFile();
					return false;
				}

				return true;
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
			{
				CleanUpTempFile();
				return false;
			}
			catch (Exception) when (wroteTempFile)
			{
				// Cancellation or another unexpected failure after we started writing the temp file --
				// don't leave it behind for the next sync to trip over. The real target (if it existed)
				// is never touched until the temp file is fully written and digest-verified.
				CleanUpTempFile();
				throw;
			}

			void CleanUpTempFile()
			{
				// A file this call did not create is not its to delete, whatever its name
				if (!wroteTempFile)
				{
					return;
				}

				try
				{
					// Read-only once this call has verified it
					FileReference.SetAttributes(tempFile, FileAttributes.Normal);
					FileReference.Delete(tempFile);
				}
				catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
				{
				}
			}
		}

		/// <summary>
		/// Whether a file has an executable bit set, off Windows (false on Windows). True when its mode can't be read, so that the file
		/// is left to the normal sync.
		/// </summary>
		static bool IsExecutableOnDisk(FileReference file)
		{
			if (OperatingSystem.IsWindows())
			{
				return false;
			}
			try
			{
				return (File.GetUnixFileMode(file.FullName) & (UnixFileMode.UserExecute | UnixFileMode.GroupExecute | UnixFileMode.OtherExecute)) != 0;
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
			{
				return true;
			}
		}

		/// <summary>
		/// Whether <paramref name="target"/> already holds the revision with this digest, so that flagging it synced is all
		/// a sync of it would do. Only a read-only regular file qualifies: writable means checked out or changed outside
		/// Perforce, and either way it's the normal sync's (and its clobber handling's) to deal with. The file is read but
		/// never changed.
		/// </summary>
		internal static async Task<bool> TryAdoptAsync(FileReference target, Md5Hash expectedDigest, long expectedSize, bool crlfToLf, CancellationToken cancellationToken)
		{
			try
			{
				FileInfo info = target.ToFileInfo();
				if (!info.Exists || !info.Attributes.HasFlag(FileAttributes.ReadOnly) || info.Attributes.HasFlag(FileAttributes.ReparsePoint))
				{
					return false;
				}

				// Perforce's size is of the depot form; a CRLF text file is that plus one byte per line, so at most twice it
				if (crlfToLf ? (info.Length < expectedSize || info.Length > 2 * expectedSize) : info.Length != expectedSize)
				{
					return false;
				}

				return await ContentDigest.FileMatchesAsync(target, expectedDigest, crlfToLf, cancellationToken);
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
			{
				return false;
			}
		}

		/// <summary>
		/// Updates Perforce's have-table for the files a single batch just resolved, without
		/// transferring any file content (SyncOptions.KeepWorkspaceFiles, i.e. "sync -k"). Called
		/// immediately after each batch (from <see cref="ResolveBatchAsync"/>) rather than once for
		/// the whole session at the end of the sync -- deferring it would leave disk content and the
		/// have-table able to diverge for the entire (potentially hours-long) transfer that follows;
		/// per-batch keeps that window to a handful of seconds. Returns true only if the command
		/// completed with no error responses, the same success rule the main transfer uses (see
		/// StaticSyncFileRevisions); on false the caller lets the normal transfer sync the batch.
		/// ConnectionFailed is true if the command timed out or failed, which (for a timeout) drops the
		/// connection, so the caller must not use it again.
		/// </summary>
		internal static async Task<(bool Succeeded, bool ConnectionFailed)> FlagBatchSyncedAsync(IPerforceConnection perforce, List<CrossBranchCandidate> resolvedInBatch, ILogger logger, CancellationToken cancellationToken)
		{
			// DepotFile is already in escaped form from the server -- see the same note in
			// ResolveBatchAsync's fstatSpecs.
			List<string> specs = resolvedInBatch.Select(f => $"{f.DepotFile}#{f.Revision}").ToList();
			bool succeeded = true;
			int responses = 0;
			try
			{
				// Same reasoning as every other Perforce call in this class (see ResolveBatchAsync and
				// BackfillAsync): the sync connection runs with EnableHangMonitor = false, so without a
				// timeout here a stalled connection would hang this call -- and, since this is awaited
				// inside a worker task that ResolveCandidatesAsync joins via Task.WhenAll, the entire
				// sync -- silently and indefinitely.
				using CancellationTokenSource batchCts = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
				batchCts.CancelAfter(BatchTimeout);

				await foreach (PerforceResponse<SyncRecord> response in perforce.TrySyncAsync(SyncOptions.KeepWorkspaceFiles, specs, batchCts.Token))
				{
					responses++;
					if (!response.Succeeded && response.Error != null)
					{
						logger.LogWarning("Failed to flag locally-reused file as synced in Perforce: {Error}", response.Error.Data);
						succeeded = false;
					}
				}
			}
			catch (OperationCanceledException) when (!cancellationToken.IsCancellationRequested)
			{
				logger.LogWarning("Flagging locally-reused files as synced timed out after {Minutes} minutes for a batch of {Count} files; syncing them from Perforce normally instead.", BatchTimeout.TotalMinutes, resolvedInBatch.Count);
				return (false, true);
			}
			catch (PerforceException ex)
			{
				// Same reasoning as every other PerforceException catch in this class: a hard
				// connection failure throws immediately rather than hanging, so it isn't caught by the
				// timeout above, and must not be allowed to propagate and fail the whole sync.
				logger.LogWarning(ex, "Failed to flag locally-reused files as synced in Perforce for a batch of {Count} files; syncing them from Perforce normally instead.", resolvedInBatch.Count);
				return (false, true);
			}

			// Perforce answers each file of the command, with a record, a warning or an error. A dropped connection can instead answer
			// with nothing, which would otherwise pass for a success; when the subtree and folder lookups found every file of the
			// batch, this is the first command the batch sends on the connection, so nothing else has shown it to be down.
			IPerforceConnectionStatus? status = perforce as IPerforceConnectionStatus;
			if (responses < specs.Count || (status != null && status.IsDropped))
			{
				logger.LogWarning("Cross-branch cache: Perforce answered for {Responses} of {Count} files flagged as synced, or dropped the connection; syncing the batch from Perforce normally instead.", responses, specs.Count);
				return (false, true);
			}
			return (succeeded, false);
		}

		/// <summary>
		/// Persists this workspace's updated FileHashCache, including entries recorded by
		/// <see cref="ResolveCandidatesAsync(IPerforceConnection, ProjectInfo, IReadOnlyList{CrossBranchCandidate}, int, HashSet{string}, Action{FileReference}?, ILogger, Action{int, int}?, int, CancellationToken)"/> for every candidate it fstat'd (whether or not a
		/// sibling copy was found), so this workspace can serve as a source for its siblings later.
		/// </summary>
		public void SaveLocalCache() => _localCache.Save();

		/// <summary>
		/// Closes the sibling caches this session searched. Safe to call more than once.
		/// </summary>
		public void Close()
		{
			foreach (FileHashCache cache in _siblingCaches)
			{
				cache.Close();
			}
		}

		/// <summary>
		/// Returns an object that closes the sibling caches (see <see cref="Close"/>) when disposed
		/// </summary>
		public IDisposable CloseWhenDone() => new SiblingCloser(this);

		sealed class SiblingCloser(CrossBranchSyncSession session) : IDisposable
		{
			public void Dispose() => session.Close();
		}
	}

	/// <summary>
	/// A Perforce connection of its own, which can be closed and opened again. Every command in this file has a timeout, and
	/// the native client cancels a running command by dropping its connection to the server for good: every later command on
	/// it returns nothing and reports no error (or, with newer native libraries, fails). So the cross-branch cache never times
	/// out a command on a connection its caller goes on to use (the main sync would then silently sync nothing), and opens a
	/// new connection after a timeout rather than carrying on with the old one. Not thread-safe: each user owns one.
	/// </summary>
	sealed class ReopenableConnection : IDisposable
	{
		readonly IPerforceSettings _settings;
		readonly ILogger _logger;
		IPerforceConnection? _connection;

		/// <summary>
		/// Opens connections with the same settings as <paramref name="template"/>, which is never used itself
		/// </summary>
		public ReopenableConnection(IPerforceConnection template)
		{
			_settings = template.Settings;
			_logger = template.Logger;
		}

		/// <summary>
		/// Returns the open connection, opening one first if there is none. Opening one waits on the server like any command,
		/// so it can stall too: <paramref name="cancellationToken"/> (normally the caller's command timeout) stops the wait.
		/// </summary>
		public async Task<IPerforceConnection> GetAsync(CancellationToken cancellationToken)
		{
			if (_connection == null)
			{
				Task<IPerforceConnection> connectTask = PerforceConnection.CreateAsync(_settings, _logger);
				try
				{
					_connection = await connectTask.WaitAsync(cancellationToken);
				}
				catch (OperationCanceledException)
				{
					// The native client cannot cancel a connection attempt, so close the connection if it is made after all
					_ = connectTask.ContinueWith(task => task.Result.Dispose(), CancellationToken.None, TaskContinuationOptions.OnlyOnRanToCompletion, TaskScheduler.Default);
					throw;
				}
			}
			return _connection;
		}

		/// <summary>
		/// Closes the connection after a command on it timed out or failed, so that the next <see cref="GetAsync"/> opens a new one
		/// </summary>
		public void Reset()
		{
			_connection?.Dispose();
			_connection = null;
		}

		/// <inheritdoc/>
		public void Dispose() => Reset();
	}
}
