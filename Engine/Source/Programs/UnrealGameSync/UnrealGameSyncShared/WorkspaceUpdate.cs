// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.Diagnostics.CodeAnalysis;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using EpicGames.Core;
using EpicGames.Perforce;
using EpicGames.ProjectStore;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Logging;
using UnrealGameSync.Lore;
using UnrealGameSync.P4X;

namespace UnrealGameSync
{
	[Flags]
	public enum WorkspaceUpdateOptions
	{
		Sync = 0x01,
		SyncSingleChange = 0x02,
		AutoResolveChanges = 0x04,
		GenerateProjectFiles = 0x08,
		SyncArchives = 0x10,
		Build = 0x20,
		Clean = 0x40,
		ScheduledBuild = 0x80,
		RunAfterSync = 0x100,
		OpenSolutionAfterSync = 0x200,
		ContentOnly = 0x400,
		UpdateFilter = 0x800,
		SyncAllProjects = 0x1000,
		IncludeAllProjectsInSolution = 0x2000,
		RemoveFilteredFiles = 0x4000,
		Clobber = 0x8000,
		Refilter = 0x10000,
		UprojectSpecificSolution = 0x20000,
		FastSync = 0x40000,
		ImportSnapshots = 0x80000,
		SyncLocalProjects = 0x100000,
		SyncBaseContent = 0x200000,
		PreferSlnx = 0x400000,
		PreferSlnf = 0x800000,
	}

	public enum WorkspaceUpdateResult
	{
		Canceled,
		FailedToSync,
		FailedToSyncLoginExpired,
		FilesToDelete,
		FilesToResolve,
		FilesToClobber,
		FailedToCompile,
		FailedToCompileWithCleanWorkspace,
		Success,
	}

	public class PerforceSyncOptions
	{
		public const int DefaultNumRetries = 0;
		public const int DefaultNumThreads = 4;
		public const int DefaultTcpBufferSize = 0;
		public const int DefaultFileBufferSize = 0;

		public const int DefaultMaxCommandsPerBatch = 200;
		public const int DefaultMaxSizePerBatch = 128 * 1024 * 1024;
		public const int DefaultNumSyncErrorRetries = 0;
		public const int DefaultSyncErrorRetryDelay = 0;

		public const bool DefaultUseFastSync = false;
		public const bool DefaultUseNativeLibrary = true;
		public const bool DefaultCollectServerStats = true;

		public int? NumThreads { get; set; }

		public int? MaxCommandsPerBatch { get; set; }
		public int? MaxSizePerBatch { get; set; }

		public int? NumSyncErrorRetries { get; set; }
		public int? SyncErrorRetryDelay { get; set; }

		public bool? UseFastSync { get; set; }

		/// <summary>
		/// Whether the sync preview asks the server to leave out the files the sync filter would discard. Null follows <see cref="DeploymentSettings.LimitMap"/>.
		/// </summary>
		public LimitMapMode? LimitMap { get; set; }

		public bool? UseNativeClient { get; set; }

		/// <summary>
		/// Whether syncs ask the Perforce server for its performance figures for each command ('p4 -Ztrack'), which the sync summary
		/// uses to show how much data was sent. Costs a few KB per command. Null means <see cref="DefaultCollectServerStats"/>.
		/// </summary>
		public bool? CollectServerStats { get; set; }

		public PerforceSyncOptions Clone()
		{
			return (PerforceSyncOptions)MemberwiseClone();
		}
	}

	/// <summary>
	/// What the sync reported doing to each file, counted as the parallel sync workers receive the records. Only the main sync's records
	/// belong here: 'sync -k' (used when reusing files from another local branch) reports the same added/updated/deleted actions while
	/// transferring nothing, so counting its records would show those files as downloaded.
	/// </summary>
	public sealed class SyncActionCounts
	{
		int _downloaded;
		long _downloadedBytes;
		int _deleted;
		int _replaced;

		/// <summary>Files added or updated, whose content was written to disk</summary>
		public int Downloaded => _downloaded;

		/// <summary>Size of the downloaded files</summary>
		public long DownloadedBytes => Interlocked.Read(ref _downloadedBytes);

		/// <summary>Files deleted</summary>
		public int Deleted => _deleted;

		/// <summary>
		/// Files Perforce reported with any other action. After a stream switch nearly every file is "replaced": its depot path changes while
		/// its local path stays the same. Perforce sends content only for the ones whose content differs, and the record doesn't say which,
		/// so the summary works that out from the server's totals. EpicGames.Perforce doesn't know "replaced" yet and parses it as Unknown;
		/// if it gains a value for it, that value should stay distinct from Updated, or every replaced file would be counted as downloaded.
		/// </summary>
		public int Replaced => _replaced;

		/// <summary>
		/// Counts one record from the sync output
		/// </summary>
		public void Add(SyncRecord record)
		{
			switch (record.Action)
			{
				case SyncAction.Added:
				case SyncAction.Updated:
					Interlocked.Increment(ref _downloaded);
					Interlocked.Add(ref _downloadedBytes, record.FileSize);
					break;
				case SyncAction.Deleted:
					Interlocked.Increment(ref _deleted);
					break;
				default:
					Interlocked.Increment(ref _replaced);
					break;
			}
		}
	}

	public class WorkspaceUpdateContext
	{
		public DateTime StartTime { get; set; } = DateTime.UtcNow;

		public int ChangeNumber { get; set; }
		public int? CodeChangeNumber { get; set; }
		public WorkspaceUpdateOptions Options { get; set; }
		public BuildConfig EditorConfig { get; set; }
		public List<string> SyncFilter { get; } = new List<string>();
		public Dictionary<string, IArchive?> ArchiveTypeToArchive { get; } = new Dictionary<string, IArchive?>();
		public Dictionary<string, bool> DeleteFiles { get; } = new Dictionary<string, bool>();

		// Written concurrently by StaticSyncFileRevisions on each sync worker thread
		public ConcurrentDictionary<string, bool> ClobberFiles { get; } = new ConcurrentDictionary<string, bool>();
		public List<ConfigObject> UserBuildStepObjects { get; } = new List<ConfigObject>();
		public HashSet<Guid> CustomBuildSteps { get; } = new HashSet<Guid>();
		public Dictionary<string, string> AdditionalVariables { get; } = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);

		// Files reported by p4 sync (added/updated/deleted). Deletes are included because
		// Windows p4 sync clears RO before DeleteFile, leaving hardlink peers writable on
		// NTFS — touch-peers needs deleted paths to find and re-RO those siblings.
		// ConcurrentBag: parallel sync workers append.
		public ConcurrentBag<string> SyncedFiles { get; } = new ConcurrentBag<string>();

		public PerforceSyncOptions? PerforceSyncOptions { get; set; }
		public List<HaveRecord> HaveFiles { get; } = new List<HaveRecord>(); // Cached when sync filter has changed
		public FilterChangeImpact? DeleteImpact { get; set; } // Measured when a filter change leaves files to remove, for the delete prompt to show
		public List<string> LoreOpenFilesNeedingAttention { get; } = new List<string>(); // Lore mode: open files the user has to deal with before submitting them
		public List<SnapshotSettings> Snapshots {  get; } = new List<SnapshotSettings>();
		public string SnapshotHost { get; set; } = "";
		public string SnapshotNamespace { get; set; } = "";

		// Lore mode: set when the sync failed for want of a valid Lore login, so a front end can offer to log in ('ugs lore-login') and retry
		public bool LoreLoginRequired { get; set; }

		public IServiceProvider ServiceProvider { get; init; }

		public UserSettings? Usersettings { get; init; }

		public UserWorkspaceSettings? UserWorkspaceSettings { get; init; }

		public UserProjectSettings? UserProjectSettings { get; init; }

		// May be updated during sync
#pragma warning disable CA2227 // Collection properties should be read only
		public ConfigFile? ProjectConfigFile { get; set; }
		public IReadOnlyList<string>? ProjectStreamFilter { get; set; }
		public ISet<string> BaseContentPaths { get; set; } = new HashSet<string>();
		public ISet<string> AdditionalPathsToSync { get; set; } = new HashSet<string>();
#pragma warning restore CA2227

		public WorkspaceUpdateContext(
			IServiceProvider serviceProvider,
			UserSettings? usersettings,
			UserWorkspaceSettings? userWorkspaceSettings,
			UserProjectSettings? userProjectSettings,
			int changeNumber, 
			WorkspaceUpdateOptions options, 
			BuildConfig editorConfig, 
			string[]? syncFilter, 
			List<ConfigObject> userBuildSteps, 
			HashSet<Guid>? customBuildSteps)
		{
			ServiceProvider = serviceProvider;
			Usersettings = usersettings;
			UserWorkspaceSettings = userWorkspaceSettings;
			UserProjectSettings = userProjectSettings;
			ChangeNumber = changeNumber;
			Options = options;
			EditorConfig = editorConfig;
			if (syncFilter != null)
			{
				SyncFilter.AddRange(syncFilter);
			}
			UserBuildStepObjects = userBuildSteps;
			if (customBuildSteps != null)
			{
				CustomBuildSteps.UnionWith(customBuildSteps);
			}
		}

