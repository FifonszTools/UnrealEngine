// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json.Serialization;
using System.Threading;
using System.Threading.Tasks;
using EpicGames.Core;
using Microsoft.Extensions.Logging;

namespace UnrealGameSync.Lore
{
	/// <summary>
	/// Files a Lore-mode sync left as they were because the user chose not to overwrite their local edits, with the changelist their
	/// edits are based on. Perforce mode leaves such files at their old have revision, which is how Perforce knows their base; in Lore
	/// mode this record is what tells the open-file check not to treat the workspace's changelist as their base (that would let a submit
	/// silently undo the changes the sync would have brought in).
	/// </summary>
	public sealed class LoreKeptFiles
	{
		/// <summary>
		/// Workspace-relative path to the changelist the local edits are based on (0 if unknown)
		/// </summary>
		[JsonInclude]
		public Dictionary<string, int> BaseChanges { get; internal set; } = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);

		static FileReference GetFile(DirectoryReference dataFolder) => FileReference.Combine(dataFolder, "lore-kept.json");

		/// <summary>
		/// A second copy in the Lore instance's folder, so the record survives the .ugs folder being deleted or reset (losing it would make
		/// the open-file check take the workspace's changelist as the base of edits that are on an older one)
		/// </summary>
		static FileReference GetBackupFile(DirectoryReference dataFolder) => FileReference.Combine(dataFolder.ParentDirectory!, ".lore", "ugs-lore-kept.json");

		/// <summary>
		/// Reads the record for a workspace (from the backup copy if the main one is missing)
		/// </summary>
		public static LoreKeptFiles Load(DirectoryReference dataFolder)
		{
			foreach (FileReference file in new[] { GetFile(dataFolder), GetBackupFile(dataFolder) })
			{
				if (FileReference.Exists(file))
				{
					LoreKeptFiles? kept = System.Text.Json.JsonSerializer.Deserialize<LoreKeptFiles>(FileReference.ReadAllBytes(file));
					if (kept != null)
					{
						kept.BaseChanges = new Dictionary<string, int>(kept.BaseChanges, StringComparer.OrdinalIgnoreCase);
						return kept;
					}
				}
			}
			return new LoreKeptFiles();
		}

		/// <summary>
		/// Saves the record for a workspace, and its backup copy if the workspace has a Lore instance
		/// </summary>
		public void Save(DirectoryReference dataFolder)
		{
			byte[] data = System.Text.Json.JsonSerializer.SerializeToUtf8Bytes(this, new System.Text.Json.JsonSerializerOptions { WriteIndented = true });
			foreach (FileReference file in new[] { GetFile(dataFolder), GetBackupFile(dataFolder) })
			{
				if (file == GetBackupFile(dataFolder) && !DirectoryReference.Exists(file.Directory))
				{
					continue;
				}
				DirectoryReference.CreateDirectory(file.Directory);
				FileReference tempFile = new FileReference(file.FullName + ".tmp");
				FileReference.WriteAllBytes(tempFile, data);
				FileReference.Move(tempFile, file, true);
			}
		}

		/// <summary>
		/// Records a kept file; a file kept again keeps its original base
		/// </summary>
		public void Add(string relativePath, int baseChange) => BaseChanges.TryAdd(relativePath, baseChange);

