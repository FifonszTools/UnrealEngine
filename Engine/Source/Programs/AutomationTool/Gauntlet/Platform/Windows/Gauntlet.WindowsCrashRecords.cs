// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Management;
using System.Runtime.InteropServices;
using System.Security;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Xml;
using System.Xml.Linq;
using Microsoft.Win32;

namespace Gauntlet
{
	/// <summary>
	/// Reads what Windows recorded about a crashed process after it has exited. A process that dies through a fail-fast
	/// (0xC0000409) skips the engine's crash handler, so it writes no crash report, callstack or log line. Windows Error
	/// Reporting still logs an Application Error event, usually leaves a report folder, and writes a dump when the machine
	/// configures LocalDumps.
	/// </summary>
	public static class WindowsCrashRecords
	{
		/// <summary>
		/// An Application Error (Event ID 1000) entry from the Windows Application event log
		/// </summary>
		public class ApplicationErrorEvent
		{
			public string AppName { get; init; }
			public string AppPath { get; init; }
			public string ModuleName { get; init; }
			public string ModuleVersion { get; init; }
			public string ModulePath { get; init; }
			public uint ExceptionCode { get; init; }
			public ulong FaultingOffset { get; init; }

			/// <summary>
			/// Parsed from the event's hex value; 0 when the event has none
			/// </summary>
			public int ProcessId { get; init; }

			/// <summary>
			/// From the event's FILETIME; null when the event has none, so an earlier holder of a reused pid can be told apart
			/// </summary>
			public DateTime? ProcessCreationTimeUtc { get; init; }

			/// <summary>
			/// Matches the IntegratorReportIdentifier in the crash's Report.wer
			/// </summary>
			public string ReportId { get; init; }

			/// <summary>
			/// The Event element as wevtutil printed it; saved as ApplicationError.xml
			/// </summary>
			public string Xml { get; init; }
		}

		/// <summary>
		/// Ctrl-C exit status. The engine's console handler terminates with it, so it has the shape of a crash code but
		/// leaves no crash record.
		/// </summary>
		private const uint StatusControlCExit = 0xC000013A;

		/// <summary>
		/// Exception code of every fail-fast, whatever its cause; the cause is the fail-fast code in the report
		/// </summary>
		private const uint StatusStackBufferOverrun = 0xC0000409;

		/// <summary>
		/// Set in an NTSTATUS of warning (0x8...) or error (0xC..., 0xE... with the customer bit) severity
		/// </summary>
		private const uint StatusSeverityWarningOrErrorBit = 0x80000000;

		/// <summary>
		/// Always clear in a real NTSTATUS; set in -1 and other non-status exit codes
		/// </summary>
		private const uint StatusReservedBit = 0x10000000;

		/// <summary>
		/// Event 1000 data in the order Windows writes it. Older Windows versions write the values without names.
		/// </summary>
		private static readonly string[] ApplicationErrorFields =
		{
			"AppName", "AppVersion", "AppTimeStamp", "ModuleName", "ModuleVersion", "ModuleTimeStamp", "ExceptionCode",
			"FaultingOffset", "ProcessId", "ProcessCreationTime", "AppPath", "ModulePath", "IntegratorReportId"
		};

		/// <summary>
		/// Fail-fast codes from winnt.h that a crash in game code is likely to report
		/// </summary>
		private static readonly Dictionary<ulong, string> FailFastCodeNames = new Dictionary<ulong, string>
		{
			{ 0, "FAST_FAIL_LEGACY_GS_VIOLATION" },
			{ 1, "FAST_FAIL_VTGUARD_CHECK_FAILURE" },
			{ 2, "FAST_FAIL_STACK_COOKIE_CHECK_FAILURE" },
			{ 3, "FAST_FAIL_CORRUPT_LIST_ENTRY" },
			{ 4, "FAST_FAIL_INCORRECT_STACK" },
			{ 5, "FAST_FAIL_INVALID_ARG" },
			{ 6, "FAST_FAIL_GS_COOKIE_INIT" },
			{ 7, "FAST_FAIL_FATAL_APP_EXIT" },
			{ 8, "FAST_FAIL_RANGE_CHECK_FAILURE" },
			{ 10, "FAST_FAIL_GUARD_ICALL_CHECK_FAILURE" },
			{ 11, "FAST_FAIL_GUARD_WRITE_CHECK_FAILURE" },
			{ 14, "FAST_FAIL_INVALID_REFERENCE_COUNT" },
			{ 21, "FAST_FAIL_INVALID_EXCEPTION_CHAIN" },
			{ 35, "FAST_FAIL_UNEXPECTED_HEAP_EXCEPTION" },
			{ 36, "FAST_FAIL_INVALID_LOCK_STATE" },
			{ 50, "FAST_FAIL_HEAP_METADATA_CORRUPTION" },
		};