		public static WorkspaceUpdateOptions GetOptionsFromConfig(GlobalSettings globalSettings, UserWorkspaceSettings workspaceSettings)
		{
			WorkspaceUpdateOptions options = 0;
			if (globalSettings.AutoResolveConflicts)
			{
				options |= WorkspaceUpdateOptions.AutoResolveChanges;
			}
			if (workspaceSettings.Filter.AllProjects ?? globalSettings.Filter.AllProjects ?? false)
			{
				options |= WorkspaceUpdateOptions.SyncAllProjects;
			}
			if (workspaceSettings.Filter.LocalProjects ?? globalSettings.Filter.LocalProjects ?? false)
			{
				options |= WorkspaceUpdateOptions.SyncLocalProjects;
			}
			if (workspaceSettings.Filter.AllProjectsInSln ?? globalSettings.Filter.AllProjectsInSln ?? false)
			{
				options |= WorkspaceUpdateOptions.IncludeAllProjectsInSolution;
			}
			if (workspaceSettings.Filter.UprojectSpecificSln ?? globalSettings.Filter.UprojectSpecificSln ?? false)
			{
				options |= WorkspaceUpdateOptions.UprojectSpecificSolution;
			}
			if (globalSettings.Perforce.UseFastSync is true)
			{
				options |= WorkspaceUpdateOptions.FastSync;
			}
			if (globalSettings.PreferSlnx)
			{
				options |= WorkspaceUpdateOptions.PreferSlnx;
			}
			if (globalSettings.PreferSlnf)
			{
				options |= WorkspaceUpdateOptions.PreferSlnf;
			}
			return options;
		}
	}

	public class WorkspaceSyncCategory
	{
		public Guid UniqueId { get; set; }
		public bool Enable { get; set; }
		public string Name { get; set; }
		public List<string> Paths { get; } = new List<string>();
		public bool Hidden { get; set; }
		public List<Guid> Requires { get; } = new List<Guid>();
		/// <summary>
		/// Categories that cannot be enabled together with this one,
		/// for example a "sync everything" hub and the per-product categories it supersedes.
		/// The Sync Filter dialog greys out the other side.
		/// The filter itself does not enforce it, so config written by other tools keeps working.
		/// </summary>
		public List<Guid> Conflicts { get; } = new List<Guid>();
		/// <summary>
		/// Optional one-line explanation shown as the tooltip.
		/// Categories without paths have nothing else to show.
		/// </summary>
		public string Description { get; set; } = String.Empty;

		public WorkspaceSyncCategory(Guid uniqueId) : this(uniqueId, "Unnamed")
		{
		}

		public WorkspaceSyncCategory(Guid uniqueId, string name, params string[] paths)
		{
			UniqueId = uniqueId;
			Enable = true;
			Name = name;
			Paths.AddRange(paths);
		}

		public static Dictionary<Guid, bool> GetDefault(IEnumerable<WorkspaceSyncCategory> categories)
		{
			return categories.ToDictionary(x => x.UniqueId, x => x.Enable);
		}

		public static Dictionary<Guid, bool> GetDelta(Dictionary<Guid, bool> source, Dictionary<Guid, bool> target)
		{
			Dictionary<Guid, bool> changes = new Dictionary<Guid, bool>();
			foreach (KeyValuePair<Guid, bool> pair in target)
			{
				bool value;
				if (!source.TryGetValue(pair.Key, out value) || value != pair.Value)
				{
					changes[pair.Key] = pair.Value;
				}
			}
			return changes;
		}

		public static void ApplyDelta(Dictionary<Guid, bool> categories, Dictionary<Guid, bool> delta)
		{
			foreach (KeyValuePair<Guid, bool> pair in delta)
			{
				categories[pair.Key] = pair.Value;
			}
		}

		public override string ToString()
		{
			return Name;
		}
	}

	public class ProjectInfo
	{
		public DirectoryReference LocalRootPath { get; } // ie. local mapping of clientname + branchpath

		public string ClientName { get; }
		public string BranchPath { get; } // starts with a slash if non-empty. does not end with a slash.
		public string ProjectPath { get; } // starts with a slash, uses forward slashes

		public string? StreamName { get; } // name of the current stream

		public string ProjectIdentifier { get; } // stream path to project
		public bool IsEnterpriseProject { get; } // whether it's an enterprise project

		// derived properties
		public FileReference LocalFileName { get; } // local path to the project file
			
		public string ClientRootPath => $"//{ClientName}{BranchPath}";
		public string ClientFileName => $"//{ClientName}{BranchPath}{ProjectPath}";

		public string TelemetryProjectIdentifier => PerforceUtils.GetClientOrDepotDirectoryName(ProjectIdentifier);
		public DirectoryReference EngineDir => DirectoryReference.Combine(LocalRootPath, "Engine");
		public DirectoryReference? ProjectDir => ProjectPath.EndsWith(".uproject", StringComparison.OrdinalIgnoreCase)|| ProjectPath.EndsWith(".uefnproject", StringComparison.OrdinalIgnoreCase) ? LocalFileName.Directory : null;
		public DirectoryReference DataFolder => GetDataFolder(LocalRootPath);
		public DirectoryReference CacheFolder => GetCacheFolder(LocalRootPath);
		public bool IsUEFNProject => ProjectPath.EndsWith(".uefnproject", StringComparison.OrdinalIgnoreCase);  // whether it's a UEFN project

		public static DirectoryReference GetDataFolder(DirectoryReference workspaceDir) => DirectoryReference.Combine(workspaceDir, ".ugs");
		public static DirectoryReference GetCacheFolder(DirectoryReference workspaceDir) => DirectoryReference.Combine(workspaceDir, ".ugs", "cache");

		public ProjectInfo(DirectoryReference localRootPath, string clientName, string branchPath, string projectPath, string localProjectPath, string? streamName, string projectIdentifier, bool isEnterpriseProject)
		{
			ValidateBranchPath(branchPath);
			ValidateProjectPath(projectPath);

			LocalRootPath = localRootPath;
			ClientName = clientName;
			BranchPath = branchPath;
			ProjectPath = projectPath;
			StreamName = streamName;
			ProjectIdentifier = projectIdentifier;
			IsEnterpriseProject = isEnterpriseProject;
			LocalFileName = new FileReference(localProjectPath);
		}

		public static async Task<ProjectInfo> CreateAsync(IPerforceConnection perforceClient, UserWorkspaceSettings settings, CancellationToken cancellationToken)
		{
			string? streamName = await perforceClient.GetCurrentStreamAsync(cancellationToken);

			// Get a unique name for the project that's selected. For regular branches, this can be the depot path. For streams, we want to include the stream name to encode imports.
			string newSelectedProjectIdentifier;
			if (streamName != null)
			{
				string expectedPrefix = String.Format("//{0}/", perforceClient.Settings.ClientName);
				if (!settings.ClientProjectPath.StartsWith(expectedPrefix, StringComparison.InvariantCultureIgnoreCase))
				{
					throw new UserErrorException($"Unexpected client path; expected '{settings.ClientProjectPath}' to begin with '{expectedPrefix}'");
				}
				string? streamPrefix = await TryGetStreamPrefixAsync(perforceClient, streamName, cancellationToken);
				if (streamPrefix == null)
				{
					throw new UserErrorException("Unable to get stream prefix");
				}
				newSelectedProjectIdentifier = String.Format("{0}/{1}", streamPrefix, settings.ClientProjectPath.Substring(expectedPrefix.Length));
			}
			else
			{
				List<PerforceResponse<WhereRecord>> records = await perforceClient.TryWhereAsync(settings.ClientProjectPath, cancellationToken).Where(x => !x.Succeeded || !x.Data.Unmap).ToListAsync(cancellationToken);
				if (!records.Succeeded() || records.Count != 1)
				{
					throw new UserErrorException($"Couldn't get depot path for {settings.ClientProjectPath}");
				}

				newSelectedProjectIdentifier = records[0].Data.DepotFile;

				Match match = Regex.Match(newSelectedProjectIdentifier, "//([^/]+)/");
				if (match.Success)
				{
					DepotRecord depot = await perforceClient.GetDepotAsync(match.Groups[1].Value, cancellationToken);
					if (depot.Type == "stream")
					{
						throw new UserErrorException($"Cannot use a legacy client ({perforceClient.Settings.ClientName}) with a stream depot ({depot.Depot}).");
					}
				}
			}

			// Figure out if it's an enterprise project. Use the synced version if we have it.
			bool isEnterpriseProject = false;
			if (settings.ClientProjectPath.EndsWith(".uproject", StringComparison.InvariantCultureIgnoreCase))
			{
				string text;
				if (settings.LocalProjectPath!= null && FileReference.Exists(settings.LocalProjectPath))
				{
					text = await FileReference.ReadAllTextAsync(settings.LocalProjectPath, cancellationToken);
				}
				else
				{
					PerforceResponse<PrintRecord<string[]>> projectLines = await perforceClient.TryPrintLinesAsync(settings.ClientProjectPath, cancellationToken);
					if (!projectLines.Succeeded)
					{
						throw new UserErrorException($"Unable to get contents of {settings.ClientProjectPath}");
					}
					text = String.Join("\n", projectLines.Data.Contents!);
				}
				isEnterpriseProject = Utility.IsEnterpriseProjectFromText(text);
			}

			return new ProjectInfo(settings.RootDir, settings.ClientName, settings.BranchPath, settings.ProjectPath, settings.LocalProjectPath!.FullName, streamName, newSelectedProjectIdentifier, isEnterpriseProject);
		}

		public static async Task<string?> TryGetStreamPrefixAsync(IPerforceConnection perforce, string streamName, CancellationToken cancellationToken)
		{
			string? currentStreamName = streamName;
			while (!String.IsNullOrEmpty(currentStreamName))
			{
				PerforceResponse<StreamRecord> response = await perforce.TryGetStreamAsync(currentStreamName, false, cancellationToken);
				if (!response.Succeeded)
				{
					return null;
				}

				StreamRecord streamSpec = response.Data;
				if (streamSpec.Type != "virtual")
				{
					return currentStreamName;
				}

				currentStreamName = streamSpec.Parent;
			}
			return null;
		}

		public static void ValidateBranchPath(string branchPath)
		{
			if (branchPath.Length > 0 && (!branchPath.StartsWith("/", StringComparison.Ordinal) || branchPath.EndsWith("/", StringComparison.Ordinal)))
			{
				throw new ArgumentException("Branch path must start with a slash, and not end with a slash", nameof(branchPath));
			}
		}

		public static void ValidateProjectPath(string projectPath)
		{
			if (!projectPath.StartsWith("/", StringComparison.Ordinal))
			{
				throw new ArgumentException("Project path must start with a slash", nameof(projectPath));
			}
			if (!projectPath.EndsWith(".uproject", StringComparison.OrdinalIgnoreCase) && 
				!projectPath.EndsWith(".uprojectdirs", StringComparison.OrdinalIgnoreCase) &&
				!projectPath.EndsWith(".uefnproject", StringComparison.OrdinalIgnoreCase))
			{
				throw new ArgumentException("Project path must be to a .uproject, .uefnproject or .uprojectdirs file", nameof(projectPath));
			}
		}

		public ProjectInfo ShallowCopy()
		{
			return (ProjectInfo)MemberwiseClone();
		}
	}

	public class WorkspaceUpdate
	{
		public const string BuildVersionFileName = "/Engine/Build/Build.version";
		public const string VersionHeaderFileName = "/Engine/Source/Runtime/Launch/Resources/Version.h";
		public const string ObjectVersionFileName = "/Engine/Source/Runtime/Core/Private/UObject/ObjectVersion.cpp";

		static readonly string LocalVersionHeaderFileName = VersionHeaderFileName.Replace('/', Path.DirectorySeparatorChar);
		static readonly string LocalObjectVersionFileName = ObjectVersionFileName.Replace('/', Path.DirectorySeparatorChar);

		static readonly SemaphoreSlim _updateSemaphore = new SemaphoreSlim(1);

		/// <summary>
		/// Sizes the files a filter change removes so the delete prompt can show them per location.
		/// The download the sync performs afterwards is a preview sync over the whole workspace, the most expensive server call of the sync,
		/// so the prompt offers it on request (EstimateDownloadAsync).
		/// </summary>
		FilterChangeImpact MeasureFilterChangeImpact(ProjectInfo project, List<(string DepotFile, string LocalPath)> removeFiles, ILogger logger, CancellationToken cancellationToken)
		{
			Progress.Set("Measuring files to remove...");
			FilterChangeImpact impact = FilterChangeImpact.Measure(removeFiles, project.LocalRootPath, count => Progress.Set($"Measuring files to remove... ({count:N0})"), cancellationToken);
			logger.LogInformation("Filter change removes {NumFiles} files, {Bytes} on disk in {NumGroups} locations ({Missing} already missing).", impact.RemoveFileCount, StringUtils.FormatBytesString(impact.RemoveBytes, 1), impact.Groups.Count, impact.RemoveMissingOnDisk);

			return impact;
		}

		/// <summary>
		/// What the sync preview ('p4 sync -n') returned and where the time went, reported in the sync summary. Perforce does
		/// not know about UGS's local filters, so records for files the filters exclude are returned too and dropped here.
		/// </summary>
		internal class PreviewStats
		{
			/// <summary>Records returned by Perforce</summary>
			public int Records;

			/// <summary>Total size of the file content those records represent (not bytes transferred)</summary>
			public long RecordBytes;

			/// <summary>Files that will be synced</summary>
			public int IncludedFiles;

			/// <summary>Content size of the files that will be synced</summary>
			public long IncludedBytes;

			/// <summary>Files dropped by the filters, or held out because they were reused from another local branch</summary>
			public int ExcludedFiles;

			/// <summary>Content size of the excluded files</summary>
			public long ExcludedBytes;

			/// <summary>Time spent waiting for Perforce to deliver the next record (server work, network and parsing)</summary>
			public TimeSpan WaitingOnPerforce;

			/// <summary>Time spent on this machine turning each record into a sync entry</summary>
			public TimeSpan HandlingRecords;

			/// <summary>Time spent matching entries against the sync filters</summary>
			public TimeSpan LocalFiltering;

			/// <summary>Time from sending each preview to its first record: the server working out the list before it sends any of it</summary>
			public TimeSpan ServerPreparing;

			/// <summary>Time from each preview's first record to its last: the list arriving and being handled on this machine</summary>
			public TimeSpan Receiving;

			/// <summary>The limit map prepared for the preview, whether or not it was used</summary>
			public LimitMapPlan? LimitMap;
		}

		/// <summary>
		/// What checking the workspace against changed sync filters did, for the summary
		/// </summary>
		internal class FilterChangeStats
		{
			public int WorkspaceFiles;
			public TimeSpan Listing;
			public bool ListingCached; // The workspace was listed earlier in this update (before a prompt), so no time was spent listing it here
			public TimeSpan Matching;
			public int RemovedFiles;
			public TimeSpan Total;
		}

		/// <summary>
		/// What syncing one kind of precompiled binaries did, for the summary
		/// </summary>
		internal class PrecompiledBinariesStats
		{
			public string Type = String.Empty;
			public int? RemovedFiles;
			public TimeSpan RemoveTime;
			public long DownloadedBytes;
			public TimeSpan DownloadTime;
			public int ExtractedFiles;
			public long ExtractedBytes;
			public TimeSpan ExtractTime;
		}

		/// <summary>
		/// Everything the end-of-update summary reads, kept outside the update method so a failed update can still report the steps that finished
		/// </summary>
		internal class SummaryData
		{
			public List<Tuple<string, TimeSpan>> Times = new List<Tuple<string, TimeSpan>>();
			public int NumFilesSynced;
			public long NumBytesSynced;
			public int NumFilesReused;
			public long NumBytesReused;
			public int NumFilesAdopted; // Of the reused files, those that already held the right bytes and were only flagged synced
			public long NumBytesAdopted;
			public PreviewStats Preview = new PreviewStats();
			public FilterChangeStats? FilterChange;
			public bool UsedFastSync;
			public List<PrecompiledBinariesStats> Binaries = new List<PrecompiledBinariesStats>();
			public SyncTrackRecorder? Track;
			public SyncActionCounts? SyncActions;
			public int ChangeNumber;
			public bool SyncCompleted;
			public bool SyncedByP4X;
		}

		/// <summary>
		/// Passes records through unchanged while adding up the time spent waiting for each next record to arrive, separating
		/// that from the time the caller spends handling them.
		/// </summary>
		static async IAsyncEnumerable<T> TimeWaitsAsync<T>(IAsyncEnumerable<T> source, Stopwatch waitTimer, Func<IDisposable?>? scopeFactory, [System.Runtime.CompilerServices.EnumeratorCancellation] CancellationToken cancellationToken)
		{
			// Held for as long as the source is being read, which is when the command is sent and its results arrive
			using IDisposable? scope = scopeFactory?.Invoke();
			await using IAsyncEnumerator<T> enumerator = source.GetAsyncEnumerator(cancellationToken);
			for (; ; )
			{
				waitTimer.Start();
				bool hasNext;
				try
				{
					hasNext = await enumerator.MoveNextAsync();
				}
				finally
				{
					waitTimer.Stop();
				}

				if (!hasNext)
				{
					yield break;
				}
				yield return enumerator.Current;
			}
		}

		class RecordCounter : IDisposable
		{
			readonly ProgressValue _progress;
			string _message;
			bool _showCount = true;
			int _count;
			readonly Stopwatch _timer = Stopwatch.StartNew();

			public RecordCounter(ProgressValue progress, string message)
			{
				_progress = progress;
				_message = message;

				progress.Set(message);
			}

			public void Dispose()
			{
				UpdateMessage();
			}

			public void Increment()
			{
				_count++;
				if (_timer.ElapsedMilliseconds > 250)
				{
					UpdateMessage();
				}
			}

			/// <summary>
			/// Moves on to the next phase. The count carries on, so it keeps counting the same records.
			/// </summary>
			public void SetMessage(string message, bool showCount)
			{
				_message = message;
				_showCount = showCount;
				UpdateMessage();
			}

			public void UpdateMessage()
			{
				_progress.Set(_showCount ? String.Format("{0} ({1:N0})", _message, _count) : _message);
				_timer.Restart();
			}
		}

		internal class SyncBatchBuilder
		{
			public int MaxCommandsPerList { get; }
			public long MaxSizePerList { get; }
			public bool KeepDirectoriesTogether { get; }
			public Queue<List<string>> Batches { get; }

			/// <summary>
			/// Whether any command covers a whole folder ('dir/...@CL'). Only those commands need the limit map on the transfer: every other
			/// command names a file that already passed the filter.
			/// </summary>
			public bool HasWildcards { get; private set; }

			List<string>? _commands;
			List<string>? _deleteCommands;
			long _size;
			string? _directory;
			readonly Dictionary<List<string>, long> _batchSizes = new Dictionary<List<string>, long>(ReferenceEqualityComparer.Instance);

			/// <param name="maxCommandsPerList">Maximum number of commands per batch</param>
			/// <param name="maxSizePerList">Maximum total file size per batch</param>
			/// <param name="keepDirectoriesTogether">Never split one directory's files across batches, even if that exceeds the limits above. See ShouldKeepDirectoriesTogether.</param>
			public SyncBatchBuilder(int? maxCommandsPerList, long? maxSizePerList, bool keepDirectoriesTogether = false)
			{
				MaxCommandsPerList = maxCommandsPerList ?? PerforceSyncOptions.DefaultMaxCommandsPerBatch;
				MaxSizePerList = maxSizePerList ?? PerforceSyncOptions.DefaultMaxSizePerBatch;
				KeepDirectoriesTogether = keepDirectoriesTogether;
				Batches = new Queue<List<string>>();
			}

			/// <param name="newCommand">The sync command</param>
			/// <param name="newSize">Size of the file(s) the command writes; zero for deletes and files that are only opened</param>
			/// <param name="directory">Local directory the command writes into. Callers must add each directory's commands consecutively.</param>
			/// <param name="isWildcard">The command covers a whole folder rather than naming a file</param>
			public void Add(string newCommand, long newSize, string directory, bool isWildcard = false)
			{
				HasWildcards |= isWildcard;
				if (newSize == 0)
				{
					if (_deleteCommands == null || _deleteCommands.Count >= MaxCommandsPerList)
					{
						_deleteCommands = new List<string>();
						Batches.Enqueue(_deleteCommands);
					}

					_deleteCommands.Add(newCommand);
				}
				else
				{
					bool full = _commands == null || _commands.Count >= MaxCommandsPerList || _size + newSize >= MaxSizePerList;
					if (full && (_commands == null || !KeepDirectoriesTogether || !String.Equals(directory, _directory, StringComparison.Ordinal)))
					{
						_commands = new List<string>();
						Batches.Enqueue(_commands);
						_size = 0;
					}

					_commands!.Add(newCommand);
					_size += newSize;
					_batchSizes[_commands] = _size;
					_directory = directory;
				}
			}

			/// <summary>
			/// Reorders the batches so deletes run first, followed by the largest batches. With KeepDirectoriesTogether a directory
			/// full of large files becomes a single batch that only one worker can sync, so starting it early keeps it from being the tail of the sync.
			/// </summary>
			public void OrderLargestFirst()
			{
				List<List<string>> batches = Batches.OrderByDescending(x => !_batchSizes.ContainsKey(x)).ThenByDescending(x => _batchSizes.GetValueOrDefault(x)).ToList();
				Batches.Clear();
				foreach (List<string> batch in batches)
				{
					Batches.Enqueue(batch);
				}
			}
		}

		/// <summary>
		/// The native client runs every sync worker as a thread in this process. On Linux the Perforce API writes each file to
		/// tmp.{pid}.{n} in the target directory before chmod and rename, this can trigger an issue where two workers writing into the 
		/// same directory can collide on temp file names.
		/// Keeping each directory in a single batch means only one worker ever writes into it.
		/// This behaviour is scoped to just the NativePerforceConnection and only for Linux.
		/// </summary>
		internal static bool ShouldKeepDirectoriesTogether(IPerforceConnection perforce, int numThreads)
		{
			return numThreads > 1 && perforce is NativePerforceConnection && OperatingSystem.IsLinux();
		}

		internal class SyncTree
		{
			public bool CanUseWildcard;
			public bool CanContainExcludedFiles { get; set; } = false;
			public int TotalIncludedFiles;
			public long TotalSize;
			public int TotalExcludedFiles;
			public Dictionary<string, long> IncludedFiles = new Dictionary<string, long>();
			public Dictionary<string, SyncTree> NameToSubTree = new Dictionary<string, SyncTree>(StringComparer.OrdinalIgnoreCase);

			public SyncTree(bool canUseWildcard, bool canContainExcludedFiles)
			{
				CanUseWildcard = canUseWildcard;
				CanContainExcludedFiles = canContainExcludedFiles;
			}

			public SyncTree FindOrAddSubTree(string name)
			{
				SyncTree? result;
				if (!NameToSubTree.TryGetValue(name, out result))
				{
					result = new SyncTree(CanUseWildcard, CanContainExcludedFiles);
					NameToSubTree.Add(name, result);
				}
				return result;
			}

			public void IncludeFile(string path, long size, ILogger logger) => IncludeFile(path, path, size, logger);

			private void IncludeFile(string fullPath, string path, long size, ILogger logger)
			{
				int idx = path.IndexOf('/', StringComparison.Ordinal);
				if (idx == -1)
				{
					if (!IncludedFiles.ContainsKey(path))
					{
						IncludedFiles.Add(path, size);
					}
				}
				else
				{
					SyncTree subTree = FindOrAddSubTree(path.Substring(0, idx));
					subTree.IncludeFile(fullPath, path.Substring(idx + 1), size, logger);
				}
				TotalIncludedFiles++;
				TotalSize += size;
			}

			public void ExcludeFile(string path)
			{
				if (!CanContainExcludedFiles)
				{
					return;
				}

				int idx = path.IndexOf('/', StringComparison.Ordinal);
				if (idx != -1)
				{
					SyncTree subTree = FindOrAddSubTree(path.Substring(0, idx));
					subTree.ExcludeFile(path.Substring(idx + 1));
				}
				TotalExcludedFiles++;
			}

			public void GetOptimizedSyncCommands(string prefix, int changeNumber, SyncBatchBuilder builder)
			{
				if (CanContainExcludedFiles)
				{
					GetOptimizedSyncCommandsWithExcludedFiles(prefix, changeNumber, builder);
				}
				else
				{
					GetOptimizedSyncCommandsWithoutExcludedFiles(prefix, changeNumber, builder);
				}
			}

			private void GetOptimizedSyncCommandsWithExcludedFiles(string prefix, int changeNumber, SyncBatchBuilder builder)
			{
				// A folder with nothing to sync gets no command: with a limit map an up-to-date workspace previews no records at all, and a
				// wildcard over it would make the server check every file again. Deletes and opened files count, with a size of zero.
				if (CanUseWildcard
				 && TotalIncludedFiles > 0
				 && TotalExcludedFiles == 0
				 && TotalSize < builder.MaxSizePerList)
				{
					builder.Add($"{prefix}/...@{changeNumber}", TotalSize, $"{prefix}/...", isWildcard: true);
				}
				else
				{
					foreach (KeyValuePair<string, long> file in IncludedFiles)
					{
						builder.Add($"{prefix}/{file.Key}@{changeNumber}", file.Value, prefix);
					}
					foreach (KeyValuePair<string, SyncTree> pair in NameToSubTree)
					{
						// Names are escaped when files are added, so they aren't escaped again here
						pair.Value.GetOptimizedSyncCommandsWithExcludedFiles($"{prefix}/{pair.Key}", changeNumber, builder);
					}
				}
			}

			private void GetOptimizedSyncCommandsWithoutExcludedFiles(string prefix, int changeNumber, SyncBatchBuilder builder)
			{
				foreach (KeyValuePair<string, long> file in IncludedFiles)
				{
					builder.Add($"{prefix}/{file.Key}@{changeNumber}", file.Value, prefix);
				}
				foreach (KeyValuePair<string, SyncTree> pair in NameToSubTree)
				{
					pair.Value.GetOptimizedSyncCommandsWithoutExcludedFiles($"{prefix}/{pair.Key}", changeNumber, builder);
				}
			}
		}

		public WorkspaceUpdateContext Context { get; }
		public ProgressValue Progress { get; } = new ProgressValue();

		// Whether this update synced through Lore (the change journal's point then moves past UGS's own writes when it ends)
		bool _loreSynced;

		readonly Stopwatch _elapsedTimer = new Stopwatch();
		SummaryData? _summary;

		/// <summary>
		/// Time since this update started
		/// </summary>
		public TimeSpan Elapsed => _elapsedTimer.Elapsed;

		/// <summary>
		/// The last line of the summary, once the update has finished or failed: what the update did, in one line ("1,234 files synced
		/// (...) in 0m 42s."). Null if no summary was written, for example after a cancellation or an update that didn't sync.
		/// </summary>
		public string? SummaryLine { get; private set; }

		/// <summary>
		/// Formats a duration the way the progress text shows it: 0:38, 12:05, 1:02:10
		/// </summary>
		public static string FormatElapsed(TimeSpan elapsed)
		{
			return (elapsed.TotalHours >= 1) ? $"{(int)elapsed.TotalHours}:{elapsed.Minutes:00}:{elapsed.Seconds:00}" : $"{(int)elapsed.TotalMinutes}:{elapsed.Seconds:00}";
		}

		public WorkspaceUpdate(WorkspaceUpdateContext context)
		{
			Context = context;
		}

		class SyncFile
		{
			public string DepotFile;
			public string RelativePath;
			public long Size;
			public int Revision;

			public SyncFile(string depotFile, string relativePath, long size)
			{
				DepotFile = depotFile;
				RelativePath = relativePath;
				Size = size;
			}
		};

		class SemaphoreScope : IDisposable
		{
			readonly SemaphoreSlim _semaphore;
			public bool HasLock { get; private set; }

			public SemaphoreScope(SemaphoreSlim semaphore)
			{
				_semaphore = semaphore;
			}

			public bool TryAcquire()
			{
				HasLock = HasLock || _semaphore.Wait(0);
				return HasLock;
			}

			public async Task AcquireAsync(CancellationToken cancellationToken)
			{
				await _semaphore.WaitAsync(cancellationToken);
				HasLock = true;
			}

			public void Release()
			{
				if (HasLock)
				{
					_semaphore.Release();
					HasLock = false;
				}
			}

			public void Dispose() => Release();
		}

		public static string ShellScriptExt { get; } = RuntimeInformation.IsOSPlatform(OSPlatform.Windows) ? "bat" : "sh";

		/// <summary>
		/// True if a configured tool path can only be executed by a Windows host. Extension is the only thing
		/// available to go on: config gives a path, not a platform.
		/// </summary>
		public static bool IsWindowsOnlyScript(string fileName)
		{
			string extension = Path.GetExtension(fileName);
			return extension.Equals(".bat", StringComparison.OrdinalIgnoreCase)
				|| extension.Equals(".cmd", StringComparison.OrdinalIgnoreCase)
				|| extension.Equals(".exe", StringComparison.OrdinalIgnoreCase)
				|| extension.Equals(".ps1", StringComparison.OrdinalIgnoreCase);
		}

		public static Task<int> ExecuteShellCommandAsync(string commandLine, Action<string> processOutput, CancellationToken cancellationToken)
		{
			if (RuntimeInformation.IsOSPlatform(OSPlatform.Windows))
			{
				string cmdExe = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "cmd.exe");
				return Utility.ExecuteProcessAsync(cmdExe, null, $"/C \"{commandLine}\"", processOutput, cancellationToken);
			}
			else
			{
				string shellExe = "/bin/sh";
				return Utility.ExecuteProcessAsync(shellExe, null, $"{commandLine}", processOutput, cancellationToken);
			}
		}

		/// <summary>
		/// Whether the workspace is a p4x virtual workspace that went offline during the update, such as when the p4x service
		/// stopped after it synced. The steps after the sync (archives, snapshots, project files, builds) write to the workspace
		/// folder, and creating it again would keep p4x from mounting the workspace on it.
		/// </summary>
		/// <param name="project">The project being updated</param>
		/// <param name="perforceSettings">The Perforce settings of the workspace</param>
		/// <param name="message">What to show when the workspace is offline, null otherwise</param>
		/// <returns>True when the workspace is offline, false otherwise</returns>
		static bool IsP4XOffline(ProjectInfo project, IPerforceSettings perforceSettings, [NotNullWhen(true)] out string? message)
		{
			if (P4XWorkspace.IsOffline(project.LocalRootPath, perforceSettings.ClientName))
			{
				message = $"{P4XWorkspace.GetOfflineMessage(project.LocalRootPath)} The rest of the update didn't run.";
				return true;
			}
			message = null;
			return false;
		}

		public async Task<(WorkspaceUpdateResult, string)> ExecuteAsync(IPerforceSettings perforceSettings, ProjectInfo project, WorkspaceStateWrapper stateMgr, ILogger logger, CancellationToken cancellationToken)
		{
			_elapsedTimer.Restart();
			_summary = null;
			SummaryLine = null;
			try
			{
				(WorkspaceUpdateResult result, string message) = await ExecuteInternalAsync(perforceSettings, project, stateMgr, logger, cancellationToken);
				if (result == WorkspaceUpdateResult.FailedToSync || result == WorkspaceUpdateResult.FailedToSyncLoginExpired || result == WorkspaceUpdateResult.FailedToCompile || result == WorkspaceUpdateResult.FailedToCompileWithCleanWorkspace)
				{
					WriteFailedSummary(logger, message);
				}
				return (result, message);
			}
			catch (Exception ex) when (ex is not OperationCanceledException)
			{
				WriteFailedSummary(logger, ex.Message);
				throw;
			}
			finally
			{
				_elapsedTimer.Stop();

				// Lore mode keeps a copy of the workspace's settings and state in its instance, refreshed as each update ends whatever the
				// result: it's how a UGS that doesn't know Lore mode, and drops the Lore settings, is told apart (see LoreWorkspaceBackup)
				if (LoreWorkspace.IsLoreMode(Context.UserWorkspaceSettings))
				{
					LoreWorkspaceBackup.Save(project.LocalRootPath, logger);
				}
			}
		}

		/// <summary>
		/// After a failed update, reports the steps that finished, so the work already done isn't lost along with the summary
		/// </summary>
		void WriteFailedSummary(ILogger logger, string? reason)
		{
			if (_summary == null)
			{
				return;
			}
			try
			{
				logger.LogInformation("");
				SummaryLine = WriteSummary(_summary, logger, _elapsedTimer.Elapsed, reason);
			}
			catch (Exception ex)
			{
				logger.LogDebug(ex, "Couldn't write the summary of the failed update");
			}
		}

		async Task<(WorkspaceUpdateResult, string)> ExecuteInternalAsync(IPerforceSettings perforceSettings, ProjectInfo project, WorkspaceStateWrapper stateMgr, ILogger logger, CancellationToken cancellationToken)
		{
			// The sync clears the current change while it changes the workspace; the history keeps the one it was synced to before
			int changeNumberBeforeUpdate = stateMgr.Current.CurrentChangeNumber;

			// What an earlier sync left to record once its files are resolved no longer describes the workspace once this one changes it
			if (stateMgr.Current.PendingSyncCompletion != null && Context.Options.HasFlag(WorkspaceUpdateOptions.Sync))
			{
				stateMgr.Modify(x => x.PendingSyncCompletion = null);
			}

			using PerfTraceScope traceUpdate = PerfTrace.Phase("update",
				("change", Context.ChangeNumber),
				("prev_change", stateMgr.Current.CurrentChangeNumber),
				("options", Context.Options.ToString()),
				("threads", Context.PerforceSyncOptions?.NumThreads ?? PerforceSyncOptions.DefaultNumThreads),
				("max_cmds_per_batch", Context.PerforceSyncOptions?.MaxCommandsPerBatch ?? PerforceSyncOptions.DefaultMaxCommandsPerBatch),
				("max_size_per_batch", Context.PerforceSyncOptions?.MaxSizePerBatch ?? PerforceSyncOptions.DefaultMaxSizePerBatch),
				("native", perforceSettings.PreferNativeClient),
				("filter_lines", Context.SyncFilter.Count),
				("archives", String.Join(";", Context.ArchiveTypeToArchive.Select(x => $"{x.Key}={x.Value?.Key}"))));
			PerfSampler.StartIfEnabled(project.LocalRootPath);

			// Collect the server's performance figures for the commands of this update, for the summary. On unless turned off in the sync options.
			SyncTrackRecorder? trackRecorder = (Context.PerforceSyncOptions?.CollectServerStats ?? PerforceSyncOptions.DefaultCollectServerStats) ? new SyncTrackRecorder() : null;
			PerforceSettings connectionSettings = new PerforceSettings(perforceSettings) { EnableHangMonitor = false };
			if (trackRecorder != null)
			{
				connectionSettings.TrackHandler = trackRecorder.Record;
			}

			// Workspaces in Lore mode sync without Perforce, so their connection is only made if something still needs it
			bool loreMode = LoreWorkspace.IsLoreMode(Context.UserWorkspaceSettings);
			using IPerforceConnection perforce = await CreateConnectionAsync(loreMode, connectionSettings, logger);

			// A p4x virtual workspace is synced by p4x, never by p4 sync: p4 would download every file and write it through the mount
			P4XWorkspaceInfo? p4x = loreMode ? null : P4XWorkspace.Find(project.LocalRootPath, perforceSettings.ClientName ?? project.ClientName, logger);

			// The GUI's project comes from the Perforce client's stream, which a Lore stream switch only moves during this sync; the CLI's
			// already comes from the Lore settings
			if (loreMode && Context.UserWorkspaceSettings is UserWorkspaceSettings switchedSettings && !String.Equals(LoreWorkspace.GetStreamName(switchedSettings, project.StreamName), project.StreamName, StringComparison.OrdinalIgnoreCase))
			{
				project = await LoreWorkspace.CreateProjectInfoAsync(switchedSettings, project.StreamName, cancellationToken);
			}

			ReadOnlyWorkspaceState state = stateMgr.Current;

			// Counted per run: the GUI reuses the context when it restarts the update (for example after the clobber prompt), so counts kept
			// on the context would add the earlier run's records to this one's
			SyncActionCounts syncActions = new SyncActionCounts();
			SummaryData summary = new SummaryData { Track = trackRecorder, SyncActions = syncActions, ChangeNumber = Context.ChangeNumber };
			_summary = summary;
			List<Tuple<string, TimeSpan>> times = summary.Times;

			int numFilesSynced = 0;
			long numBytesSynced = 0;
			int numFilesReused = 0;
			long numBytesReused = 0;
			PreviewStats previewStats = summary.Preview;
			FilterChangeStats? filterChangeStats = null;
			bool usedFastSync = false;
			List<PrecompiledBinariesStats> binariesStats = summary.Binaries;
			PrecompiledBinariesStats GetBinariesStats(string type)
			{
				PrecompiledBinariesStats? stats = binariesStats.FirstOrDefault(x => x.Type == type);
				if (stats == null)
				{
					stats = new PrecompiledBinariesStats { Type = type };
					binariesStats.Add(stats);
				}
				return stats;
			}
			if (Context.Options.HasFlag(WorkspaceUpdateOptions.Sync) || Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange))
			{
				// finally re-runs user post-sync if the sync block exited early (clobber,
				// p4 mid-transfer error, cancel) — touched files still need the RO-restore
				// hook. The inline path sets userPostSyncRan = true to claim execution.
				bool userPostSyncRan = false;
				try
				{
					using (TelemetryStopwatch syncTelemetryStopwatch = new TelemetryStopwatch("Workspace_Sync", project.TelemetryProjectIdentifier))
					using (PerfTraceScope traceSync = PerfTrace.Phase("sync"))
					{
						logger.LogInformation("Syncing to {Change} on {ServerAndPort} as {UserName}...", Context.ChangeNumber, perforceSettings.ServerAndPort, perforceSettings.UserName);

						syncTelemetryStopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName, Backend = loreMode ? "Lore" : (p4x != null) ? "p4x" : "Perforce" });

						// Make sure we're logged in (Lore mode checks its own login when it reads the mirror)
						if (!loreMode)
						{
							PerforceResponse<LoginRecord> loginResponse;
							using (PerfTrace.Phase("login"))
							{
								loginResponse = await perforce.TryGetLoginStateAsync(cancellationToken);
							}
							if (!loginResponse.Succeeded)
							{
								return (WorkspaceUpdateResult.FailedToSyncLoginExpired, "User is not logged in.");
							}
						}

						// Figure out which paths to sync
						List<string> relativeSyncPaths = GetRelativeSyncPaths(project, Context.Options, Context.SyncFilter, Context.AdditionalPathsToSync, Context.BaseContentPaths);
						List<string> syncPaths = new List<string>(relativeSyncPaths.Select(x => project.ClientRootPath + x));
						if (PerfTrace.IsEnabled)
						{
							PerfTrace.Write("sync_paths", ("paths", syncPaths), ("filter", Context.SyncFilter));
						}

						// Lore mode: Lore writes the files, and no Perforce command runs (see UnrealGameSync.Lore.LoreSync)
						LoreTransferResult? loreTransfer = null;
						SyncTree? syncTree = null;
						List<string>? syncDepotPaths = null;
						CrossBranchSyncSession? crossBranchSession = null;
						if (loreMode)
						{
							int previousLoreChangeNumber = state.CurrentChangeNumber;

							// A workspace switched to Lore mode by an earlier build still has the client's own line endings: it gets LineEnd share (checked once), so
							// Perforce writes LF as Lore does (its files are LF already, as Lore wrote them)
							try
							{
								await LoreLineEndings.EnsureShareOnceAsync(perforce, project, logger, cancellationToken);
							}
							catch (Exception ex) when (ex is PerforceException or LoreCommandException)
							{
								logger.LogWarning("Couldn't set the Perforce client's line endings to share: {Message}", ex.Message);
							}

							// Files Perforce wrote at revisions newer than any changelist UGS synced to mean it synced files outside UGS (P4V's Get Latest)
							LoreWorkspaceSettings? loreSettings = Context.UserWorkspaceSettings?.Lore;
							int newestSyncedChange = Math.Max(Math.Max(Context.ChangeNumber, previousLoreChangeNumber), Math.Max(loreSettings?.TakeoverChange ?? 0, LoreDriftedFiles.LoadNewestChange(project.DataFolder)));
							Task<bool?> HasNewerInPerforceAsync(IReadOnlyList<string> paths, CancellationToken ct) => (loreSettings == null || loreSettings.IsOnOtherStreamThanClient) ? Task.FromResult<bool?>(null) : LorePerforceSync.HasNewerRevisionsAsync(perforce, project, paths, newestSyncedChange, logger, ct);

							// Keep Perforce in sync with Lore (see LoreSyncedRecords): before a workspace starts recording what Lore writes, Perforce's
							// have table is brought in line with the disk as switching back to Perforce mode does, so files Lore wrote earlier don't keep
							// an older record that the open-file check would then trust. The repair records files above the takeover, so the workspace is
							// marked as recording first; until the repair succeeds, syncs retry it and stop before writing anything. A repair that
							// fails before recording anything above the takeover (RepairStarted) drops the activation instead, and the sync goes on.
							// Always on until Lore mode supports workspaces detached from Perforce (GlobalSettings.LoreKeepPerforceInSync is kept for then)
							bool startRecording = loreSettings != null && !loreSettings.IsOnOtherStreamThanClient && previousLoreChangeNumber > 0 && !LoreSyncedRecords.IsActive(project.DataFolder) && !LorePerforceSync.IsBranchMovePending(project.DataFolder);
							int? recordingChange = null;
							if (startRecording)
							{
								// The repair records at the changelist on disk, which the state's lags after a sync whose later steps failed
								try
								{
									recordingChange = await LorePerforceSync.GetInstanceChangeAsync(project, loreSettings!, logger, cancellationToken);
								}
								catch (LoreException ex)
								{
									logger.LogWarning("Lore: couldn't ask Lore which changelist the workspace is at ({Message}).", ex.Message);
								}
								if (recordingChange == null)
								{
									logger.LogWarning("Lore: this sync doesn't start recording the files Lore writes in Perforce's have table (the workspace's changelist isn't known); the next one tries again.");
									startRecording = false;
								}
							}
							LoreRecordsPending recordsPending = LoreSyncedRecords.LoadPending(project.DataFolder);
							if (loreSettings != null && (startRecording || (recordsPending.RepairChange > 0 && LoreSyncedRecords.IsActive(project.DataFolder))))
							{
								if (startRecording)
								{
									LoreSyncedRecords.Activate(project.DataFolder);
									recordsPending.RepairChange = recordingChange!.Value;
									recordsPending.RepairStarted = false;
									LoreSyncedRecords.SavePending(project.DataFolder, recordsPending);
								}
								// Syncs write nothing while the repair is pending, so the disk is still at the changelist recording started at
								int repairChange = recordsPending.RepairChange;
								string? repairFailure;
								try
								{
									LorePerforceSyncResult repair = await LorePerforceSync.RepairHaveTableAsync(perforce, project, loreSettings, repairChange, logger, cancellationToken, Progress);
									repairFailure = repair.Succeeded ? null : repair.Message;
									if (repair.Succeeded)
									{
										recordsPending = LoreSyncedRecords.LoadPending(project.DataFolder);
										recordsPending.RepairChange = 0;
										recordsPending.RepairStarted = false;
										LoreSyncedRecords.SavePending(project.DataFolder, recordsPending);
										LoreDriftedFiles.ClearHaveMoved(project.DataFolder);
										logger.LogInformation("Lore: from now on syncs record the files Lore writes in Perforce's have table ({Message}).", repair.Message);
									}
								}
								catch (Exception ex) when (ex is not OperationCanceledException)
								{
									repairFailure = ex.Message;
								}
								if (repairFailure != null)
								{
									if (!LoreSyncedRecords.LoadPending(project.DataFolder).RepairStarted)
									{
										LoreSyncedRecords.Deactivate(project.DataFolder);
										logger.LogWarning("Lore: couldn't start keeping Perforce in sync with Lore ({Message}); this sync goes on without it, and the next one tries again.", repairFailure);
									}
									else
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Lore: couldn't bring Perforce's have table in line with the disk before recording synced files ({repairFailure}); nothing was synced. The next sync retries.");
									}
								}
							}

							// Prototype: the have table describes ClientStream, except after a switch sync that started writing and stopped before it
							// recorded the new stream (the marker): then the client may be on the stream that sync moved it to, which is taken.
							bool switchUnfinished = LorePerforceSync.IsClientSwitchUnfinished(project.DataFolder);
							string? actualClientStream = null;
							if (loreSettings != null && loreSettings.ClientStream != null && LoreSyncedRecords.IsActive(project.DataFolder))
							{
								try
								{
									actualClientStream = await perforce.GetCurrentStreamAsync(cancellationToken);
								}
								catch (PerforceException ex)
								{
									// Unknown: a pending switch then stops below, which needs Perforce too
									logger.LogWarning("Lore: couldn't ask Perforce which stream the client is on ({Message}).", ex.Message);
								}
								if (switchUnfinished && actualClientStream != null && !String.Equals(actualClientStream, loreSettings.ClientStream, StringComparison.OrdinalIgnoreCase) && !String.Equals(actualClientStream, loreSettings.Stream, StringComparison.OrdinalIgnoreCase))
								{
									logger.LogInformation("Lore: the Perforce client is on {Actual}, not {Recorded} (an earlier stream switch stopped part-way); this sync finishes moving it to {Stream}.", actualClientStream, loreSettings.ClientStream, loreSettings.Stream);
									loreSettings.ClientStream = actualClientStream;
									// A settings save from the UI (eg. the log panel's height) replaces the Lore settings object, so the one read above may
									// no longer be the one saved
									if (Context.UserWorkspaceSettings!.Lore is LoreWorkspaceSettings currentLoreSettings)
									{
										currentLoreSettings.ClientStream = actualClientStream;
									}
									Context.UserWorkspaceSettings!.Save(logger);
								}
							}

							// Prototype: a recording workspace switching streams moves its Perforce client after this transfer ('p4 client -s'), which
							// Perforce refuses while files are open, so they're checked before anything is written. A switch that moved the client and
							// stopped before recording is finished whatever the settings say now.
							bool switchingStreams = loreSettings != null && LoreSyncedRecords.IsActive(project.DataFolder) && (loreSettings.IsOnOtherStreamThanClient || switchUnfinished);
							if (loreSettings != null && switchingStreams)
							{
								HashSet<string>? openedNow = await LorePerforceSync.TryGetOpenedPathsAsync(perforce, logger, cancellationToken);
								if (openedNow == null || openedNow.Count > 0)
								{
									string reason = (openedNow == null) ? "Perforce couldn't say which files are open; log in to Perforce and sync again" : $"{openedNow.Count} files are open in Perforce (eg. {openedNow.First()}); submit, shelve or revert them first";
									return (WorkspaceUpdateResult.FailedToSync, $"The workspace is switching to {loreSettings.Stream}, but {reason}, or switch back with 'ugs switch {loreSettings.ClientStream}'. Nothing was synced.");
								}
								if (!switchUnfinished && actualClientStream == null)
								{
									return (WorkspaceUpdateResult.FailedToSync, $"The workspace is switching to {loreSettings.Stream}, but Perforce couldn't say which stream the client is on; log in to Perforce and sync again. Nothing was synced.");
								}
							}

							// 'ugs switch' moves the client ahead of the have table, as Perforce mode does, and a failed move or a cancel can leave it on
							// another stream. What this sync records goes through the view the have table describes, so the client goes back there first.
							if (loreSettings != null && !switchUnfinished && actualClientStream != null && !String.Equals(actualClientStream, loreSettings.ClientStream, StringComparison.OrdinalIgnoreCase))
							{
								try
								{
									logger.LogInformation("Lore: the Perforce client goes back to {ClientStream}, which its have table describes{Ends}.", loreSettings.ClientStream, switchingStreams ? $", while this sync moves the files; it ends on {loreSettings.Stream}" : "");
									await perforce.SwitchClientToStreamAsync(loreSettings.ClientStream!, SwitchClientOptions.None, cancellationToken);
								}
								catch (PerforceException ex)
								{
									return (WorkspaceUpdateResult.FailedToSync, $"Perforce couldn't put the client back on {loreSettings.ClientStream}, which its have table describes ({ex.Message}). Nothing was synced.");
								}
							}

							// From here the switch can't be cancelled by switching back: the have table moves with the files (SwitchStreamAsync)
							bool switchMarked = false;
							if (switchingStreams && !switchUnfinished)
							{
								LorePerforceSync.MarkClientSwitchStarted(project.DataFolder, loreSettings!.Stream!);
								switchMarked = true;
							}

							trackRecorder?.SetStep(SyncTrackSteps.Syncing);
							Stopwatch loreTransferTimer = Stopwatch.StartNew();
							loreTransfer = await LoreSync.TransferAsync(Context, project, relativeSyncPaths, Progress, () =>
							{
								// Clear the current sync changelist before any file changes, in case we cancel
								state = stateMgr.Modify(x =>
								{
									x.CurrentChangeNumber = -1;
									x.AdditionalChangeNumbers.Clear();
								});
							}, ct => LorePerforceSync.TryGetOpenedPathsAsync(perforce, logger, ct), logger, cancellationToken, HasNewerInPerforceAsync, (paths, ct) => LorePerforceSync.TryGetAlwaysWritablePathsAsync(perforce, project, paths, logger, ct),
								// A backward sync records its files before Lore writes them; a stream switch's sync records the new stream itself
								(loreSettings != null && LoreSyncedRecords.IsActive(project.DataFolder) && !switchingStreams) ? async (paths, change, ct) => await LorePerforceSync.UpdateHaveTableAsync(perforce, project, paths, change, null, logger, ct) == 0 : null);
							syncTelemetryStopwatch.AddData(new { LoreRemote = loreSettings?.Remote, LoreResult = loreTransfer.Reason, LoreUpdated = loreTransfer.Updated, LoreDeleted = loreTransfer.Deleted, LoreBytes = loreTransfer.Bytes, LoreSeconds = loreTransferTimer.Elapsed.TotalSeconds });
							if (loreTransfer.Result != WorkspaceUpdateResult.Success)
							{
								UgsTelemetry.SendEvent("Lore_SyncRefused", new { Project = project.TelemetryProjectIdentifier, Reason = loreTransfer.Reason, Result = loreTransfer.Result.ToString(), MachineName = System.Net.Dns.GetHostName(), UserName = perforce.Settings.UserName });
								Context.LoreLoginRequired = loreTransfer.LoginRequired;
								if (!loreTransfer.FilesChanged && previousLoreChangeNumber > 0)
								{
									// Lore stopped before writing anything
									state = stateMgr.Modify(x => x.CurrentChangeNumber = previousLoreChangeNumber);
								}
								if (!loreTransfer.FilesChanged && switchMarked)
								{
									LorePerforceSync.ClearClientSwitchStarted(project.DataFolder);
								}
								return (loreTransfer.Result, loreTransfer.Message);
							}
							_loreSynced = true;
							LorePerforceSync.SetBranchMovePending(project.DataFolder, false);

							// As for a Perforce transfer: recorded now, so the summary of an update that fails later still reports what was written
							times.Add(new Tuple<string, TimeSpan>("Sync Files Transfer", loreTransferTimer.Elapsed));
							summary.NumFilesSynced = loreTransfer.Updated + loreTransfer.Deleted;
							summary.NumBytesSynced = loreTransfer.Bytes;

							// Files Perforce wrote outside UGS that the transfer put back: Perforce's have revision has to say what's on disk again
							await LorePerforceSync.RecordPutBackFilesAsync(perforce, project, loreTransfer.PutBackPaths, Context.ChangeNumber, logger, cancellationToken, Context.UserWorkspaceSettings?.Lore);

							// Prototype: what Lore wrote is recorded straight away, before the slower steps below (a checkout before then sees it pending).
							// After a Lore stream switch ('ugs switch'), Perforce moves to the new stream here instead, as a Perforce mode sync does.
							if (LoreSyncedRecords.IsActive(project.DataFolder) && loreSettings != null)
							{
								if (switchingStreams && loreTransfer.Session != null)
								{
									try
									{
										LoreViewMatcher view = new LoreViewMatcher(LoreSync.BuildView(relativeSyncPaths, Context.SyncFilter, Context.Options));
										await LorePerforceSync.SwitchClientStreamAsync(perforce, project, Context.UserWorkspaceSettings!, loreTransfer.Session.Target, view, logger, cancellationToken);
									}
									catch (LoreHaveFloorException ex)
									{
										return (WorkspaceUpdateResult.FailedToSync, ex.Message);
									}
								}
								else
								{
									// A backward sync whose records failed leaves Perforce with newer revisions than the disk, which a checkout and submit
									// would silently undo, so it fails as the have floor's does; a forward one only leaves stale bases, so it warns.
									// Unknown previous changelist (eg. this retries a failed sync) counts as backward. The disk's changelist is the instance's
									// before the transfer: the state's lags behind it after a sync that ended with files to resolve.
									int transferChange = loreTransfer.Session?.Target.Change ?? 0;
									int diskChange = Math.Max(previousLoreChangeNumber, loreTransfer.BaseChange);
									bool backward = previousLoreChangeNumber <= 0 || (transferChange > 0 && transferChange < diskChange);
									string? recordFailure;
									try
									{
										LoreRecordSyncedResult recorded = await LorePerforceSync.RecordSyncedFilesAsync(perforce, project, loreSettings, transferChange, logger, cancellationToken);
										recordFailure = (recorded.Failed > 0) ? $"{recorded.Failed:N0} files Lore wrote have no record in Perforce's have table yet (see the log)" : null;
									}
									catch (Exception ex) when (ex is not OperationCanceledException)
									{
										recordFailure = ex.Message;
										logger.LogWarning("Lore: couldn't record the files Lore wrote in Perforce's have table ({Message}); the next sync retries.", ex.Message);
									}
									if (recordFailure != null && backward)
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Lore: {recordFailure}. Until they're recorded, Perforce believes newer revisions are on disk: don't check those files out in P4V. Sync again to retry.");
									}
								}
							}
							LoreWorkspaceBackup.Save(project.LocalRootPath, logger);
							string syncFilterHash = ComputeSyncFilterHash(relativeSyncPaths, Context.SyncFilter);
							state = stateMgr.Modify(x =>
							{
								x.CurrentSyncFilterHash = syncFilterHash;
								if (previousLoreChangeNumber > 0)
								{
									// As for the Perforce transfer: keep the previous changelist until the post-sync steps succeed
									x.CurrentChangeNumber = previousLoreChangeNumber;
								}
							});
						}

						// p4x virtual workspace: the p4x service moves the tree the mount shows and sets the have list. Its client view is
						// the p4x.clientview.txt at its root, which UGS writes from its sync paths and sync filter first.
						P4XSyncResult? p4xTransfer = null;
						List<string>? p4xVersionFiles = null;
						if (p4x != null)
						{
							if (p4x.Mount == null || p4x.Executable == null)
							{
								return (WorkspaceUpdateResult.FailedToSync, p4x.Problem ?? $"{project.LocalRootPath} is a p4x virtual workspace that can't be synced now.");
							}
							if (Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange))
							{
								return (WorkspaceUpdateResult.FailedToSync, "This workspace is a p4x virtual workspace, which p4x syncs whole to a changelist: it can't sync the files of a single changelist. Sync the workspace to the changelist instead.");
							}
							if (Context.Options.HasFlag(WorkspaceUpdateOptions.ContentOnly))
							{
								return (WorkspaceUpdateResult.FailedToSync, "This workspace is a p4x virtual workspace, which p4x syncs whole to a changelist: it can't sync only content. Sync the workspace instead.");
							}
							if (!project.LocalRootPath.Equals(p4x.Mount.Root))
							{
								// The client view is relative to the root of the mount, the sync paths to the root of the workspace
								return (WorkspaceUpdateResult.FailedToSync, $"{project.LocalRootPath} is in the p4x virtual workspace mounted on {p4x.Mount.Root}, but isn't its root: open the workspace at {p4x.Mount.Root} in UGS instead.");
							}
							logger.LogInformation("{Root} is the p4x virtual workspace {Id}: p4x syncs it.", p4x.Mount.Root, p4x.Mount.Id);

							// The version files UGS writes itself after the sync (see "Update the version files" below), which p4x mustn't
							// sync over: UGS takes them out of the have list and writes them, as it does in a Perforce workspace. The project
							// config is read from the synced files after the sync; the files the workspace has now tell which ones it writes,
							// and the sync checks that the config it syncs still does.
							ConfigFile projectConfigFile = Context.ProjectConfigFile ?? await ReadProjectConfigFile(perforce, project, Context.ServiceProvider.GetRequiredService<ILogger<WorkspaceUpdate>>());
							p4xVersionFiles = GetP4XVersionFiles(project, Context.Options, projectConfigFile);
							List<string> clientView = P4XClientView.Build(relativeSyncPaths, Context.SyncFilter, p4xVersionFiles);
							FileReference clientViewFile = FileReference.Combine(p4x.Mount.Root, P4XClientView.FileName);
							bool customClientView = false;
							try
							{
								switch (P4XClientView.Update(p4x.Mount.Root, clientView))
								{
									case P4XClientViewUpdate.Created:
										logger.LogInformation("Wrote the client view of the sync filter to {File}.", clientViewFile);
										break;
									case P4XClientViewUpdate.Changed:
										logger.LogInformation("The client view of the sync filter changed, because the filter or the categories it uses changed (the project config defines the categories): wrote it to {File}, which p4x applies with this sync, listing the files of the whole view again.", clientViewFile);
										break;
									case P4XClientViewUpdate.Unchanged:
										logger.LogInformation("{File} already has the client view of the sync filter.", clientViewFile);
										break;
									default:
										customClientView = true;
										logger.LogWarning("{File} is a client view of its own, which UGS didn't write: p4x syncs with it, and UGS's sync filter doesn't apply. Delete the file, or make it start with '{Prefix}', for UGS to write it from the sync filter.", clientViewFile, P4XClientView.GeneratedPrefix);
										break;
								}
							}
							catch (Exception ex) when (ex is IOException || ex is UnauthorizedAccessException)
							{
								return (WorkspaceUpdateResult.FailedToSync, $"UGS couldn't write the client view of the sync filter to {clientViewFile}: {ex.Message}");
							}

							// Clear the current sync changelist before the workspace changes, in case we cancel or fail
							int previousP4XChangeNumber = state.CurrentChangeNumber;
							state = stateMgr.Modify(x =>
							{
								x.CurrentChangeNumber = -1;
								x.AdditionalChangeNumbers.Clear();
							});

							trackRecorder?.SetStep(SyncTrackSteps.Syncing);
							Stopwatch p4xTimer = Stopwatch.StartNew();
							using (PerfTrace.Phase("p4x_sync"))
							{
								p4xTransfer = await P4XSync.RunAsync(p4x.Executable, project.LocalRootPath, perforceSettings, Context.ChangeNumber, Progress, logger, cancellationToken);
							}
							syncTelemetryStopwatch.AddData(new { P4XExitCode = p4xTransfer.ExitCode, P4XSeconds = p4xTimer.Elapsed.TotalSeconds });
							if (!p4xTransfer.Succeeded)
							{
								return (WorkspaceUpdateResult.FailedToSync, p4xTransfer.Message);
							}
							times.Add(new Tuple<string, TimeSpan>("Sync Files Transfer", p4xTimer.Elapsed));

							string p4xSyncFilterHash = ComputeSyncFilterHash(relativeSyncPaths, Context.SyncFilter);
							state = stateMgr.Modify(x =>
							{
								// With a client view of its own, the workspace doesn't have the files of the sync filter: a later sync with
								// Perforce must look for the files the filter leaves out
								x.CurrentSyncFilterHash = customClientView ? "INVALID" : p4xSyncFilterHash;
								if (previousP4XChangeNumber > 0)
								{
									// As for the Perforce transfer: keep the previous changelist until the post-sync steps succeed
									x.CurrentChangeNumber = previousP4XChangeNumber;
								}
							});
						}

						if (loreTransfer == null && p4xTransfer == null)
						{
							// Get the user's sync filter
							FileFilter userFilter = CreateSyncFileFilter(Context.SyncFilter);

							// Check if the new sync filter matches the previous one.
							// If not, we'll enumerate all files in the workspace and make sure there's nothing extra there.
							string nextSyncFilterHash = ComputeSyncFilterHash(relativeSyncPaths, Context.SyncFilter);

							// If the hash differs, enumerate everything in the workspace to find what needs to be removed.
							// ShouldReconcileSyncFilter decides when a requested Refilter (Save and sync now) forces that enumeration.
							bool filterChanged = nextSyncFilterHash != state.CurrentSyncFilterHash;
							bool refilterRequested = (Context.Options & WorkspaceUpdateOptions.Refilter) != 0;
							bool reconcile = ShouldReconcileSyncFilter(state.CurrentSyncFilterHash, nextSyncFilterHash, refilterRequested);
							if (refilterRequested && !reconcile)
							{
								logger.LogInformation("Sync filter unchanged since the last completed sync ({Hash}); nothing to reconcile.", nextSyncFilterHash);
							}
							if (reconcile)
							{
								// disable fast sync to make sure that all the files are considered
								logger.LogInformation("Disabling fast sync as filters are being reconsidered.");
								Context.Options &= ~WorkspaceUpdateOptions.FastSync;

								trackRecorder?.SetStep(SyncTrackSteps.FilterChange);
								using (TelemetryStopwatch filterStopwatch = new TelemetryStopwatch("Workspace_Sync_FilterChanged", project.TelemetryProjectIdentifier))
								using (PerfTraceScope traceReconcile = PerfTrace.Phase("filter_reconcile", ("filter_changed", filterChanged)))
								{
									if (filterChanged)
									{
										logger.LogInformation("Filter has changed ({PrevHash} -> {NextHash}); finding files in workspace that need to be removed.", (String.IsNullOrEmpty(state.CurrentSyncFilterHash)) ? "None" : state.CurrentSyncFilterHash, nextSyncFilterHash);
									}
									else
									{
										logger.LogInformation("Re-applying the sync filter ({Hash}) because the previous reconcile did not complete; finding files in workspace that need to be removed.", nextSyncFilterHash);
									}

									filterStopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName });

									// Find all the files that are in this workspace
									List<HaveRecord> haveFiles = Context.HaveFiles;
									filterChangeStats ??= new FilterChangeStats();
									filterChangeStats.ListingCached = haveFiles.Count > 0;
									if (haveFiles.Count == 0)
									{
										Stopwatch haveTimer = Stopwatch.StartNew();
										using (PerfTraceScope traceHave = PerfTrace.Phase("have_enum"))
										using (RecordCounter haveCounter = new RecordCounter(Progress, "Checking workspace files..."))
										{
											traceHave.Set("records", 0);
											await foreach (PerforceResponse<HaveRecord> record in perforce.TryHaveAsync(FileSpecList.Any, cancellationToken))
											{
												if (record.Succeeded)
												{
													haveFiles.Add(record.Data);
													haveCounter.Increment();
												}
												else
												{
													return (WorkspaceUpdateResult.FailedToSync, $"Unable to query files ({record}).");
												}
											}
											traceHave.Set("records", haveFiles.Count);
										}
										logger.LogInformation("Enumerated {NumFiles} files in the workspace in {Time}.", haveFiles.Count, FormatTime((long)haveTimer.Elapsed.TotalSeconds));
										filterChangeStats.Listing = haveTimer.Elapsed;
									}
									filterChangeStats.WorkspaceFiles = haveFiles.Count;

									// Build a filter for the current sync paths
									FileFilter syncPathsFilter = new FileFilter(FileFilterType.Exclude);
									foreach (string relativeSyncPath in relativeSyncPaths)
									{
										syncPathsFilter.Include(relativeSyncPath);
									}

									// Remove all the files that are not included by the filter
									const int MaxLogFiles = 1000;

									// Cap the failed files we report to avoid flooding messages
									const int MaxMatchFailureRecords = 8;
									object matchFailureLock = new object();
									Exception? matchException = null;
									List<(HaveRecord Record, Exception Exception)> matchFailures = new List<(HaveRecord, Exception)>();
									// Keep the local path alongside the depot path: the delete prompt measures sizes on disk.
									ConcurrentBag<(string DepotFile, string LocalPath)> removeFilesBag = new ConcurrentBag<(string DepotFile, string LocalPath)>();
									Stopwatch matchTimer = Stopwatch.StartNew();
									Parallel.ForEach(haveFiles, (haveFile, loopState) =>
									{
										try
										{
											FileReference fullPath = new FileReference(haveFile.Path);
											if (MatchFilter(project, fullPath, syncPathsFilter) && !MatchFilter(project, fullPath, userFilter))
											{
												removeFilesBag.Add((haveFile.DepotFile, haveFile.Path));
											}
										}
										catch (PathTooLongException)
										{
											// We don't actually care about this when looking for files to remove. Perforce may think that it's synced the path, and silently failed. Just ignore it.
										}
										catch (Exception ex)
										{
											// Record the file that failed to provide more information 
											// but still stop the loop so we don't waste further time on a failed op
											lock (matchFailureLock)
											{
												matchException ??= ex;
												if (matchFailures.Count < MaxMatchFailureRecords)
												{
													matchFailures.Add((haveFile, ex));
												}
											}
											loopState.Stop();
										}
									});

									if (matchException != null)
									{
										StringBuilder matchFailureMessage = new StringBuilder();
										matchFailureMessage.Append((matchFailures.Count == 1) ? "Unable to match a workspace file against the sync filter" : "Unable to match workspace files against the sync filter");

										foreach ((HaveRecord record, Exception exception) in matchFailures)
										{
											matchFailureMessage.AppendFormat("\n\n  {0}\n  {1}\n  {2}: {3}", record.DepotFile, record.Path, exception.GetType().Name, exception.Message);
										}

										matchFailureMessage.Append("\n\nMatching stopped at the first failure, so these are the files that were being matched at the time rather than every file affected.");

										logger.LogError(matchException, "Sync filter matching failed.");

										return (WorkspaceUpdateResult.FailedToSync, matchFailureMessage.ToString());
									}

									List<(string DepotFile, string LocalPath)> removeFiles = removeFilesBag.ToList();
									logger.LogInformation("Matched {NumFiles} workspace files against the sync filter in {Time}; {NumRemove} to remove.", haveFiles.Count, FormatTime((long)matchTimer.Elapsed.TotalSeconds), removeFiles.Count);
									filterChangeStats ??= new FilterChangeStats();
									filterChangeStats.Matching = matchTimer.Elapsed;
									filterChangeStats.RemovedFiles = removeFiles.Count;
									PerfTrace.Write("filter_match", ("ms", Math.Round(matchTimer.Elapsed.TotalMilliseconds, 3)), ("have", haveFiles.Count), ("remove", removeFiles.Count));
									List<string> removeDepotPaths = removeFiles.Select(x => x.DepotFile).ToList();
									for (int i=0; i<Math.Min(removeDepotPaths.Count, MaxLogFiles); i++)
									{
										logger.LogInformation("  {DepotFile}", removeDepotPaths[i]);
									}
									if (removeDepotPaths.Count > MaxLogFiles)
									{
										logger.LogInformation("  ...and {NumFiles} others.", removeDepotPaths.Count - MaxLogFiles);
									}

									// Check if there are any paths outside the regular sync paths
									if (removeDepotPaths.Count > 0 && (Context.Options & WorkspaceUpdateOptions.RemoveFilteredFiles) == 0)
									{
										bool deleteListMatches = true;

										Dictionary<string, bool> prevDeleteFiles = new Dictionary<string, bool>(Context.DeleteFiles, StringComparer.OrdinalIgnoreCase);

										Context.DeleteFiles.Clear();
										foreach (string removeDepotPath in removeDepotPaths)
										{
											bool delete;
											if (!prevDeleteFiles.TryGetValue(removeDepotPath, out delete))
											{
												deleteListMatches = false;
												delete = true;
											}
											Context.DeleteFiles[removeDepotPath] = delete;
										}

										if (!deleteListMatches)
										{
											// Measure before prompting, so the user decides on sizes per location rather than a bare file count.
											Context.DeleteImpact = MeasureFilterChangeImpact(project, removeFiles, logger, cancellationToken);
											return (WorkspaceUpdateResult.FilesToDelete, $"Cancelled after finding {Context.DeleteFiles.Count} files excluded by filter");
										}

										removeDepotPaths.RemoveAll(x => !Context.DeleteFiles[x]);
									}

									// Actually delete any files that we don't want
									if (removeDepotPaths.Count > 0)
									{
										// Clear the current sync filter hash. If the sync is canceled, we'll be in an indeterminate state, and we should always clean next time round.
										state = stateMgr.Modify(x => x.CurrentSyncFilterHash = "INVALID");

										// Find all the depot paths that will be synced
										HashSet<string> remainingDepotPathsToRemove = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
										remainingDepotPathsToRemove.UnionWith(removeDepotPaths);

										// Build the list of revisions to sync
										List<string> revisionsToRemove = new List<string>();
										revisionsToRemove.AddRange(removeDepotPaths.Select(x => String.Format("{0}#0", x)));

										// Not counted in the sync's actions: the summary reports these under the filter change
										(WorkspaceUpdateResult, string) removeResult;
										using (PerfTrace.Phase("filter_remove", ("files", revisionsToRemove.Count)))
										{
											removeResult = await SyncFileRevisions(perforce, "Removing files...", Context, revisionsToRemove, remainingDepotPathsToRemove, null, Progress, logger, cancellationToken);
										}
										if (removeResult.Item1 != WorkspaceUpdateResult.Success)
										{
											return removeResult;
										}
									}

									// Update the sync filter hash. We've removed any files we need to at this point.
									state = stateMgr.Modify(x => x.CurrentSyncFilterHash = nextSyncFilterHash);

									TimeSpan filterChangedTime = filterStopwatch.Stop("Success");
									logger.LogInformation("Sync filter reconcile took {Time}.", FormatTime((long)filterChangedTime.TotalSeconds));
									times.Add(new Tuple<string, TimeSpan>("Sync Filters Changed", filterChangedTime));
									if (filterChangeStats != null)
									{
										filterChangeStats.Total = filterChangedTime;
										summary.FilterChange = filterChangeStats;
									}
								}
							}

							// Create a filter for all the files we don't want
							FileFilter filter = CreateTransferFilter(userFilter, Context.Options);

							// Decide now whether Fast Sync will actually be used, since the sync tree needs to know before any records arrive. A ranged
							// preview only lists changed files, so the tree must not track excluded files (it would allow directory wildcards that pull in
							// filtered files). A full preview lists everything, so the tree should track them; otherwise every file becomes its own sync
							// command. Deciding from the setting alone gave the slow form to every full sync of a Fast Sync user (first sync, stream switch,
							// syncing backwards, a long jump).
							const int maxChangelistDistance = 500_000;
							bool fastSyncRequested = Context.Options.HasFlag(WorkspaceUpdateOptions.Sync) && Context.Options.HasFlag(WorkspaceUpdateOptions.FastSync);
							bool changelistDistanceInRange = Math.Abs(Context.ChangeNumber - state.CurrentChangeNumber) < maxChangelistDistance;
							bool targetChangelistBiggerThanCurrent = (Context.ChangeNumber >= state.CurrentChangeNumber);
							bool useFastSync = fastSyncRequested && state.CurrentChangeNumber > 0 && changelistDistanceInRange && targetChangelistBiggerThanCurrent;

							// Create a tree to store the sync path
							bool canContainExcludedFiles = !useFastSync;
							syncTree = new SyncTree(false, canContainExcludedFiles);
							if (!Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange))
							{
								foreach (string relativeSyncPath in relativeSyncPaths)
								{
									const string wildcardSuffix = "/...";
									if (relativeSyncPath.EndsWith(wildcardSuffix, StringComparison.Ordinal))
									{
										SyncTree leaf = syncTree;

										string[] fragments = relativeSyncPath.Split('/');
										for (int idx = 1; idx < fragments.Length - 1; idx++)
										{
											// Escaped like the paths of the files added later, so both land in the same subtree
											leaf = leaf.FindOrAddSubTree(PerforceUtils.EscapePath(fragments[idx]));
										}

										leaf.CanUseWildcard = true;
									}
								}
							}

							// Cross-branch file reuse: opt-in, off by default (UserSettings.CrossBranchCacheEnabled).
							// Reuses files already synced by another local branch enlistment on this machine,
							// matched by Perforce digest, instead of re-fetching byte-identical revisions from
							// the server. Reused files are held out of the transfer by never being included in the sync tree.
							crossBranchSession = CrossBranchSyncSession.TryCreate(Context.Usersettings, project);

							// Save the current changelist before clearing, so we can restore it if the sync
							// transfers files successfully but fails in a post-sync step (e.g. files to resolve).
							// This preserves the ability to use fast sync on retry instead of forcing a full sync.
							int previousChangeNumber = state.CurrentChangeNumber;

							// Called by the cache's worker tasks just before it first changes each target file
							object crossBranchInstallLock = new object();
							void OnCrossBranchInstalling(FileReference file)
							{
								lock (crossBranchInstallLock)
								{
									// Clear the current sync changelist before the cache moves a file ahead of it, in case we cancel or fail
									if (!Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange) && state.CurrentChangeNumber != -1)
									{
										state = stateMgr.Modify(x =>
										{
											x.CurrentChangeNumber = -1;
											x.AdditionalChangeNumbers.Clear();
										});
									}
								}
								// SyncedFiles is a ConcurrentBag, so this is safe outside the lock
								Context.SyncedFiles.Add(file.FullName);
							}

							// Find all the server changes, and anything that's opened for edit locally. We need to sync files we have open to schedule a resolve.
							bool keepDirectoriesTogether = ShouldKeepDirectoriesTogether(perforce, Context.PerforceSyncOptions?.NumThreads ?? PerforceSyncOptions.DefaultNumThreads);
							SyncBatchBuilder batchBuilder = new SyncBatchBuilder(Context.PerforceSyncOptions?.MaxCommandsPerBatch, Context.PerforceSyncOptions?.MaxSizePerBatch, keepDirectoriesTogether);
							syncDepotPaths = new List<string>();
							// Set once the preview has decided on a limit map; the transfer sends it if it stayed in use for the whole preview
							LimitMapPlan? transferLimitMap = null;
							using (RecordCounter counter = new RecordCounter(Progress, "Filtering files..."))
							{
								trackRecorder?.SetStep(SyncTrackSteps.WorkingOut);
								using (TelemetryStopwatch filterStopwatch = new TelemetryStopwatch("Workspace_Sync_FilteringFiles", project.TelemetryProjectIdentifier))
								using (PerfTraceScope traceEnumerate = PerfTrace.Phase("enumerate"))
								{
									// The sibling caches are only searched while the files to sync are worked out, so they are closed when this
									// ends, however it ends: while this workspace has one open, the sibling may not be able to save its own (see
									// FileHashCache.Save)
									using IDisposable? closeSiblingCaches = crossBranchSession?.CloseWhenDone();
									filterStopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName });

									// Track the total new bytes that will be required on disk when syncing. Add an extra 100MB for padding.
									long requiredFreeSpace = 100 * 1024 * 1024;

									string syncFilter = Context.Options.HasFlag(WorkspaceUpdateOptions.Sync) ? $"{Context.ChangeNumber}" : $"={Context.ChangeNumber}";

									if (fastSyncRequested)
									{
										if (useFastSync)
										{
											syncFilter = $"{state.CurrentChangeNumber},{Context.ChangeNumber}";
											logger.LogInformation("Using Fast Sync between current changelist {CurrentChangelist} and target changelist {TargetChangelist}", state.CurrentChangeNumber, Context.ChangeNumber);
											usedFastSync = summary.UsedFastSync = true;
										}
										else
										{
											if (state.CurrentChangeNumber <= 0)
											{
												logger.LogInformation("Fast Sync cannot be used with current changelist {CurrentChangelist} and target changelist {TargetChangelist} because there is no current change list to compare to.", state.CurrentChangeNumber, Context.ChangeNumber);
											}
											else if (!targetChangelistBiggerThanCurrent)
											{
												logger.LogInformation("Fast Sync cannot be used with current changelist {CurrentChangelist} and target changelist {TargetChangelist} because workspace syncing backwards.", state.CurrentChangeNumber, Context.ChangeNumber);
											}
											else if (!changelistDistanceInRange)
											{
												logger.LogInformation("Fast Sync cannot be used with current changelist {CurrentChangelist} and target changelist {TargetChangelist} because the distance between them is > {MaxDistance}K changelists.", state.CurrentChangeNumber, Context.ChangeNumber, maxChangelistDistance / 1000);
											}
										}
									}

									// An optional optimization: ask the server to leave out files the filters would discard. It is only used once small
									// queries have shown that this server applies the map, and the sync carries on without it if anything looks wrong.
									LimitMapMode limitMapMode = Context.PerforceSyncOptions?.LimitMap ?? DeploymentSettings.Instance.LimitMap;
									LimitMapPlan limitMapPlan = await LimitMapSupport.PrepareAsync(perforce, limitMapMode, Context.SyncFilter, project.BranchPath, logger, cancellationToken);
									previewStats.LimitMap = limitMapPlan;
									transferLimitMap = limitMapPlan;
									if (limitMapPlan.IsActive)
									{
										// The preview no longer lists the files the map leaves out, so the transfer sends the same map: a directory wildcard
										// ('dir/...@CL') then covers exactly what the preview listed, and the tree only has to track what the local filter
										// removed from it. Without the map on the transfer, every file would need its own sync command.
										logger.LogDebug("Using a limit map of {NumEntries} entries ({Mode}); {NumSkipped} filter rules are left to the local filter. Setting it up took {Time}.", limitMapPlan.Variables.Count, limitMapPlan.Mode, limitMapPlan.Translation?.Skipped.Count ?? 0, limitMapPlan.SetupTime.ToString(@"m\:ss\.fff"));
									}
									else if (limitMapMode != LimitMapMode.Off)
									{
										logger.LogDebug("Not using a limit map: {Reason}.", limitMapPlan.NotUsedReason);
									}

									foreach (string syncPath in syncPaths)
									{
										async Task<(WorkspaceUpdateResult, string)> inlineGetSyncRecords(bool firstTry, RecordCounter counter)
										{
											List<SyncFile> syncFiles = new List<SyncFile>();
											using PerfTraceScope tracePreview = PerfTrace.Phase("preview_sync", ("path", $"{syncPath}@{syncFilter}"));
											long previewRecords = 0, previewAdded = 0, previewUpdated = 0, previewDeleted = 0, previewBytes = 0;
											double previewFirstRecordMs = -1.0;
											// Counted per attempt and only added to the totals once this attempt succeeds, so a retry without fast sync is not double counted
												int attemptRecords = 0;
												long attemptRecordBytes = 0;
												Stopwatch previewTimer = Stopwatch.StartNew();
												Stopwatch waitTimer = new Stopwatch();
												// Perforce works out the whole list before it sends any of it, so the wait for the first record is its preparation time
												TimeSpan timeToFirstRecord = TimeSpan.Zero;
												counter.SetMessage("Waiting for Perforce to work out what changed...", false);
												bool retryWithoutLimitMap = false;
												await foreach (PerforceResponse<SyncRecord> response in TimeWaitsAsync(perforce.TrySyncAsync(SyncOptions.PreviewOnly, -1, 0, -1, -1, -1, -1, $"{syncPath}@{syncFilter}", cancellationToken), waitTimer, limitMapPlan.Apply, cancellationToken))
											{
												if (PerfTrace.IsEnabled)
												{
													if (previewFirstRecordMs < 0.0)
													{
														previewFirstRecordMs = tracePreview.ElapsedMs;
														tracePreview.Set("first_record_ms", Math.Round(previewFirstRecordMs, 3));
													}
													if (response.Succeeded && response.Info == null)
													{
														SyncAction previewAction = response.Data.Action;
														if (previewAction == SyncAction.Added)
														{
															previewAdded++;
														}
														else if (previewAction == SyncAction.Deleted)
														{
															previewDeleted++;
														}
														else
														{
															previewUpdated++;
														}
														if (previewAction != SyncAction.Deleted)
														{
															previewBytes += response.Data.FileSize;
														}
													}
													if ((++previewRecords % 100000) == 0)
													{
														PerfTrace.Write("preview_progress", ("records", previewRecords), ("ms", Math.Round(tracePreview.ElapsedMs, 3)));
													}
												}
												if (!response.Succeeded)
												{
													// The map is only an optimization, so a failure with it is retried without before anything else is blamed. The tree
													// stays in per-file mode: paths already previewed with the map recorded no excluded files.
													if (limitMapPlan.IsActive)
													{
														limitMapPlan.Disable($"the server returned an error for the preview ({response.Error})");
														// Paths already previewed with the map recorded none of the files it hid, and the transfer won't send it now
														syncTree.CanContainExcludedFiles = false;
														logger.LogWarning("Preview with a limit map failed ({Error}); retrying without it.", response.Error);
														// Retried after the loop, once the scope that sends the map has been closed
														retryWithoutLimitMap = true;
														break;
													}

													// if a ranged (Fast Sync) preview fails, retry without fast sync
													if (firstTry && useFastSync)
													{
														// change sync filter
														syncFilter = Context.Options.HasFlag(WorkspaceUpdateOptions.Sync) ? $"{Context.ChangeNumber}" : $"={Context.ChangeNumber}";
														Context.Options &= ~WorkspaceUpdateOptions.FastSync;
														usedFastSync = summary.UsedFastSync = false;
														useFastSync = false;
														// Deliberately still not tracking excluded files: paths already previewed by range have recorded none, so allowing
														// directory wildcards now could sync files the filters exclude. Per-file commands are slower but correct.
														syncTree.CanContainExcludedFiles = false;
														logger.LogWarning("Couldn't enumerate changes matching with fast sync enabled: {SyncPath}. Disabling fast sync and retrying.", syncPath);

														return await inlineGetSyncRecords(false, counter);
													}

													logger.LogWarning("The preview of {SyncPath} failed: {Error}", syncPath, response.Error);
													return (WorkspaceUpdateResult.FailedToSync, $"Couldn't enumerate changes matching {syncPath}.");
												}
												if (response.Info != null)
												{
													logger.LogInformation("Note: {Note}", response.Info.Data);
													continue;
												}

												SyncRecord record = response.Data;

												// Get the full local path
												string relativePath;
												try
												{
													FileReference syncFile = new FileReference(record.Path.ToString());
													relativePath = PerforceUtils.GetClientRelativePath(project.LocalRootPath, syncFile);
												}
												catch (PathTooLongException)
												{
													logger.LogInformation("The local path for {Path} exceeds the maximum allowed by Windows. Re-sync your workspace to a directory with a shorter name, or delete the file from the server.", record.Path);
													return (WorkspaceUpdateResult.FailedToSync, "File exceeds maximum path length allowed by Windows.");
												}

												// Create the sync record
												long syncSize = (record.Action == SyncAction.Deleted) ? 0 : record.FileSize;
												syncFiles.Add(new SyncFile(record.DepotFile.ToString(), relativePath, syncSize) { Revision = record.Revision });
												if (attemptRecords == 0)
												{
													timeToFirstRecord = previewTimer.Elapsed;
													counter.SetMessage("Receiving the file list from Perforce...", true);
												}
												attemptRecords++;
												attemptRecordBytes += syncSize;
												counter.Increment();
											}
											if (retryWithoutLimitMap)
											{
												return await inlineGetSyncRecords(firstTry, counter);
											}
											previewTimer.Stop();
											if (attemptRecords == 0)
											{
												timeToFirstRecord = previewTimer.Elapsed;
											}

											tracePreview.Set("records", previewRecords);
											tracePreview.Set("added", previewAdded);
											tracePreview.Set("updated", previewUpdated);
											tracePreview.Set("deleted", previewDeleted);
											tracePreview.Set("bytes", previewBytes);
											tracePreview.Dispose();

												// Also sync the currently open files
											using PerfTraceScope traceOpened = PerfTrace.Phase("opened");
											await foreach (PerforceResponse<OpenedRecord> response in perforce.TryOpenedAsync(OpenedOptions.None, FileSpecList.Any, cancellationToken))
											{
												if (!response.Succeeded)
												{
													logger.LogWarning("Listing the open files failed: {Error}", response.Error);
													return (WorkspaceUpdateResult.FailedToSync, $"Couldn't enumerate changes matching {syncPath}.");
												}

												OpenedRecord record = response.Data;
												if (!String.IsNullOrEmpty(record.DepotFile) && !String.IsNullOrEmpty(record.ClientFile))
												{
													if (record.Action != FileAction.Add && record.Action != FileAction.Branch && record.Action != FileAction.MoveAdd)
													{
														string relativePath = PerforceUtils.GetClientRelativePath(record.ClientFile);
														syncFiles.Add(new SyncFile(record.DepotFile, relativePath, 0));
													}
												}
											}
											traceOpened.Dispose();

											// Cross-branch file reuse: resolve eligible candidates (large binary files that are
											// actually going to be synced, i.e. not deletes or open-for-edit files) against sibling
											// branches before building the sync tree, so any hits can be held out of the real
											// transfer entirely rather than folded into a directory wildcard sync command.
											// FileHashCache.PathComparer, not a hardcoded OrdinalIgnoreCase: these are the same
											// kind of workspace-relative path keys, and this set drives a destructive decision
											// (holding a file out of the sync tree entirely) -- on a case-sensitive filesystem
											// (Linux/ext4), two paths differing only by case are genuinely different files, and
											// treating them as the same key here would exclude one from syncing without it ever
											// having been resolved/copied.
											HashSet<string> locallyResolvedRelativePaths = new HashSet<string>(FileHashCache.PathComparer);
											if (crossBranchSession != null)
											{
												List<CrossBranchCandidate> crossBranchCandidates = new List<CrossBranchCandidate>();
												foreach (SyncFile syncRecord in syncFiles)
												{
													if (syncRecord.Revision > 0 && syncRecord.Size > 0 && syncRecord.Size >= crossBranchSession.MinFileSize && filter.Matches(syncRecord.RelativePath))
													{
														crossBranchCandidates.Add(new CrossBranchCandidate(syncRecord.DepotFile, syncRecord.RelativePath, syncRecord.Size, syncRecord.Revision));
													}
												}

												if (crossBranchCandidates.Count > 0)
												{
													// Preflight check BEFORE any cross-branch copies run: those copies can write
													// hundreds of GB straight to disk (a fresh workspace with nothing synced yet is
													// the headline use case for this feature), and the requiredFreeSpace check
													// further below only runs after every sync path has been enumerated/resolved --
													// by which point these copies, the single biggest disk consumer here, have
													// already happened. Check available space against this path's worst case (as
													// if every file needed a real transfer, i.e. nothing gets reused) before
													// starting any of them. Mirrors the requiredFreeSpace computation further down
													// this function exactly -- only files the sync filter actually matches count
													// (an excluded file is never transferred under any outcome, cross-branch or
													// not), and an existing on-disk file's bytes are freed as it's replaced -- an
													// earlier version of this check summed every preview record unconditionally,
													// which could overestimate enough to fail a sync that would otherwise fit.
													try
													{
														DirectoryInfo localRootInfo = project.LocalRootPath.ToDirectoryInfo();
														DriveInfo drive = new DriveInfo(localRootInfo.FullName);

														List<SyncFile> matchingSyncFiles = syncFiles.Where(x => filter.Matches(x.RelativePath)).ToList();
														long worstCaseRequiredSpace = matchingSyncFiles.Sum(x => x.Size);
														Parallel.ForEach(matchingSyncFiles, syncRecord =>
														{
															FileInfo localFileInfo = FileReference.Combine(project.LocalRootPath, syncRecord.RelativePath).ToFileInfo();
															if (localFileInfo.Exists)
															{
																Interlocked.Add(ref worstCaseRequiredSpace, -localFileInfo.Length);
															}
														});

														if (drive.AvailableFreeSpace < worstCaseRequiredSpace)
														{
															logger.LogInformation("Syncing requires up to {RequiredSpace} which exceeds the {AvailableSpace} available free space on {Drive}.", StringUtils.FormatBytesString(worstCaseRequiredSpace), StringUtils.FormatBytesString(drive.AvailableFreeSpace), drive.Name);
															return (WorkspaceUpdateResult.FailedToSync, "Not enough available free space.");
														}
													}
													catch (SystemException)
													{
														logger.LogInformation("Unable to check available free space for {RootPath}.", project.LocalRootPath);
													}

													logger.LogInformation("Checking cross-branch cache for {Count:N0} candidate files...", crossBranchCandidates.Count);

													// ProgressValue.Set (see EpicGames.Core.ProgressTextReader) has no internal
													// locking of its own -- every other worker-thread progress path in this file
													// (UpdateSyncState, called from StaticSyncWorker threads) funnels updates
													// through a lock on a shared state object for exactly that reason. This
													// callback is invoked from ResolveCandidatesAsync's worker tasks, one per
													// completed batch per connection, so it needs the same discipline.
													object crossBranchProgressLock = new object();
													void ReportCrossBranchProgress(int done, int total)
													{
														lock (crossBranchProgressLock)
														{
															Progress.Set($"Checking cross-branch cache... ({done:N0} / {total:N0})");
														}
													}

													int crossBranchNumThreads = Context.PerforceSyncOptions?.NumThreads ?? PerforceSyncOptions.DefaultNumThreads;
													// This whole block already runs inside the "Sync Filtering Files" stopwatch above (it's
													// part of inlineGetSyncRecords), so its time is already reflected in that entry's
													// contribution to "Total time" -- adding it to `times` separately as well would double-
													// count it. TelemetryStopwatch.Dispose() still sends its own telemetry event regardless
													// (see UgsTelemetry.SendEvent), so this is purely for that, not for the printed total.
													using (TelemetryStopwatch crossBranchStopwatch = new TelemetryStopwatch("Workspace_Sync_CrossBranchCache", project.TelemetryProjectIdentifier))
													{
														// The cache works on connections of its own, and this one would otherwise sit idle until the next sync path's
														// preview, long enough on a stream switch for the server or proxy to close it (see KeepAliveAsync)
														using CancellationTokenSource keepAliveCts = new CancellationTokenSource();
														Task<bool> keepAlive = CrossBranchFileCache.KeepAliveAsync(perforce, CrossBranchFileCache.KeepAliveInterval, CrossBranchFileCache.KeepAliveCommandTimeout, logger, keepAliveCts.Token, cancellationToken);
														bool connectionUsable = true;
														try
														{
															await crossBranchSession.ResolveCandidatesAsync(perforce, project, crossBranchCandidates, (Context.Usersettings?.CrossBranchCacheFolderLookup ?? true) ? Context.ChangeNumber : 0, locallyResolvedRelativePaths, OnCrossBranchInstalling, logger, ReportCrossBranchProgress, crossBranchNumThreads, cancellationToken);
															crossBranchStopwatch.Stop("Success");
														}
														catch (PerforceException ex)
														{
															// Defense in depth on top of CrossBranchSyncSession's own internal per-batch
															// handling: a hard connection failure (confirmed in production via a WSAENOBUFS
															// TCP failure) must never abort the whole sync for a feature that's explicitly
															// an optional optimization. Whatever wasn't resolved into
															// locallyResolvedRelativePaths before the failure simply falls through to the
															// normal transfer below, same as any other cache miss.
															crossBranchStopwatch.Stop("Failed");
															logger.LogWarning(ex, "Cross-branch cache resolution failed with a Perforce error; falling back to a normal sync for any files not already reused.");
														}
														finally
														{
															// Waited for, so that a command it has in progress finishes before the sync uses the connection again
															await keepAliveCts.CancelAsync();
															connectionUsable = await keepAlive;
														}
														if (!connectionUsable)
														{
															// The keep-alive cancelled a command that took too long, which can drop this connection without later commands
															// reporting it: a preview on it could list nothing, and the sync would pass for a success
															return (WorkspaceUpdateResult.FailedToSync, "The Perforce connection stopped responding while files were reused from other branches. Sync again.");
														}
													}
												}
											}

											counter.SetMessage("Applying sync filters...", true);
											Stopwatch filterTimer = Stopwatch.StartNew();
											int attemptIncluded = 0;
											long attemptIncludedBytes = 0;

											// Enumerate all the files to be synced. NOTE: depotPath is escaped, whereas clientPath is not.
											using PerfTraceScope traceTree = PerfTrace.Phase("filter_tree", ("records", syncFiles.Count));
											List<string> syncRelativePaths = new();
											foreach (SyncFile syncRecord in syncFiles)
											{
												if (locallyResolvedRelativePaths.Contains(syncRecord.RelativePath))
												{
													// Already copied locally from a sibling branch and digest-verified; hold it out of
													// the sync tree entirely so it's never folded into a directory wildcard command.
													// The bytes are already on disk by this point (the cross-branch copy ran earlier,
													// above) -- unlike syncRecord.Size for a file that's still pending transfer below,
													// this isn't additional space the drive still needs to have free, so it's not
													// added to requiredFreeSpace.
													syncTree.ExcludeFile(PerforceUtils.EscapePath(syncRecord.RelativePath));
												}
												else if (filter.Matches(syncRecord.RelativePath))
												{
													syncTree.IncludeFile(PerforceUtils.EscapePath(syncRecord.RelativePath), syncRecord.Size, logger);
													attemptIncluded++;
													attemptIncludedBytes += syncRecord.Size;
													syncDepotPaths.Add(syncRecord.DepotFile);
													syncRelativePaths.Add(syncRecord.RelativePath);
													requiredFreeSpace += syncRecord.Size;
												}
												else
												{
													syncTree.ExcludeFile(PerforceUtils.EscapePath(syncRecord.RelativePath));
												}
											}

											filterTimer.Stop();

											// Everything Perforce returned that is not being synced was dropped by the filters (or held out as reused from another local branch)
											previewStats.Records += attemptRecords;
											previewStats.RecordBytes += attemptRecordBytes;
											previewStats.IncludedFiles += attemptIncluded;
											previewStats.IncludedBytes += attemptIncludedBytes;
											previewStats.ExcludedFiles += syncFiles.Count - attemptIncluded;
											previewStats.ExcludedBytes += attemptRecordBytes - attemptIncludedBytes;
											previewStats.WaitingOnPerforce += waitTimer.Elapsed;
											previewStats.HandlingRecords += previewTimer.Elapsed - waitTimer.Elapsed;
											previewStats.LocalFiltering += filterTimer.Elapsed;
											previewStats.ServerPreparing += timeToFirstRecord;
											previewStats.Receiving += previewTimer.Elapsed - timeToFirstRecord;

											// Detail for the log file; the summary only reports the totals
											logger.LogDebug("Sync preview of {SyncPath}@{SyncFilter}: {NumRecords:N0} records ({Size}), {NumIncluded:N0} to sync ({IncludedSize}), {NumExcluded:N0} dropped by filters ({ExcludedSize}); {WaitTime} waiting on Perforce, {FilterTime} matching filters.",
												syncPath, syncFilter, attemptRecords, StringUtils.FormatBytesString(attemptRecordBytes), attemptIncluded, StringUtils.FormatBytesString(attemptIncludedBytes), syncFiles.Count - attemptIncluded, StringUtils.FormatBytesString(attemptRecordBytes - attemptIncludedBytes), waitTimer.Elapsed.ToString(@"m\:ss\.fff"), filterTimer.Elapsed.ToString(@"m\:ss\.fff"));

											traceTree.Set("included", syncRelativePaths.Count);
											traceTree.Dispose();

											using PerfTraceScope traceExists = PerfTrace.Phase("local_exists", ("files", syncRelativePaths.Count));
											int numExistingLocalFiles = 0;
											Parallel.ForEach(syncRelativePaths, syncRelativePath =>
											{
												// If the file exists the required free space can be reduced as those bytes will be replaced.
												FileInfo localFileInfo = FileReference.Combine(project.LocalRootPath, syncRelativePath).ToFileInfo();
												if (localFileInfo.Exists)
												{
													Interlocked.Add(ref requiredFreeSpace, -localFileInfo.Length);
													Interlocked.Increment(ref numExistingLocalFiles);
												}
											});
											traceExists.Set("existing", numExistingLocalFiles);

											// return success
											return (WorkspaceUpdateResult.Success, String.Empty);
										}

										(WorkspaceUpdateResult, string) ret = await inlineGetSyncRecords(true, counter);
										if (ret.Item1 != WorkspaceUpdateResult.Success)
										{
											return ret;
										}
									}

									try
									{
										DirectoryInfo localRootInfo = project.LocalRootPath.ToDirectoryInfo();
										DriveInfo drive = new DriveInfo(localRootInfo.FullName);

										if (drive.AvailableFreeSpace < requiredFreeSpace)
										{
											logger.LogInformation("Syncing requires {RequiredSpace} which exceeds the {AvailableSpace} available free space on {Drive}.", StringUtils.FormatBytesString(requiredFreeSpace), StringUtils.FormatBytesString(drive.AvailableFreeSpace), drive.Name);
											return (WorkspaceUpdateResult.FailedToSync, "Not enough available free space.");
										}
									}
									catch (SystemException)
									{
										logger.LogInformation("Unable to check available free space for {RootPath}.", project.LocalRootPath);
									}

									TimeSpan filteringTime = filterStopwatch.Stop("Success");
									// The summary shows this time too, so it only goes to the log file
									logger.LogDebug("Enumerating and filtering the files to sync took {Time}.", FormatTime((long)filteringTime.TotalSeconds).Trim());
									times.Add(new Tuple<string, TimeSpan>("Sync Filtering Files", filteringTime));
								}
							}

							using (PerfTraceScope traceCommands = PerfTrace.Phase("build_commands", ("included_files", syncTree.TotalIncludedFiles), ("excluded_files", syncTree.TotalExcludedFiles), ("bytes", syncTree.TotalSize)))
							{
								syncTree.GetOptimizedSyncCommands(project.ClientRootPath, Context.ChangeNumber, batchBuilder);
								if (keepDirectoriesTogether)
								{
									batchBuilder.OrderLargestFirst();
									logger.LogInformation("Keeping each directory's files in a single sync batch ({NumBatches} batches).", batchBuilder.Batches.Count);
								}
								if (PerfTrace.IsEnabled)
								{
									int numCommands = batchBuilder.Batches.Sum(x => x.Count);
									int numWildcards = batchBuilder.Batches.Sum(x => x.Count(y => y.Contains("/...@", StringComparison.Ordinal)));
									traceCommands.Set("batches", batchBuilder.Batches.Count);
									traceCommands.Set("commands", numCommands);
									traceCommands.Set("wildcard_commands", numWildcards);
								}
							}

							// Clear the current sync changelist, in case we cancel
							if (!Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange))
							{
								state = stateMgr.Modify(x =>
								{
									x.CurrentChangeNumber = -1;
									x.AdditionalChangeNumbers.Clear();
								});
							}

							// Find all the depot paths that will be synced
							HashSet<string> remainingDepotPaths = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
							remainingDepotPaths.UnionWith(syncDepotPaths);

							trackRecorder?.SetStep(SyncTrackSteps.Syncing);
							using (TelemetryStopwatch transferStopwatch = new TelemetryStopwatch("Workspace_Sync_TransferFiles", project.TelemetryProjectIdentifier))
							{
								transferStopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName, IncludedFiles = syncTree.TotalIncludedFiles, ExcludedFiles = syncTree.TotalExcludedFiles, Size = syncTree.TotalSize, NumThreads = Context.PerforceSyncOptions?.NumThreads ?? PerforceSyncOptions.DefaultNumThreads });

								int transferThreads = Context.PerforceSyncOptions?.NumThreads ?? PerforceSyncOptions.DefaultNumThreads;
								logger.LogDebug("Transferring {NumFiles:N0} files ({Size}) in {NumBatches:N0} sync commands on up to {NumThreads} connections.", syncTree.TotalIncludedFiles, StringUtils.FormatBytesString(syncTree.TotalSize), batchBuilder.Batches.Count, transferThreads);

								// The map goes with the transfer only if it was used for the whole preview (see the tree comments above), and only if
								// some command covers a whole folder. Fast Sync, single-change syncs and folders that keep excluded files are synced file
								// by file, and those files already passed the filter, so the map would only add server work to each command.
								IReadOnlyList<KeyValuePair<string, string>>? transferVariables = (batchBuilder.HasWildcards && transferLimitMap != null && transferLimitMap.IsActive) ? transferLimitMap.Variables : null;
								(WorkspaceUpdateResult, string) syncResult;
								using (PerfTrace.Phase("transfer", ("files", syncDepotPaths.Count), ("bytes", syncTree.TotalSize), ("batches", batchBuilder.Batches.Count)))
								{
									syncResult = await SyncFileRevisions(perforce, "Syncing files...", Context, batchBuilder.Batches, remainingDepotPaths, syncActions, Progress, logger, cancellationToken, transferVariables);
								}
								if (syncResult.Item1 != WorkspaceUpdateResult.Success)
								{
									// For retryable results (e.g. FilesToClobber), restore the previous changelist
									// so fast sync remains usable on the next attempt instead of forcing a full sync.
									if (syncResult.Item1 == WorkspaceUpdateResult.FilesToClobber
										&& !Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange)
										&& previousChangeNumber > 0)
									{
										state = stateMgr.Modify(x => x.CurrentChangeNumber = previousChangeNumber);
									}
									transferStopwatch.AddData(new { SyncResult = syncResult.Item2.ToString(), CompletedFilesFiles = syncDepotPaths.Count - remainingDepotPaths.Count });
									return syncResult;
								}

								// Cross-branch reuse already flagged each resolved file synced (have-table only)
								// immediately after copying and verifying it, per batch, well before the real
								// transfer above even started -- not deferred to here, so disk content and the
								// have-table can't diverge for the duration of a long transfer. Just persist the
								// local cache now that this sync is done.
								crossBranchSession?.SaveLocalCache();

								TimeSpan stop = transferStopwatch.Stop("Ok");
								transferStopwatch.AddData(new { TransferRate = syncTree.TotalSize / Math.Max(transferStopwatch.Elapsed.TotalSeconds, 0.0001f) });

								logger.LogDebug("Transfer finished in {Time:N1}s, {Rate}/s overall across all connections.", stop.TotalSeconds, StringUtils.FormatBytesString((long)(syncTree.TotalSize / Math.Max(stop.TotalSeconds, 0.0001))));
								times.Add(new Tuple<string, TimeSpan>("Sync Files Transfer", stop));
							}

							// Record what was transferred now, so that if a later step fails (version files, post-sync tools) the failure
							// summary still reports the transfer that finished
							summary.NumFilesSynced = syncDepotPaths.Count;
							summary.NumBytesSynced = syncTree.TotalSize;
							if (crossBranchSession != null)
							{
								summary.NumFilesReused = crossBranchSession.ResolvedCount;
								summary.NumBytesReused = crossBranchSession.ResolvedBytes;
								summary.NumFilesAdopted = crossBranchSession.AdoptedCount;
								summary.NumBytesAdopted = crossBranchSession.AdoptedBytes;
							}

							// File transfer succeeded. Restore the previous changelist so that if a post-sync
							// step fails (e.g. files to resolve, version file update), fast sync remains usable
							// on the next retry. The success path below will overwrite this with Context.ChangeNumber.
							if (!Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange) && previousChangeNumber > 0)
							{
								state = stateMgr.Modify(x => x.CurrentChangeNumber = previousChangeNumber);
							}
						}

						int versionChangeNumber = -1;
						// A p4x workspace always writes its version files: its client view leaves them out, so p4x took them out of the
						// workspace, even when only the filter was updated
						if (Context.Options.HasFlag(WorkspaceUpdateOptions.Sync) && (!Context.Options.HasFlag(WorkspaceUpdateOptions.UpdateFilter) || p4xTransfer != null))
						{
							// Read the new config file
							PerfTraceScope traceConfig = PerfTrace.Phase("post_config");
							string? branchOrStreamName;
							if (loreTransfer != null)
							{
								// Lore mode: the config comes from the synced files, and the stream is the one the mirror branch mirrors (mirrored
								// streams are concrete, so there's no virtual stream to resolve)
								Context.ProjectConfigFile = await LoreWorkspace.ReadProjectConfigFileAsync(project, Context.ServiceProvider.GetRequiredService<ILogger<WorkspaceUpdate>>(), cancellationToken);
								Context.ProjectStreamFilter = await LoreWorkspace.ReadProjectStreamFilterAsync(loreTransfer.Session, Context.ProjectConfigFile, project, logger, cancellationToken);
								branchOrStreamName = LoreWorkspace.GetStreamName(Context.UserWorkspaceSettings, project.StreamName);
								traceConfig.Dispose();
								if (branchOrStreamName == null)
								{
									return (WorkspaceUpdateResult.FailedToSync, $"Couldn't determine the stream for {project.ClientFileName}; run 'ugs backend lore' again to record it.");
								}
							}
							else
							{
								Context.ProjectConfigFile = await ReadProjectConfigFile(perforce, project, Context.ServiceProvider.GetRequiredService<ILogger<WorkspaceUpdate>>());
								Context.ProjectStreamFilter = await ReadProjectStreamFilter(perforce, Context.ProjectConfigFile, cancellationToken);

								// The client view of a p4x workspace left out the version files of the config it had before the sync
								if (p4xVersionFiles != null && !p4xVersionFiles.SequenceEqual(GetP4XVersionFiles(project, Context.Options, Context.ProjectConfigFile), StringComparer.OrdinalIgnoreCase))
								{
									traceConfig.Dispose();
									return (WorkspaceUpdateResult.FailedToSync, "This sync changed which version files the project has UGS write, so the p4x client view left out other ones. Sync again: the client view will leave out the new ones.");
								}

								// Get the branch name
								branchOrStreamName = await perforce.GetCurrentStreamAsync(cancellationToken);
								traceConfig.Dispose();
								if (branchOrStreamName != null)
								{
									// If it's a virtual stream, take the concrete parent stream instead
									HashSet<string> versionStreams = new HashSet<string>(Context.ProjectConfigFile.GetValues("Perforce.VersionStreams", Array.Empty<string>()), StringComparer.OrdinalIgnoreCase);
									while (!versionStreams.Contains(branchOrStreamName))
									{
										StreamRecord streamSpec = await perforce.GetStreamAsync(branchOrStreamName, false, cancellationToken);
										if (streamSpec.Type != "virtual" || streamSpec.Parent == "none" || streamSpec.Parent == null)
										{
											break;
										}
										branchOrStreamName = streamSpec.Parent;
									}
								}
								else
								{
									// Otherwise use the depot path for GenerateProjectFiles.bat in the root of the workspace
									List<WhereRecord> files = await perforce.WhereAsync(project.ClientRootPath + "/GenerateProjectFiles.bat", cancellationToken).Where(x => !x.Unmap).ToListAsync(cancellationToken);
									if (files.Count != 1)
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Couldn't determine branch name for {project.ClientFileName}.");
									}
									branchOrStreamName = PerforceUtils.GetClientOrDepotDirectoryName(files[0].DepotFile);
								}
							}

							logger.LogInformation("");

							// Update the version files only when a non uefn project is selected
							if (!project.ClientFileName.EndsWith(".uefnproject", StringComparison.OrdinalIgnoreCase) 
							  || project.ClientFileName.EndsWith(".uefnproject", StringComparison.OrdinalIgnoreCase) && Context.Options.HasFlag(WorkspaceUpdateOptions.SyncBaseContent))
							{
								// Get the last code change
								int codeChangeNumber = Context.CodeChangeNumber ?? 0;
								if (codeChangeNumber == 0)
								{
									trackRecorder?.SetStep(SyncTrackSteps.LastCodeChange);
									using (TelemetryStopwatch findingLastCodeChangeStopwatch = new TelemetryStopwatch("Workspace_Sync_FindingLastCodeChange", project.TelemetryProjectIdentifier))
									using (PerfTraceScope traceCodeChange = PerfTrace.Phase("last_code_change", ("min_change", state.CurrentCodeChangeNumber)))
									{
										findingLastCodeChangeStopwatch.AddData(new
										{
											MachineName = System.Net.Dns.GetHostName(),
											DomainName = Environment.UserDomainName,
											ServerAndPort = perforce.Settings.ServerAndPort,
											ClientName = perforce.Settings.ClientName,
											UserName = perforce.Settings.UserName
										});

										logger.LogInformation("Finding last code change for CL {Number}...", Context.ChangeNumber);

										// If we are syncing to a newer change than the last code change we found (and it is not the first sync in a workspace)
										// go head and use the last code change we found as the minimum change in our query
										// A Lore stream switch leaves the previous stream's code change in the state until its first sync ends, and the search
										// for the new stream must not start from it
										int? minChangeNumber = null;
										bool switchingStreams = Context.UserWorkspaceSettings?.Lore?.IsOnOtherStreamThanClient ?? false;
										if ((Context.ChangeNumber >= state.CurrentCodeChangeNumber) && (state.CurrentCodeChangeNumber > 0) && !switchingStreams)
										{
											minChangeNumber = state.CurrentCodeChangeNumber;
										}

										string[] codeRules = Utility.GetCodeFilter(Context.ProjectConfigFile);
										string[] uefnRules = Utility.GetUEFNFilter(Context.ProjectConfigFile);
										// Lore mode asks Perforce first too: the mirror's history costs seconds per revision to search (filtered on the
										// client), Perforce answers the same rule in one query. The mirror's history is searched if Perforce can't answer.
										// After a Lore stream switch the Perforce client still maps the old stream, so Perforce would answer for it:
										// the mirror's history goes first then, as Perforce's answer did before.
										bool loreSearch = loreTransfer?.Session != null && !LoreSync.IsFault("skip:lore_code_search");
										bool loreFirst = loreSearch && (Context.UserWorkspaceSettings?.Lore?.IsOnOtherStreamThanClient ?? false);
										async Task<int> FindInLoreAsync(bool cachedOnly = false)
										{
											LoreCodeChangeFinder finder = LoreCodeChangeFinder.Create(loreTransfer!.Session!, relativeSyncPaths, branchOrStreamName, codeRules, logger);
											int? loreCodeChangeNumber = await finder.FindAsync(loreTransfer.Session!.Index, Context.ChangeNumber, minChangeNumber, cancellationToken, cachedOnly);
											traceCodeChange.Set(cachedOnly ? "lore_cached_found" : "lore_found", loreCodeChangeNumber != null);
											if (!cachedOnly)
											{
												traceCodeChange.Set("lore_deltas", finder.DeltasRead);
											}
											return loreCodeChangeNumber ?? 0;
										}
										if (loreFirst)
										{
											codeChangeNumber = await FindInLoreAsync();
										}
										else if (loreSearch)
										{
											// The mirror's history answers at once when every revision down to the code change was classified before (the
											// same rule as Perforce's); otherwise Perforce
											try
											{
												codeChangeNumber = await FindInLoreAsync(cachedOnly: true);
											}
											catch (Exception ex) when (ex is not OperationCanceledException)
											{
												logger.LogInformation("Couldn't read the mirror's classified history ({Message}); asking Perforce.", ex.Message);
											}
											if (codeChangeNumber != 0)
											{
												logger.LogInformation("Found the last code change in the mirror's history already read.");
											}
										}
										if (codeChangeNumber == 0)
										{
											try
											{
												try
												{
													await foreach (PerforceChangeDetails details in Utility.EnumerateChangeDetails(perforce, minChangeNumber, maxChangeNumber: Context.ChangeNumber, syncPaths, codeRules, uefnRules, cancellationToken))
													{
														if (details.ContainsCode)
														{
															codeChangeNumber = details.Number;
															break;
														}
													}
												}
												catch (EpicGames.Perforce.PerforceException)
												{
													logger.LogInformation("Falling back to the slow way of finding last code change for CL {Number}...", Context.ChangeNumber);

													await foreach (PerforceChangeDetails details in Utility.EnumerateChangeDetails(perforce, null, maxChangeNumber: Context.ChangeNumber, syncPaths, codeRules, uefnRules, cancellationToken))
													{
														if (details.ContainsCode)
														{
															codeChangeNumber = details.Number;
															break;
														}
													}
												}
											}
											catch (Exception ex) when (loreSearch && !loreFirst && ex is not OperationCanceledException)
											{
												logger.LogInformation("Perforce couldn't find the last code change ({Message}); searching the Lore mirror's history instead.", ex.Message);
											}
										}
										if (codeChangeNumber == 0 && loreSearch && !loreFirst)
										{
											codeChangeNumber = await FindInLoreAsync();
										}

										if (codeChangeNumber == 0)
										{
											return (WorkspaceUpdateResult.FailedToSync, $"Could not find any code changes before CL {Context.ChangeNumber}.");
										}

										logger.LogInformation("Using code CL {Number}", codeChangeNumber);
										traceCodeChange.Set("code_change", codeChangeNumber);
										times.Add(new Tuple<string, TimeSpan>("Sync Finding Last Code Change", findingLastCodeChangeStopwatch.Stop("Success")));
									}
								}

								// Set the version change
								if (Context.ProjectConfigFile.GetValue("Options.VersionToLastCodeChange", true))
								{
									versionChangeNumber = codeChangeNumber;
								}
								else
								{
									versionChangeNumber = Context.ChangeNumber;
								}

								using PerfTraceScope traceVersionFiles = PerfTrace.Phase("version_files");
								// Lore mode reads the version files from the mirror, and doesn't remove them from Perforce's have table
								LoreSession? loreSession = loreTransfer?.Session;
								Task<bool> IsLicenseeVersionForWorkspace() => (loreSession != null) ? LoreWorkspace.IsLicenseeVersionAsync(loreSession, project, cancellationToken) : IsLicenseeVersion(perforce, project, cancellationToken);
								Task<bool> UpdateVersionFileForWorkspace(string fileName, Func<string, string> update) => (loreSession != null) ? LoreWorkspace.UpdateVersionFileAsync(loreSession, project, fileName, update, logger, cancellationToken) : UpdateVersionFile(perforce, project.ClientRootPath + fileName, Context.ChangeNumber, update, logger, cancellationToken);
								if (Context.ProjectConfigFile.GetValue("Options.UseFastModularVersioningV2", false))
								{
									bool isLicenseeVersion = await IsLicenseeVersionForWorkspace();
									if (!await UpdateVersionFileForWorkspace(BuildVersionFileName, text => UpdateBuildVersion(text, Context.ChangeNumber, versionChangeNumber, branchOrStreamName, isLicenseeVersion)))
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Failed to update {BuildVersionFileName}.");
									}
								}
								else if (Context.ProjectConfigFile.GetValue("Options.UseFastModularVersioning", false))
								{
									bool isLicenseeVersion = await IsLicenseeVersionForWorkspace();
									if (!await UpdateVersionFileForWorkspace(BuildVersionFileName, text => UpdateBuildVersion(text, Context.ChangeNumber, versionChangeNumber, branchOrStreamName, isLicenseeVersion)))
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Failed to update {BuildVersionFileName}");
									}

									Dictionary<string, string> versionHeaderStrings = new Dictionary<string, string>();
									versionHeaderStrings["#define ENGINE_IS_PROMOTED_BUILD"] = " (0)";
									versionHeaderStrings["#define BUILT_FROM_CHANGELIST"] = " 0";
									versionHeaderStrings["#define BRANCH_NAME"] = " \"" + branchOrStreamName.Replace('/', '+') + "\"";
									if (!await UpdateVersionFileForWorkspace(VersionHeaderFileName, text => UpdateVersionStrings(text, versionHeaderStrings)))
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Failed to update {VersionHeaderFileName}.");
									}
									if (!await UpdateVersionFileForWorkspace(ObjectVersionFileName, text => UpdateVersionStrings(text, new Dictionary<string, string>())))
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Failed to update {ObjectVersionFileName}.");
									}
								}
								else
								{
									if (!await UpdateVersionFileForWorkspace(BuildVersionFileName, text => UpdateVersionStrings(text, new Dictionary<string, string>())))
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Failed to update {BuildVersionFileName}");
									}

									Dictionary<string, string> versionStrings = new Dictionary<string, string>();
									versionStrings["#define ENGINE_VERSION"] = " " + versionChangeNumber.ToString();
									versionStrings["#define ENGINE_IS_PROMOTED_BUILD"] = " (0)";
									versionStrings["#define BUILT_FROM_CHANGELIST"] = " " + versionChangeNumber.ToString();
									versionStrings["#define BRANCH_NAME"] = " \"" + branchOrStreamName.Replace('/', '+') + "\"";
									if (!await UpdateVersionFileForWorkspace(VersionHeaderFileName, text => UpdateVersionStrings(text, versionStrings)))
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Failed to update {VersionHeaderFileName}");
									}
									if (!await UpdateVersionFileForWorkspace(ObjectVersionFileName, text => UpdateVersionStrings(text, versionStrings)))
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Failed to update {ObjectVersionFileName}");
									}
								}
							}
						}

						// Check if there are any files which need resolving
						PerfTraceScope traceUnresolved = PerfTrace.Phase("unresolved");
						// (Lore syncs hand the open files they changed to Perforce's resolve themselves, including the automatic resolve)
						List<FStatRecord> unresolvedFiles;
						List<string> openFilesNeedingAttention = new List<string>();
						if (loreTransfer != null)
						{
							try
							{
								(unresolvedFiles, openFilesNeedingAttention) = await LorePerforceSync.AfterLoreSyncAsync(perforce, project, Context.UserWorkspaceSettings?.Lore ?? new LoreWorkspaceSettings(), loreTransfer.KeptOpenPaths, loreTransfer.BaseChange, Context.ChangeNumber, Context.Options.HasFlag(WorkspaceUpdateOptions.AutoResolveChanges), logger, cancellationToken, loreTransfer.Session);
							}
							catch (LoreHaveFloorException ex)
							{
								// The files are synced, but Perforce's have table still describes newer revisions: the sync fails, and the next one retries
								traceUnresolved.Dispose();
								return (WorkspaceUpdateResult.FailedToSync, ex.Message);
							}
						}
						else
						{
							unresolvedFiles = await FindUnresolvedFiles(perforce, syncPaths, cancellationToken);
						}
						if (loreTransfer == null && unresolvedFiles.Count > 0 && Context.Options.HasFlag(WorkspaceUpdateOptions.AutoResolveChanges))
						{
							foreach (FStatRecord unresolvedFile in unresolvedFiles)
							{
								if (unresolvedFile.DepotFile != null)
								{
									await perforce.ResolveAsync(-1, ResolveOptions.Automatic, unresolvedFile.DepotFile, cancellationToken);
								}
							}
							unresolvedFiles = await FindUnresolvedFiles(perforce, syncPaths, cancellationToken);
						}
						traceUnresolved.Set("files", unresolvedFiles.Count);
						traceUnresolved.Dispose();
						// User post-sync must run even with unresolved files (RO-restore on the
						// already-transferred files); defer the FilesToResolve return until after.
						// Project Sync.Step entries stay gated on resolves below.
						bool hasUnresolvedFiles = unresolvedFiles.Count > 0;
						if (hasUnresolvedFiles)
						{
							logger.LogInformation("{NumFiles} files need resolving:", unresolvedFiles.Count);
							foreach (FStatRecord unresolvedFile in unresolvedFiles)
							{
								logger.LogInformation("  {ClientFile}", unresolvedFile.ClientFile);
							}
						}
						Context.LoreOpenFilesNeedingAttention.Clear();
						Context.LoreOpenFilesNeedingAttention.AddRange(openFilesNeedingAttention);
						if (openFilesNeedingAttention.Count > 0)
						{
							logger.LogWarning("{NumFiles} open files need attention before you submit them:", openFilesNeedingAttention.Count);
							foreach (string line in openFilesNeedingAttention)
							{
								logger.LogWarning("  {Message}", line);
							}
						}

						// Continue processing sync-only actions
						bool hasProjectPostSyncSteps = true;
						if (Context.Options.HasFlag(WorkspaceUpdateOptions.Sync) && !Context.Options.HasFlag(WorkspaceUpdateOptions.UpdateFilter))
						{
							Context.ProjectConfigFile ??= await ConfigUtils.ReadProjectConfigFileAsync(perforce, project, Context.ServiceProvider.GetRequiredService<ILogger<WorkspaceUpdate>>(), cancellationToken);

							string[]? postSyncSteps = Context.ProjectConfigFile.GetValues("Sync.Step", null, project.ProjectIdentifier);
							hasProjectPostSyncSteps = postSyncSteps != null;
							List<UserPostSyncStep>? userPostSyncSteps = Context.Usersettings?.Global?.PostSyncSteps;
							bool hasUserSteps = userPostSyncSteps != null && userPostSyncSteps.Count > 0;

							if ((postSyncSteps != null || hasUserSteps) && IsP4XOffline(project, perforce.Settings, out string? postSyncOfflineMessage))
							{
								return (WorkspaceUpdateResult.FailedToSync, postSyncOfflineMessage);
							}
							if (postSyncSteps != null || hasUserSteps)
							{
								trackRecorder?.SetStep(SyncTrackSteps.PostSyncTools);
								using (TelemetryStopwatch postSyncStopwatch = new TelemetryStopwatch("Workspace_Sync_PostSyncSteps", project.TelemetryProjectIdentifier))
								using (PerfTrace.Phase("post_sync", ("steps", postSyncSteps?.Length ?? 0), ("user_steps", userPostSyncSteps?.Count ?? 0)))
								{
									postSyncStopwatch.AddData(new
									{
										MachineName = System.Net.Dns.GetHostName(),
										DomainName = Environment.UserDomainName,
										ServerAndPort = perforce.Settings.ServerAndPort,
										ClientName = perforce.Settings.ClientName,
										UserName = perforce.Settings.UserName
									});

									logger.LogInformation("");
									logger.LogInformation("Executing post-sync steps...");

									Dictionary<string, string> postSyncVariables = ConfigUtils.GetWorkspaceVariables(
										project,
										Context.ChangeNumber,
										versionChangeNumber,
										null,
										Context.ProjectConfigFile,
										perforceSettings);
									if (loreTransfer != null && project.StreamName != null)
									{
										// Mirrored streams are concrete, so the stream is its own prefix (Perforce mode looks it up on demand)
										postSyncVariables["StreamPrefix"] = project.StreamName;
									}

									using (PostSyncExtension postSyncExtension = new PostSyncExtension(logger, Context, perforce, project))
									{
										// stepText is the full text passed to ExpandAsync so it can detect
										// which $(Var) references appear (some only materialize on demand).
										async Task<(bool ok, string? err)> ExecuteAsync(string stepText, string fileNameRaw, string argumentsRaw)
										{
											using PerfTraceScope traceStep = PerfTrace.Phase("post_sync_step", ("step", fileNameRaw));
											Dictionary<string, string> expanded = await postSyncExtension.ExpandAsync(stepText, postSyncVariables, cancellationToken);

											string toolFileName = Utility.ExpandVariables(fileNameRaw, expanded);
											string toolArguments = Utility.ExpandVariables(argumentsRaw, expanded);

											// Checked-in post-sync steps are written for Windows hosts (.bat wrappers around
											// Windows tooling). Off Windows there is nothing to run them with, so skip them
											// instead of failing the sync - the files themselves are already up to date.
											if (!OperatingSystem.IsWindows() && IsWindowsOnlyScript(toolFileName))
											{
												logger.LogWarning("post-sync> Skipping {FileName}: Windows-only post-sync step.", toolFileName);
												return (true, null);
											}

											logger.LogInformation("post-sync> Running {FileName} {Arguments}", toolFileName, toolArguments);

											if (!File.Exists(toolFileName))
											{
												return (false, $"Unable to find {toolFileName}. You may have an incomplete sync; try cleaning your workspace.");
											}

											int rc = await Utility.ExecuteProcessAsync(
												toolFileName,
												null,
												toolArguments,
												line => ProcessOutput(line, "post-sync> ", Progress, logger),
												cancellationToken);
											if (rc != 0)
											{
												return (false, $"Post-sync step terminated with exit code {rc}.");
											}
											return (true, null);
										}

										try
										{
											// Project Sync.Step entries are checked-in build steps (UBT, project
											// gen, etc.) that assume a clean tree; skip them when resolves are
											// pending. User steps below still run — they target on-disk side
											// effects of the file transfer that already happened.
											if (postSyncSteps != null && !hasUnresolvedFiles)
											{
												foreach (string postSyncStep in postSyncSteps.Select(x => x.Trim()))
												{
													ConfigObject obj = new ConfigObject(postSyncStep);
													(bool ok, string? err) = await ExecuteAsync(postSyncStep, obj.GetValue("FileName", ""), obj.GetValue("Arguments", ""));
													if (!ok)
													{
														return (WorkspaceUpdateResult.FailedToSync, err!);
													}
												}
											}

											if (hasUserSteps)
											{
												foreach (UserPostSyncStep userStep in userPostSyncSteps!)
												{
													// Set userPostSyncRan in finally so a partial-execution throw still
													// claims the step — otherwise the outer-finally cleanup re-runs it.
													try
													{
														string stepText = userStep.FileName + " " + userStep.Arguments;
														(bool ok, string? err) = await ExecuteAsync(stepText, userStep.FileName, userStep.Arguments);
														if (!ok)
														{
															return (WorkspaceUpdateResult.FailedToSync, err!);
														}
													}
													finally
													{
														userPostSyncRan = true;
													}
												}
											}
										}
										catch (Exception e)
										{
											logger.LogError(e, "Exception raised in post-sync scripts");
											return (WorkspaceUpdateResult.FailedToSync,
															$"Post-sync step terminated with exception {e.Message}.");
										}
									}

									string postSyncResult = hasUnresolvedFiles ? "FilesToResolve" : "Success";
									times.Add(new Tuple<string, TimeSpan>("Sync Post Sync Steps", postSyncStopwatch.Stop(postSyncResult)));
								}
							}
						}

						if (hasUnresolvedFiles)
						{
							// A sync that has nothing left to do after the transfer can be marked as finished once the files are resolved,
							// without syncing again (Lore mode has its own step after the transfer)
							const WorkspaceUpdateOptions StepsAfterTheTransfer = WorkspaceUpdateOptions.SyncArchives | WorkspaceUpdateOptions.ImportSnapshots | WorkspaceUpdateOptions.GenerateProjectFiles | WorkspaceUpdateOptions.Build;
							PendingSyncCompletion? completion = null;
							if (!hasProjectPostSyncSteps && loreTransfer == null && (Context.Options & StepsAfterTheTransfer) == 0)
							{
								completion = new PendingSyncCompletion(Context.ChangeNumber, versionChangeNumber, changeNumberBeforeUpdate, state.CurrentChangeNumber, Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange), project.StreamName);
							}
							state = stateMgr.Modify(x => x.PendingSyncCompletion = completion);
							return (WorkspaceUpdateResult.FilesToResolve, "Files need resolving.");
						}

						// A change synced on its own keeps its own mark in the build list, so it isn't added to the history. The change
						// the workspace was synced to before is, for a workspace synced before the history was kept.
						if (!Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange))
						{
							WorkspaceSyncHistory.Add(stateMgr.RootDir, [changeNumberBeforeUpdate, Context.ChangeNumber]);
						}

						// Update the current state
						state = stateMgr.Modify(x =>
						{
							x.PendingSyncCompletion = null;
							if (Context.Options.HasFlag(WorkspaceUpdateOptions.SyncSingleChange))
							{
								x.AdditionalChangeNumbers.Add(Context.ChangeNumber);
							}
							else
							{
								x.CurrentChangeNumber = Context.ChangeNumber;
								x.CurrentCodeChangeNumber = versionChangeNumber;
							}
						});

						// Update the timing info
						times.Add(new Tuple<string, TimeSpan>("Sync Total", syncTelemetryStopwatch.Stop("Success")));

						// Save the number of files synced (and, if cross-branch reuse is enabled, how many
						// were instead copied locally from another branch enlistment on this machine)
						// (p4x doesn't say how many files a sync changed)
						numFilesSynced = summary.NumFilesSynced = (loreTransfer != null) ? loreTransfer.Updated + loreTransfer.Deleted : (p4xTransfer != null) ? 0 : syncDepotPaths!.Count;
						numBytesSynced = summary.NumBytesSynced = (loreTransfer != null) ? loreTransfer.Bytes : (p4xTransfer != null) ? 0 : syncTree!.TotalSize;
						summary.SyncedByP4X = (p4xTransfer != null);
						summary.SyncCompleted = true;
						if (crossBranchSession != null)
						{
							numFilesReused = summary.NumFilesReused = crossBranchSession.ResolvedCount;
							numBytesReused = summary.NumBytesReused = crossBranchSession.ResolvedBytes;
							summary.NumFilesAdopted = crossBranchSession.AdoptedCount;
							summary.NumBytesAdopted = crossBranchSession.AdoptedBytes;
						}
						logger.LogInformation("");
					}
				}
				finally
				{
					if (!userPostSyncRan && !Context.SyncedFiles.IsEmpty)
					{
						try
						{
							await RunUserPostSyncCleanupAsync(perforce, project, perforceSettings, logger, cancellationToken);
						}
						catch (Exception ex)
						{
							// Don't rethrow from finally (CA2219) — would mask any in-flight
							// exception that triggered this finally. The original cancellationToken
							// still propagates naturally to anything else that observes it.
							logger.LogError(ex, "User post-sync cleanup failed");
						}
					}
				}
			}

			if (IsP4XOffline(project, perforce.Settings, out string? syncOfflineMessage))
			{
				return (WorkspaceUpdateResult.FailedToSync, syncOfflineMessage);
			}

			// Extract an archive from the depot path
			if (Context.Options.HasFlag(WorkspaceUpdateOptions.SyncArchives))
			{
				if (!project.IsUEFNProject || Context.Options.HasFlag(WorkspaceUpdateOptions.SyncBaseContent))
				{
					trackRecorder?.SetStep(SyncTrackSteps.PrecompiledBinaries);
					using (TelemetryStopwatch stopwatch = new TelemetryStopwatch("Workspace_SyncArchives", project.TelemetryProjectIdentifier))
					using (PerfTrace.Phase("archives"))
					{
						stopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName });

						// Create the directory for extracted archive manifests
						DirectoryReference manifestDirectoryName;
						if (project.LocalFileName.HasExtension(".uproject") || project.LocalFileName.HasExtension(".uefnproject"))
						{
							manifestDirectoryName = DirectoryReference.Combine(project.LocalFileName.Directory, "Saved", "UnrealGameSync");
						}
						else
						{
							manifestDirectoryName = DirectoryReference.Combine(project.LocalFileName.Directory, "Engine", "Saved", "UnrealGameSync");
						}
						DirectoryReference.CreateDirectory(manifestDirectoryName);

						// Sync and extract (or just remove) the given archives
						foreach ((string archiveType, IArchive? archive) in Context.ArchiveTypeToArchive)
						{
							// the archive type does not require cleaning we skip this
							bool removeOldBinaries = true;
							if (archive != null && archive.RemoveOldBinaries.HasValue)
							{
								removeOldBinaries = archive.RemoveOldBinaries.Value;
							}
							// Remove any existing binaries
							FileReference manifestFileName = FileReference.Combine(manifestDirectoryName, String.Format("{0}.zipmanifest", archiveType));
							if (removeOldBinaries && FileReference.Exists(manifestFileName))
							{
								bool isNotLastSyncedEditorArchive = archiveType != IArchiveChannel.EditorArchiveType || (archive != null && archive.Key != state.LastSyncEditorArchive);
								if (isNotLastSyncedEditorArchive)
								{
									logger.LogInformation("Removing {ArchiveType} binaries...", archiveType);
									Progress.Set(String.Format("Removing {0} binaries...", archiveType), 0.0f);
									Stopwatch removeTimer = Stopwatch.StartNew();
									int removedFiles;
									using (PerfTrace.Phase("archive_remove", ("type", archiveType)))
									{
										removedFiles = ArchiveUtils.RemoveExtractedFiles(project.LocalRootPath, manifestFileName, Progress, logger, $"Removing previous {archiveType} binaries...");
									}
									PrecompiledBinariesStats removedStats = GetBinariesStats(archiveType);
									removedStats.RemovedFiles = removedFiles;
									removedStats.RemoveTime = removeTimer.Elapsed;
									FileReference.Delete(manifestFileName);
									logger.LogInformation("");
								}
							}

							// If we have a new depot path, sync it down and extract it
							if (archive != null)
							{
								string archiveKey = archive.Key;
								if (archiveType != IArchiveChannel.EditorArchiveType || archiveKey != state.LastSyncEditorArchive)
								{
									logger.LogInformation("Syncing {ArchiveType} binaries...", archiveType);
									Progress.Set(String.Format("Syncing {0} binaries...", archiveType), 0.0f);
									bool downloaded;
									using (PerfTrace.Phase("archive_download", ("type", archiveType), ("key", archiveKey), ("impl", archive.GetType().Name)))
									{
										downloaded = await archive.DownloadAsync(perforce, project.LocalRootPath, manifestFileName, logger, Progress, CancellationToken.None);
									}
									if (!downloaded)
									{
										return (WorkspaceUpdateResult.FailedToSync, $"Couldn't read {archiveKey}");
									}
									if (archive is IArchiveDownloadStats downloadStats && downloadStats.DownloadedBytes > 0)
									{
										PrecompiledBinariesStats downloadedStats = GetBinariesStats(archiveType);
										downloadedStats.DownloadedBytes = downloadStats.DownloadedBytes;
										downloadedStats.DownloadTime = downloadStats.DownloadTime;
										downloadedStats.ExtractedFiles = downloadStats.ExtractedFiles;
										downloadedStats.ExtractedBytes = downloadStats.ExtractedBytes;
										downloadedStats.ExtractTime = downloadStats.ExtractTime;
									}
									// Update last synced editor archive
									if (archiveType == IArchiveChannel.EditorArchiveType)
									{
										state = stateMgr.Modify(x =>
										{
											x.LastSyncEditorArchive = archiveKey;
										});
									}
								}
								else
								{
									logger.LogInformation("Skipping {ArchiveType} binaries download, already downloaded", IArchiveChannel.EditorArchiveType);
								}
							}
						}

						// Update the state
						state = stateMgr.Modify(x =>
						{
							x.ExpandedArchiveTypes.Clear();
							x.ExpandedArchiveTypes.UnionWith(Context.ArchiveTypeToArchive.Where(x => x.Value != null).Select(x => x.Key));
						});

						// Add the finish time
						times.Add(new Tuple<string, TimeSpan>("Archive", stopwatch.Stop("Success")));
					}
				}
			}

			if (Context.Options.HasFlag(WorkspaceUpdateOptions.ImportSnapshots))
			{
				if (project.ProjectDir == null)
				{
					logger.LogWarning("Unable to determine project directory to use for snapshot import - snapshot import will be skipped");
				}
				else if (project.StreamName == null)
				{
					logger.LogWarning("Unable to determine stream to use for snapshot import - snapshot import will be skipped");
				}
				else
				{
					using (TelemetryStopwatch stopwatch = new TelemetryStopwatch("Workspace_ImportSnapshots", project.TelemetryProjectIdentifier))
					{
						stopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName });
						List<Task<int>> snapshotTasks = new List<Task<int>>();

						string hostPlatform;

						if (RuntimeInformation.IsOSPlatform(OSPlatform.Windows))
						{
							hostPlatform = "Win64";
						}
						else if (RuntimeInformation.IsOSPlatform(OSPlatform.OSX))
						{
							hostPlatform = "Mac";
						}
						else
						{
							hostPlatform = "Linux";
						}

						// If we're not syncing a precompiled editor archive, make sure ZenLaunch is built and up to date.
						// Slightly annoying that we can't just use Context.Options.HasFlag(WorkspaceUpdateOptions.SyncArchives) here,
						// as that flag gets set sometimes even if precompiled binaries are disabled, in order to indicate that some
						// old archives should be cleaned up.
						//
						// So instead, we just check if we have any editor archives that are requested to sync to a new version,
						// indicated by a non-null value in ArchiveTypeToArchive.
						if (!Context.ArchiveTypeToArchive.Any(x => x.Key == IArchiveChannel.EditorArchiveType && x.Value != null))
						{
							DirectoryReference batchFilesDir = DirectoryReference.Combine(project.EngineDir, "Build", "BatchFiles");
							FileReference runUbt = FileReference.Combine(batchFilesDir, $"RunUBT.{ShellScriptExt}");

							string ubtCommandLine = $"\"{runUbt}\" ZenLaunch {hostPlatform} development";
							logger.LogInformation("ubt> Building ZenLaunch with command line {CommandLine}", ubtCommandLine);
							await ExecuteShellCommandAsync(ubtCommandLine, line => ProcessOutput(line, "ubt> ", Progress, logger), cancellationToken);
						}

						FileReference zenLaunchExe = new FileReference(Path.Combine(project.EngineDir.FullName, "Binaries", hostPlatform, String.Format("ZenLaunch{0}", RuntimePlatform.ExeExtension)));
						string zenLaunchCommandline = $"\"{zenLaunchExe}\" \"{project.LocalFileName.FullName}\" -SponsorProcessID={Environment.ProcessId}";
						logger.LogInformation("zen> Running ZenLaunch with command line {CommandLine}", zenLaunchCommandline);
						await ExecuteShellCommandAsync(zenLaunchCommandline, line => ProcessOutput(line, "zen> ", Progress, logger), cancellationToken);

						Action<string, string> runApp = (string app, string cmdLine) =>
						{
							logger.LogInformation("zen> Running Zen command {App} {CommandLine}", app, cmdLine);
							snapshotTasks.Add(ExecuteShellCommandAsync(app + " " + cmdLine, line => ProcessOutput(line, "zen> ", Progress, logger), cancellationToken));
						};

						try
						{
							BuildIndex buildIndex = await UnrealCloudDDCBuildIndex.CreateBuildIndexAsync(Context.SnapshotHost, Context.SnapshotNamespace, (string app, string cmdLine) => runApp(app, cmdLine), true);
							DirectoryReference cookedPlatformDir = DirectoryReference.Combine(project.ProjectDir, "Saved", "Cooked", "{Platform}");

							foreach (SnapshotSettings snapshot in Context.Snapshots)
							{
								Build build = buildIndex.GetBuild(project.StreamName, project.LocalFileName.GetFileNameWithoutAnyExtensions(), snapshot.Platform, snapshot.Runtime, Context.ChangeNumber, true);
								if (build.GetChangelist() != Context.ChangeNumber)
								{
									logger.LogWarning("No exact match found for target changelist {}. Closest changelist found was {}. You may require an incremental cook for this snapshot to function properly.", Context.ChangeNumber, build.GetChangelist());
								}

								build.Import(project.LocalFileName, project.LocalRootPath, project.EngineDir, cookedPlatformDir, false, false);
							}

							await Task.WhenAll(snapshotTasks);

							times.Add(new Tuple<string, TimeSpan>("ImportSnapshots", stopwatch.Stop("Success")));
						}
						catch (BuildIndexException e)
						{
							logger.LogWarning("Failed to import snapshots: {}", e.Message);
						}
					}
				}
			}

			// Take the lock before doing anything else. Building and generating project files can only be done on one workspace at a time.
			using SemaphoreScope scope = new SemaphoreScope(_updateSemaphore);
			if (Context.Options.HasFlag(WorkspaceUpdateOptions.GenerateProjectFiles) || Context.Options.HasFlag(WorkspaceUpdateOptions.Build))
			{
				if (!scope.TryAcquire())
				{
					logger.LogInformation("Waiting for other workspaces to finish...");
					await scope.AcquireAsync(cancellationToken);
				}
			}

			if (IsP4XOffline(project, perforce.Settings, out string? buildOfflineMessage))
			{
				return (WorkspaceUpdateResult.FailedToSync, buildOfflineMessage);
			}

			// Generate project files in the workspace
			if (Context.Options.HasFlag(WorkspaceUpdateOptions.GenerateProjectFiles))
			{
				using (TelemetryStopwatch stopwatch = new TelemetryStopwatch("Workspace_GenerateProjectFiles", project.TelemetryProjectIdentifier))
				{
					Progress.Set("Generating project files...", 0.0f);

					stopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName });

					StringBuilder commandLine = new StringBuilder();
					commandLine.AppendFormat("\"{0}\"", FileReference.Combine(project.LocalRootPath, $"GenerateProjectFiles.{ShellScriptExt}"));
					if (!Context.Options.HasFlag(WorkspaceUpdateOptions.IncludeAllProjectsInSolution))
					{
						if (project.LocalFileName.HasExtension(".uproject"))
						{
							commandLine.AppendFormat(" -Project=\"{0}\"", project.LocalFileName);

							// Uproject specific solutions are only valid if a Source folder exists
							if (Context.Options.HasFlag(WorkspaceUpdateOptions.UprojectSpecificSolution) && DirectoryReference.Exists(DirectoryReference.Combine(project.LocalFileName.Directory, "Source")))
							{
								commandLine.Append(" -Game");
							}
						}
					}
					commandLine.Append(" -progress");
					logger.LogInformation("Generating project files...");
					logger.LogInformation("gpf> Running {Arguments}", commandLine);

					int generateProjectFilesResult;
					using (PerfTrace.Phase("gpf"))
					{
						generateProjectFilesResult = await ExecuteShellCommandAsync(commandLine.ToString(), line => ProcessOutput(line, "gpf> ", Progress, logger), cancellationToken);
					}
					if (generateProjectFilesResult != 0)
					{
						return (WorkspaceUpdateResult.FailedToCompile, $"Failed to generate project files (exit code {generateProjectFilesResult}).");
					}

					logger.LogInformation("");
					times.Add(new Tuple<string, TimeSpan>("Prj gen", stopwatch.Stop("Success")));
				}
			}

			// Build everything using MegaXGE
			if (Context.Options.HasFlag(WorkspaceUpdateOptions.Build))
			{
				Context.ProjectConfigFile ??= await ReadProjectConfigFile(perforce, project, Context.ServiceProvider.GetRequiredService<ILogger<WorkspaceUpdate>>());

				// Figure out the new editor target
				TargetReceipt defaultEditorReceipt = ConfigUtils.CreateDefaultEditorReceipt(project, Context.ProjectConfigFile, Context.EditorConfig);

				FileReference editorTargetFile = ConfigUtils.GetEditorTargetFile(project, Context.ProjectConfigFile);
				string editorTargetName = editorTargetFile.GetFileNameWithoutAnyExtensions();
				FileReference editorReceiptFile = ConfigUtils.GetReceiptFile(project, Context.ProjectConfigFile, editorTargetFile, Context.EditorConfig.ToString());

				// Get the build steps
				bool usingPrecompiledEditor = Context.ArchiveTypeToArchive.TryGetValue(IArchiveChannel.EditorArchiveType, out IArchive? archive) && archive != null;
				Dictionary<Guid, ConfigObject> buildStepObjects = ConfigUtils.GetDefaultBuildStepObjects(project, editorTargetName, Context.EditorConfig, Context.ProjectConfigFile, usingPrecompiledEditor);
				BuildStep.MergeBuildStepObjects(buildStepObjects, Context.ProjectConfigFile.GetValues("Build.Step", [], project.ProjectIdentifier).Select(x => new ConfigObject(x)));
				BuildStep.MergeBuildStepObjects(buildStepObjects, Context.UserBuildStepObjects);

				// Construct build steps from them
				List<BuildStep> buildSteps = buildStepObjects.Values.Select(x => new BuildStep(x)).OrderBy(x => (x.OrderIndex == -1) ? 10000 : x.OrderIndex).ToList();
				if (Context.CustomBuildSteps != null && Context.CustomBuildSteps.Count > 0)
				{
					buildSteps.RemoveAll(x => !Context.CustomBuildSteps.Contains(x.UniqueId));
				}
				else if (Context.Options.HasFlag(WorkspaceUpdateOptions.ScheduledBuild))
				{
					buildSteps.RemoveAll(x => !x.ScheduledSync);
				}
				else
				{
					buildSteps.RemoveAll(x => !x.NormalSync);
				}

				// Check if the last successful build was before a change that we need to force a clean for
				bool forceClean = false;
				if (state.LastBuiltChangeNumber != 0)
				{
					foreach (string cleanBuildChange in Context.ProjectConfigFile.GetValues("ForceClean.Changelist", Array.Empty<string>()))
					{
						int changeNumber;
						if (Int32.TryParse(cleanBuildChange, out changeNumber))
						{
							if ((state.LastBuiltChangeNumber >= changeNumber) != (state.CurrentChangeNumber >= changeNumber))
							{
								logger.LogInformation("Forcing clean build due to changelist {Change}.", changeNumber);
								logger.LogInformation("");
								forceClean = true;
								break;
							}
						}
					}
				}

				// Execute them all
				using (TelemetryStopwatch stopwatch = new TelemetryStopwatch("Workspace_Build", project.TelemetryProjectIdentifier))
				using (PerfTrace.Phase("build", ("steps", buildSteps.Count)))
				{
					Progress.Set("Starting build...", 0.0f);

					stopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName });

					// Execute all the steps
					float maxProgressFraction = 0.0f;
					foreach (BuildStep step in buildSteps)
					{
						maxProgressFraction += (float)step.EstimatedDuration / (float)Math.Max(buildSteps.Sum(x => x.EstimatedDuration), 1);

						Progress.Set(step.StatusText ?? "Executing build step");
						Progress.Push(maxProgressFraction);

						logger.LogInformation("{Status}", step.StatusText);

						DirectoryReference batchFilesDir = DirectoryReference.Combine(project.LocalRootPath, "Engine", "Build", "BatchFiles");
						if (RuntimeInformation.IsOSPlatform(OSPlatform.OSX))
						{
							batchFilesDir = DirectoryReference.Combine(batchFilesDir, "Mac");
						}
						else if (RuntimeInformation.IsOSPlatform(OSPlatform.Linux))
						{
							batchFilesDir = DirectoryReference.Combine(batchFilesDir, "Linux");
						}

						if (step.IsValid())
						{
							// Get the build variables for this step
							TargetReceipt? editorReceipt;
							if (!ConfigUtils.TryReadEditorReceipt(project, editorReceiptFile, out editorReceipt))
							{
								editorReceipt = defaultEditorReceipt;
							}
							Dictionary<string, string> variables = ConfigUtils.GetWorkspaceVariables(project, state.CurrentChangeNumber, state.CurrentCodeChangeNumber, editorReceipt, Context.ProjectConfigFile, perforceSettings, Context.AdditionalVariables);

							// Handle all the different types of steps
							switch (step.Type)
							{
								case BuildStepType.Compile:
									using (TelemetryStopwatch stepStopwatch = new TelemetryStopwatch("Workspace_Execute_Compile", project.TelemetryProjectIdentifier))
									{
										stepStopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName });
										stepStopwatch.AddData(new { Target = step.Target });

										FileReference buildBat = FileReference.Combine(batchFilesDir, $"Build.{ShellScriptExt}");

										string commandLine = $"\"{buildBat}\" {step.Target} {step.Platform} {step.Configuration} {Utility.ExpandVariables(step.Arguments ?? "", variables)} -NoHotReloadFromIDE";
										if (Context.Options.HasFlag(WorkspaceUpdateOptions.Clean) || forceClean)
										{
											logger.LogInformation("ubt> Running {Arguments}", commandLine + " -clean");
											await ExecuteShellCommandAsync(commandLine + " -clean", line => ProcessOutput(line, "ubt> ", Progress, logger), cancellationToken);
										}

										logger.LogInformation("ubt> Running {FileName} {Arguments}", buildBat, commandLine + " -progress");

										int resultFromBuild = await ExecuteShellCommandAsync(commandLine + " -progress", line => ProcessOutput(line, "ubt> ", Progress, logger), cancellationToken);
										if (resultFromBuild != 0)
										{
											stepStopwatch.Stop("Failed");

											WorkspaceUpdateResult result;
											if (await HasModifiedSourceFiles(perforce, project, cancellationToken) || Context.UserBuildStepObjects.Count > 0)
											{
												result = WorkspaceUpdateResult.FailedToCompile;
											}
											else
											{
												result = WorkspaceUpdateResult.FailedToCompileWithCleanWorkspace;
											}

											return (result, $"Failed to compile {step.Target}");
										}

										stepStopwatch.Stop("Success");
									}
									break;
								case BuildStepType.Cook:
									using (TelemetryStopwatch stepStopwatch = new TelemetryStopwatch("Workspace_Execute_Cook", project.TelemetryProjectIdentifier))
									{
										stepStopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName });
										stepStopwatch.AddData(new { Project = Path.GetFileNameWithoutExtension(step.FileName) });

										FileReference localRunUat = FileReference.Combine(batchFilesDir, $"RunUAT.{ShellScriptExt}");
										string arguments = String.Format("\"{0}\" -profile=\"{1}\"", localRunUat, FileReference.Combine(project.LocalRootPath, step.FileName ?? "unknown"));
										logger.LogInformation("uat> Running {FileName} {Argument}", localRunUat, arguments);

										int resultFromUat = await ExecuteShellCommandAsync(arguments, line => ProcessOutput(line, "uat> ", Progress, logger), cancellationToken);
										if (resultFromUat != 0)
										{
											stepStopwatch.Stop("Failed");
											return (WorkspaceUpdateResult.FailedToCompile, $"Cook failed. ({resultFromUat})");
										}

										stepStopwatch.Stop("Success");
									}
									break;
								case BuildStepType.Other:
									using (TelemetryStopwatch stepStopwatch = new TelemetryStopwatch("Workspace_Execute_Custom", project.TelemetryProjectIdentifier))
									{
										stepStopwatch.AddData(new { MachineName = System.Net.Dns.GetHostName(), DomainName = Environment.UserDomainName, ServerAndPort = perforce.Settings.ServerAndPort, ClientName = perforce.Settings.ClientName, UserName = perforce.Settings.UserName });
										stepStopwatch.AddData(new { FileName = Path.GetFileNameWithoutExtension(step.FileName) });

										FileReference toolFileName = FileReference.Combine(project.LocalRootPath, Utility.ExpandVariables(step.FileName ?? "unknown", variables));
										string toolWorkingDir = String.IsNullOrWhiteSpace(step.WorkingDir) ? toolFileName.Directory.FullName : Utility.ExpandVariables(step.WorkingDir, variables);
										string toolArguments = Utility.ExpandVariables(step.Arguments ?? "", variables);
										logger.LogInformation("tool> Running {Tool} {Arguments}", toolFileName, toolArguments);

										if (!FileReference.Exists(toolFileName))
										{
											logger.LogInformation("Unable to find {FileName}. You may have an incomplete sync; try cleaning your workspace.", toolFileName);
											stepStopwatch.Stop("Failed");
											return (WorkspaceUpdateResult.FailedToCompile, $"Unable to run {toolFileName}");
										}

										if (step.UseLogWindow)
										{
											int resultFromTool = await Utility.ExecuteProcessAsync(toolFileName.FullName, toolWorkingDir, toolArguments, line => ProcessOutput(line, "tool> ", Progress, logger), cancellationToken);
											if (resultFromTool != 0)
											{
												stepStopwatch.Stop("Failed");
												return (WorkspaceUpdateResult.FailedToCompile, $"Tool terminated with exit code {resultFromTool}.");
											}
										}
										else
										{
											ProcessStartInfo startInfo = new ProcessStartInfo(toolFileName.FullName, toolArguments);
											startInfo.WorkingDirectory = toolWorkingDir;
											using (Process.Start(startInfo))
											{
											}
										}

										stepStopwatch.Stop("Success");
									}
									break;
							}
						}

						logger.LogInformation("");
						Progress.Pop();
					}

					times.Add(new Tuple<string, TimeSpan>("Build", stopwatch.Stop("Success")));
				}

				// Update the last successful build change number
				if (Context.CustomBuildSteps == null || Context.CustomBuildSteps.Count == 0)
				{
					state = stateMgr.Modify(x => x.LastBuiltChangeNumber = state.CurrentChangeNumber);
				}
			}

			SummaryLine = WriteSummary(summary, logger, null);

			// Lore mode: what UGS wrote after the transfer (precompiled binaries, version files) isn't a change made outside UGS
			if (_loreSynced)
			{
				LoreDriftedFiles.SaveJournalPosition(project.DataFolder, LoreChangeJournal.GetPosition(project.LocalRootPath));
			}

			DateTime finishTime = DateTime.Now;
			logger.LogInformation("");
			logger.LogInformation("UPDATE SUCCEEDED ({FinishDate} {FinishTime})", finishTime.ToShortDateString(), finishTime.ToShortTimeString());

			traceUpdate.Set("result", "Success");
			traceUpdate.Set("files_synced", numFilesSynced);
			traceUpdate.Set("bytes_synced", numBytesSynced);
			PerfTrace.Flush();

			if (Context.LoreOpenFilesNeedingAttention.Count > 0)
			{
				logger.LogWarning("{NumFiles} open files need attention before you submit them (listed above).", Context.LoreOpenFilesNeedingAttention.Count);
			}
			return (WorkspaceUpdateResult.Success, "Update succeeded");
		}

		// Best-effort fallback runner used from ExecuteAsync's outer-finally when the
		// inline post-sync block never ran. Per-step failures log and continue; never
		// surfaces a new failure mode to the sync result.
		private async Task RunUserPostSyncCleanupAsync(IPerforceConnection perforce, ProjectInfo project, IPerforceSettings perforceSettings, ILogger logger, CancellationToken cancellationToken)
		{
			List<UserPostSyncStep>? userSteps = Context.Usersettings?.Global?.PostSyncSteps;
			if (userSteps == null || userSteps.Count == 0)
			{
				return;
			}

			logger.LogInformation("");
			logger.LogInformation("Running user post-sync (cleanup phase, {Count} files touched)...", Context.SyncedFiles.Count);

			// ProjectConfigFile may not be loaded if sync failed before reaching the inline
			// post-sync block; tolerate failure here — $(SyncedFileNames) does not need it.
			if (Context.ProjectConfigFile == null)
			{
				try
				{
					Context.ProjectConfigFile = LoreWorkspace.IsLoreMode(Context.UserWorkspaceSettings)
						? await LoreConfigFiles.ReadProjectConfigFileAsync(project, Context.UserWorkspaceSettings?.Lore ?? new LoreWorkspaceSettings(), Context.ServiceProvider.GetRequiredService<ILogger<WorkspaceUpdate>>(), cancellationToken)
						: await ConfigUtils.ReadProjectConfigFileAsync(perforce, project, Context.ServiceProvider.GetRequiredService<ILogger<WorkspaceUpdate>>(), cancellationToken);
				}
				catch (Exception ex)
				{
					logger.LogWarning(ex, "Could not load project config for post-sync variable expansion; proceeding with limited variable set");
				}
			}

			// versionChangeNumber unknown here; -1 matches the inline path's pre-header sentinel.
			Dictionary<string, string> postSyncVariables = ConfigUtils.GetWorkspaceVariables(
				project, Context.ChangeNumber, -1, null, Context.ProjectConfigFile, perforceSettings);
			if (LoreWorkspace.IsLoreMode(Context.UserWorkspaceSettings) && project.StreamName != null)
			{
				postSyncVariables["StreamPrefix"] = project.StreamName;
			}

			using PostSyncExtension postSyncExtension = new PostSyncExtension(logger, Context, perforce, project);
			foreach (UserPostSyncStep userStep in userSteps)
			{
				try
				{
					string stepText = userStep.FileName + " " + userStep.Arguments;
					Dictionary<string, string> expanded = await postSyncExtension.ExpandAsync(stepText, postSyncVariables, cancellationToken);
					string toolFileName = Utility.ExpandVariables(userStep.FileName, expanded);
					string toolArguments = Utility.ExpandVariables(userStep.Arguments, expanded);

					logger.LogInformation("post-sync> Running {FileName} {Arguments}", toolFileName, toolArguments);

					if (!File.Exists(toolFileName))
					{
						logger.LogError("Post-sync step skipped — {FileName} not found", toolFileName);
						continue;
					}

					int rc = await Utility.ExecuteProcessAsync(
						toolFileName, null, toolArguments,
						line => ProcessOutput(line, "post-sync> ", Progress, logger),
						cancellationToken);
					if (rc != 0)
					{
						logger.LogError("Post-sync step exited with code {Code}", rc);
					}
				}
				catch (OperationCanceledException)
				{
					throw;
				}
				catch (Exception ex)
				{
					logger.LogError(ex, "Post-sync step {FileName} failed", userStep.FileName);
				}
			}
		}

		static void ProcessOutput(string line, string prefix, ProgressValue progress, ILogger logger)
		{
			string? parsedLine = ProgressTextReader.ParseLine(line, progress);
			if (parsedLine != null)
			{
				logger.LogInformation("{Prefix}{Message}", prefix, parsedLine);
			}
		}

		static async Task<bool> IsLicenseeVersion(IPerforceConnection perforce, ProjectInfo project, CancellationToken cancellationToken)
		{
			string[] files =
			{
				project.ClientRootPath + "/Engine/Build/NotForLicensees/EpicInternal.txt",
				project.ClientRootPath + "/Engine/Restricted/NotForLicensees/Build/EpicInternal.txt"
			};

			List<FStatRecord> records = await perforce.FStatAsync(files, cancellationToken).ToListAsync(cancellationToken);
			return !records.Any(x => x.IsMapped);
		}

		/// <summary>
		/// The file filter a sync applies client-side to the records a preview sync returns:
		/// the combined sync filter lines, ignoring blanks and comment lines.
		/// </summary>
		public static FileFilter CreateSyncFileFilter(IEnumerable<string> syncFilter)
		{
			FileFilter filter = new FileFilter(FileFilterType.Include);
			filter.AddRules(syncFilter.Select(x => x.Trim()).Where(x => x.Length > 0 && !x.StartsWith(";", StringComparison.Ordinal) && !x.StartsWith("#", StringComparison.Ordinal)));
			return filter;
		}

		/// <summary>
		/// The files a sync transfers: the user sync filter minus Build.version, which the sync rewrites locally, and minus shader sources on a content-only sync.
		/// </summary>
		/// <summary>
		/// The version files a sync writes itself after the transfer, which the client view of a p4x workspace leaves out: Build.version
		/// always, as CreateTransferFilter leaves it out, and the version header and object version files unless the project uses
		/// fast modular versioning V2 or is a UEFN project that doesn't sync its base content, as "Update the version files" does
		/// </summary>
		/// <param name="project">The project</param>
		/// <param name="options">The options of the update</param>
		/// <param name="projectConfigFile">The config of the project</param>
		/// <returns>The version files, relative to the root of the workspace</returns>
		public static List<string> GetP4XVersionFiles(ProjectInfo project, WorkspaceUpdateOptions options, ConfigFile projectConfigFile)
		{
			List<string> versionFiles = [BuildVersionFileName];
			bool writesVersionFiles = !project.ClientFileName.EndsWith(".uefnproject", StringComparison.OrdinalIgnoreCase) || options.HasFlag(WorkspaceUpdateOptions.SyncBaseContent);
			if (writesVersionFiles && !projectConfigFile.GetValue("Options.UseFastModularVersioningV2", false))
			{
				versionFiles.Add(VersionHeaderFileName);
				versionFiles.Add(ObjectVersionFileName);
			}
			return versionFiles;
		}

		public static FileFilter CreateTransferFilter(FileFilter userFilter, WorkspaceUpdateOptions options)
		{
			FileFilter filter = new FileFilter(userFilter);
			filter.Exclude(BuildVersionFileName);
			if (options.HasFlag(WorkspaceUpdateOptions.ContentOnly))
			{
				filter.Exclude("*.usf");
				filter.Exclude("*.ush");
			}
			return filter;
		}

		/// <summary>
		/// Whether a preview-sync record adds to the download: the transfer filter keeps its path and it is not a deletion.
		/// </summary>
		public static bool CountsTowardDownload(string relativePath, bool deleted, FileFilter filter)
		{
			return !deleted && filter.Matches(relativePath);
		}

		/// <summary>
		/// Estimates the transfer a sync to changeNumber would perform:
		/// a preview sync over the sync paths, counted through the same transfer filter as the sync stage (CreateTransferFilter).
		/// This is the most expensive server call the sync itself makes, so it is only run on request.
		/// onProgress reports the records enumerated so far, roughly every thousand, from the Perforce client's calling thread.
		/// </summary>
		public static async Task<(int Files, long Bytes)> EstimateDownloadAsync(IPerforceSettings perforceSettings, ProjectInfo project, IReadOnlyList<string> syncPaths, IReadOnlyList<string> syncFilter, WorkspaceUpdateOptions options, int changeNumber, Action<int>? onProgress, ILogger logger, CancellationToken cancellationToken)
		{
			using IPerforceConnection perforce = await PerforceConnection.CreateAsync(new PerforceSettings(perforceSettings) { EnableHangMonitor = false }, logger);
			FileFilter filter = CreateTransferFilter(CreateSyncFileFilter(syncFilter), options);
			int files = 0;
			long bytes = 0;
			int records = 0;
			foreach (string syncPath in syncPaths)
			{
				await foreach (PerforceResponse<SyncRecord> response in perforce.TrySyncAsync(SyncOptions.PreviewOnly, -1, 0, -1, -1, -1, -1, $"{syncPath}@{changeNumber}", cancellationToken))
				{
					if (!response.Succeeded)
					{
						throw new PerforceException($"Preview sync failed for {syncPath}: {response}");
					}
					if (response.Info != null)
					{
						continue;
					}
					SyncRecord record = response.Data;
					string relativePath;
					try
					{
						relativePath = PerforceUtils.GetClientRelativePath(project.LocalRootPath, new FileReference(record.Path.ToString()));
					}
					catch (PathTooLongException)
					{
						continue;
					}
					if (CountsTowardDownload(relativePath, record.Action == SyncAction.Deleted, filter))
					{
						files++;
						bytes += record.FileSize;
					}
					if ((++records & 1023) == 0)
					{
						onProgress?.Invoke(records);
					}
				}
			}
			logger.LogInformation("Download estimate at CL {Change}: {Files} files, {Bytes} after the sync filter ({Records} records enumerated).", changeNumber, files, StringUtils.FormatBytesString(bytes, 1), records);
			return (files, bytes);
		}

		/// <summary>
		/// Whether a sync must enumerate the workspace to remove files the filter now excludes:
		/// the filter differs from the one the last completed reconcile stored,
		/// or a re-apply was requested and the previous reconcile never completed (hash INVALID, or never stored).
		/// A requested re-apply with an unchanged, completed filter has nothing to remove
		/// and skips the enumeration (a p4 have plus a preview sync over the whole workspace).
		/// </summary>
		public static bool ShouldReconcileSyncFilter(string? storedFilterHash, string nextFilterHash, bool refilterRequested)
		{
			bool filterChanged = nextFilterHash != storedFilterHash;
			bool lastReconcileIncomplete = String.IsNullOrEmpty(storedFilterHash) || storedFilterHash == "INVALID";
			return filterChanged || (refilterRequested && lastReconcileIncomplete);
		}

		/// <summary>
		/// The sync filter hash stored in workspace state (CurrentSyncFilterHash) after each sync.
		/// Callers comparing a live filter against the stored hash must use this function so both sides share one format.
		/// </summary>
		public static string ComputeSyncFilterHash(IReadOnlyList<string> relativeSyncPaths, IReadOnlyList<string> syncFilter)
		{
#pragma warning disable CA5350 // Do Not Use Weak Cryptographic Algorithms
			using (SHA1 sha = SHA1.Create())
			{
				StringBuilder combinedFilter = new StringBuilder();
				foreach (string relativeSyncPath in relativeSyncPaths)
				{
					combinedFilter.AppendFormat("{0}\n", relativeSyncPath);
				}
				if (syncFilter.Count > 0)
				{
					combinedFilter.Append("--FROM--\n");
					combinedFilter.Append(String.Join("\n", syncFilter));
				}
				return StringUtils.FormatHexString(sha.ComputeHash(Encoding.UTF8.GetBytes(combinedFilter.ToString())));
			}
#pragma warning restore CA5350 // Do Not Use Weak Cryptographic Algorithms
		}

		public static List<string> GetSyncPaths(ProjectInfo project, WorkspaceUpdateOptions options, string[] syncFilter, ISet<string> additionalPathsToSync, ISet<string> baseContentPaths)
		{
			List<string> syncPaths = GetRelativeSyncPaths(project, options, syncFilter, additionalPathsToSync, baseContentPaths);
			return syncPaths.Select(x => project.ClientRootPath + x).ToList();
		}

		/// <summary>
		/// The path of a folder of the workspace relative to its root, in the form of a sync path: "/Samples/Games/Lyra",
		/// or "" for the root itself. Slicing FullName by the length of the root drops the leading separator when the root
		/// is a drive root ("P:\", whose FullName keeps its trailing separator, unlike "D:\P4\Main"), which made
		/// "EngineTest/..." and then "//client" + "EngineTest/..." (an invalid path) out of a workspace mounted on a drive.
		/// </summary>
		internal static string GetRelativeProjectPath(DirectoryReference rootDir, DirectoryInfo projectDir)
		{
			string relativePath = Path.GetRelativePath(rootDir.FullName, projectDir.FullName);
			return (relativePath == ".") ? "" : "/" + relativePath.Replace('\\', '/');
		}

		/// <summary>
		/// Whether a sync path from GetRelativeProjectPath is in the /Templates folder, whose projects are synced all together.
		/// The whole folder name must match: "/TemplatesExtra/Game" is a project of its own.
		/// </summary>
		internal static bool IsInTemplatesFolder(string relativeProjectPath)
		{
			return relativeProjectPath.Equals("/Templates", StringComparison.OrdinalIgnoreCase)
				|| relativeProjectPath.StartsWith("/Templates/", StringComparison.OrdinalIgnoreCase);
		}