		/// <summary>
		/// Drops the records of files that no longer hold kept content (put back at the workspace's revision, eg. after the user reverted
		/// them, or synced to a new base by Perforce): a stale record would give a later checkout of the file its old base
		/// </summary>
		public static void Forget(DirectoryReference dataFolder, IEnumerable<string> relativePaths)
		{
			LoreKeptFiles kept = Load(dataFolder);
			bool changed = false;
			foreach (string relativePath in relativePaths)
			{
				changed |= kept.BaseChanges.Remove(relativePath);
			}
			if (changed)
			{
				kept.Save(dataFolder);
			}
		}
	}

	/// <summary>
	/// Records still to make (see <see cref="LoreSyncedRecords"/>)
	/// </summary>
	public sealed class LoreRecordsPending
	{
		/// <summary>
		/// Workspace-relative path to the changelist whose revision is on disk
		/// </summary>
		public Dictionary<string, int> Changes { get; init; } = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Files a transfer was about to write, to the changelist it was syncing to: settled against the instance's revision before the
		/// next transfer or record (<see cref="LoreSyncedRecords.SettleProvisional"/>)
		/// </summary>
		public Dictionary<string, int> Provisional { get; init; } = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Files a backward transfer recorded in Perforce at its changelist before Lore wrote them (marked before the record is made): if
		/// the instance reaches that changelist the record is right, otherwise it goes back to the instance's (<see cref="LoreSyncedRecords.SettleProvisional"/>)
		/// </summary>
		public Dictionary<string, int> PreRecorded { get; init; } = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Changelist the have table still has to be repaired at before the workspace's syncs may write anything (set while recording
		/// starts, until the repair succeeds), or 0
		/// </summary>
		public int RepairChange { get; set; }

		/// <summary>
		/// Whether the repair at <see cref="RepairChange"/> has started recording files above the takeover; until then the workspace can
		/// stop recording (<see cref="LoreSyncedRecords.Deactivate"/>) without the have table having records it doesn't expect
		/// </summary>
		public bool RepairStarted { get; set; }

		/// <summary>
		/// Every path whose record Perforce may not have yet
		/// </summary>
		[System.Text.Json.Serialization.JsonIgnore]
		public IEnumerable<string> Paths => Changes.Keys.Concat(Provisional.Keys).Concat(PreRecorded.Keys);

		internal bool IsEmpty => Changes.Count == 0 && Provisional.Count == 0 && PreRecorded.Count == 0 && RepairChange == 0;
	}

	/// <summary>
	/// Prototype (GlobalSettings.LoreKeepPerforceInSync): whether a workspace's syncs record the files Lore writes in Perforce's
	/// have table, and the records still to make. Records can be newer than the takeover, which the have-floor steps don't expect, so once
	/// a workspace records it keeps recording until it switches back to Perforce mode or is taken over afresh, whatever the setting says.
	/// Kept in files of their own (with a copy in the Lore instance's folder, as lore-kept.json) rather than in the workspace settings, so
	/// rebuilding the settings, or a UGS that doesn't know them saving the settings, can't drop them.
	/// </summary>
	public static class LoreSyncedRecords
	{
		/// <summary>
		/// File saying a stream switch's sync started writing the new stream's files and hasn't recorded them yet (see LorePerforceSync)
		/// </summary>
		internal const string ClientSwitchMarkerName = "lore-client-switch.txt";

		static FileReference[] GetMarkerFiles(DirectoryReference dataFolder) => new[] { FileReference.Combine(dataFolder, "lore-records-synced.txt"), FileReference.Combine(dataFolder.ParentDirectory!, ".lore", "ugs-lore-records-synced.txt") };

		// With a copy next to the marker's, so a reset .ugs folder can't leave a recording workspace without its records to make
		static FileReference[] GetPendingFiles(DirectoryReference dataFolder) => new[] { FileReference.Combine(dataFolder, "lore-records-pending.json"), FileReference.Combine(dataFolder.ParentDirectory!, ".lore", "ugs-lore-records-pending.json") };

		/// <summary>
		/// Whether the workspace records synced files
		/// </summary>
		public static bool IsActive(DirectoryReference dataFolder) => GetMarkerFiles(dataFolder).Any(FileReference.Exists);

		/// <summary>
		/// Marks the workspace as recording synced files (before the first records are made, so an interrupted sync still leaves it)
		/// </summary>
		public static void Activate(DirectoryReference dataFolder)
		{
			foreach (FileReference file in GetMarkerFiles(dataFolder).Where(x => DirectoryReference.Exists(x.Directory)))
			{
				FileReference.WriteAllText(file, "Syncs record the files Lore writes in Perforce's have table (UGS Lore mode prototype). Cleared by switching to Perforce mode.");
			}
		}

		/// <summary>
		/// Stops recording, once Perforce's have table describes the workspace again (switched to Perforce mode, or taken over afresh)
		/// </summary>
		public static void Deactivate(DirectoryReference dataFolder)
		{
			foreach (FileReference file in GetMarkerFiles(dataFolder).Concat(GetPendingFiles(dataFolder)).Append(FileReference.Combine(dataFolder, ClientSwitchMarkerName)))
			{
				FileUtils.ForceDeleteFile(file);
			}
		}

		/// <summary>
		/// Notes that the pending repair (<see cref="LoreRecordsPending.RepairChange"/>) is about to record files above the takeover
		/// </summary>
		public static void MarkRepairStarted(DirectoryReference dataFolder)
		{
			LoreRecordsPending pending = LoadPending(dataFolder);
			if (pending.RepairChange > 0 && !pending.RepairStarted)
			{
				pending.RepairStarted = true;
				SavePending(dataFolder, pending);
			}
		}

		/// <summary>
		/// Reads the records still to make
		/// </summary>
		public static LoreRecordsPending LoadPending(DirectoryReference dataFolder)
		{
			FileReference? file = GetPendingFiles(dataFolder).FirstOrDefault(FileReference.Exists);
			LoreRecordsPending? pending = (file != null) ? System.Text.Json.JsonSerializer.Deserialize<LoreRecordsPending>(FileReference.ReadAllBytes(file)) : null;
			return new LoreRecordsPending
			{
				Changes = new Dictionary<string, int>(pending?.Changes ?? new Dictionary<string, int>(), StringComparer.OrdinalIgnoreCase),
				Provisional = new Dictionary<string, int>(pending?.Provisional ?? new Dictionary<string, int>(), StringComparer.OrdinalIgnoreCase),
				PreRecorded = new Dictionary<string, int>(pending?.PreRecorded ?? new Dictionary<string, int>(), StringComparer.OrdinalIgnoreCase),
				RepairChange = pending?.RepairChange ?? 0,
				RepairStarted = pending?.RepairStarted ?? false,
			};
		}

		/// <summary>
		/// Saves the records still to make (deleting the file when there are none)
		/// </summary>
		public static void SavePending(DirectoryReference dataFolder, LoreRecordsPending pending)
		{
			byte[] data = System.Text.Json.JsonSerializer.SerializeToUtf8Bytes(pending);
			foreach (FileReference file in GetPendingFiles(dataFolder))
			{
				if (pending.IsEmpty)
				{
					FileUtils.ForceDeleteFile(file);
				}
				else if (DirectoryReference.Exists(file.Directory))
				{
					FileReference tempFile = new FileReference(file.FullName + ".tmp");
					FileReference.WriteAllBytes(tempFile, data);
					FileReference.Move(tempFile, file, true);
				}
			}
		}

		/// <summary>
		/// Before a transfer writes anything: the files it's about to write (or delete) go on the provisional records for its changelist.
		/// Files kept as the user has them aren't Lore's revision and are left out, and dropped if an earlier attempt of the same transfer
		/// added them.
		/// </summary>
		public static void AddProvisional(DirectoryReference dataFolder, IEnumerable<string> plannedPaths, IEnumerable<string> keptPaths, int change)
		{
			LoreRecordsPending pending = LoadPending(dataFolder);
			HashSet<string> kept = new HashSet<string>(keptPaths, StringComparer.OrdinalIgnoreCase);
			foreach (string path in plannedPaths)
			{
				if (!kept.Contains(path))
				{
					pending.Provisional[path] = change;
				}
				else if (pending.Provisional.TryGetValue(path, out int provisionalChange) && provisionalChange == change)
				{
					pending.Provisional.Remove(path);
				}
			}
			SavePending(dataFolder, pending);
		}

		/// <summary>
		/// Lore moves its instance to a revision only once it has written all of it, so given the changelist the instance mirrors now, the
		/// provisional records for that changelist were written and become records to make, and the others' transfers didn't finish and were
		/// (or will be) rolled back to the instance's revision: they're dropped.
		/// </summary>
		public static void SettleProvisional(DirectoryReference dataFolder, int instanceChange)
		{
			LoreRecordsPending pending = LoadPending(dataFolder);
			if (pending.Provisional.Count == 0 && pending.PreRecorded.Count == 0)
			{
				return;
			}
			foreach ((string path, int provisionalChange) in pending.Provisional)
			{
				// Recorded before Lore wrote it, at the changelist Lore then wrote: nothing left to record
				bool recorded = pending.PreRecorded.TryGetValue(path, out int preRecordedChange) && preRecordedChange == instanceChange;
				if (provisionalChange == instanceChange && !recorded)
				{
					pending.Changes[path] = provisionalChange;
				}
			}
			// Recorded at a changelist the instance didn't reach (the transfer stopped before Lore wrote, or was rolled back): the disk has the
			// instance's revision. Recorded at the one it reached: an older record still pending for the file would undo it.
			foreach ((string path, int preRecordedChange) in pending.PreRecorded)
			{
				if (preRecordedChange != instanceChange)
				{
					pending.Changes[path] = instanceChange;
				}
				else
				{
					pending.Changes.Remove(path);
				}
			}
			pending.Provisional.Clear();
			pending.PreRecorded.Clear();
			SavePending(dataFolder, pending);
		}

		/// <summary>
		/// Before a backward transfer records files at its changelist ahead of Lore writing them (see <see cref="LoreRecordsPending.PreRecorded"/>)
		/// </summary>
		public static void MarkPreRecorded(DirectoryReference dataFolder, IEnumerable<string> paths, int change)
		{
			LoreRecordsPending pending = LoadPending(dataFolder);
			foreach (string path in paths)
			{
				pending.PreRecorded[path] = change;
			}
			SavePending(dataFolder, pending);
		}

		/// <summary>
		/// Files whose record went back to the changelist on disk after being recorded ahead of Lore (eg. kept, or conflicting)
		/// </summary>
		public static void UnmarkPreRecorded(DirectoryReference dataFolder, IEnumerable<string> paths)
		{
			LoreRecordsPending pending = LoadPending(dataFolder);
			bool changed = false;
			foreach (string path in paths)
			{
				changed |= pending.PreRecorded.Remove(path);
			}
			if (changed)
			{
				SavePending(dataFolder, pending);
			}
		}

		/// <summary>
		/// Drops provisional records of files Lore didn't leave at its revision (eg. conflicts with local changes): they're the user's
		/// </summary>
		public static void ForgetProvisional(DirectoryReference dataFolder, IEnumerable<string> paths)
		{
			LoreRecordsPending pending = LoadPending(dataFolder);
			bool changed = false;
			foreach (string path in paths)
			{
				changed |= pending.Provisional.Remove(path);
			}
			if (changed)
			{
				SavePending(dataFolder, pending);
			}
		}
	}

	/// <summary>
	/// What loading a workspace's settings did about Lore settings another UGS dropped (see <see cref="LoreWorkspaceBackup.RecoverResetSettings(UserWorkspaceSettings)"/>)
	/// </summary>
	public enum LoreSettingsRecovery
	{
		/// <summary>
		/// Nothing to recover
		/// </summary>
		None,

		/// <summary>
		/// A UGS that doesn't know Lore mode had saved the settings without the Lore ones; they were put back from the Lore instance's copy
		/// </summary>
		Restored,

		/// <summary>
		/// As for <see cref="Restored"/>, but that UGS may also have synced the workspace through Perforce: the next sync checks every file
		/// </summary>
		RestoredAfterSync,
	}

	/// <summary>
	/// A copy of UGS's workspace settings and state (.ugs\settings.json and state.json) kept in the Lore instance's folder. The settings are
	/// what makes UGS sync the workspace through Lore (backend, Lore settings, takeover state, sync filter); if the .ugs folder is deleted
	/// or reset, 'ugs init' (and the GUI, opening the workspace) restores them from here instead of starting the workspace over in Perforce
	/// mode. A UGS that doesn't know Lore mode drops the Lore settings whenever it saves the file (eg. opening the workspace): loading the
	/// settings puts them back from here (<see cref="RecoverResetSettings(UserWorkspaceSettings)"/>).
	/// </summary>
	public static class LoreWorkspaceBackup
	{
		// The workspace's settings and state, and what Lore mode changed about its line endings (the client's own LineEnd setting, and the
		// files converted to LF), without which switching back to Perforce mode couldn't put them back
		static readonly string[] s_fileNames = { "settings.json", "state.json", "lore-line-endings.json", "lore-line-endings-crlf.txt.gz", "lore-line-endings-crlf-w.txt.gz" };

		static DirectoryReference GetDir(DirectoryReference root) => DirectoryReference.Combine(root, ".lore", "ugs-backup");

		/// <summary>
		/// Refreshes the copy, if the workspace has a Lore instance: files that changed are copied, and copies of files .ugs no longer has
		/// are removed
		/// </summary>
		public static void Save(DirectoryReference root, ILogger logger)
		{
			if (!DirectoryReference.Exists(DirectoryReference.Combine(root, ".lore")))
			{
				return;
			}
			try
			{
				DirectoryReference dir = GetDir(root);
				DirectoryReference.CreateDirectory(dir);
				foreach (string name in s_fileNames)
				{
					FileInfo source = FileReference.Combine(root, ".ugs", name).ToFileInfo();
					FileInfo target = FileReference.Combine(dir, name).ToFileInfo();
					if (!source.Exists)
					{
						FileUtils.ForceDeleteFile(new FileReference(target.FullName));
					}
					else if (!target.Exists || target.Length != source.Length || target.LastWriteTimeUtc != source.LastWriteTimeUtc)
					{
						FileReference temp = new FileReference(target.FullName + ".tmp");
						FileReference.Copy(new FileReference(source.FullName), temp, true);
						FileReference.Move(temp, new FileReference(target.FullName), true);
					}
				}
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
			{
				logger.LogDebug("Couldn't copy the workspace settings into the Lore instance: {Message}", ex.Message);
			}
		}

		/// <summary>
		/// For settings just loaded: puts the Lore settings back if a UGS that doesn't know Lore mode saved them without (it drops the fields it
		/// doesn't know). They have to come back whatever that UGS did: they hold what Perforce's have table describes (the takeover's
		/// changelist, and .ugs's records of the files Lore changed since), which Perforce mode's own sync doesn't put right. If that UGS also
		/// synced the workspace through Perforce (its changelist moved since Lore mode last saw it, or the copy is too old to tell), the files
		/// Perforce wrote are on top of Lore's revision: the workspace is marked as not synced to a single changelist, and the next sync checks
		/// every file, putting back the ones Perforce changed (edits are left alone), as after P4V's Get Latest.
		/// </summary>
		public static LoreSettingsRecovery RecoverResetSettings(UserWorkspaceSettings settings)
			=> RecoverResetSettings(settings, persistRecovery: true);

		internal static LoreSettingsRecovery RecoverResetSettings(UserWorkspaceSettings settings, bool persistRecovery)
		{
			if (settings.Backend != WorkspaceBackend.Perforce || settings.Lore != null)
			{
				return LoreSettingsRecovery.None;
			}
			DirectoryReference root = settings.RootDir;
			FileReference settingsCopy = FileReference.Combine(GetDir(root), "settings.json");
			if (!FileReference.Exists(settingsCopy))
			{
				return LoreSettingsRecovery.None;
			}
			try
			{
				if (!Utility.TryLoadJson(settingsCopy, out UserWorkspaceSettings? copy) || copy.Backend != WorkspaceBackend.Lore || copy.Lore == null || !String.Equals(copy.ClientName, settings.ClientName, StringComparison.OrdinalIgnoreCase))
				{
					return LoreSettingsRecovery.None;
				}

				settings.Backend = WorkspaceBackend.Lore;
				settings.Lore = copy.Lore;
				if (!persistRecovery)
				{
					// The planner only needs to detect the backend. Leave the sync state
					// and lore-check.json for the next normal workspace load.
					return LoreSettingsRecovery.Restored;
				}

				// Only syncs change the workspace's changelist, and every Lore mode update refreshes the copy as it ends
				FileReference stateFile = FileReference.Combine(root, ".ugs", "state.json");
				int? copyChange = ReadCurrentChange(FileReference.Combine(GetDir(root), "state.json"));
				int? currentChange = ReadCurrentChange(stateFile);
				if (copyChange != null && copyChange == currentChange)
				{
					return LoreSettingsRecovery.Restored;
				}
				if (currentChange != null && currentChange != -1)
				{
					System.Text.Json.Nodes.JsonNode? state = System.Text.Json.Nodes.JsonNode.Parse(FileReference.ReadAllBytes(stateFile));
					if (state != null)
					{
						state["CurrentChangeNumber"] = -1;
						FileReference.WriteAllText(stateFile, state.ToJsonString(new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
					}
				}
				FileUtils.ForceDeleteFile(FileReference.Combine(root, ".ugs", "lore-check.json"));
				return LoreSettingsRecovery.RestoredAfterSync;
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.Text.Json.JsonException)
			{
				return LoreSettingsRecovery.None;
			}
		}

		static int? ReadCurrentChange(FileReference stateFile)
		{
			if (!FileReference.Exists(stateFile))
			{
				return null;
			}
			using System.Text.Json.JsonDocument document = System.Text.Json.JsonDocument.Parse(FileReference.ReadAllBytes(stateFile));
			return (document.RootElement.TryGetProperty("CurrentChangeNumber", out System.Text.Json.JsonElement change) && change.TryGetInt32(out int number)) ? number : null;
		}

		/// <summary>
		/// Explains a recovery for the user (null for none)
		/// </summary>
		public static string? DescribeRecovery(LoreSettingsRecovery recovery) => recovery switch
		{
			LoreSettingsRecovery.Restored => "This workspace is in Lore mode, but a UGS that doesn't know Lore mode had saved its settings without the Lore ones; they've been put back. Open this workspace only in a UGS with Lore mode: another UGS would sync it through Perforce.",
			LoreSettingsRecovery.RestoredAfterSync => "This workspace is in Lore mode, but a UGS that doesn't know Lore mode saved its settings without the Lore ones, and may have synced it through Perforce since. The Lore settings have been put back. Sync the workspace before submitting anything: the sync checks every file and puts back the ones Perforce changed (your edits are left alone). Open this workspace only in a UGS with Lore mode.",
			_ => null,
		};

		/// <summary>
		/// Puts the copy back over the workspace's settings and state, if there is one for this Perforce client. Returns whether it did.
		/// </summary>
		public static bool TryRestore(DirectoryReference root, string clientName, ILogger logger)
		{
			FileReference settingsCopy = FileReference.Combine(GetDir(root), "settings.json");
			if (!FileReference.Exists(settingsCopy))
			{
				return false;
			}
			try
			{
				using System.Text.Json.JsonDocument document = System.Text.Json.JsonDocument.Parse(FileReference.ReadAllBytes(settingsCopy));
				if (!document.RootElement.TryGetProperty("ClientName", out System.Text.Json.JsonElement client) || !String.Equals(client.GetString(), clientName, StringComparison.OrdinalIgnoreCase))
				{
					return false;
				}
				foreach (string name in s_fileNames)
				{
					FileReference copy = FileReference.Combine(GetDir(root), name);
					if (FileReference.Exists(copy))
					{
						DirectoryReference.CreateDirectory(DirectoryReference.Combine(root, ".ugs"));
						FileReference.Copy(copy, FileReference.Combine(root, ".ugs", name), true);
					}
				}
				return true;
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.Text.Json.JsonException)
			{
				logger.LogWarning("Couldn't restore the workspace settings kept in the Lore instance: {Message}", ex.Message);
				return false;
			}
		}
	}

	/// <summary>
	/// Files Perforce wrote outside UGS that Lore mode put back at the workspace's revision, whose have revision Perforce still has to be
	/// told (in .ugs\lore-have-pending.json until it has been). Lore mode relies on Perforce's have revision being either the takeover's or
	/// the one on disk: a have revision Perforce set after the takeover is the base of the user's edits (see LorePerforceSync.PrepareOpenFilesAsync).
	/// </summary>
	public sealed class LoreHavePending
	{
		/// <summary>
		/// Workspace-relative path to the changelist whose revision is on disk
		/// </summary>
		[JsonInclude]
		public Dictionary<string, int> Changes { get; internal set; } = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Paths recorded before their files were changed (put back by a sync or a workspace check that may not finish), at the changelist they
		/// were going back to. The next successful sync leaves every unedited file at its changelist, so it records these at that changelist
		/// (<see cref="LorePerforceSync.RecordPutBackFilesAsync"/>); until then, the changelist recorded here is what the disk has after the
		/// interrupted sync rolls back.
		/// </summary>
		[JsonInclude]
		public HashSet<string> Provisional { get; internal set; } = new HashSet<string>(StringComparer.OrdinalIgnoreCase);

		static FileReference GetFile(DirectoryReference dataFolder) => FileReference.Combine(dataFolder, "lore-have-pending.json");

		/// <summary>
		/// Records files about to be put back at a changelist, before they change, so Perforce is told their revision even if the sync or check
		/// putting them back is cancelled or fails part-way
		/// </summary>
		public static void RecordProvisional(DirectoryReference dataFolder, IEnumerable<string> paths, int change)
		{
			LoreHavePending pending = Load(dataFolder);
			int count = pending.Changes.Count;
			foreach (string path in paths)
			{
				pending.Changes[path] = change;
				pending.Provisional.Add(path);
			}
			if (pending.Changes.Count > 0 || count > 0)
			{
				pending.Save(dataFolder);
			}
		}

		/// <summary>
		/// Forgets provisional entries for files whose put-back failed: they still hold what Perforce wrote, which is its have revision already
		/// </summary>
		public static void RemoveProvisional(DirectoryReference dataFolder, IEnumerable<string> paths)
		{
			LoreHavePending pending = Load(dataFolder);
			bool changed = false;
			foreach (string path in paths)
			{
				if (pending.Provisional.Remove(path))
				{
					pending.Changes.Remove(path);
					changed = true;
				}
			}
			if (changed)
			{
				pending.Save(dataFolder);
			}
		}

		/// <summary>
		/// Reads the record for a workspace
		/// </summary>
		public static LoreHavePending Load(DirectoryReference dataFolder)
		{
			FileReference file = GetFile(dataFolder);
			try
			{
				LoreHavePending? pending = FileReference.Exists(file) ? System.Text.Json.JsonSerializer.Deserialize<LoreHavePending>(FileReference.ReadAllBytes(file)) : null;
				if (pending != null)
				{
					pending.Changes = new Dictionary<string, int>(pending.Changes, StringComparer.OrdinalIgnoreCase);
					pending.Provisional = new HashSet<string>((pending.Provisional ?? new HashSet<string>()).Where(pending.Changes.ContainsKey), StringComparer.OrdinalIgnoreCase);
					return pending;
				}
			}
			catch (System.Text.Json.JsonException)
			{
			}
			return new LoreHavePending();
		}

		/// <summary>
		/// Saves the record for a workspace (deleting it when empty)
		/// </summary>
		public void Save(DirectoryReference dataFolder)
		{
			FileReference file = GetFile(dataFolder);
			if (Changes.Count == 0)
			{
				FileUtils.ForceDeleteFile(file);
				return;
			}
			DirectoryReference.CreateDirectory(dataFolder);
			FileReference tempFile = new FileReference(file.FullName + ".tmp");
			FileReference.WriteAllBytes(tempFile, System.Text.Json.JsonSerializer.SerializeToUtf8Bytes(this, new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
			FileReference.Move(tempFile, file, true);
		}
	}

	/// <summary>
	/// A sync filter change being applied to a Lore mode workspace: the views the workspace may have files from, and the new one. Written
	/// before any file is added or removed, and deleted once the change is done, so the next sync completes a change that was interrupted.
	/// </summary>
	public sealed class LoreViewChange
	{
		/// <summary>
		/// Views the workspace had all its files from before the change began
		/// </summary>
		public List<List<string>> PreviousViews { get; init; } = new List<List<string>>();

		/// <summary>
		/// Views an interrupted change was going to, which may have left files on disk
		/// </summary>
		public List<List<string>> IntermediateViews { get; init; } = new List<List<string>>();

		/// <summary>
		/// The view being applied
		/// </summary>
		public List<string> NewView { get; init; } = new List<string>();

		/// <summary>
		/// Files the user may have edited, in folders the view brings in, copied aside (under <see cref="GetKeptDir"/>) while Lore writes
		/// the folders: put back afterwards, and by the next sync if the change is interrupted
		/// </summary>
		public List<string> KeptFiles { get; init; } = new List<string>();

		/// <summary>
		/// Kept files that were read-only (eg. P4V wrote them): read-only again once put back
		/// </summary>
		public List<string> ReadOnlyFiles { get; init; } = new List<string>();

		/// <summary>
		/// Files already in the view that were missing from the disk (eg. deleted, or open for delete) in folders Lore writes: deleted again
		/// once it has, and by the next sync if the change is interrupted
		/// </summary>
		public List<string> DeletedFiles { get; init; } = new List<string>();

		/// <summary>
		/// Folder of the copies of <see cref="KeptFiles"/>
		/// </summary>
		public static DirectoryReference GetKeptDir(DirectoryReference dataFolder) => DirectoryReference.Combine(dataFolder, "lore-view-kept");

		static FileReference GetFile(DirectoryReference dataFolder) => FileReference.Combine(dataFolder, "lore-view-change.json");

		/// <summary>
		/// Reads the record of an unfinished change, or null if there's none
		/// </summary>
		public static LoreViewChange? Load(DirectoryReference dataFolder)
		{
			FileReference file = GetFile(dataFolder);
			try
			{
				return FileReference.Exists(file) ? System.Text.Json.JsonSerializer.Deserialize<LoreViewChange>(FileReference.ReadAllBytes(file)) : null;
			}
			catch (System.Text.Json.JsonException)
			{
				return null;
			}
		}

		/// <summary>
		/// Saves the record
		/// </summary>
		public void Save(DirectoryReference dataFolder)
		{
			FileReference file = GetFile(dataFolder);
			DirectoryReference.CreateDirectory(dataFolder);
			FileReference tempFile = new FileReference(file.FullName + ".tmp");
			FileReference.WriteAllBytes(tempFile, System.Text.Json.JsonSerializer.SerializeToUtf8Bytes(this));
			FileReference.Move(tempFile, file, true);
		}

		/// <summary>
		/// Deletes the record once the change is done
		/// </summary>
		public static void Delete(DirectoryReference dataFolder) => FileUtils.ForceDeleteFile(GetFile(dataFolder));
	}

	/// <summary>
	/// The files Lore changed since Perforce's have table last described the workspace (the takeover, or a switch back to Lore mode), with
	/// their size and modification time when UGS last saw them. Perforce's have revision of these is older than the workspace's, so a revert
	/// or 'p4 clean' that writes it puts stale content in the workspace (read-only, so it looks like Perforce's and nothing else notices).
	/// Comparing them with the record after each sync finds the ones rewritten since, without checking the whole workspace: a few
	/// milliseconds per thousand files.
	/// </summary>
	public sealed class LoreDriftedFiles
	{
		/// <summary>
		/// Recorded size of a file the workspace doesn't have
		/// </summary>
		const long Missing = -1;

		/// <summary>
		/// Recorded size of a file a sync deleted (Lore's revision doesn't have it, while Perforce's have table still does)
		/// </summary>
		const long DeletedBySync = -2;

		const int StatThreads = 16;

		readonly Dictionary<string, (long Size, long Ticks)> _files = new Dictionary<string, (long, long)>(StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Number of files in the record
		/// </summary>
		public int Count => _files.Count;

		/// <summary>
		/// Number of files the record kept when it was last cut back to the files that really differ (<see cref="RetainOnly"/>)
		/// </summary>
		public int PrunedCount { get; private set; }

		/// <summary>
		/// Newest changelist a sync took the workspace to since the takeover. Perforce's have revision of a file UGS put back can be that
		/// changelist's, so a file Perforce writes at a revision up to it isn't a sign of a sync outside UGS.
		/// </summary>
		public int NewestChange { get; private set; }

		/// <summary>
		/// Records a changelist a sync took the workspace to
		/// </summary>
		public void NoteChange(int change) => NewestChange = Math.Max(NewestChange, change);

		static FileReference GetJournalPositionFile(DirectoryReference dataFolder) => FileReference.Combine(dataFolder, "lore-journal.txt");

		/// <summary>
		/// Where the workspace's volume's change journal was when the last sync finished (see <see cref="LoreChangeJournal"/>), or null
		/// </summary>
		public static LoreJournalPosition? LoadJournalPosition(DirectoryReference dataFolder)
		{
			try
			{
				FileReference file = GetJournalPositionFile(dataFolder);
				if (FileReference.Exists(file))
				{
					string[] fields = FileReference.ReadAllText(file).Trim().Split(' ');
					if (fields.Length == 2 && UInt64.TryParse(fields[0], out ulong journalId) && Int64.TryParse(fields[1], out long usn))
					{
						return new LoreJournalPosition(journalId, usn);
					}
				}
			}
			catch (IOException)
			{
			}
			return null;
		}

		/// <summary>
		/// Records where the change journal is as a sync finishes (or forgets it, with null)
		/// </summary>
		public static void SaveJournalPosition(DirectoryReference dataFolder, LoreJournalPosition? position)
		{
			FileReference file = GetJournalPositionFile(dataFolder);
			if (position == null)
			{
				FileUtils.ForceDeleteFile(file);
				return;
			}
			DirectoryReference.CreateDirectory(dataFolder);
			FileReference.WriteAllText(file, $"{position.Value.JournalId} {position.Value.Usn}");
		}

		/// <summary>
		/// Reads just <see cref="NewestChange"/> from a workspace's record (0 if there's none)
		/// </summary>
		public static int LoadNewestChange(DirectoryReference dataFolder)
		{
			try
			{
				FileReference file = GetFile(dataFolder);
				if (FileReference.Exists(file))
				{
					foreach (string line in File.ReadLines(file.FullName).Take(2))
					{
						if (line.StartsWith("#newest\t", StringComparison.Ordinal) && Int32.TryParse(line.Substring(8), out int change))
						{
							return change;
						}
					}
				}
			}
			catch (IOException)
			{
			}
			return 0;
		}

		static FileReference GetFile(DirectoryReference dataFolder) => FileReference.Combine(dataFolder, "lore-drifted.txt");

		static FileReference GetHaveMovedFile(DirectoryReference dataFolder) => FileReference.Combine(dataFolder, "lore-have-moved.txt");

		static FileReference GetHaveFloorFile(DirectoryReference dataFolder) => FileReference.Combine(dataFolder, "lore-have-floor.txt");

		/// <summary>
		/// The lowest changelist Perforce's have table was brought down to for the files Lore changed (0 if never: the takeover's)
		/// </summary>
		public static int LoadHaveFloor(DirectoryReference dataFolder)
		{
			try
			{
				FileReference file = GetHaveFloorFile(dataFolder);
				return (FileReference.Exists(file) && Int32.TryParse(FileReference.ReadAllText(file).Trim(), out int floor)) ? floor : 0;
			}
			catch (IOException)
			{
				return 0;
			}
		}

		/// <summary>
		/// Records the lowest changelist Perforce's have table was brought down to
		/// </summary>
		public static void SaveHaveFloor(DirectoryReference dataFolder, int change)
		{
			DirectoryReference.CreateDirectory(dataFolder);
			FileReference.WriteAllText(GetHaveFloorFile(dataFolder), change.ToString(System.Globalization.CultureInfo.InvariantCulture));
		}

		/// <summary>
		/// Deletes the record of the lowest changelist, once Perforce's have table is back at the takeover's changelist
		/// </summary>
		public static void ClearHaveFloor(DirectoryReference dataFolder) => FileUtils.ForceDeleteFile(GetHaveFloorFile(dataFolder));

		/// <summary>
		/// Reads the record for a workspace (empty if there's none)
		/// </summary>
		public static LoreDriftedFiles Load(DirectoryReference dataFolder)
		{
			LoreDriftedFiles drifted = new LoreDriftedFiles();
			FileReference file = GetFile(dataFolder);
			try
			{
				if (FileReference.Exists(file))
				{
					foreach (string line in File.ReadLines(file.FullName))
					{
						if (line.StartsWith("#pruned\t", StringComparison.Ordinal) && Int32.TryParse(line.Substring(8), out int prunedCount))
						{
							drifted.PrunedCount = prunedCount;
							continue;
						}
						if (line.StartsWith("#newest\t", StringComparison.Ordinal) && Int32.TryParse(line.Substring(8), out int newestChange))
						{
							drifted.NewestChange = newestChange;
							continue;
						}
						if (line.StartsWith("#", StringComparison.Ordinal))
						{
							continue;
						}
						string[] fields = line.Split('\t', 3);
						if (fields.Length == 3 && Int64.TryParse(fields[0], out long size) && Int64.TryParse(fields[1], out long ticks))
						{
							drifted._files[fields[2]] = (size, ticks);
						}
					}
				}
			}
			catch (IOException)
			{
			}
			return drifted;
		}

		/// <summary>
		/// Saves the record for a workspace
		/// </summary>
		public void Save(DirectoryReference dataFolder)
		{
			FileReference file = GetFile(dataFolder);
			DirectoryReference.CreateDirectory(dataFolder);
			FileReference tempFile = new FileReference(file.FullName + ".tmp");
			using (StreamWriter writer = new StreamWriter(tempFile.FullName, false, new UTF8Encoding(false)))
			{
				writer.Write("#pruned\t");
				writer.Write(PrunedCount);
				writer.Write('\n');
				writer.Write("#newest\t");
				writer.Write(NewestChange);
				writer.Write('\n');

				foreach ((string path, (long size, long ticks)) in _files)
				{
					writer.Write(size);
					writer.Write('\t');
					writer.Write(ticks);
					writer.Write('\t');
					writer.Write(path);
					writer.Write('\n');
				}
			}
			FileReference.Move(tempFile, file, true);
		}

		/// <summary>
		/// Deletes the record, once Perforce's have table describes the workspace again
		/// </summary>
		public static void Clear(DirectoryReference dataFolder)
		{
			FileUtils.ForceDeleteFile(GetFile(dataFolder));
			FileUtils.ForceDeleteFile(GetHaveMovedFile(dataFolder));
			FileUtils.ForceDeleteFile(GetHaveFloorFile(dataFolder));
			FileUtils.ForceDeleteFile(GetJournalPositionFile(dataFolder));
		}

		/// <summary>
		/// Deletes the record of files whose have revision UGS moved, which a workspace keeping Perforce in sync doesn't use
		/// </summary>
		public static void ClearHaveMoved(DirectoryReference dataFolder) => FileUtils.ForceDeleteFile(GetHaveMovedFile(dataFolder));

		/// <summary>
		/// Files whose Perforce have revision UGS moved (put back at another changelist than the takeover's): their have revision is neither
		/// the takeover's nor necessarily the workspace's, so they stay in the record whatever a diff from the takeover revision says
		/// </summary>
		public static HashSet<string> LoadHaveMoved(DirectoryReference dataFolder) => new HashSet<string>(LoadHaveMovedChanges(dataFolder).Keys, StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Files whose Perforce have revision UGS moved, and the changelist each was recorded at (0 if a record from an earlier build doesn't
		/// say): one 'path, tab, changelist' line per file
		/// </summary>
		public static Dictionary<string, int> LoadHaveMovedChanges(DirectoryReference dataFolder)
		{
			Dictionary<string, int> changes = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
			FileReference file = GetHaveMovedFile(dataFolder);
			try
			{
				if (FileReference.Exists(file))
				{
					foreach (string line in File.ReadLines(file.FullName).Where(x => x.Length > 0))
					{
						int tab = line.LastIndexOf('\t');
						if (tab > 0 && Int32.TryParse(line.AsSpan(tab + 1), System.Globalization.NumberStyles.Integer, System.Globalization.CultureInfo.InvariantCulture, out int change))
						{
							changes[line.Substring(0, tab)] = change;
						}
						else
						{
							changes[line] = 0;
						}
					}
				}
			}
			catch (IOException)
			{
			}
			return changes;
		}

		/// <summary>
		/// Records the changelist the Perforce have revision of the given files was moved to
		/// </summary>
		public static void AddHaveMoved(DirectoryReference dataFolder, IEnumerable<string> paths, int change)
		{
			Dictionary<string, int> haveMoved = LoadHaveMovedChanges(dataFolder);
			bool changed = false;
			foreach (string path in paths)
			{
				if (!haveMoved.TryGetValue(path, out int recorded) || recorded != change)
				{
					haveMoved[path] = change;
					changed = true;
				}
			}
			if (changed)
			{
				SaveHaveMoved(dataFolder, haveMoved);
			}
		}

		/// <summary>
		/// Forgets files whose have revision UGS moved, once Perforce's have table no longer lists them (a filter change removed them)
		/// </summary>
		public static void RemoveHaveMoved(DirectoryReference dataFolder, IEnumerable<string> paths)
		{
			Dictionary<string, int> haveMoved = LoadHaveMovedChanges(dataFolder);
			int count = haveMoved.Count;
			foreach (string path in paths)
			{
				haveMoved.Remove(path);
			}
			if (haveMoved.Count != count)
			{
				SaveHaveMoved(dataFolder, haveMoved);
			}
		}

		static void SaveHaveMoved(DirectoryReference dataFolder, Dictionary<string, int> haveMoved)
		{
			DirectoryReference.CreateDirectory(dataFolder);
			FileReference file = GetHaveMovedFile(dataFolder);
			FileReference tempFile = new FileReference(file.FullName + ".tmp");
			File.WriteAllLines(tempFile.FullName, haveMoved.OrderBy(x => x.Key, StringComparer.OrdinalIgnoreCase).Select(x => $"{x.Key}\t{x.Value.ToString(System.Globalization.CultureInfo.InvariantCulture)}"));
			FileReference.Move(tempFile, file, true);
		}

		/// <summary>
		/// Keeps only the given files in the record (those whose content differs from the takeover revision's, and those whose have revision
		/// UGS moved), and remembers how many there are
		/// </summary>
		public void RetainOnly(ISet<string> paths)
		{
			foreach (string path in _files.Keys.Where(x => !paths.Contains(x)).ToList())
			{
				_files.Remove(path);
			}
			PrunedCount = _files.Count;
		}

		/// <summary>
		/// Whether the record has grown enough since it was last cut back to be worth a diff against the takeover revision: past the
		/// threshold, and three times what it kept last time, so a workspace that really differs that much isn't diffed on every sync
		/// </summary>
		public bool ShouldPrune(int threshold) => _files.Count > Math.Max(threshold, 3 * PrunedCount);

		static (long Size, long Ticks) Stat(FileReference file, bool deletedBySync)
		{
			FileInfo info = new FileInfo(file.FullName);
			return info.Exists ? (info.Length, info.LastWriteTimeUtc.Ticks) : (deletedBySync ? DeletedBySync : Missing, 0);
		}

		/// <summary>
		/// The files of the record that changed since UGS last saw them, other than the given ones (eg. those the sync just wrote)
		/// </summary>
		public List<string> FindChanged(DirectoryReference root, ISet<string> except)
		{
			// Reading file metadata is mostly waiting on the file system, so it's spread over several threads
			System.Collections.Concurrent.ConcurrentBag<string> changed = new System.Collections.Concurrent.ConcurrentBag<string>();
			Parallel.ForEach(_files.Where(x => !except.Contains(x.Key)), new ParallelOptions { MaxDegreeOfParallelism = StatThreads }, entry =>
			{
				(long size, long ticks) = Stat(FileReference.Combine(root, entry.Key), entry.Value.Size == DeletedBySync);
				if (size != entry.Value.Size || ticks != entry.Value.Ticks)
				{
					changed.Add(entry.Key);
				}
			});
			return changed.ToList();
		}

		/// <summary>
		/// Which of the given files a sync deleted (so Lore's revision doesn't have them, while Perforce may put them back)
		/// </summary>
		public HashSet<string> GetDeletedBySync(IEnumerable<string> paths) => new HashSet<string>(paths.Where(x => _files.TryGetValue(x, out (long Size, long) entry) && entry.Size == DeletedBySync), StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Records files a sync wrote or deleted, as they are now
		/// </summary>
		/// <param name="root">Root of the workspace</param>
		/// <param name="paths">Workspace-relative paths</param>
		/// <param name="deletedBySync">Those of them the sync deleted</param>
		public void Update(DirectoryReference root, IEnumerable<string> paths, ISet<string> deletedBySync)
		{
			List<string> list = paths.ToList();
			(long, long)[] stats = new (long, long)[list.Count];
			Parallel.For(0, list.Count, new ParallelOptions { MaxDegreeOfParallelism = StatThreads }, idx => stats[idx] = Stat(FileReference.Combine(root, list[idx]), deletedBySync.Contains(list[idx])));
			for (int idx = 0; idx < list.Count; idx++)
			{
				_files[list[idx]] = stats[idx];
			}
		}

		/// <summary>
		/// Records files of the record as they are now (eg. after they were checked and put back)
		/// </summary>
		public void Refresh(DirectoryReference root, IEnumerable<string> paths)
		{
			foreach (string path in paths)
			{
				if (_files.TryGetValue(path, out (long Size, long Ticks) entry))
				{
					_files[path] = Stat(FileReference.Combine(root, path), entry.Size == DeletedBySync);
				}
			}
		}
	}

	/// <summary>
	/// The user's files a sync moved aside before letting Lore overwrite them, written before anything is overwritten. A sync puts the
	/// files back and deletes its journal when it ends; a journal whose sync is no longer running means the sync was interrupted (crash,
	/// kill, power loss), and the next sync puts the files back (<see cref="LoreSync"/>).
	/// </summary>
	public sealed class LoreKeptJournal
	{
		/// <summary>
		/// Name of the journal in its folder (.ugs\lore-kept\[stamp])
		/// </summary>
		public const string FileName = "journal.json";

		/// <summary>
		/// Process that wrote the journal
		/// </summary>
		public int ProcessId { get; set; }

		/// <summary>
		/// When that process started (process ids are reused)
		/// </summary>
		public DateTime ProcessStartUtc { get; set; }

		/// <summary>
		/// Workspace-relative path of each file to the copy kept in the journal's folder (relative to it), or null for a file to keep deleted
		/// </summary>
		[JsonInclude]
		public Dictionary<string, string?> Files { get; internal set; } = new Dictionary<string, string?>(StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Workspace-relative paths of the files the sync makes writable or writes, which should be read-only when it's done (Perforce keeps
		/// files that aren't open read-only, and Lore mode tells Perforce's writes from the user's edits by it). Cleared when the sync ends.
		/// </summary>
		public List<string> ReadOnlyAfter { get; init; } = new List<string>();

		/// <summary>
		/// Revision the sync was going to: an interrupted sync can leave files with its content while the instance is still at the old
		/// revision, and those aren't the user's edits
		/// </summary>
		public string? TargetRevision { get; set; }

		/// <summary>
		/// Workspace-relative path of each file the sync changes, to how: 'M' modified, 'D' deleted (also the old path of a move), 'A' added
		/// where there was no file, 'a' added over a file that was there
		/// </summary>
		[JsonInclude]
		public Dictionary<string, char> Planned { get; internal set; } = new Dictionary<string, char>(StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Whether Lore had started writing files. Lore records the new revision only once it has written everything, so a sync that stops
		/// after this leaves files the instance's revision doesn't describe, and they're rolled back (see LoreSync.RollBackAsync).
		/// </summary>
		public bool LoreStarted { get; set; }

		/// <summary>
		/// A journal for the current process
		/// </summary>
		public static LoreKeptJournal ForCurrentProcess()
		{
			using System.Diagnostics.Process process = System.Diagnostics.Process.GetCurrentProcess();
			return new LoreKeptJournal { ProcessId = process.Id, ProcessStartUtc = process.StartTime.ToUniversalTime() };
		}

		/// <summary>
		/// Whether the process that wrote the journal is still running
		/// </summary>
		public bool IsOwnerRunning()
		{
			try
			{
				using System.Diagnostics.Process process = System.Diagnostics.Process.GetProcessById(ProcessId);
				return Math.Abs((process.StartTime.ToUniversalTime() - ProcessStartUtc).TotalSeconds) < 2.0;
			}
			catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or System.ComponentModel.Win32Exception)
			{
				return false;
			}
		}

		/// <summary>
		/// Reads a journal, or returns null if it can't be read
		/// </summary>
		public static LoreKeptJournal? Load(FileReference file)
		{
			try
			{
				LoreKeptJournal? journal = System.Text.Json.JsonSerializer.Deserialize<LoreKeptJournal>(FileReference.ReadAllBytes(file));
				if (journal != null)
				{
					journal.Files = new Dictionary<string, string?>(journal.Files, StringComparer.OrdinalIgnoreCase);
					journal.Planned = new Dictionary<string, char>(journal.Planned, StringComparer.OrdinalIgnoreCase);
				}
				return journal;
			}
			catch (Exception ex) when (ex is IOException or System.Text.Json.JsonException)
			{
				return null;
			}
		}

		/// <summary>
		/// Writes the journal (complete or not at all)
		/// </summary>
		public void Save(FileReference file)
		{
			DirectoryReference.CreateDirectory(file.Directory);
			FileReference tempFile = new FileReference(file.FullName + ".tmp");
			FileReference.WriteAllBytes(tempFile, System.Text.Json.JsonSerializer.SerializeToUtf8Bytes(this, new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
			FileReference.Move(tempFile, file, true);
		}
	}

	/// <summary>
	/// What UGS asks Perforce about a workspace, answered without Perforce for workspaces in Lore mode: project info, configuration,
	/// stream, licensee status and the version files
	/// </summary>
	public static class LoreWorkspace
	{
		/// <summary>
		/// Files whose presence marks an Epic-internal (not licensee) branch, as WorkspaceUpdate.IsLicenseeVersion checks them
		/// </summary>
		static readonly string[] s_epicInternalFiles =
		{
			"Engine/Build/NotForLicensees/EpicInternal.txt",
			"Engine/Restricted/NotForLicensees/Build/EpicInternal.txt"
		};

		/// <summary>
		/// Whether a workspace's files come from Lore
		/// </summary>
		public static bool IsLoreMode(UserWorkspaceSettings? settings) => settings?.Backend == WorkspaceBackend.Lore;

		/// <summary>
		/// The stream a workspace in Lore mode is on: the stream its mirror branch mirrors, else the stream UGS last saw from Perforce
		/// </summary>
		public static string? GetStreamName(UserWorkspaceSettings? settings, string? fallbackStreamName) => settings?.Lore?.Stream ?? fallbackStreamName;

		/// <summary>
		/// The mirror branch for a stream. Mirrors name branches after the stream, except the mainline, which is "main"
		/// (//Depot/Main is main, //Depot/Release-1.0 is Release-1.0).
		/// </summary>
		public static string GetMirrorBranch(string streamName)
		{
			string leaf = streamName.TrimEnd('/');
			leaf = leaf.Substring(leaf.LastIndexOf('/') + 1);
			return leaf.Equals("Main", StringComparison.OrdinalIgnoreCase) ? "main" : leaf;
		}

		/// <summary>
		/// Depot of a stream path (//Depot/Main is Depot)
		/// </summary>
		public static string GetDepotName(string streamName)
		{
			string trimmed = streamName.TrimStart('/');
			int slash = trimmed.IndexOf('/', StringComparison.Ordinal);
			return (slash >= 0) ? trimmed.Substring(0, slash) : trimmed;
		}

		/// <summary>
		/// The Lore mirror configured for a workspace's stream, or null (then Lore mode isn't offered). The most specific setting wins:
		/// <list type="number">
		/// <item>the user's mirror for the stream (a LoreMirrors entry whose Depot is a stream path, eg. //Depot/Dev-Secure)</item>
		/// <item>the project's mirror for the stream ([Lore] +StreamRemote=(Stream="//Depot/Dev-Secure", Remote="..."), eg. in
		/// Build/UnrealGameSync.ini), for a stream mirrored in a repository of its own</item>
		/// <item>the user's mirror for the stream's depot (a LoreMirrors entry whose Depot is a depot name, eg. Depot)</item>
		/// <item>the project's mirror ([Lore] Remote=)</item>
		/// </list>
		/// </summary>
		public static string? GetConfiguredRemote(string? streamName, ConfigFile? projectConfig, IEnumerable<LoreMirrorSettings>? userMirrors)
		{
			if (streamName != null)
			{
				string depot = GetDepotName(streamName);

				string? streamRemote = GetStreamSpecificRemote(streamName, projectConfig, userMirrors);
				if (streamRemote != null)
				{
					return streamRemote;
				}

				LoreMirrorSettings? userDepotMirror = userMirrors?.FirstOrDefault(x => !IsStreamPath(x.Depot) && x.Depot.Trim().TrimStart('/').Equals(depot, StringComparison.OrdinalIgnoreCase) && !String.IsNullOrWhiteSpace(x.Remote));
				if (userDepotMirror != null)
				{
					return userDepotMirror.Remote.Trim();
				}
			}
			string? remote = projectConfig?.GetValue("Lore.Remote", null);
			return String.IsNullOrWhiteSpace(remote) ? null : remote.Trim();
		}

		// The mirror set for this one stream (the user's entry for it, then the project's [Lore] +StreamRemote=), or null
		static string? GetStreamSpecificRemote(string streamName, ConfigFile? projectConfig, IEnumerable<LoreMirrorSettings>? userMirrors)
		{
			string stream = NormalizeStreamName(streamName);
			LoreMirrorSettings? userStreamMirror = userMirrors?.FirstOrDefault(x => IsStreamPath(x.Depot) && NormalizeStreamName(x.Depot).Equals(stream, StringComparison.OrdinalIgnoreCase) && !String.IsNullOrWhiteSpace(x.Remote));
			return (userStreamMirror != null) ? userStreamMirror.Remote.Trim() : GetProjectStreamRemote(stream, projectConfig);
		}

		/// <summary>
		/// Why a workspace in Lore mode, syncing from <paramref name="currentRemote"/>, can't switch from <paramref name="currentStream"/> to
		/// <paramref name="targetStream"/> of the same depot, or null if it can. Only a stream with a mirror of its own (eg. //Depot/Dev-Secure
		/// in its own repository), on either side, is checked; between the depot's other streams, switching works as before whatever the
		/// workspace's mirror URL looks like.
		/// </summary>
		public static string? GetStreamSwitchMirrorConflict(string? currentStream, string targetStream, string? currentRemote, ConfigFile? projectConfig, IEnumerable<LoreMirrorSettings>? userMirrors)
		{
			bool hasOwnMirror = GetStreamSpecificRemote(targetStream, projectConfig, userMirrors) != null || (currentStream != null && GetStreamSpecificRemote(currentStream, projectConfig, userMirrors) != null);
			if (!hasOwnMirror)
			{
				return null;
			}
			string? targetRemote = GetConfiguredRemote(targetStream, projectConfig, userMirrors);
			if (IsSameRemote(targetRemote, currentRemote))
			{
				return null;
			}
			return $"{targetStream} is mirrored in {targetRemote}, not in the workspace's Lore mirror ({currentRemote}); switch the workspace to Perforce mode to use it.";
		}

		// The project's [Lore] +StreamRemote= entry for a stream (normalized), or null
		static string? GetProjectStreamRemote(string stream, ConfigFile? projectConfig)
		{
			string[]? entries = projectConfig?.GetValues("Lore.StreamRemote", null);
			if (entries != null)
			{
				foreach (string entry in entries)
				{
					ConfigObject obj = new ConfigObject(entry);
					string? entryStream = obj.GetValue("Stream", null);
					string? entryRemote = obj.GetValue("Remote", null);
					if (!String.IsNullOrWhiteSpace(entryStream) && !String.IsNullOrWhiteSpace(entryRemote) && NormalizeStreamName(entryStream).Equals(stream, StringComparison.OrdinalIgnoreCase))
					{
						return entryRemote.Trim();
					}
				}
			}
			return null;
		}

		/// <summary>
		/// Whether two mirror URLs name the same repository (ignoring case, the scheme and a trailing slash); a missing one matches any
		/// </summary>
		public static bool IsSameRemote(string? remote, string? otherRemote)
		{
			if (String.IsNullOrWhiteSpace(remote) || String.IsNullOrWhiteSpace(otherRemote))
			{
				return true;
			}
			return NormalizeRemote(remote).Equals(NormalizeRemote(otherRemote), StringComparison.OrdinalIgnoreCase);
		}

		static string NormalizeRemote(string remote)
		{
			string normalized = remote.Trim();
			int scheme = normalized.IndexOf("://", StringComparison.Ordinal);
			if (scheme >= 0)
			{
				normalized = normalized.Substring(scheme + 3);
			}
			return normalized.TrimEnd('/');
		}

		// Whether a mirror setting's Depot names a stream (//Depot/Stream) rather than a depot (Depot, //Depot)
		static bool IsStreamPath(string depotOrStream) => depotOrStream.Trim().Trim('/').Contains('/', StringComparison.Ordinal);

		// A stream path as //Depot/Stream, for comparisons
		static string NormalizeStreamName(string streamName) => "//" + streamName.Trim().Trim('/');

		/// <summary>
		/// Whether a workspace on this stream can switch to Lore mode: a mirror is configured for it
		/// </summary>
		public static bool IsLoreAvailable(string? streamName, ConfigFile? projectConfig, IEnumerable<LoreMirrorSettings>? userMirrors) => GetConfiguredRemote(streamName, projectConfig, userMirrors) != null;

		/// <summary>
		/// The mirror a workspace uses: the one it was switched to Lore mode with, else the configured one; null if neither
		/// </summary>
		public static string? GetRemote(UserWorkspaceSettings? workspaceSettings, string? streamName, ConfigFile? projectConfig, IEnumerable<LoreMirrorSettings>? userMirrors)
		{
			string? remote = workspaceSettings?.Lore?.Remote;
			return String.IsNullOrEmpty(remote) ? GetConfiguredRemote(streamName, projectConfig, userMirrors) : remote;
		}

		/// <summary>
		/// Local path of the project file. A stream client maps the stream to its root one to one, as the Lore instance does.
		/// </summary>
		public static FileReference GetLocalProjectPath(UserWorkspaceSettings settings) => FileReference.Combine(settings.RootDir, (settings.BranchPath + settings.ProjectPath).TrimStart('/'));

		/// <summary>
		/// Creates the project info for a workspace in Lore mode from its settings and the files on disk (ProjectInfo.CreateAsync asks Perforce)
		/// </summary>
		/// <param name="settings">Workspace settings</param>
		/// <param name="fallbackStreamName">Stream to use if the Lore settings don't record one (the stream UGS last saw from Perforce)</param>
		/// <param name="cancellationToken">Cancellation token</param>
		public static async Task<ProjectInfo> CreateProjectInfoAsync(UserWorkspaceSettings settings, string? fallbackStreamName, CancellationToken cancellationToken)
		{
			string? streamName = GetStreamName(settings, fallbackStreamName);
			if (streamName == null)
			{
				throw new UserErrorException("The workspace's Lore settings don't record its stream; run 'ugs backend lore' again to record it.");
			}

			string projectIdentifier = $"{streamName}/{(settings.BranchPath + settings.ProjectPath).TrimStart('/')}";
			FileReference localProjectPath = settings.LocalProjectPath ?? GetLocalProjectPath(settings);

			bool isEnterpriseProject = false;
			if (settings.ProjectPath.EndsWith(".uproject", StringComparison.OrdinalIgnoreCase) && FileReference.Exists(localProjectPath))
			{
				string text = await FileReference.ReadAllTextAsync(localProjectPath, cancellationToken);
				isEnterpriseProject = Utility.IsEnterpriseProjectFromText(text);
			}

			return new ProjectInfo(settings.RootDir, settings.ClientName, settings.BranchPath, settings.ProjectPath, localProjectPath.FullName, streamName, projectIdentifier, isEnterpriseProject);
		}

		/// <summary>
		/// Reads the project's UGS configuration from the files in the workspace, as WorkspaceUpdate.ReadProjectConfigFile does after a
		/// sync (without the injection scripts). Before a sync, UGS reads the depot's version instead: see <see cref="LoreConfigFiles.ReadProjectConfigFileAsync"/>.
		/// </summary>
		public static async Task<ConfigFile> ReadProjectConfigFileAsync(ProjectInfo project, ILogger logger, CancellationToken cancellationToken)
		{
			DirectoryInfo engineDir = DirectoryReference.Combine(project.LocalRootPath, "Engine").ToDirectoryInfo();
			List<FileInfo> localConfigFiles = Utility.GetLocalConfigPaths(engineDir, project.LocalFileName.ToFileInfo());

			ConfigFile projectConfig = new ConfigFile();
			foreach (FileInfo localConfigFile in localConfigFiles)
			{
				try
				{
					string[] lines = await File.ReadAllLinesAsync(localConfigFile.FullName, cancellationToken);
					projectConfig.Parse(lines, project.ProjectIdentifier);
					logger.LogDebug("Read config file from {FileName}", localConfigFile.FullName);
				}
				catch (Exception ex) when (ex is not OperationCanceledException)
				{
					logger.LogWarning(ex, "Failed to read config file from {FileName}", localConfigFile.FullName);
				}
			}

			SkipConfigInjection(projectConfig, project, logger);
			return projectConfig;
		}

		/// <summary>
		/// Dynamic config injection scripts (IniDynamicInjection) query Perforce for the client and the stream themselves, and only add
		/// settings for UEFN projects, so Lore mode doesn't run them
		/// </summary>
		public static void SkipConfigInjection(ConfigFile projectConfig, ProjectInfo project, ILogger logger)
		{
			string[] injectLines = projectConfig.GetValues("IniDynamicInjection.Inject", Array.Empty<string>(), project.ProjectIdentifier);
			if (injectLines.Length > 0)
			{
				if (project.IsUEFNProject)
				{
					logger.LogWarning("Skipping {Count} config injection script(s): they need Perforce, and UEFN projects aren't supported in Lore mode yet.", injectLines.Length);
				}
				else
				{
					logger.LogDebug("Skipping {Count} config injection script(s) in Lore mode; they only add UEFN project settings.", injectLines.Length);
				}
			}
		}

		/// <summary>
		/// Reads the quick-select stream list (Options.QuickSelectStreamList, a depot path) from the workspace or the mirror. Lists
		/// outside the workspace's stream aren't available in Lore mode.
		/// </summary>
		public static async Task<IReadOnlyList<string>?> ReadProjectStreamFilterAsync(LoreSession? session, ConfigFile projectConfigFile, ProjectInfo project, ILogger logger, CancellationToken cancellationToken)
		{
			string? streamListDepotPath = projectConfigFile.GetValue("Options.QuickSelectStreamList", null);
			if (streamListDepotPath == null)
			{
				return null;
			}

			string? streamName = project.StreamName;
			if (streamName == null || !streamListDepotPath.StartsWith(streamName + "/", StringComparison.OrdinalIgnoreCase))
			{
				logger.LogInformation("The quick-select stream list {Path} is outside the workspace's stream, so it isn't available in Lore mode.", streamListDepotPath);
				return null;
			}

			string relativePath = streamListDepotPath.Substring(streamName.Length + 1);
			FileReference localFile = FileReference.Combine(project.LocalRootPath, relativePath);
			string? text = null;
			if (FileReference.Exists(localFile))
			{
				text = await FileReference.ReadAllTextAsync(localFile, cancellationToken);
			}
			else if (session != null)
			{
				byte[]? data = await session.ReadFileAsync(relativePath, cancellationToken);
				text = (data == null) ? null : DecodeText(data);
			}
			return text?.Split('\n').Select(x => x.Trim()).Where(x => x.Length > 0).ToList().AsReadOnly();
		}

		/// <summary>
		/// Whether the branch is a licensee version: neither EpicInternal.txt file exists. Checks the workspace, then the mirror (the
		/// files may be outside the sync filter).
		/// </summary>
		public static async Task<bool> IsLicenseeVersionAsync(LoreSession session, ProjectInfo project, CancellationToken cancellationToken)
		{
			if (s_epicInternalFiles.Any(x => FileReference.Exists(FileReference.Combine(project.LocalRootPath, x))))
			{
				return false;
			}
			foreach (string file in s_epicInternalFiles)
			{
				if (await session.ReadFileAsync(file, cancellationToken) != null)
				{
					return false;
				}
			}
			return true;
		}

		/// <summary>
		/// Rewrites a version file from its content at the synced revision, as WorkspaceUpdate.UpdateVersionFile does from Perforce, but
		/// without removing the file from Perforce's have table (Perforce doesn't track the workspace in Lore mode)
		/// </summary>
		/// <param name="session">The workspace's Lore session</param>
		/// <param name="project">Project being synced</param>
		/// <param name="relativePath">Path relative to the stream root, eg. /Engine/Build/Build.version</param>
		/// <param name="update">Produces the new text from the text at the synced revision (lines joined with \n)</param>
		/// <param name="logger">Logger</param>
		/// <param name="cancellationToken">Cancellation token</param>
		public static async Task<bool> UpdateVersionFileAsync(LoreSession session, ProjectInfo project, string relativePath, Func<string, string> update, ILogger logger, CancellationToken cancellationToken)
		{
			byte[]? data;
			try
			{
				data = await session.ReadFileAsync(relativePath, cancellationToken);
			}
			catch (LoreException ex)
			{
				logger.LogInformation("Couldn't get the contents of {Path} at revision {Revision}: {Message}", relativePath, session.Target.Number, ex.Message);
				return false;
			}
			if (data == null)
			{
				logger.LogInformation("Ignoring {Path}; not found in the mirror.", relativePath);
				return true;
			}

			string text = String.Join("\n", SplitLines(DecodeText(data)));
			string newText = update(text);

			FileReference localFile = FileReference.Combine(project.LocalRootPath, relativePath.TrimStart('/'));
			try
			{
				if (FileReference.Exists(localFile) && await FileReference.ReadAllTextAsync(localFile, cancellationToken) == newText)
				{
					logger.LogInformation("Ignored {FileName}; contents haven't changed", localFile);
				}
				else
				{
					DirectoryReference.CreateDirectory(localFile.Directory);
					Utility.ForceDeleteFile(localFile.FullName);
					await FileReference.WriteAllTextAsync(localFile, newText, cancellationToken);
					logger.LogInformation("Written {FileName}", localFile);
				}
				return true;
			}
			catch (Exception ex) when (ex is not OperationCanceledException)
			{
				logger.LogError(ex, "Failed to write to {FileName}.", localFile);
				return false;
			}
		}

		/// <summary>
		/// Decodes a text file as UGS reads one from Perforce (File.ReadAllLines over p4 print's output): the encoding comes from the byte
		/// order mark, which is dropped (the mirror keeps utf8 files' BOM)
		/// </summary>
		public static string DecodeText(byte[] data)
		{
			using StreamReader reader = new StreamReader(new MemoryStream(data), Encoding.UTF8, detectEncodingFromByteOrderMarks: true);
			return reader.ReadToEnd();
		}

		/// <summary>
		/// Splits text into lines as File.ReadAllLines does: no line terminators, and no empty entry after a final newline
		/// </summary>
		public static List<string> SplitLines(string text)
		{
			List<string> lines = new List<string>();
			using StringReader reader = new StringReader(text);
			for (string? line; (line = reader.ReadLine()) != null;)
			{
				lines.Add(line);
			}
			return lines;
		}
	}
}