		/// <summary>
		/// True for the NTSTATUS an unhandled exception kills a process with (0xC0000005, 0xC0000409, 0xE06D7363, 0x80000003); never for the engine's own 1/3, Gauntlet's -1 or Ctrl-C
		/// </summary>
		public static bool IsCrashExitCode(int ExitCode)
		{
			uint Status = unchecked((uint)ExitCode);
			return (Status & StatusSeverityWarningOrErrorBit) != 0 && (Status & StatusReservedBit) == 0 && Status != StatusControlCExit;
		}

		public static bool IsFailFast(uint ExceptionCode)
		{
			return ExceptionCode == StatusStackBufferOverrun;
		}

		/// <summary>
		/// Reads the newest 100 Application Error events logged at or after SinceUtc, newest first; false when wevtutil could not run, failed or outran Timeout, which a retry will not change
		/// </summary>
		public static bool TryQueryApplicationErrorEvents(DateTime SinceUtc, TimeSpan Timeout, out List<ApplicationErrorEvent> Events)
		{
			Events = new List<ApplicationErrorEvent>();
			string Since = SinceUtc.ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ss.fffZ", CultureInfo.InvariantCulture);
			string Query = $"*[System[Provider[@Name='Application Error'] and (EventID=1000) and TimeCreated[@SystemTime>='{Since}']]]";

			// ArgumentList passes the query untouched; Utils.RunLocalProcessAndReturnStdOut turns its single quotes into double quotes
			ProcessStartInfo StartInfo = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory, "wevtutil.exe"))
			{
				UseShellExecute = false,
				RedirectStandardOutput = true,
				RedirectStandardError = true,
				CreateNoWindow = true
			};
			// The newest 100 since launch, newest first: the role's event is among them, and a host's unrelated ones are not read without end
			foreach (string Argument in new[] { "qe", "Application", "/rd:true", "/c:100", "/f:xml", "/q:" + Query })
			{
				StartInfo.ArgumentList.Add(Argument);
			}

			Process Wevtutil;
			try
			{
				Wevtutil = Process.Start(StartInfo);
			}
			catch (Exception Ex) when (Ex is Win32Exception || Ex is InvalidOperationException)
			{
				Log.Verbose("Could not start wevtutil: {Message}", Ex.Message);
				return false;
			}