#pragma warning disable IDE0060 // Remove unused parameter
		public static List<string> GetRelativeSyncPaths(ProjectInfo project, WorkspaceUpdateOptions options, IReadOnlyList<string>? syncFilter, ISet<string> additionalPathsToSync, ISet<string> baseContentPaths)
#pragma warning restore IDE0060 // Remove unused parameter
		{
			bool syncAllProjects = (options & WorkspaceUpdateOptions.SyncAllProjects) != 0;
			bool bSyncLocalProjects = (options & WorkspaceUpdateOptions.SyncLocalProjects) != 0;

			List<string> syncPaths = new List<string>();

			// Check the client path is formatted correctly
			if (!project.ClientFileName.StartsWith(project.ClientRootPath + "/", StringComparison.OrdinalIgnoreCase))
			{
				throw new Exception(String.Format("Expected '{0}' to start with '{1}'", project.ClientFileName, project.ClientRootPath));
			}

			// Add the default project paths
			int lastSlashIdx = project.ClientFileName.LastIndexOf('/');
			if (syncAllProjects ||
				(!project.ClientFileName.EndsWith(".uproject", StringComparison.OrdinalIgnoreCase) &&
				!project.IsUEFNProject)
				|| lastSlashIdx <= project.ClientRootPath.Length)
			{
				syncPaths.Add("/...");
			}
			// For UEFN projects we do not have any hardcoded sync paths
			else if (!project.IsUEFNProject)
			{
				syncPaths.Add("/*");
				syncPaths.Add("/Engine/...");
				if (project.IsEnterpriseProject)
				{
					syncPaths.Add("/Enterprise/...");
				}
				syncPaths.Add(project.ClientFileName.Substring(project.ClientRootPath.Length, lastSlashIdx - project.ClientRootPath.Length) + "/...");

				if (bSyncLocalProjects)
				{
					DirectoryInfo rootDir = project.LocalRootPath.ToDirectoryInfo();
					// We don't use EnumerateFiles because we don't want to visit subdirectories of projects, or other directories which we know cannot contain
					// projects but may be still around in the workspace (Intermediate, Content etc.).
					Queue<DirectoryInfo> traversalQueue = new Queue<DirectoryInfo>();
					traversalQueue.Enqueue(rootDir);
					bool bAddedTemplatesDir = false;
					while (traversalQueue.Count > 0)
					{
						DirectoryInfo currentDir = traversalQueue.Dequeue();
						bool bIsProjectDir = false;
						foreach (FileInfo file in currentDir.GetFiles())
						{
							if (file.Name.EndsWith(".uproject", System.StringComparison.OrdinalIgnoreCase))
							{
								bIsProjectDir = true;
								string relativeProjectPath = GetRelativeProjectPath(project.LocalRootPath, currentDir);

								if (IsInTemplatesFolder(relativeProjectPath))
								{
									// Special handling for /Templates: this directory contains lots of projects and we don't want to add 40 or so individual
									// template directories to the sync filter. If at least one template is present, sync all of them.
									if (!bAddedTemplatesDir)
									{
										syncPaths.Add("/Templates/...");
										bAddedTemplatesDir = true;
									}
								}
								else
								{
									syncPaths.Add(relativeProjectPath + "/...");
								}
								break;
							}
						}
						if (bIsProjectDir)
						{
							// Projects cannot have sub-projects.
							continue;
						}
						foreach (DirectoryInfo subDir in currentDir.GetDirectories())
						{
							if (subDir.Name != "Engine" && subDir.Name != "Intermediate" && subDir.Name != "Saved" && subDir.Name != "Content" && subDir.Name != "Plugins")
							{
								traversalQueue.Enqueue(subDir);
							}
						}
					}
				}
			}
			else if(project.IsUEFNProject && options.HasFlag(WorkspaceUpdateOptions.SyncBaseContent))
			{
				syncPaths.AddRange(baseContentPaths);
			}

			// Apply the sync filter to that list. We only want inclusive rules in the output list, but we can manually apply exclusions to previous entries.
			if (syncFilter != null)
			{
				foreach (string syncPath in syncFilter)
				{
					applySyncPath(syncPaths, syncPath);
				}
			}

			// Sort the remaining paths by length, and remove any paths which are included twice
			syncPaths = syncPaths.OrderBy(x => x.Length).ToList();
			for (int idx = 0; idx < syncPaths.Count; idx++)
			{
				string syncPath = syncPaths[idx];
				if (syncPath.EndsWith("...", StringComparison.Ordinal))
				{
					string syncPathPrefix = syncPath.Substring(0, syncPath.Length - 3);
					for (int otherIdx = syncPaths.Count - 1; otherIdx > idx; otherIdx--)
					{
						if (syncPaths[otherIdx].StartsWith(syncPathPrefix, StringComparison.Ordinal))
						{
							syncPaths.RemoveAt(otherIdx);
						}
					}
				}
			}

			return syncPaths;
		}

		/// <summary>
		/// Returns the workspace relative path of a file under the workspace root, or null when the file is outside it.
		/// Equivalent to FileReference.MakeRelativeTo but does not handle .. within the path, simplifying the code.
		/// </summary>
		public static string? GetWorkspaceRelativePath(DirectoryReference localRootPath, FileReference fileName)
		{
			if (!fileName.IsUnderDirectory(localRootPath))
			{
				return null;
			}

			string fullPath = fileName.FullName;

			int offset = localRootPath.FullName.Length;
			if (offset < fullPath.Length && fullPath[offset] == Path.DirectorySeparatorChar)
			{
				offset++;
			}

			return (offset >= fullPath.Length) ? "." : fullPath.Substring(offset);
		}

		public static bool MatchFilter(ProjectInfo project, FileReference fileName, FileFilter filter)
		{
			bool match = true;

			string? relativePath = GetWorkspaceRelativePath(project.LocalRootPath, fileName);
			if (relativePath != null && !filter.Matches(relativePath))
			{
				match = false;
			}
			return match;
		}

		class SyncState
		{
			public int TotalDepotPaths;
			public HashSet<string> RemainingDepotPaths;
			public Queue<List<string>> SyncCommandLists;
			public string StatusMessage;
			public WorkspaceUpdateResult Result = WorkspaceUpdateResult.Success;
			// Server variables (a limit map) sent with every sync command, or null
			public IReadOnlyList<KeyValuePair<string, string>>? ServerVariables;

			public SyncState(HashSet<string> remainingDepotPaths, Queue<List<string>> syncCommandLists)
			{
				TotalDepotPaths = remainingDepotPaths.Count;
				RemainingDepotPaths = remainingDepotPaths;
				SyncCommandLists = syncCommandLists;
				StatusMessage = "Succeeded.";
			}
		}

		static void applySyncPath(List<string> syncPaths, string syncPath)
		{
			string trimSyncPath = syncPath.Trim();
			if (trimSyncPath.StartsWith("/", StringComparison.Ordinal))
			{
				syncPaths.Add(trimSyncPath);
			}
			else if (trimSyncPath.StartsWith("-/", StringComparison.Ordinal) && trimSyncPath.EndsWith("...", StringComparison.Ordinal))
			{
				syncPaths.RemoveAll(x => x.StartsWith(trimSyncPath.Substring(1, trimSyncPath.Length - 4), StringComparison.Ordinal));
			}
		}

		static Task<(WorkspaceUpdateResult, string)> SyncFileRevisions(IPerforceConnection perforce, string prefix, WorkspaceUpdateContext context, List<string> syncCommands, HashSet<string> remainingDepotPaths, SyncActionCounts? syncActions, ProgressValue progress, ILogger logger, CancellationToken cancellationToken, IReadOnlyList<KeyValuePair<string, string>>? serverVariables = null)
		{
			Queue<List<string>> syncCommandLists = new Queue<List<string>>();
			foreach (IReadOnlyList<string> batch in syncCommands.Batch(2000))
			{
				syncCommandLists.Enqueue(batch.ToList());
			}
			return SyncFileRevisions(perforce, prefix, context, syncCommandLists, remainingDepotPaths, syncActions, progress, logger, cancellationToken, serverVariables);
		}

		// syncActions counts what the sync reported doing to each file, for the summary; it is null for syncs the summary reports separately
		static async Task<(WorkspaceUpdateResult, string)> SyncFileRevisions(IPerforceConnection perforce, string prefix, WorkspaceUpdateContext context, Queue<List<string>> syncCommandLists, HashSet<string> remainingDepotPaths, SyncActionCounts? syncActions, ProgressValue progress, ILogger logger, CancellationToken cancellationToken, IReadOnlyList<KeyValuePair<string, string>>? serverVariables = null)
		{
			// Figure out the number of additional background threads we want to run with. We can run worker on the current thread.
			int numThreads = context.PerforceSyncOptions?.NumThreads ?? PerforceSyncOptions.DefaultNumThreads;
			int numExtraThreads = Math.Max(Math.Min(syncCommandLists.Count, numThreads) - 1, 0);
			PerfTrace.Write("transfer_threads", ("prefix", prefix), ("threads", numExtraThreads + 1), ("batches", syncCommandLists.Count));

			List<IPerforceConnection> childConnections = new List<IPerforceConnection>();
			List<Task> childTasks = new List<Task>(numExtraThreads);
			StreamWriter? syncRecordsWriter = null;
			object syncRecordsLock = new object();
			try
			{
				// Create the state object shared by all the worker threads
				SyncState state = new SyncState(remainingDepotPaths, syncCommandLists) { ServerVariables = serverVariables };

				// Wrapper writer around the log class to prevent multiple threads writing to it at once
				ILogger logWrapper = logger;

				// Initialize Sync Progress
				UpdateSyncState(prefix, state, progress);

				// Append mode: a single WorkspaceUpdate can call SyncFileRevisions multiple
				// times (filter-removal pass + main forward sync); keep both phases in the
				// same StartTime-keyed file.
				if (context.Usersettings?.Global?.LogSyncRecords == true)
				{
					try
					{
						DirectoryReference? rootDir = context.UserWorkspaceSettings?.RootDir;
						if (rootDir != null)
						{
							DirectoryReference logDir = DirectoryReference.Combine(rootDir, ".ugs");
							DirectoryReference.CreateDirectory(logDir);
							// PID suffix: two concurrent WorkspaceUpdates starting the same second
							// would otherwise share a file with no boundary marker.
							string timestamp = context.StartTime.ToString("yyyyMMdd-HHmmss-fff");
							int pid = Environment.ProcessId;
							FileReference logFile = FileReference.Combine(logDir, $"sync-records-{timestamp}-p{pid}.log");
							bool newFile = !FileReference.Exists(logFile);
							// pendingWriter local until headers commit so a write failure can dispose
							// the handle (CA2000) without leaving the outer writer half-initialised.
							StreamWriter pendingWriter = new StreamWriter(logFile.FullName, append: true) { AutoFlush = true };
							try
							{
								if (newFile)
								{
									await pendingWriter.WriteLineAsync($"# UGS sync record audit");
									await pendingWriter.WriteLineAsync($"# StartTime (UTC): {context.StartTime:o}");
									await pendingWriter.WriteLineAsync($"# ChangeNumber: {context.ChangeNumber}");
									await pendingWriter.WriteLineAsync($"# Client: {context.UserWorkspaceSettings?.ClientName}");
									await pendingWriter.WriteLineAsync($"# RootDir: {rootDir.FullName}");
									await pendingWriter.WriteLineAsync($"# Columns: action\trev\tfileSize\tdepotFile\tclientPath");
								}
								await pendingWriter.WriteLineAsync($"# Phase: {prefix} (started {DateTime.UtcNow:o})");
								syncRecordsWriter = pendingWriter;
								pendingWriter = null!;
							}
							finally
							{
								if (pendingWriter != null)
								{
									await pendingWriter.DisposeAsync();
								}
							}
						}
					}
					catch (Exception ex)
					{
						logger.LogWarning(ex, "Failed to open sync records debug log; continuing without per-record audit");
						if (syncRecordsWriter != null)
						{
							await syncRecordsWriter.DisposeAsync();
							syncRecordsWriter = null;
						}
					}
				}

				Action<SyncRecord, ILogger> syncOutput = (record, localLog) =>
				{
					if (!record.Path.IsEmpty)
					{
						syncActions?.Add(record);
					}
					if ((record.Action == SyncAction.Added || record.Action == SyncAction.Updated || record.Action == SyncAction.Deleted) && !record.Path.IsEmpty)
					{
						context.SyncedFiles.Add(record.Path.ToString());
					}
					// Worker threads call this concurrently; guard the writer with a lock.
					// Swallow any audit-log failure — the sync itself must not fail on it.
					if (syncRecordsWriter != null)
					{
						try
						{
							lock (syncRecordsLock)
							{
								syncRecordsWriter.WriteLine($"{record.Action}\t{record.Revision}\t{record.FileSize}\t{record.DepotFile}\t{record.Path}");
							}
						}
						catch { }
					}
					UpdateSyncState(prefix, record, state, progress, localLog);
				};

				// Create all the child threads
				for (int threadIdx = 0; threadIdx < numExtraThreads; threadIdx++)
				{
					int threadNumber = threadIdx + 2;

					// Create connection
					IPerforceConnection childConnection = await PerforceConnection.CreateAsync(perforce.Settings, perforce.Logger);
					childConnections.Add(childConnection);

					Task childTask = Task.Run(() => StaticSyncWorker(threadNumber, childConnection, context, state, syncOutput, logWrapper, cancellationToken), cancellationToken);
					childTasks.Add(childTask);
				}

				// Run one worker on the current thread
				await StaticSyncWorker(1, perforce, context, state, syncOutput, logWrapper, cancellationToken);

				// Allow the tasks to throw
				foreach (Task childTask in childTasks)
				{
					await childTask;
				}

				// Return the result that was set on the state object
				return (state.Result, state.StatusMessage);
			}
			finally
			{
				foreach (Task childTask in childTasks)
				{
					await childTask.ContinueWith(_ => { }, TaskScheduler.Default); // Swallow exceptions until we've disposed the connections
				}

				foreach (IPerforceConnection childConnection in childConnections)
				{
					childConnection.Dispose();
				}

				if (syncRecordsWriter != null)
				{
					try
					{
						await syncRecordsWriter.WriteLineAsync($"# EndTime (UTC): {DateTime.UtcNow:o}");
						await syncRecordsWriter.DisposeAsync();
					}
					catch { }
				}
			}
		}

		static void UpdateSyncState(string prefix, SyncState state, ProgressValue progress)
		{
			lock (state)
			{
				string message = String.Format("{0} ({1:n0}/{2:n0})", prefix, state.TotalDepotPaths - state.RemainingDepotPaths.Count, state.TotalDepotPaths);
				float fraction = Math.Min((float)(state.TotalDepotPaths - state.RemainingDepotPaths.Count) / (float)state.TotalDepotPaths, 1.0f);
				progress.Set(message, fraction);
			}
		}

		static void UpdateSyncState(string prefix, SyncRecord record, SyncState state, ProgressValue progress, ILogger logger)
		{
			lock (state)
			{
				state.RemainingDepotPaths.Remove(record.DepotFile.ToString());

				string message = String.Format("{0} ({1:n0}/{2:n0})", prefix, state.TotalDepotPaths - state.RemainingDepotPaths.Count, state.TotalDepotPaths);
				float fraction = Math.Min((float)(state.TotalDepotPaths - state.RemainingDepotPaths.Count) / (float)state.TotalDepotPaths, 1.0f);
				progress.Set(message, fraction);

				// EpicGames.Perforce parses "replaced" (a stream switch) as Unknown; in this path that is the only action it doesn't know, so it
				// is logged under Perforce's own word, which front ends such as UnrealGameSyncUi already count
				string action = (record.Action == SyncAction.Unknown) ? "Replaced" : record.Action.ToString();
				logger.LogInformation("p4>   {Action} {Path}", action, record.Path);
			}
		}

		static async Task StaticSyncWorker(int threadNumber, IPerforceConnection perforce, WorkspaceUpdateContext context, SyncState state, Action<SyncRecord, ILogger> syncOutput, ILogger globalLog, CancellationToken cancellationToken)
		{
			PrefixedTextWriter threadLog = new PrefixedTextWriter(String.Format("{0}:", threadNumber), globalLog);
			for (; ; )
			{
				// Remove the next batch that needs to be synced
				List<string> syncCommands;
				lock (state)
				{
					if (state.Result == WorkspaceUpdateResult.Success && state.SyncCommandLists.Count > 0)
					{
						syncCommands = state.SyncCommandLists.Dequeue();
					}
					else
					{
						break;
					}
				}

				WorkspaceUpdateResult result = WorkspaceUpdateResult.FailedToSync;
				string statusMessage = "";

				int maxRetries = context.PerforceSyncOptions?.NumSyncErrorRetries ?? PerforceSyncOptions.DefaultNumSyncErrorRetries;
				int retryDelay = context.PerforceSyncOptions?.SyncErrorRetryDelay ?? PerforceSyncOptions.DefaultSyncErrorRetryDelay;

				// Per-batch accounting for the perf trace: files and bytes the server actually sent, and the time spent in the per-record
				// callback (progress, logging and the shared lock) as opposed to the Perforce command itself.
				double batchStartMs = PerfTrace.NowMs;
				long batchRecords = 0;
				long batchBytes = 0;
				long batchCallbackTicks = 0;
				Action<SyncRecord> batchOutput = record => syncOutput(record, threadLog);
				if (PerfTrace.IsEnabled)
				{
					batchOutput = record =>
					{
						long callbackStart = Stopwatch.GetTimestamp();
						batchRecords++;
						if (record.Action != SyncAction.Deleted)
						{
							batchBytes += record.FileSize;
						}
						syncOutput(record, threadLog);
						batchCallbackTicks += Stopwatch.GetTimestamp() - callbackStart;
					};
				}

				int attemptCount = 0;
				for (int attempt = 0; ; attempt++)
				{
					// Sync the files
					string? errorMessage;
					attemptCount++;
					(result, statusMessage, errorMessage) = await StaticSyncFileRevisions(perforce, context, syncCommands, state.ServerVariables, batchOutput, cancellationToken);
					if (result != WorkspaceUpdateResult.FailedToSync || attempt >= maxRetries)
					{
						break;
					}

					threadLog.LogWarning("Sync error ({Message}); waiting ({RetryDelay}ms) and retrying... ({Count}/{MaxCount})", errorMessage ?? "unknown", retryDelay, attempt + 1, maxRetries);

					if (retryDelay > 0)
					{
						await Task.Delay(retryDelay, cancellationToken);
					}
				}

				if (PerfTrace.IsEnabled)
				{
					PerfTrace.Write("batch",
						("thread", threadNumber),
						("ncmds", syncCommands.Count),
						("cmd0", syncCommands.Count > 0 ? syncCommands[0] : null),
						("start", Math.Round(batchStartMs, 3)),
						("ms", Math.Round(PerfTrace.NowMs - batchStartMs, 3)),
						("records", batchRecords),
						("bytes", batchBytes),
						("cb_ms", Math.Round(batchCallbackTicks * 1000.0 / Stopwatch.Frequency, 3)),
						("attempts", attemptCount),
						("result", result.ToString()));
				}

				// If it failed, try to set it on the state if nothing else has failed first
				if (result != WorkspaceUpdateResult.Success)
				{
					lock (state)
					{
						if (state.Result == WorkspaceUpdateResult.Success)
						{
							state.Result = result;
							state.StatusMessage = statusMessage;
						}
					}
					break;
				}
			}
		}

		static async Task<(WorkspaceUpdateResult, string, string?)> StaticSyncFileRevisions(IPerforceConnection perforce, WorkspaceUpdateContext context, List<string> syncCommands, IReadOnlyList<KeyValuePair<string, string>>? serverVariables, Action<SyncRecord> syncOutput, CancellationToken cancellationToken)
		{
			// The commands may contain directory wildcards that are only correct with the limit map the preview used
			IPerforceServerVariables? variableConnection = perforce as IPerforceServerVariables;
			if (serverVariables != null && variableConnection == null)
			{
				return (WorkspaceUpdateResult.FailedToSync, "This Perforce connection can't send the limit map the sync needs.", "no server variable support");
			}

			// Sync them all. Explicitly disable parallel syncing here to avoid shelling out to p4.exe.
			List<PerforceResponse<SyncRecord>> responses;
			using (serverVariables != null ? variableConnection!.SetServerVariables(serverVariables) : null)
			{
				responses = await perforce.TrySyncAsync(SyncOptions.None, -1, 0, -1, -1, -1, -1, syncCommands, cancellationToken).ToListAsync(cancellationToken);
			}

			List<string> tamperedFiles = new List<string>();
			foreach (PerforceResponse<SyncRecord> response in responses)
			{
				const string noClobberPrefix = "Can't clobber writable file ";
				if (response.Info != null)
				{
					continue;
				}
				else if (response.Succeeded)
				{
					syncOutput(response.Data);
				}
				else if (response.Error != null && response.Error.Generic == PerforceGenericCode.Client && response.Error.Data.StartsWith(noClobberPrefix, StringComparison.OrdinalIgnoreCase))
				{
					tamperedFiles.Add(response.Error.Data.Substring(noClobberPrefix.Length).Trim());
				}
				else
				{
					return (WorkspaceUpdateResult.FailedToSync, $"Aborted sync due to error ({response}). If you are on an unreliable connection, you may wish to increase the number of retries from Options > Application Settings... > Advanced.", response.ToString());
				}
			}

			// If any files need to be clobbered, defer to the main thread to figure out which ones
			if (tamperedFiles.Count > 0)
			{
				if ((context.Options & WorkspaceUpdateOptions.Clobber) == 0)
				{
					int numNewFilesToClobber = 0;
					foreach (string tamperedFile in tamperedFiles)
					{
						if (context.ClobberFiles.TryAdd(tamperedFile, true))
						{
							if (tamperedFile.EndsWith(LocalObjectVersionFileName, StringComparison.OrdinalIgnoreCase) || tamperedFile.EndsWith(LocalVersionHeaderFileName, StringComparison.OrdinalIgnoreCase))
							{
								// Hack for UseFastModularVersioningV2; we don't need to update these files any more.
								continue;
							}
							numNewFilesToClobber++;
						}
					}
					if (numNewFilesToClobber > 0)
					{
						return (WorkspaceUpdateResult.FilesToClobber, $"Cancelled sync after checking files to clobber ({numNewFilesToClobber} new files).", null);
					}
				}
				// One command for all of them, at the revision this batch syncs to (see GetClobberSyncSpec)
				string? revisionSuffix = GetCommonRevisionSuffix(syncCommands);
				List<string> clobberSpecs = tamperedFiles.Where(x => (context.Options & WorkspaceUpdateOptions.Clobber) != 0 || context.ClobberFiles[x]).Select(x => GetClobberSyncSpec(x, revisionSuffix)).ToList();
				if (clobberSpecs.Count > 0)
				{
					// Each file is tracked as its response arrives, so the files the command synced are tracked even when it fails partway, and
					// an error is reported once it has ended. An informational response counts as succeeded but carries no record.
					PerforceResponse<SyncRecord>? clobberError = null;
					await foreach (PerforceResponse<SyncRecord> response in perforce.TrySyncAsync(SyncOptions.Force, -1, 0, -1, -1, -1, -1, clobberSpecs, cancellationToken))
					{
						if (response.Info != null)
						{
							continue;
						}
						if (response.Succeeded)
						{
							syncOutput(response.Data);
						}
						else
						{
							clobberError ??= response;
						}
					}
					if (clobberError != null)
					{
						return (WorkspaceUpdateResult.FailedToSync, $"Couldn't sync files to clobber ({clobberError}).", clobberError.ToString());
					}
				}
			}

			// All succeeded
			return (WorkspaceUpdateResult.Success, "Succeeded.", null);
		}

		/// <summary>
		/// Builds the file spec for force-syncing a file that the server refused to clobber.
		/// The path comes from the text of the server's "Can't clobber writable file" error, which is a raw local path. It has to be
		/// escaped before it goes back to the server, or a name such as "icon_128x128@2x.png" gets parsed as a revision specifier.
		/// The file is synced at the revision the batch was syncing to (see <see cref="GetCommonRevisionSuffix"/>), not at head.
		/// </summary>
		internal static string GetClobberSyncSpec(string tamperedFile, string? revisionSuffix)
		{
			return PerforceUtils.EscapePath(tamperedFile) + (revisionSuffix ?? String.Empty);
		}

		/// <summary>
		/// Returns the revision suffix ("@123", "#0") shared by every command in a batch, or null if there isn't a single one.
		/// Commands hold escaped paths, so the last '@' or '#' in each one starts its revision specifier.
		/// </summary>
		internal static string? GetCommonRevisionSuffix(IReadOnlyList<string> syncCommands)
		{
			string? suffix = null;
			foreach (string syncCommand in syncCommands)
			{
				int idx = syncCommand.LastIndexOfAny(new[] { '@', '#' });
				if (idx < 0)
				{
					return null;
				}

				string commandSuffix = syncCommand.Substring(idx);
				if (suffix == null)
				{
					suffix = commandSuffix;
				}
				else if (!String.Equals(suffix, commandSuffix, StringComparison.Ordinal))
				{
					return null;
				}
			}
			return suffix;
		}

		public static async Task<ConfigFile> ReadProjectConfigFile(IPerforceConnection perforce, ProjectInfo projectInfo, ILogger logger)
		{
			// Find the valid config file paths
			DirectoryInfo engineDir = DirectoryReference.Combine(projectInfo.LocalRootPath, "Engine").ToDirectoryInfo();
			List<FileInfo> localConfigFiles = Utility.GetLocalConfigPaths(engineDir, projectInfo.LocalFileName.ToFileInfo());

			// Read them in
			ConfigFile projectConfig = new ConfigFile();
			foreach (FileInfo localConfigFile in localConfigFiles)
			{
				try
				{
					string[] lines = await File.ReadAllLinesAsync(localConfigFile.FullName);
					projectConfig.Parse(lines, projectInfo.ProjectIdentifier);

					logger.LogDebug("Read config file from {FileName}", localConfigFile.FullName);
				}
				catch (Exception ex)
				{
					logger.LogWarning(ex, "Failed to read config file from {FileName}", localConfigFile.FullName);
				}
			}

			await ConfigUtils.ExecuteConfigInjectionScriptsAsync(
				perforce, 
				projectInfo.BranchPath,
				projectInfo.ClientFileName,
				projectInfo.ProjectIdentifier, 
				projectInfo.CacheFolder, 
				projectConfig,
				localConfigFiles.Select(l => new KeyValuePair<FileReference, DateTime>(new FileReference(l.FullName), l.LastWriteTimeUtc)).ToList(),
				logger);

			return projectConfig;
		}

		public static async Task<IReadOnlyList<string>?> ReadProjectStreamFilter(IPerforceConnection perforce, ConfigFile projectConfigFile, CancellationToken cancellationToken)
		{
			string? streamListDepotPath = projectConfigFile.GetValue("Options.QuickSelectStreamList", null);
			if (streamListDepotPath == null)
			{
				return null;
			}

			PerforceResponse<PrintRecord<string[]>> response = await perforce.TryPrintLinesAsync(streamListDepotPath, cancellationToken);
			if (!response.Succeeded)
			{
				return null;
			}

			return response.Data.Contents?.Select(x => x.Trim()).Where(x => x.Length > 0).ToList().AsReadOnly();
		}

		/// <summary>
		/// Writes the end-of-update summary. After a failure, failedAfter is the time until the failure, failureReason says what failed if known,
		/// and only the steps that finished are shown.
		/// </summary>
		/// <returns>The summary's last line (see <see cref="SummaryLine"/>), or null if it has none</returns>
		static string? WriteSummary(SummaryData d, ILogger logger, TimeSpan? failedAfter, string? failureReason = null)
		{
			// Write out all the timing information. "Sync Total" (syncTelemetryStopwatch) spans the
			// entire sync block and already includes each of the "Sync ..." sub-phase entries below,
			// plus sync work that isn't individually instrumented (config/stream filter reads, version
			// file updates, unresolved-file finding/resolve, etc.) -- summing "Sync Total" alongside
			// its own sub-phases would double-count just the sub-phases. Excluding "Sync Total"
			// entirely instead (as an earlier version of this code did) fixed that double-count but
			// silently dropped the unmeasured work along with it, under-reporting the real total. Only
			// the specific sub-phase entries are excluded here; "Sync Total" itself, and every phase
			// that runs outside the sync block entirely (Archive, ImportSnapshots, Prj gen, Build), are
			// all counted.
			HashSet<string> syncSubPhaseNames = new HashSet<string>
			{
				"Sync Filters Changed",
				"Sync Filtering Files",
				"Sync Files Transfer",
				"Sync Finding Last Code Change",
				"Sync Post Sync Steps",
			};
			long totalSeconds = d.Times.Where(x => !syncSubPhaseNames.Contains(x.Item1)).Sum(x => (long)(x.Item2.TotalMilliseconds / 1000));
			if (failedAfter != null)
			{
				logger.LogInformation("Update failed after {Time}. The steps that finished:", FormatTime((long)failedAfter.Value.TotalSeconds).Trim());
			}
			else
			{
				logger.LogInformation("Update took {Time}", FormatTime(totalSeconds).Trim());
			}
			
			// One block per phase, in the order the progress showed them, then one line for each step that has no breakdown. Phases that did
			// not run are left out.
			TimeSpan StepTime(string name) => d.Times.Where(x => x.Item1 == name).Aggregate(TimeSpan.Zero, (total, x) => total + x.Item2);
			bool StepRan(string name) => d.Times.Any(x => x.Item1 == name);
			string Time(TimeSpan time) => FormatTime((long)time.TotalSeconds);
			// Each step is a header with its time, then rows of a time (or blank), a short label and the figures, so runs can be compared by eye
			string Size(long bytes) => StringUtils.FormatBytesString(bytes);
			string Rate(long bytes, TimeSpan time) => (time.TotalSeconds >= 1) ? $"  {StringUtils.FormatBytesString((long)(bytes / time.TotalSeconds))}/s" : String.Empty;
			string Files(long count) => (count == 1) ? "1 file" : $"{count:N0} files";
			void Header(string title, TimeSpan time)
			{
				// "-- Title (1m 31s) -----", so each step's total stands apart from the times of its parts
				string head = $"-- {title} ({Time(time).Trim()}) ";
				logger.LogInformation("{Header}", head + new string('-', Math.Max(4, 72 - head.Length)));
			}
			void Row(TimeSpan? time, string label, string text) => logger.LogInformation("{Time}  {Label,-18} {Text}", (time != null) ? Time(time.Value) : new string(' ', 8), label, text);
			
			// Data sizes come from the server's performance output, when it was asked for. It reports them in whole megabytes.
			IReadOnlyList<(string Step, int Commands, long SentToClientMb, long FileDataSentMb, double ServerSeconds, double CpuSeconds, double SendSeconds)> serverTotals = d.Track?.Totals() ?? [];
			long previewBytes = serverTotals.Where(x => x.Step == SyncTrackSteps.WorkingOut).Sum(x => x.SentToClientMb) * 1024 * 1024;
			long transferBytes = serverTotals.Where(x => x.Step == SyncTrackSteps.Syncing).Sum(x => x.SentToClientMb) * 1024 * 1024;

			// Files whose content the server actually sent during the transfer, or -1 without server stats
			List<SyncTrackEntry> transferEntries = (d.Track?.Entries ?? []).Where(x => x.Step == SyncTrackSteps.Syncing).ToList();
			long serverFilesSent = (transferEntries.Count > 0) ? transferEntries.Sum(x => x.FilesSent) : -1;
			
			if (d.FilterChange != null && d.FilterChange.Total > TimeSpan.Zero)
			{
				TimeSpan removing = d.FilterChange.Total - d.FilterChange.Listing - d.FilterChange.Matching;
				Header("Checking workspace against changed filters", d.FilterChange.Total);
				if (d.FilterChange.ListingCached)
				{
					Row(null, "workspace", $"{Files(d.FilterChange.WorkspaceFiles)} (listed before the earlier prompt)");
				}
				else
				{
					Row(d.FilterChange.Listing, "listing", Files(d.FilterChange.WorkspaceFiles));
				}
				Row(d.FilterChange.Matching, "matching", "against the sync filters");
				Row((removing > TimeSpan.Zero) ? removing : TimeSpan.Zero, "removing", $"{Files(d.FilterChange.RemovedFiles)} now excluded");
			}
			
			// Perforce does not know about the local filters, so its list includes every file the filters exclude
			if (d.Preview.Records > 0)
			{
				Header(d.UsedFastSync ? "Working out what to sync with Fast Sync" : "Working out what to sync", StepTime("Sync Filtering Files"));
				Row(d.Preview.ServerPreparing, "server listing", Files(d.Preview.Records));
				Row(d.Preview.Receiving, "receiving", (previewBytes > 0) ? $"{Size(previewBytes)}{Rate(previewBytes, d.Preview.Receiving)}" : "file list");
				Row(d.Preview.LocalFiltering, "filtering", $"{d.Preview.ExcludedFiles:N0} excluded -> {Files(d.Preview.IncludedFiles)} to sync ({Size(d.Preview.IncludedBytes)})");
				LimitMapPlan? limitMap = d.Preview.LimitMap;
				if (limitMap != null && limitMap.Mode != LimitMapMode.Off)
				{
					// Whether the server left out the excluded files before sending, and if not, why
					int leftLocal = limitMap.Translation?.Skipped.Count ?? 0;
					Row(null, "server filter", (limitMap.NotUsedReason == null) ? $"{limitMap.Variables.Count:N0} entries sent ({leftLocal:N0} rules left to local filtering)" : $"not used: {limitMap.NotUsedReason}");
				}
			}
			
			// Reused and kept files are shown even when they are all the sync did
			if (d.NumFilesSynced > 0 || d.NumFilesReused > 0)
			{
				TimeSpan transferTime = StepTime("Sync Files Transfer");
				Header("Syncing files", transferTime);
				bool showNetwork = transferBytes >= 100L * 1024 * 1024;

				// After a stream switch most files are "replaced": same local path, new depot path. Perforce sends content only where it differs,
				// so the server's count of files sent, less the added and updated files, is how many replaced files were downloaded. The size of
				// those isn't known, so no disk figure is shown rather than one that leaves them out.
				SyncActionCounts? actions = d.SyncActions;
				bool replacedFiles = actions != null && actions.Replaced > 0;
				if (actions == null || (actions.Downloaded == 0 && actions.Deleted == 0 && actions.Replaced == 0))
				{
					// No sync records were seen
					if (d.NumFilesSynced > 0)
					{
						Row(null, "files", Files(d.NumFilesSynced));
					}
				}
				else if (replacedFiles && serverFilesSent < 0)
				{
					// Without server stats, replaced files can't be split into downloaded and unchanged
					Row(null, "added or updated", Files(actions.Downloaded));
					Row(null, "replaced", $"{Files(actions.Replaced)} (content sent only where it changed)");
				}
				else
				{
					int replacedSent = replacedFiles ? (int)Math.Clamp(serverFilesSent - actions.Downloaded, 0, actions.Replaced) : 0;
					Row(null, "downloaded", Files(actions.Downloaded + replacedSent));
					if (actions.Replaced - replacedSent > 0)
					{
						Row(null, "unchanged", Files(actions.Replaced - replacedSent));
					}
				}
				if (actions != null && actions.Deleted > 0)
				{
					Row(null, "deleted", Files(actions.Deleted));
				}
				if (d.NumFilesReused - d.NumFilesAdopted > 0)
				{
					Row(null, "reused", $"{Files(d.NumFilesReused - d.NumFilesAdopted)}  {Size(d.NumBytesReused - d.NumBytesAdopted)} (copied from other local branches)");
				}
				if (d.NumFilesAdopted > 0)
				{
					Row(null, "kept", $"{Files(d.NumFilesAdopted)}  {Size(d.NumBytesAdopted)} (already held the right bytes)");
				}
				if (showNetwork)
				{
					Row(null, "network", $"{Size(transferBytes)}{Rate(transferBytes, transferTime)}");
				}
				if (!replacedFiles && d.NumFilesSynced > 0)
				{
					// Files are usually sent compressed, so more can land on disk than came over the network. After a stream switch the size of the
					// replaced files that were downloaded isn't known, so no disk figure is shown rather than one that leaves them out. Nor is
					// one shown when Perforce synced nothing: the rows above give what reused and kept files wrote.
					Row(null, "disk", $"{Size(d.NumBytesSynced)} written{Rate(d.NumBytesSynced, transferTime)}");
				}
			}
			
			foreach (PrecompiledBinariesStats binaries in d.Binaries)
			{
				Header($"Precompiled binaries: {binaries.Type}", binaries.RemoveTime + binaries.DownloadTime + binaries.ExtractTime);
				if (binaries.RemovedFiles != null)
				{
					Row(binaries.RemoveTime, "removing", Files(binaries.RemovedFiles.Value));
				}
				if (binaries.DownloadedBytes > 0)
				{
					Row(binaries.DownloadTime, "downloading", $"{Size(binaries.DownloadedBytes)}{Rate(binaries.DownloadedBytes, binaries.DownloadTime)}");
					Row(binaries.ExtractTime, "unpacking", $"{Files(binaries.ExtractedFiles)}  {Size(binaries.ExtractedBytes)}{Rate(binaries.ExtractedBytes, binaries.ExtractTime)}");
				}
			}
			if (d.Binaries.Count == 0 && StepTime("Archive") >= TimeSpan.FromSeconds(1))
			{
				// Binaries from a source that does not report its figures
				Header("Precompiled binaries", StepTime("Archive"));
			}
			
			foreach ((string step, string title) in new[] { ("Sync Post Sync Steps", "Post-sync tools"), ("ImportSnapshots", "Importing snapshots"), ("Prj gen", "Generating project files"), ("Build", "Building") })
			{
				if (StepRan(step))
				{
					Header(title, StepTime(step));
				}
			}
			
			string? summaryLine = FormatSummaryLine(d, failedAfter, TimeSpan.FromSeconds(totalSeconds), transferBytes, serverFilesSent, failureReason);
			if (summaryLine != null)
			{
				logger.LogInformation("");
				logger.LogInformation("{SummaryLine}", summaryLine);
			}

			// Detail for support, in the log file only. Commands that took under 0.1s and sent nothing are counted rather than listed.
			int quietCommands = 0;
			foreach (SyncTrackEntry entry in d.Track?.Entries ?? [])
			{
				double lapseSeconds = entry.Lapse?.TotalSeconds ?? 0;
				if (lapseSeconds < 0.1 && entry.SentToClientMb == 0 && entry.FilesSent == 0)
				{
					quietCommands++;
					continue;
				}

				// 'print -o' and similar don't count their files in the server's totals, so a zero count is left out rather than shown next to the data sent
				string files = (entry.FilesSent > 0) ? $" | {entry.FilesSent:N0} {(entry.FilesSent == 1 ? "file" : "files")} ({entry.FileDataSentMb:N0} MB of file data)" : String.Empty;
				logger.LogDebug("Perforce performance: {Step} | {Command} | {Lapse:N1}s on the server ({Cpu:N1}s CPU, {Send:N1}s waiting to send) | {Sent:N0} MB sent{Files}", entry.Step, entry.Command, lapseSeconds, entry.CpuSeconds, entry.SendSeconds, entry.SentToClientMb, files);
			}
			if (quietCommands > 0)
			{
				logger.LogDebug("Perforce performance: {Count} more {Commands} took under 0.1s and sent nothing", quietCommands, quietCommands == 1 ? "command" : "commands");
			}
			if (serverFilesSent >= 0)
			{
				logger.LogDebug("Perforce performance: {Step} total | {Files:N0} files to sync | sync reported {Downloaded:N0} added or updated, {Replaced:N0} replaced, {Deleted:N0} deleted | server sent {Sent:N0} files ({Data:N0} MB of file data) in {Commands:N0} commands", SyncTrackSteps.Syncing, d.NumFilesSynced, d.SyncActions?.Downloaded ?? 0, d.SyncActions?.Replaced ?? 0, d.SyncActions?.Deleted ?? 0, serverFilesSent, transferEntries.Sum(x => x.FileDataSentMb), transferEntries.Count);
			}

			return summaryLine;
		}

		/// <summary>
		/// The summary's last line: what the update did, in one line that can be read or shared on its own. Synced files keep the form
		/// "N files synced (...)", with no parentheses inside the brackets, which earlier versions of UnrealGameSyncUi match to show it.
		/// </summary>
		/// <param name="d">The summary data</param>
		/// <param name="failedAfter">Time until the failure, or null if the update succeeded</param>
		/// <param name="total">Time the whole update took</param>
		/// <param name="transferBytes">Data the server sent while syncing files, or zero without server stats</param>
		/// <param name="serverFilesSent">Files whose content the server sent while syncing, or -1 without server stats</param>
		/// <param name="failureReason">What failed, for a failed update; only its first line is used</param>
		internal static string? FormatSummaryLine(SummaryData d, TimeSpan? failedAfter, TimeSpan total, long transferBytes, long serverFilesSent, string? failureReason = null)
		{
			if (failedAfter != null)
			{
				// The reason goes in the last line because front ends such as UnrealGameSyncUi show only that line
				string failedLine = $"Update failed after {FormatTime((long)failedAfter.Value.TotalSeconds).Trim()}";
				string? reason = failureReason?.Split('\n')[0].Trim().TrimEnd('.');
				return String.IsNullOrEmpty(reason) ? $"{failedLine}." : $"{failedLine}: {reason}.";
			}

			string took = FormatTime((long)total.TotalSeconds).Trim();
			if (d.NumFilesSynced == 0 && d.NumFilesReused == 0)
			{
				if (!d.SyncCompleted)
				{
					// An update that didn't sync (building only, say) has nothing to report here
					return null;
				}
				if (d.SyncedByP4X)
				{
					// p4x doesn't say how many files a sync changed, so the count of zero doesn't mean the workspace was up to date
					return $"Synced to changelist {d.ChangeNumber} with p4x in {took}.";
				}
				return d.Binaries.Any(x => x.DownloadedBytes > 0)
					? $"No files to sync at changelist {d.ChangeNumber}; precompiled binaries updated in {took}."
					: $"Already up to date at changelist {d.ChangeNumber}.";
			}

			List<string> parts = new List<string>();
			SyncActionCounts? actions = d.SyncActions;
			int replaced = actions?.Replaced ?? 0;

			// Data size of what was downloaded: what came over the network when the server reported enough of it to be worth showing, otherwise
			// the files' size on the server. After a stream switch that size would include files that were already present, so it is left out.
			long? downloadedBytes = (transferBytes >= 100L * 1024 * 1024 || (replaced > 0 && transferBytes > 0)) ? transferBytes : (replaced == 0) ? d.NumBytesSynced : null;
			string size = (downloadedBytes != null) ? $", {StringUtils.FormatBytesString(downloadedBytes.Value)}" : String.Empty;

			if (actions == null || (actions.Downloaded == 0 && actions.Deleted == 0 && replaced == 0))
			{
				// No sync records were seen, so say no more than the original line did
				parts.Add(StringUtils.FormatBytesString(d.NumBytesSynced));
			}
			else if (replaced > 0 && serverFilesSent < 0)
			{
				// Without server stats, replaced files can't be split into downloaded and unchanged
				parts.Add($"{actions.Downloaded:N0} added or updated, {replaced:N0} replaced");
			}
			else
			{
				int replacedSent = (replaced > 0) ? (int)Math.Clamp(serverFilesSent - actions.Downloaded, 0, replaced) : 0;
				int downloaded = actions.Downloaded + replacedSent;
				if (downloaded > 0)
				{
					parts.Add($"{downloaded:N0} downloaded{size}");
				}
				if (replaced - replacedSent > 0)
				{
					parts.Add($"{replaced - replacedSent:N0} unchanged");
				}
			}
			if (d.NumFilesReused - d.NumFilesAdopted > 0)
			{
				parts.Add($"{d.NumFilesReused - d.NumFilesAdopted:N0} copied from other local branches");
			}
			if (d.NumFilesAdopted > 0)
			{
				parts.Add($"{d.NumFilesAdopted:N0} already up to date on disk");
			}
			if (actions != null && actions.Deleted > 0)
			{
				parts.Add($"{actions.Deleted:N0} deleted");
			}

			return $"{d.NumFilesSynced + d.NumFilesReused:N0} files synced ({String.Join("; ", parts)}) in {took}.";
		}

		static string FormatTime(long seconds)
		{
			if (seconds >= 60)
			{
				return String.Format("{0,3}m {1:00}s", seconds / 60, seconds % 60);
			}
			else
			{
				return String.Format("     {0,2}s", seconds);
			}
		}

		static async Task<bool> HasModifiedSourceFiles(IPerforceConnection perforce, ProjectInfo project, CancellationToken cancellationToken)
		{
			List<OpenedRecord> openFiles = await perforce.OpenedAsync(OpenedOptions.None, project.ClientRootPath + "/...", cancellationToken).ToListAsync(cancellationToken);
			if (openFiles.Any(x => x.DepotFile.Contains("/Source/", StringComparison.OrdinalIgnoreCase)))
			{
				return true;
			}
			return false;
		}

		static async Task<List<FStatRecord>> FindUnresolvedFiles(IPerforceConnection perforce, IEnumerable<string> syncPaths, CancellationToken cancellationToken)
		{
			List<FStatRecord> unresolvedFiles = new List<FStatRecord>();
			foreach (string syncPath in syncPaths)
			{
				List<FStatRecord> records = await perforce.FStatAsync(FStatOptions.OnlyUnresolved, syncPath, cancellationToken).ToListAsync(cancellationToken);
				unresolvedFiles.AddRange(records);
			}
			return unresolvedFiles;
		}

		static async Task<IPerforceConnection> CreateConnectionAsync(bool lazy, PerforceSettings settings, ILogger logger)
		{
			if (lazy)
			{
				return new LazyPerforceConnection(settings, logger);
			}
			return await PerforceConnection.CreateAsync(settings, logger);
		}

		static async Task<bool> UpdateVersionFile(IPerforceConnection perforce, string clientPath, int changeNumber, Func<string, string> update, ILogger logger, CancellationToken cancellationToken)
		{
			List<PerforceResponse<FStatRecord>> records = await perforce.TryFStatAsync(FStatOptions.None, clientPath, cancellationToken).ToListAsync(cancellationToken);
			if (!records.Succeeded())
			{
				logger.LogInformation("Failed to query records for {ClientPath}", clientPath);
				return false;
			}
			if (records.Count > 1)
			{
				// Attempt to remove any existing file which is synced
				await perforce.SyncAsync(SyncOptions.Force, -1, $"{clientPath}#0", cancellationToken).ToListAsync(cancellationToken);

				// Try to get the mapped files again
				records = await perforce.TryFStatAsync(FStatOptions.None, clientPath, cancellationToken).ToListAsync(cancellationToken);
				if (!records.Succeeded())
				{
					logger.LogInformation("Failed to query records for {ClientPath}", clientPath);
					return false;
				}
			}
			if (records.Count == 0)
			{
				logger.LogInformation("Ignoring {ClientPath}; not found on server.", clientPath);
				return true;
			}

			FStatRecord record = records[0].Data;
			string? localPath = record.ClientFile; // Actually a filesystem path
			if (localPath == null)
			{
				logger.LogInformation("Version file is not mapped to workspace ({ClientFile})", clientPath);
				return false;
			}
			string? depotPath = record.DepotFile;
			if (depotPath == null)
			{
				logger.LogInformation("Version file does not exist in depot ({ClientFile})", clientPath);
				return false;
			}

			PerforceResponse<PrintRecord<string[]>> response = await perforce.TryPrintLinesAsync($"{depotPath}@{changeNumber}", cancellationToken);
			if (!response.Succeeded)
			{
				logger.LogInformation("Couldn't get default contents of {DepotPath}", depotPath);
				return false;
			}

			string[]? contents = response.Data.Contents;
			if (contents == null)
			{
				logger.LogInformation("No data returned for {DepotPath}", depotPath);
				return false;
			}

			string text = String.Join("\n", contents);
			text = update(text);
			return await WriteVersionFile(perforce, localPath, depotPath, text, logger, cancellationToken);
		}

		static string UpdateVersionStrings(string text, Dictionary<string, string> versionStrings)
		{
			using StringWriter writer = new StringWriter();
			foreach (string line in text.Split('\n'))
			{
				string newLine = line;
				foreach (KeyValuePair<string, string> versionString in versionStrings)
				{
					if (UpdateVersionLine(ref newLine, versionString.Key, versionString.Value))
					{
						break;
					}
				}
				writer.WriteLine(newLine);
			}
			return writer.ToString();
		}

		static string UpdateBuildVersion(string text, int changelist, int codeChangelist, string branchOrStreamName, bool isLicenseeVersion)
		{
			Dictionary<string, object> obj = JsonSerializer.Deserialize<Dictionary<string, object>>(text, Utility.DefaultJsonSerializerOptions)!;

			int prevCompatibleChangelist = 0;
			if (obj.TryGetValue("CompatibleChangelist", out object? prevCompatibleChangelistObj))
			{
				if (!Int32.TryParse(prevCompatibleChangelistObj?.ToString(), out prevCompatibleChangelist))
				{
					prevCompatibleChangelist = 0;
				}
			}

			int prevIsLicenseeVersion = 0;
			if (obj.TryGetValue("IsLicenseeVersion", out object? prevIsLicenseeVersionObj))
			{
				if (!Int32.TryParse(prevIsLicenseeVersionObj?.ToString(), out prevIsLicenseeVersion))
				{
					prevIsLicenseeVersion = 0;
				}
			}

			obj["Changelist"] = changelist;
			if (prevCompatibleChangelist == 0 || (prevIsLicenseeVersion != 0) != isLicenseeVersion)
			{
				// Don't overwrite the compatible changelist if we're in a hotfix release
				obj["CompatibleChangelist"] = codeChangelist;
			}
			obj["BranchName"] = branchOrStreamName.Replace('/', '+');
			obj["IsPromotedBuild"] = 0;
			obj["IsLicenseeVersion"] = isLicenseeVersion ? 1 : 0;

			return JsonSerializer.Serialize(obj, new JsonSerializerOptions
			{
				WriteIndented = true,
				// do not escape +
				Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping
			});
		}

		static async Task<bool> WriteVersionFile(IPerforceConnection perforce, string localPath, string depotPath, string newText, ILogger logger, CancellationToken cancellationToken)
		{
			try
			{
				if (File.Exists(localPath) && await File.ReadAllTextAsync(localPath, cancellationToken) == newText)
				{
					logger.LogInformation("Ignored {FileName}; contents haven't changed", localPath);
				}
				else
				{
					Directory.CreateDirectory(Path.GetDirectoryName(localPath)!);
					Utility.ForceDeleteFile(localPath);
					if (depotPath != null)
					{
						await perforce.SyncAsync(depotPath + "#0", cancellationToken).ToListAsync(cancellationToken);
					}
					await File.WriteAllTextAsync(localPath, newText, cancellationToken);
					logger.LogInformation("Written {FileName}", localPath);
				}
				return true;
			}
			catch (Exception ex)
			{
				logger.LogError(ex, "Failed to write to {FileName}.", localPath);
				return false;
			}
		}

		static bool UpdateVersionLine(ref string line, string prefix, string suffix)
		{
			int lineIdx = 0;
			int prefixIdx = 0;
			for (; ; )
			{
				string? prefixToken = ReadToken(prefix, ref prefixIdx);
				if (prefixToken == null)
				{
					break;
				}

				string? lineToken = ReadToken(line, ref lineIdx);
				if (lineToken == null || lineToken != prefixToken)
				{
					return false;
				}
			}
			line = line.Substring(0, lineIdx) + suffix;
			return true;
		}

		static string? ReadToken(string line, ref int lineIdx)
		{
			for (; ; lineIdx++)
			{
				if (lineIdx == line.Length)
				{
					return null;
				}
				else if (!Char.IsWhiteSpace(line[lineIdx]))
				{
					break;
				}
			}

			int startIdx = lineIdx++;
			if (Char.IsLetterOrDigit(line[startIdx]) || line[startIdx] == '_')
			{
				while (lineIdx < line.Length && (Char.IsLetterOrDigit(line[lineIdx]) || line[lineIdx] == '_'))
				{
					lineIdx++;
				}
			}

			return line.Substring(startIdx, lineIdx - startIdx);
		}

		/// <summary>
		/// The progress for display, with the time since the update started. Worked out when it is read, so a display that redraws
		/// often shows the time counting up even while nothing else changes.
		/// </summary>
		public Tuple<string, float> CurrentProgress
		{
			get
			{
				Tuple<string, float> current = Progress.Current;
				return _elapsedTimer.IsRunning ? Tuple.Create($"{current.Item1} ({FormatElapsed(Elapsed)})", current.Item2) : current;
			}
		}
	}
}