			using (Wevtutil)
			{
				Task<string> ErrorOutput = Wevtutil.StandardError.ReadToEndAsync();
				Task<string> Output = Wevtutil.StandardOutput.ReadToEndAsync();
				if (!Wevtutil.WaitForExit((int)Math.Max(0, Timeout.TotalMilliseconds)))
				{
					try
					{
						Wevtutil.Kill(true);
					}
					catch (Exception Ex) when (Ex is Win32Exception || Ex is InvalidOperationException || Ex is AggregateException)
					{
						Log.Verbose("Could not stop wevtutil: {Message}", Ex.Message);
					}

					// An answer that arrived while wevtutil was being stopped still counts
					if (!Wevtutil.HasExited || Wevtutil.ExitCode != 0)
					{
						Log.Verbose("wevtutil did not answer within {Timeout}; no Application Error events were read", Timeout);
						return false;
					}
				}
				else if (Wevtutil.ExitCode != 0)
				{
					Log.Verbose("wevtutil failed to query the Application event log (exit code {ExitCode}): {Error}", Wevtutil.ExitCode, ErrorOutput.Result.Trim());
					return false;
				}

				// Output that is not XML is a failed read, not an empty log
				return TryParseApplicationErrorEvents(Output.Result, out Events);
			}
		}

		/// <summary>
		/// Parses what 'wevtutil qe /f:xml' prints, which is Event elements with no root element around them; empty when it is not XML
		/// </summary>
		public static List<ApplicationErrorEvent> ParseApplicationErrorEvents(string WevtutilXml)
		{
			TryParseApplicationErrorEvents(WevtutilXml, out List<ApplicationErrorEvent> Events);
			return Events;
		}

		/// <summary>
		/// As above; false, with no events, when the output is not XML (nothing printed is an empty log, and true)
		/// </summary>
		public static bool TryParseApplicationErrorEvents(string WevtutilXml, out List<ApplicationErrorEvent> Events)
		{
			Events = new List<ApplicationErrorEvent>();
			if (string.IsNullOrWhiteSpace(WevtutilXml))
			{
				return true;
			}

			XElement Root;
			try
			{
				Root = XElement.Parse("<Events>" + WevtutilXml + "</Events>");
			}
			catch (XmlException Ex)
			{
				Log.Verbose("wevtutil did not print XML ({Message}): {Output}", Ex.Message, WevtutilXml.Length > 200 ? WevtutilXml.Substring(0, 200) : WevtutilXml);
				return false;
			}

			// Output that is not Event elements (a message in plain text parses as text inside the wrapper) is a failed read as well
			List<XElement> EventElements = Root.Elements().Where(Element => Element.Name.LocalName == "Event").ToList();
			if (EventElements.Count == 0)
			{
				Log.Verbose("wevtutil did not print events: {Output}", WevtutilXml.Length > 200 ? WevtutilXml.Substring(0, 200) : WevtutilXml);
				return false;
			}

			foreach (XElement Event in EventElements)
			{
				List<XElement> Data = Event.Descendants().Where(Element => Element.Name.LocalName == "Data").ToList();
				bool bNamedData = Data.Any(Element => Element.Attribute("Name") != null);

				string GetField(string FieldName)
				{
					if (bNamedData)
					{
						return Data.FirstOrDefault(Element => (string)Element.Attribute("Name") == FieldName)?.Value ?? string.Empty;
					}

					int Index = Array.IndexOf(ApplicationErrorFields, FieldName);
					return Index < Data.Count ? Data[Index].Value : string.Empty;
				}

				Events.Add(new ApplicationErrorEvent
				{
					AppName = GetField("AppName"),
					AppPath = GetField("AppPath"),
					ModuleName = GetField("ModuleName"),
					ModuleVersion = GetField("ModuleVersion"),
					ModulePath = GetField("ModulePath"),
					ExceptionCode = (uint)ParseHex(GetField("ExceptionCode")),
					FaultingOffset = ParseHex(GetField("FaultingOffset")),
					ProcessId = (int)ParseHex(GetField("ProcessId")),
					ProcessCreationTimeUtc = ParseFileTime(GetField("ProcessCreationTime")),
					ReportId = GetField("IntegratorReportId"),
					Xml = Event.ToString()
				});
			}

			return true;
		}

		/// <summary>
		/// This role's event: the newest for AppName, of the launched pid when known; a process created at another time than StartedUtc (or before SinceUtc when StartedUtc is unknown) is another holder of the pid or name
		/// </summary>
		public static ApplicationErrorEvent SelectCrashEvent(IEnumerable<ApplicationErrorEvent> Events, int LaunchedProcessId, string AppName, DateTime SinceUtc, DateTime? StartedUtc = null)
		{
			IEnumerable<ApplicationErrorEvent> ThisProcess = Events.Where(Event => string.Equals(Event.AppName, AppName, StringComparison.OrdinalIgnoreCase)
				&& (Event.ProcessCreationTimeUtc == null || (StartedUtc != null ? Event.ProcessCreationTimeUtc == StartedUtc : Event.ProcessCreationTimeUtc >= SinceUtc)));
			return ThisProcess.FirstOrDefault(Event => LaunchedProcessId == 0 || Event.ProcessId == LaunchedProcessId);
		}

		/// <summary>
		/// Slack on the launch-time filters: a volume with coarse file times (FAT, 2 s) can date a file written after the launch before it
		/// </summary>
		private static readonly TimeSpan FileTimeTolerance = TimeSpan.FromSeconds(2);

		/// <summary>
		/// The report folder matching the event's ReportId (or, without one, the newest for AppName) with its parsed Report.wer; ReportValues is empty when none matched
		/// </summary>
		public static DirectoryInfo FindWerReport(string ReportId, string AppName, DateTime SinceUtc, out Dictionary<string, string> ReportValues)
		{
			string[] StoreRoots =
			{
				Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Microsoft", "Windows", "WER"),
				Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "Microsoft", "Windows", "WER")
			};

			// Windows moves a report from the queue to the archive once; a listed report gone by the time it is read was moved after the archive listing, so the stores are listed once more
			for (int Listing = 1; Listing <= 2; Listing++)
			{
				List<DirectoryInfo> Candidates = new List<DirectoryInfo>();
				foreach (string Store in StoreRoots.SelectMany(Root => new[] { Path.Combine(Root, "ReportQueue"), Path.Combine(Root, "ReportArchive") }))
				{
					try
					{
						if (Directory.Exists(Store))
						{
							Candidates.AddRange(new DirectoryInfo(Store).EnumerateDirectories().Where(Report => Report.LastWriteTimeUtc >= SinceUtc - FileTimeTolerance));
						}
					}
					catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
					{
						Log.Verbose("Unable to read the Windows Error Reporting store {Store}: {Message}", Store, Ex.Message);
					}
				}

				foreach (DirectoryInfo Report in Candidates.OrderByDescending(Report => Report.LastWriteTimeUtc))
				{
					ReportValues = ReadWerReport(Report);
					bool bMatches = string.IsNullOrEmpty(ReportId)
						? string.Equals(ReportValues.GetValueOrDefault("NsAppName"), AppName, StringComparison.OrdinalIgnoreCase)
						: string.Equals(ReportValues.GetValueOrDefault("IntegratorReportIdentifier"), ReportId, StringComparison.OrdinalIgnoreCase);
					if (bMatches)
					{
						return Report;
					}
				}

				if (Candidates.All(Report => Directory.Exists(Report.FullName)))
				{
					break;
				}
			}

			ReportValues = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
			return null;
		}

		/// <summary>
		/// Reads a report folder's Report.wer, which Windows writes as UTF-16 Key=Value lines
		/// </summary>
		public static Dictionary<string, string> ReadWerReport(DirectoryInfo Report)
		{
			string ReportFile = Path.Combine(Report.FullName, "Report.wer");
			try
			{
				return File.Exists(ReportFile)
					? ParseWerReport(File.ReadAllText(ReportFile, Encoding.Unicode))
					: new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				Log.Verbose("Unable to read {ReportFile}: {Message}", ReportFile, Ex.Message);
				return new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
			}
		}

		public static Dictionary<string, string> ParseWerReport(string ReportText)
		{
			Dictionary<string, string> Values = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
			foreach (string Line in ReportText.Split('\n'))
			{
				int Separator = Line.IndexOf('=');
				if (Separator > 0)
				{
					Values[Line.Substring(0, Separator).Trim()] = Line.Substring(Separator + 1).Trim();
				}
			}

			return Values;
		}

		/// <summary>
		/// Returns a report signature value by its name (e.g. "Exception Data"). Report.wer stores signatures as numbered
		/// Sig[N].Name / Sig[N].Value pairs.
		/// </summary>
		public static string GetWerSignature(Dictionary<string, string> ReportValues, string SignatureName)
		{
			foreach (KeyValuePair<string, string> Entry in ReportValues)
			{
				if (Entry.Key.StartsWith("Sig[", StringComparison.OrdinalIgnoreCase)
					&& Entry.Key.EndsWith("].Name", StringComparison.OrdinalIgnoreCase)
					&& string.Equals(Entry.Value, SignatureName, StringComparison.OrdinalIgnoreCase))
				{
					string ValueKey = Entry.Key.Substring(0, Entry.Key.Length - "Name".Length) + "Value";
					return ReportValues.GetValueOrDefault(ValueKey);
				}
			}

			return null;
		}

		/// <summary>
		/// Describes the fail-fast code that a 0xC0000409 report stores as its "Exception Data" signature, e.g.
		/// "2 (FAST_FAIL_STACK_COOKIE_CHECK_FAILURE)"
		/// </summary>
		public static string DescribeFailFastCode(string ExceptionData)
		{
			if (string.IsNullOrEmpty(ExceptionData))
			{
				return null;
			}

			if (!TryParseHex(ExceptionData, out ulong Code))
			{
				return $"{ExceptionData.Trim()} (not a code)";
			}

			return FailFastCodeNames.TryGetValue(Code, out string Name) ? $"{Code} ({Name})" : Code.ToString(CultureInfo.InvariantCulture);
		}

		/// <summary>
		/// The folder LocalDumps writes AppName's dumps to, or null when the machine has no LocalDumps key for it and Windows writes no dump
		/// </summary>
		public static DirectoryInfo GetLocalDumpFolder(string AppName)
		{
			const string LocalDumpsKey = @"SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps";
			if (!OperatingSystem.IsWindows())
			{
				return null;
			}

			// A per-application key's values override the machine-wide key's
			bool bConfigured = false;
			string Folder = null;
			foreach (string KeyName in new[] { LocalDumpsKey + "\\" + AppName, LocalDumpsKey })
			{
				try
				{
					using RegistryKey Key = Registry.LocalMachine.OpenSubKey(KeyName);
					if (Key != null)
					{
						bConfigured = true;
						Folder ??= Key.GetValue("DumpFolder") as string;
					}
				}
				catch (Exception Ex) when (Ex is SecurityException || Ex is IOException || Ex is UnauthorizedAccessException)
				{
					Log.Verbose("Unable to read HKLM\\{Key}: {Message}", KeyName, Ex.Message);
				}
			}

			if (!bConfigured)
			{
				return null;
			}

			return new DirectoryInfo(string.IsNullOrEmpty(Folder)
				? Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "CrashDumps")
				: Environment.ExpandEnvironmentVariables(Folder));
		}

		/// <summary>
		/// The dumps LocalDumps finished writing for this crash at or after SinceUtc: the given process's dump, or without a process id every dump of AppName, newest first
		/// </summary>
		public static List<FileInfo> FindLocalDumps(DirectoryInfo DumpFolder, string AppName, int ProcessId, DateTime SinceUtc)
		{
			string Pattern = ProcessId != 0 ? $"{AppName}.{ProcessId}.dmp" : $"{AppName}.*.dmp";
			try
			{
				// WerFault creates the folder with the first dump, after a DirectoryInfo made earlier cached its absence
				DumpFolder.Refresh();
				if (!DumpFolder.Exists)
				{
					return new List<FileInfo>();
				}

				return DumpFolder.EnumerateFiles(Pattern)
					.Where(Dump => Dump.LastWriteTimeUtc >= SinceUtc - FileTimeTolerance && IsReleased(Dump))
					.OrderByDescending(Dump => Dump.LastWriteTimeUtc)
					.ToList();
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				Log.Verbose("Unable to read the LocalDumps folder {DumpFolder}: {Message}", DumpFolder.FullName, Ex.Message);
				return new List<FileInfo>();
			}
		}

		/// <summary>
		/// The given process's LocalDumps dump once the looks have run out, found and classified in one pass: bHeld says WerFault is still writing it, so the summary can name it as not saved; null when there is none
		/// </summary>
		public static FileInfo FindLocalDump(DirectoryInfo DumpFolder, string AppName, int ProcessId, DateTime SinceUtc, out bool bHeld)
		{
			bHeld = false;
			if (ProcessId == 0)
			{
				return null;
			}
			try
			{
				DumpFolder.Refresh();
				if (!DumpFolder.Exists)
				{
					return null;
				}
				FileInfo Dump = DumpFolder.EnumerateFiles($"{AppName}.{ProcessId}.dmp").FirstOrDefault(Candidate => Candidate.LastWriteTimeUtc >= SinceUtc - FileTimeTolerance);
				bHeld = Dump != null && !IsReleased(Dump);
				return Dump;
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				Log.Verbose("Unable to read the LocalDumps folder {DumpFolder}: {Message}", DumpFolder.FullName, Ex.Message);
				return null;
			}
		}

		/// <summary>
		/// False until Report.wer and every file it lists are in the folder and WerFault has released them all, so a later look takes the report complete; a report Windows has archived is as complete as it will get
		/// </summary>
		public static bool IsReleased(DirectoryInfo Report)
		{
			try
			{
				FileInfo Manifest = new FileInfo(Path.Combine(Report.FullName, "Report.wer"));
				if (!Manifest.Exists || !IsReleased(Manifest))
				{
					return false;
				}

				// Windows drops the files it sent when it archives the report
				return (IsArchived(Report) || ListedFiles(Report).All(ListedFile => ListedFile.Exists)) && Report.EnumerateFiles().All(IsReleased);
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				return false;
			}
		}

		private static bool IsArchived(DirectoryInfo Report)
		{
			return string.Equals(Report.Parent?.Name, "ReportArchive", StringComparison.OrdinalIgnoreCase);
		}

		/// <summary>
		/// The files Report.wer names as File[N].Path (File[N].Original.Path is where each came from), as they would lie in the report folder
		/// </summary>
		private static IEnumerable<FileInfo> ListedFiles(DirectoryInfo Report)
		{
			return ParseWerReport(File.ReadAllText(Path.Combine(Report.FullName, "Report.wer"), Encoding.Unicode))
				.Where(Entry => Regex.IsMatch(Entry.Key, @"^File\[\d+\]\.Path$", RegexOptions.IgnoreCase))
				.Select(Entry => new FileInfo(Path.Combine(Report.FullName, Path.GetFileName(Entry.Value))));
		}

		/// <summary>
		/// False while WerFault still has the dump open for writing, so a later look takes it complete
		/// </summary>
		private static bool IsReleased(FileInfo Dump)
		{
			try
			{
				using FileStream Stream = Dump.Open(FileMode.Open, FileAccess.Read, FileShare.Read);
				// The length and times read at the listing are stale once WerFault closed the file
				Dump.Refresh();
				return true;
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				return false;
			}
		}

		/// <summary>
		/// A record file past this size (a full-memory dump) stays where Windows wrote it and is named as not saved; the copy would hold the executor lock
		/// </summary>
		public const long MaxCopyBytes = 1L << 30;

		/// <summary>
		/// Copies a report folder to Destination and returns the paths written; a heap dump (gigabytes) is left out by design, a file past MaxFileBytes, one WerFault still holds or one that fails to copy is returned in Skipped. Abandoned, once signalled, ends the copy with the file in hand left as .partial; a caller that gave up lists what was published while holding PublishLock, and nothing is published after that
		/// </summary>
		public static List<string> CopyReportFiles(DirectoryInfo Report, string Destination, long MaxFileBytes, out List<string> Skipped, CancellationToken Abandoned = default, object PublishLock = null)
		{
			List<string> Copied = new List<string>();
			Skipped = new List<string>();
			List<FileInfo> ReportFiles;
			try
			{
				Directory.CreateDirectory(Destination);
				ReportFiles = Report.EnumerateFiles().ToList();
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				Log.Info("Could not read the Windows Error Reporting folder {Report}: {Message}", Report.FullName, Ex.Message);
				// A folder Windows moved is found again by the caller; one that is there but cannot be read is a lost record
				if (Directory.Exists(Report.FullName))
				{
					Skipped.Add(Report.FullName);
				}
				return Copied;
			}

			foreach (FileInfo ReportFile in ReportFiles)
			{
				// A caller that stopped waiting has named the report as not saved; nothing more goes under a final name
				if (Abandoned.IsCancellationRequested)
				{
					break;
				}
				string Target = Path.Combine(Destination, ReportFile.Name);
				try
				{
					if (ReportFile.Extension.Equals(".hdmp", StringComparison.OrdinalIgnoreCase))
					{
						Log.Info("Skipping heap dump {ReportFile} ({Size} bytes)", ReportFile.FullName, ReportFile.Length);
						continue;
					}
					// The size is read again here: WerFault may still be appending to a file the enumeration saw smaller; a file Windows moved away meanwhile is skipped like a failed copy
					ReportFile.Refresh();
					if (ReportFile.Length > MaxFileBytes)
					{
						Log.Info("Report file {ReportFile} ({Size} bytes) is past {Limit} bytes and stays where Windows wrote it", ReportFile.FullName, ReportFile.Length, MaxFileBytes);
						Skipped.Add(ReportFile.FullName);
						continue;
					}
					// Under a .partial name until whole: a copy the caller gave up waiting for leaves nothing under the final name
					string Partial = Target + ".partial";
					ReportFile.CopyTo(Partial, true);
					// The size is checked on the copy as well: WerFault may have appended past the limit after the check above
					if (new FileInfo(Partial).Length > MaxFileBytes)
					{
						File.Delete(Partial);
						Log.Info("Report file {ReportFile} grew past {Limit} bytes while being copied and stays where Windows wrote it", ReportFile.FullName, MaxFileBytes);
						Skipped.Add(ReportFile.FullName);
						continue;
					}
					// The check and the publication are one step under the lock the giver-up lists under
					lock (PublishLock ?? Copied)
					{
						if (Abandoned.IsCancellationRequested)
						{
							break;
						}
						File.Move(Partial, Target, true);
						Copied.Add(Target);
					}
				}
				catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
				{
					Log.Info("Could not copy {ReportFile}: {Message}", ReportFile.FullName, Ex.Message);
					Skipped.Add(ReportFile.FullName);
				}
			}

			// A file Report.wer lists that was neither copied nor named above is lost too: WerFault never wrote it (the looks ran out first) or wrote it after the folder was listed; an archived report has shed its files by design
			if (ReportFiles.Any(ReportFile => ReportFile.Name.Equals("Report.wer", StringComparison.OrdinalIgnoreCase)) && !IsArchived(Report))
			{
				try
				{
					HashSet<string> Named = new HashSet<string>(Copied.Select(Path.GetFileName).Concat(Skipped.Select(Path.GetFileName)), StringComparer.OrdinalIgnoreCase);
					Skipped.AddRange(ListedFiles(Report)
						.Where(Listed => !Named.Contains(Listed.Name) && !Listed.Extension.Equals(".hdmp", StringComparison.OrdinalIgnoreCase))
						.Select(Listed => Listed.FullName));
				}
				catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
				{
					Log.Verbose("Could not read the file list of {Report}: {Message}", Report.FullName, Ex.Message);
				}
			}

			return Copied;
		}

		/// <summary>
		/// Bound on the WMI connection and query for WerFault command lines; a wedged WMI service must not hold a kill
		/// </summary>
		public static readonly TimeSpan WmiQueryTimeout = TimeSpan.FromSeconds(10);

		/// <summary>
		/// How long a kill waits on the question between looks at whether the run was cancelled
		/// </summary>
		private static readonly TimeSpan WmiWaitSlice = TimeSpan.FromMilliseconds(250);

		/// <summary>
		/// Set once WMI failed to answer within WmiQueryTimeout; the process does not ask again, so a wedged service costs one abandoned query, not one per kill
		/// </summary>
		private static volatile bool bWmiUnresponsive;

		/// <summary>
		/// The question in flight and when it was asked, shared by kills asking at the same time so a wedged service is asked once, not once per kill; answered or given up, the next kill asks anew
		/// </summary>
		private static (Task<List<string>> Answer, long AskedAt) WerFaultQuestion;
		private static readonly object WerFaultQuestionLock = new object();

		/// <summary>
		/// True while a WerFault.exe is collecting the crash of ProcessId, asked of WMI within Timeout (at most WmiQueryTimeout) and for as long as Abandon, when given, says no; Windows holds the crashed process until it is done, so a kill then takes the crash code and the record with it
		/// </summary>
		public static bool IsWerFaultCollecting(int ProcessId, TimeSpan Timeout, Func<bool> Abandon = null)
		{
			if (ProcessId == 0 || !OperatingSystem.IsWindows() || bWmiUnresponsive)
			{
				return false;
			}

			// Every kill of a live role comes through here; WMI is asked only when a WerFault runs at all
			try
			{
				Process[] WerFaultProcesses = Process.GetProcessesByName("WerFault");
				bool bAnyWerFault = WerFaultProcesses.Length > 0;
				Array.ForEach(WerFaultProcesses, WerFault => WerFault.Dispose());
				if (!bAnyWerFault)
				{
					return false;
				}
			}
			catch (Exception Ex) when (Ex is InvalidOperationException || Ex is Win32Exception)
			{
				Log.Verbose("Could not list processes: {Message}", Ex.Message);
				return false;
			}

			// The connection and the query run apart from the kill, on a thread of their own so a busy pool cannot delay the question and have WMI blamed for it: past the bound the kill goes on and WMI's answer, whenever it comes, is dropped. A question another kill has in flight is joined, not asked beside; one asked before this kill began may predate this role's WerFault, so only a yes is taken from it and a no is asked once more
			long Began = Stopwatch.GetTimestamp();
			bool bAbandoned = false;
			// No question is waited on past its own WmiQueryTimeout, a joined one included: one that old and still unanswered ends the asking for the run, below
			TimeSpan LeftToWait(long AskedAt)
			{
				TimeSpan Mine = Timeout - Stopwatch.GetElapsedTime(Began);
				TimeSpan Its = WmiQueryTimeout - Stopwatch.GetElapsedTime(AskedAt);
				return Mine < Its ? Mine : Its;
			}
			while (Timeout - Stopwatch.GetElapsedTime(Began) > TimeSpan.Zero && !bAbandoned)
			{
				(Task<List<string>> Answer, long AskedAt) Question;
				lock (WerFaultQuestionLock)
				{
					if (WerFaultQuestion.Answer == null || WerFaultQuestion.Answer.IsCompleted)
					{
						// The time is taken before the question starts, so a kill that begins while it is being started counts as younger than it
						long AskedAt = Stopwatch.GetTimestamp();
						WerFaultQuestion = (Task.Factory.StartNew(QueryWerFaultCommandLines, CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default), AskedAt);
					}
					Question = WerFaultQuestion;
				}
				// Waited in slices, so a run cancelled meanwhile does not sit out the question
				bool bAnswered = false;
				bool bCollecting = false;
				try
				{
					for (TimeSpan Left = LeftToWait(Question.AskedAt); !bAnswered && Left > TimeSpan.Zero && !bAbandoned; Left = LeftToWait(Question.AskedAt))
					{
						bAnswered = Question.Answer.Wait(Left < WmiWaitSlice ? Left : WmiWaitSlice);
						bAbandoned = !bAnswered && Abandon != null && Abandon();
					}
					bCollecting = bAnswered && Question.Answer.Result.Any(CommandLine => WerFaultTargetsProcess(CommandLine, ProcessId));
				}
				catch (AggregateException Ex)
				{
					// The query catches what WMI throws; anything else is read as no answer, so the kill goes on
					Log.Verbose("The WerFault question for pid {ProcessId} failed: {Message}", ProcessId, Ex.InnerException?.Message ?? Ex.Message);
					return false;
				}
				if (!bAnswered)
				{
					// A question unanswered for a full WmiQueryTimeout is the last asked in this run; one given up sooner, on the caller's allowance or a cancelled run, says nothing about WMI and clears nothing another kill learned
					if (Stopwatch.GetElapsedTime(Question.AskedAt) >= WmiQueryTimeout)
					{
						bWmiUnresponsive = true;
					}
					break;
				}
				if (bCollecting)
				{
					return true;
				}
				if (Question.AskedAt >= Began)
				{
					return false;
				}
			}
			if (bAbandoned)
			{
				Log.Info("The run was cancelled before WMI answered whether a WerFault is collecting pid {ProcessId}; not waiting for it", ProcessId);
			}
			else
			{
				Log.Info("WMI did not answer within {Timeout} whether a WerFault is collecting pid {ProcessId}; not waiting for it", Timeout, ProcessId);
			}
			return false;
		}

		private static List<string> QueryWerFaultCommandLines()
		{
			List<string> CommandLines = new List<string>();
			try
			{
				System.Management.EnumerationOptions Bounded = new System.Management.EnumerationOptions { Timeout = WmiQueryTimeout, ReturnImmediately = true };
				using ManagementObjectSearcher Searcher = new ManagementObjectSearcher(new ManagementScope(), new ObjectQuery("SELECT CommandLine FROM Win32_Process WHERE Name = 'WerFault.exe'"), Bounded);
				using ManagementObjectCollection WerFaults = Searcher.Get();
				foreach (ManagementBaseObject WerFault in WerFaults)
				{
					using (WerFault)
					{
						CommandLines.Add(WerFault["CommandLine"] as string);
					}
				}
			}
			catch (Exception Ex) when (Ex is ManagementException || Ex is COMException || Ex is UnauthorizedAccessException || Ex is InvalidOperationException || Ex is PlatformNotSupportedException)
			{
				Log.Verbose("Could not list WerFault processes: {Message}", Ex.Message);
			}
			return CommandLines;
		}

		/// <summary>
		/// True when a WerFault command line ("WerFault.exe -u -p 5896 -s 1234") names ProcessId after -p
		/// </summary>
		public static bool WerFaultTargetsProcess(string CommandLine, int ProcessId)
		{
			if (string.IsNullOrEmpty(CommandLine))
			{
				return false;
			}

			string[] Arguments = CommandLine.Split((char[])null, StringSplitOptions.RemoveEmptyEntries);
			int PidArgument = Array.IndexOf(Arguments, "-p");
			return PidArgument >= 0 && PidArgument + 1 < Arguments.Length
				&& int.TryParse(Arguments[PidArgument + 1], NumberStyles.None, CultureInfo.InvariantCulture, out int Pid) && Pid == ProcessId;
		}

		/// <summary>
		/// Returns the frames of the STACK_TEXT section of a cdb analysis as "module!symbol+offset", without the address
		/// columns cdb prints in front of each frame ("child-sp ret-addr : args : module!symbol+offset")
		/// </summary>
		public static List<string> ParseCdbStack(string AnalysisOutput)
		{
			List<string> Stack = new List<string>();
			Match StackText = Regex.Match(AnalysisOutput ?? string.Empty, @"STACK_TEXT:.*", RegexOptions.IgnoreCase);
			if (!StackText.Success)
			{
				return Stack;
			}

			foreach (string Line in AnalysisOutput.Substring(StackText.Index + StackText.Length).Split('\n').Skip(1).Select(L => L.Trim()))
			{
				if (string.IsNullOrEmpty(Line))
				{
					break;
				}

				int Separator = Line.LastIndexOf(" : ", StringComparison.Ordinal);
				Stack.Add(Separator >= 0 ? Line.Substring(Separator + 3) : Line);
			}

			return Stack;
		}

		private static DateTime? ParseFileTime(string Value)
		{
			ulong FileTime = ParseHex(Value);
			try
			{
				return FileTime != 0 ? DateTime.FromFileTimeUtc((long)FileTime) : null;
			}
			catch (ArgumentOutOfRangeException)
			{
				return null;
			}
		}

		private static ulong ParseHex(string Value)
		{
			return TryParseHex(Value, out ulong Result) ? Result : 0;
		}

		private static bool TryParseHex(string Value, out ulong Result)
		{
			string Digits = Value.Trim();
			if (Digits.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
			{
				Digits = Digits.Substring(2);
			}

			return ulong.TryParse(Digits, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out Result);
		}
	}
}
