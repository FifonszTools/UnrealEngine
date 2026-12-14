// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Diagnostics;
using System.IO;
using AutomationTool;
using UnrealBuildTool;
using Gauntlet.Utils;
using static AutomationTool.ProcessResult;
using EpicGames.Core;
using System.ComponentModel;
using System.Runtime.ExceptionServices;
using System.Runtime.InteropServices;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using System.Text.RegularExpressions;
using UnrealBuildBase;

namespace Gauntlet
{
	/// <summary>
	/// Win32/64 implementation of a device to run applications
	/// </summary>
	public class TargetDeviceWindows : TargetDeviceDesktopCommon
	{
		/// <summary>
		/// Optional executable that bootstraps the build
		/// </summary>
		[AutoParam]
		public string Bootstrap { get; protected set; }
		
		public TargetDeviceWindows(string InName, string InCacheDir)
			: base(InName, InCacheDir)
		{
			Platform = UnrealTargetPlatform.Win64;
			RunOptions = CommandUtils.ERunOptions.NoWaitForExit | CommandUtils.ERunOptions.NoLoggingOfRunCommand;
		}

		public override void InstallBuild(UnrealAppConfig AppConfig)
		{
			if (AppConfig.Build is IWindowsSelfInstallingBuild SelfInstallingBuild)
			{
				SelfInstallingBuild.Install(AppConfig);
				return;
			}

			base.InstallBuild(AppConfig);
		}

		public override IAppInstall CreateAppInstall(UnrealAppConfig AppConfig)
		{
			IAppInstall Install;
			IBuild Build = AppConfig.Build;

			switch (AppConfig.Build)
			{
				case NativeStagedBuild:
					Install = CreateNativeStagedInstall(AppConfig, Build as NativeStagedBuild);
					break;
				case StagedBuild:
					Install = CreateStagedInstall(AppConfig, Build as StagedBuild);
					break;
				case EditorBuild:
					Install = CreateEditorInstall(AppConfig, Build as EditorBuild);
					break;
				case IWindowsSelfInstallingBuild:
					Install = CreateSelfInstall(AppConfig, Build as IWindowsSelfInstallingBuild);
					break;
				default:
					throw new AutomationException("{0} is an invalid build type for {1}!", Build.GetType().Name, Platform);
			}

			return Install;
		}

		public override IAppInstance Run(IAppInstall App)
		{
			WindowsAppInstall WinApp = App as WindowsAppInstall;

			if (WinApp == null)
			{
				throw new AutomationException("AppInstance is of incorrect type!");
			}

			if (File.Exists(WinApp.ExecutablePath) == false)
			{
				throw new AutomationException("Specified path {0} not found!", WinApp.ExecutablePath);
			}

			string CmdLine = WinApp.CommandArguments;
			Log.Info("Launching {0} on {1}", App.Name, ToString());
			Log.Verbose("\t{0}", CmdLine);

			ILongProcessResult Result = new LongProcessResult(
				WinApp.ExecutablePath,
				CmdLine,
				WinApp.RunOptions,
				OutputCallback: WinApp.FilterLoggingDelegate,
				WorkingDir: WinApp.WorkingDirectory,
				LocalCache: WinApp.Device.LocalCachePath
			);

			if (Result.HasExited && Result.ExitCode != 0)
			{
				throw new AutomationException("Failed to launch {0}. Error {1}", WinApp.ExecutablePath, Result.ExitCode);
			}

			return new WindowsAppInstance(WinApp, Result, WinApp.LogFile);
		}

		protected override IAppInstall CreateNativeStagedInstall(UnrealAppConfig AppConfig, NativeStagedBuild Build)
		{
			PopulateDirectoryMappings(Path.Combine(Build.BuildPath, AppConfig.ProjectName));

			WindowsAppInstall WinApp = new WindowsAppInstall(AppConfig.Name, AppConfig.ProjectName, this)
			{
				ExecutablePath = Path.Combine(Build.BuildPath, Build.ExecutablePath),
				WorkingDirectory = Build.BuildPath
			};
			WinApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, Build.BuildPath);

			return WinApp;
		}

		protected override IAppInstall CreateStagedInstall(UnrealAppConfig AppConfig, StagedBuild Build)
		{
			string BuildDir = GetStagedBuildDirectory(AppConfig, Build);

			PopulateDirectoryMappings(Path.Combine(BuildDir, AppConfig.ProjectName));

			string ExecutablePath = Path.IsPathRooted(Build.ExecutablePath)
					? Build.ExecutablePath
					: Path.Combine(BuildDir, Build.ExecutablePath);

			WindowsAppInstall WinApp = new WindowsAppInstall(AppConfig.Name, AppConfig.ProjectName, this)
			{
				ExecutablePath = ExecutablePath,
				WorkingDirectory = Path.GetDirectoryName(ExecutablePath)
			};
			WinApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, BuildDir);

			return WinApp;
		}

		protected override IAppInstall CreateEditorInstall(UnrealAppConfig AppConfig, EditorBuild Build)
		{
			PopulateDirectoryMappings(AppConfig.ProjectFile.Directory.FullName);

			WindowsAppInstall WinApp = new WindowsAppInstall(AppConfig.Name, AppConfig.ProjectName, this)
			{
				ExecutablePath = Build.ExecutablePath,
				WorkingDirectory = Path.GetDirectoryName(Build.ExecutablePath)
			};
			WinApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, WinApp.WorkingDirectory);

			return WinApp;
		}

		protected IAppInstall CreateSelfInstall(UnrealAppConfig AppConfig, IWindowsSelfInstallingBuild Build)
		{
			WindowsAppInstall WinApp = Build.CreateAppInstall(this, AppConfig, out string BasePath);
			PopulateDirectoryMappings(Path.Combine(BasePath, AppConfig.ProjectName));
			return WinApp;
		}

		#region Legacy Implementations
		public override IAppInstall InstallApplication(UnrealAppConfig AppConfig)
		{
			switch (AppConfig.Build)
			{
				case NativeStagedBuild:
					return InstallNativeStagedBuild(AppConfig, AppConfig.Build as NativeStagedBuild);

				case StagedBuild:
					return InstallStagedBuild(AppConfig, AppConfig.Build as StagedBuild);

				case EditorBuild:
					return InstallEditorBuild(AppConfig, AppConfig.Build as EditorBuild);

				case IWindowsSelfInstallingBuild:
					return InstallSelfInstallingBuild(AppConfig, AppConfig.Build as IWindowsSelfInstallingBuild);

				default:
					throw new AutomationException("{0} is an invalid build type!", AppConfig.Build.ToString());
			}
		}

		protected void BootstrapInstall(WindowsAppInstall Install)
		{
			if (string.IsNullOrEmpty(Bootstrap))
			{
				return;
			}

			string[] SearchPaths =
			[
				Path.GetDirectoryName(Install.ExecutablePath),
				Path.Combine(Unreal.RootDirectory.FullName, "Engine", "Binaries", Platform.ToString())
			];

			if (SearchPaths.Select(x => Path.Combine(x, Bootstrap)).FirstOrDefault(File.Exists) is not { } BootstrapCandidate)
			{
				Log.Error("Failed to find bootstrapper '{0}'", Bootstrap);
				return;
			}
			
			Install.CommandArguments += " -BootstrapTarget=\"" + Install.ExecutablePath + "\"";
			Install.ExecutablePath = BootstrapCandidate;
		}

		protected override IAppInstall InstallNativeStagedBuild(UnrealAppConfig AppConfig, NativeStagedBuild InBuild)
		{
			WindowsAppInstall WinApp = new WindowsAppInstall(AppConfig.Name, AppConfig.ProjectName, this);
			WinApp.WorkingDirectory = InBuild.BuildPath;
			WinApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, InBuild.BuildPath);
			WinApp.ExecutablePath = Path.Combine(InBuild.BuildPath, InBuild.ExecutablePath);

			BootstrapInstall(WinApp);

			CopyAdditionalFiles(AppConfig.FilesToCopy);

			return WinApp;
		}

		protected override IAppInstall InstallStagedBuild(UnrealAppConfig AppConfig, StagedBuild InBuild)
		{
			string BuildDir = InBuild.BuildPath;

			if (Utils.SystemHelpers.IsNetworkPath(BuildDir))
			{
				string SubDir = string.IsNullOrEmpty(AppConfig.Sandbox) ? AppConfig.ProjectName : AppConfig.Sandbox;
				string InstallDir = Path.Combine(InstallRoot, SubDir, AppConfig.ProcessType.ToString());

				if (!AppConfig.SkipInstall)
				{
					InstallDir = StagedBuild.InstallBuildParallel(AppConfig, InBuild, BuildDir, InstallDir, ToString());
				}
				else
				{
					Log.Info("Skipping install of {0} (-SkipInstall)", BuildDir);
				}

				BuildDir = InstallDir;
				Utils.SystemHelpers.MarkDirectoryForCleanup(InstallDir);
			}

			WindowsAppInstall WinApp = new WindowsAppInstall(AppConfig.Name, AppConfig.ProjectName, this);
			WinApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, BuildDir);

			if (LocalDirectoryMappings.Count == 0)
			{
				PopulateDirectoryMappings(Path.Combine(BuildDir, AppConfig.ProjectName));
			}

			CopyAdditionalFiles(AppConfig.FilesToCopy);

			if (Path.IsPathRooted(InBuild.ExecutablePath))
			{
				WinApp.ExecutablePath = InBuild.ExecutablePath;
			}
			else
			{
				// TODO - this check should be at a higher level....
				string BinaryPath = Path.Combine(BuildDir, InBuild.ExecutablePath);

				// check for a local newer executable
				if (Globals.Params.ParseParam("dev") && AppConfig.ProcessType.UsesEditor() == false)
				{
					string LocalBinary = Path.Combine(Environment.CurrentDirectory, InBuild.ExecutablePath);

					bool LocalFileExists = File.Exists(LocalBinary);
					bool LocalFileNewer = LocalFileExists && File.GetLastWriteTime(LocalBinary) > File.GetLastWriteTime(BinaryPath);

					Log.Verbose("Checking for newer binary at {0}", LocalBinary);
					Log.Verbose("LocalFile exists: {0}. Newer: {1}", LocalFileExists, LocalFileNewer);

					if (LocalFileExists && LocalFileNewer)
					{
						// need to -basedir to have our exe load content from the path
						WinApp.CommandArguments += $" -basedir=\"{Path.GetDirectoryName(BinaryPath)}\"";

						BinaryPath = LocalBinary;
					}
				}

				WinApp.ExecutablePath = BinaryPath;
			}

			WinApp.WorkingDirectory = Path.GetDirectoryName(WinApp.ExecutablePath);

			BootstrapInstall(WinApp);

			return WinApp;
		}

		protected override IAppInstall InstallEditorBuild(UnrealAppConfig AppConfig, EditorBuild Build)
		{
			WindowsAppInstall WinApp = new WindowsAppInstall(AppConfig.Name, AppConfig.ProjectName, this);

			WinApp.WorkingDirectory = Path.GetDirectoryName(Build.ExecutablePath);
			WinApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, WinApp.WorkingDirectory);
			WinApp.ExecutablePath = Build.ExecutablePath;

			if (LocalDirectoryMappings.Count == 0)
			{
				PopulateDirectoryMappings(AppConfig.ProjectFile.Directory.FullName);
			}

			BootstrapInstall(WinApp);

			CopyAdditionalFiles(AppConfig.FilesToCopy);

			return WinApp;
		}

		protected IAppInstall InstallSelfInstallingBuild(UnrealAppConfig AppConfig, IWindowsSelfInstallingBuild Build)
		{
			Build.Install(AppConfig);

			WindowsAppInstall WinApp = Build.CreateAppInstall(this, AppConfig, out string BasePath);

			PopulateDirectoryMappings(Path.Combine(BasePath, AppConfig.ProjectName));

			BootstrapInstall(WinApp);

			CopyAdditionalFiles(AppConfig.FilesToCopy);
			return WinApp;
		}
		#endregion
	}

	public class WindowsAppInstall : DesktopCommonAppInstall<TargetDeviceWindows>, IAppInstall.IDynamicCommandLine
	{
		/// Obsolete! Will be removed in a future release.
		/// Use 'DesktopDevice' instead
		public TargetDeviceWindows WinDevice => DesktopDevice;

		public WindowsAppInstall(string InName, string InProjectName, TargetDeviceWindows InDevice)
			: base(InName, InProjectName, InDevice)
		{ }

		/// <summary>
		/// Adds -AllowWindowsErrorReporting to an unattended non-editor Win64 role whose command line may change, so Windows keeps the records WindowsAppInstance collects; an editor's workers would inherit the cleared error mode without the no-UI flag
		/// </summary>
		public override void SetDefaultCommandLineArguments(UnrealAppConfig AppConfig, CommandUtils.ERunOptions InRunOptions, string BuildDir)
		{
			base.SetDefaultCommandLineArguments(AppConfig, InRunOptions, BuildDir);
			if (CanAlterCommandArgs && AppConfig.Platform == UnrealTargetPlatform.Win64 && HasFlag(AppConfig.CommandLine, "unattended")
				&& !AppConfig.ProcessType.IsEditor() && !AppConfig.ProcessType.UsesEditor())
			{
				CommandArguments += " -AllowWindowsErrorReporting";
			}
		}

		/// <summary>
		/// Whether the command line carries Flag as a whole token outside quotes, the way the engine's FParse::Param reads it (-UnattendedInput is not -unattended); the engine's rebuild of its line from argv differs only for arguments Gauntlet never writes (a flag wrapped in its own quotes, a quoted value whose whitespace is tabs only)
		/// </summary>
		public static bool HasFlag(string CommandLine, string Flag)
		{
			string Line = CommandLine ?? string.Empty;
			// FParse::Param scans with Strifind(..., bSkipQuotedChars: true): a token preceded by an odd number of quotes is inside a quoted value
			return Regex.Matches(Line, $@"(?<=^|\s)[-/]{Regex.Escape(Flag)}(?=\s|$)", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant)
				.Any(Token => Line.Take(Token.Index).Count(Char => Char == '"') % 2 == 0);
		}
	}

	public class WindowsAppInstance : DesktopCommonAppInstance<WindowsAppInstall, TargetDeviceWindows>, IWithPlatformCrashRecords
	{
		[DllImport("dbghelp", SetLastError = true)]
		private static extern bool MiniDumpWriteDump(SafeHandle hProcess, uint ProcessId, SafeHandle hFile, MINIDUMP_TYPE DumpType, IntPtr ExceptionParam, IntPtr UserStreamParam, IntPtr CallbackParam);

		private enum MINIDUMP_TYPE
		{
			MiniDumpNormal = 0x00000000,
			MiniDumpWithDataSegs = 0x00000001,
			MiniDumpWithFullMemory = 0x00000002,
			MiniDumpWithHandleData = 0x00000004,
			MiniDumpFilterMemory = 0x00000008,
			MiniDumpScanMemory = 0x00000010,
			MiniDumpWithUnloadedModules = 0x00000020,
			MiniDumpWithIndirectlyReferencedMemory = 0x00000040,
			MiniDumpFilterModulePaths = 0x00000080,
			MiniDumpWithProcessThreadData = 0x00000100,
			MiniDumpWithPrivateReadWriteMemory = 0x00000200,
			MiniDumpWithoutOptionalData = 0x00000400,
			MiniDumpWithFullMemoryInfo = 0x00000800,
			MiniDumpWithThreadInfo = 0x00001000,
			MiniDumpWithCodeSegs = 0x00002000,
			MiniDumpWithoutAuxiliaryState = 0x00004000,
			MiniDumpWithFullAuxiliaryState = 0x00008000,
			MiniDumpWithPrivateWriteCopyMemory = 0x00010000,
			MiniDumpIgnoreInaccessibleMemory = 0x00020000,
			MiniDumpWithTokenInformation = 0x00040000,
			MiniDumpWithModuleHeaders = 0x00080000,
			MiniDumpFilterTriage = 0x00100000,
			MiniDumpWithAvxXStateContext = 0x00200000,
			MiniDumpWithIptTrace = 0x00400000,
			MiniDumpScanInaccessiblePartialPages = 0x00800000,
			MiniDumpFilterWriteCombinedMemory,
			MiniDumpValidTypeFlags = 0x01ffffff
		}

		/// <summary>
		/// Looks a crashed role makes for its records, CrashRecordRetryDelay apart; Windows writes them as the process exits, so the first look usually has them
		/// </summary>
		private const int CrashRecordLookups = 7;

		private static readonly TimeSpan CrashRecordRetryDelay = TimeSpan.FromSeconds(2);

		/// <summary>
		/// Longer than any healthy query of the Application event log; one that outlasts it ends the lookup
		/// </summary>
		private static readonly TimeSpan EventQueryTimeout = TimeSpan.FromSeconds(10);

		/// <summary>
		/// Bound on cdb's analysis of a dump; past it cdb is stopped and the dump goes without a stack
		/// </summary>
		private static readonly TimeSpan CdbTimeout = TimeSpan.FromMinutes(5);

		/// <summary>
		/// Looking time all crashed roles of this run share, spent apart from the executor lock, and the bound of the wait for a collection when the session instance is disposed; once it is gone a role takes what its first look finds
		/// </summary>
		private static readonly TimeSpan CrashRecordLookupBudget = TimeSpan.FromSeconds(60);

		/// <summary>
		/// cdb time all crashed roles of this run share, spent off the executor lock, at most CdbTimeout per dump so a second crash still gets its stack; once it is gone a dump is saved without a stack
		/// </summary>
		private static readonly TimeSpan CrashRecordCdbBudget = TimeSpan.FromMinutes(10);

		/// <summary>
		/// Waiting time all killed roles of this run share for a WerFault still collecting their crash; Windows holds the crashed process until WerFault is done
		/// </summary>
		private static readonly TimeSpan WerFaultWaitBudget = TimeSpan.FromSeconds(60);

		// The budgets are per process: a run of several tests shares them, so a later crash can get one look and a dump without a stack; the collections run apart from the executor lock
		private static readonly object CrashRecordBudgetLock = new object();
		private static TimeSpan CrashRecordLookupSpent;
		private static TimeSpan CrashRecordCdbSpent;
		private static TimeSpan WerFaultWaitSpent;

		/// <summary>
		/// Kills holding a question's reservation, counted under the budget lock together with the reservation, so a kill that reserves nothing either sees the question holding the time or finds the time back; a kill short of time waits for one of these to give time back, not for a kill in its wait and not when there is none
		/// </summary>
		private static int WerFaultAskers;

		/// <summary>
		/// Waiting time the disposals of this run's session instances share for collections still running; the looks of every collection stop together with the looking budget, so one wait normally covers the rest
		/// </summary>
		private static readonly TimeSpan CrashRecordWaitBudget = TimeSpan.FromSeconds(60);
		private static TimeSpan CrashRecordWaitSpent;

		/// <summary>
		/// Collections holding a look's reservation right now; a look short of its own waits for a refund only while there is one to come
		/// </summary>
		private static int LookersCount;

		/// <summary>
		/// The longest a look can hold its reservation (its delay, its event query, its store read and its dump-folder read); a role short of a look waits for a refund no longer than that
		/// </summary>
		private static readonly TimeSpan LongestLook = CrashRecordRetryDelay + EventQueryTimeout + EventQueryTimeout + EventQueryTimeout;

		/// <summary>
		/// The LocalDumps folders and the Windows Error Reporting stores, each read one at a time within a bound, and the record copies, one at a time apart from the reads so a copy does not hold a folder's read turn, keyed by the folder copied from so a folder that stalled gets no second copy
		/// </summary>
		private static readonly BoundedStore DumpFolders = new BoundedStore();
		private static readonly BoundedStore WerStores = new BoundedStore();
		private static readonly BoundedStore RecordCopies = new BoundedStore();
		private const string WerStoresName = "the Windows Error Reporting stores";

		/// <summary>
		/// A record copy (a dump or a report's files, up to MaxCopyBytes each) is given this long; one from a path that stalls would otherwise hold the collection past the disposal wait
		/// </summary>
		private static readonly TimeSpan CopyTimeout = TimeSpan.FromSeconds(60);

		/// <summary>
		/// Allowance for the process having started before this instance was created, used when its own start time cannot be read
		/// </summary>
		private static readonly TimeSpan LaunchTimeMargin = TimeSpan.FromSeconds(5);

		/// <summary>
		/// Captured at launch because ProcessObject is released once the process is stopped
		/// </summary>
		private readonly int LaunchedProcessId;

		/// <summary>
		/// Lower bound for the role's event, report and dump times; every store is shared by all processes on the host
		/// </summary>
		private readonly DateTime LaunchTimeUtc;

		/// <summary>
		/// The process's own creation time, which its Application Error event repeats; null when the handle was already gone
		/// </summary>
		private readonly DateTime? ProcessStartUtc;

		/// <summary>
		/// Holds the reading of the memo and the start of a collection together: a later save's continuation (FinishLaterSave) runs apart from the executor lock the saves run under
		/// </summary>
		private readonly object CrashRecordStartLock = new object();

		/// <summary>
		/// Set by the first SaveCrashRecords call that found a record; a test may save artifacts mid-test and again at the end, and the records are saved once
		/// </summary>
		private volatile bool bCrashRecordsLookedUp;

		private volatile string CrashRecordDirectory;

		/// <summary>
		/// The collection SaveCrashRecords started, and the pointer write a later save chained onto it; waited for when the session instance is disposed
		/// </summary>
		private volatile Task CrashRecordCollection;

		/// <summary>
		/// The collection running or last run, apart from the chain: a later save's pointer waits for it when a new collection replaced a failed one
		/// </summary>
		private volatile Task CrashRecordActive;

		public WindowsAppInstance(WindowsAppInstall InInstall, ILongProcessResult InProcess, string InProcessLogFile = null)
			: base(InInstall, InProcess, InProcessLogFile)
		{
			ProcessStartUtc = StartTimeUtcOf(InProcess);
			LaunchTimeUtc = ProcessStartUtc ?? DateTime.UtcNow - LaunchTimeMargin;
			LaunchedProcessId = ProcessIdOf(InProcess);
		}

		/// <summary>
		/// Pid of a launched process, or 0 when a concurrent StopProcess() has already nulled or closed its handle
		/// </summary>
		static int ProcessIdOf(ILongProcessResult Result)
		{
			try
			{
				return Result.ProcessObject?.Id ?? 0;
			}
			catch (InvalidOperationException)
			{
				return 0;
			}
		}

		/// <summary>
		/// Start time of a launched process, or null when a concurrent StopProcess() has already nulled or closed its handle
		/// </summary>
		static DateTime? StartTimeUtcOf(ILongProcessResult Result)
		{
			try
			{
				return Result.ProcessObject?.StartTime.ToUniversalTime();
			}
			catch (Exception Ex) when (Ex is InvalidOperationException || Ex is Win32Exception)
			{
				return null;
			}
		}

		public override void Kill(bool bGenerateDump)
		{
			// Windows holds a crashed process until WerFault has its report; a kill in that window takes the crash code and the record with it, so a role WerFault is collecting gets a bounded wait first. The WMI question and the wait come out of one shared allowance, the question bounded by what is left of it
			bool bWasRunning = !HasExited;
			if (bWasRunning && bGenerateDump)
			{
				// The timeout dump first: it suspends the role and lets it run again, and a crash in that window is still seen by the question below, which nothing else comes between the kill and
				try
				{
					GenerateDump();
				}
				catch (Exception Ex)
				{
					Log.Info("Failed to generate dump before killing process: {Message}", Ex.Message);
				}
			}
			// The question's time is reserved before it is asked, like the wait's below, so kills on other threads see what this one took; the unused part goes back. A kill that finds the allowance all held by questions under way waits, no longer than a question can last, for one of them to give its unused time back
			TimeSpan Question = TimeSpan.Zero;
			bool bCollecting = false;
			bool bHeldByQuestion;
			if (bWasRunning && !Globals.CancelSignalled)
			{
				// A question shorter than a step is not asked while another kill's question holds time that may come back: what was taken goes back, and the ask is made again after a step
				Stopwatch Short = Stopwatch.StartNew();
				while ((Question = ReserveWerFaultWait(WindowsCrashRecords.WmiQueryTimeout, true, out bHeldByQuestion)) < CrashRecordRetryDelay
					&& bHeldByQuestion && Short.Elapsed < WindowsCrashRecords.WmiQueryTimeout && !Globals.CancelSignalled)
				{
					if (Question > TimeSpan.Zero)
					{
						AnswerWerFaultQuestion(Question, TimeSpan.Zero);
					}
					Thread.Sleep(CrashRecordRetryDelay);
				}
				if (Question > TimeSpan.Zero)
				{
					Stopwatch Asked = Stopwatch.StartNew();
					try
					{
						bCollecting = WindowsCrashRecords.IsWerFaultCollecting(LaunchedProcessId, Question, () => Globals.CancelSignalled);
					}
					finally
					{
						AnswerWerFaultQuestion(Question, Asked.Elapsed);
					}
				}
			}
			if (bCollecting)
			{
				// The shared allowance is taken a step at a time, so kills waiting together share what is left instead of the first taking it all; a step that comes back empty ends the wait, unless a question under way holds time it may give back, which is waited for no longer than a question can last
				Log.Info("Windows Error Reporting is collecting a crash of {AppName} (pid {ProcessId}); waiting for it before the kill, within what is left of the {Budget} shared by this run's kills", Path.GetFileName(Install.ExecutablePath), LaunchedProcessId, WerFaultWaitBudget);
				Stopwatch Starved = null;
				while (!HasExited && !Globals.CancelSignalled)
				{
					TimeSpan Step = ReserveWerFaultWait(CrashRecordRetryDelay, false, out bHeldByQuestion);
					if (Step <= TimeSpan.Zero)
					{
						if (Starved == null)
						{
							Starved = Stopwatch.StartNew();
						}
						if (!bHeldByQuestion || Starved.Elapsed >= WindowsCrashRecords.WmiQueryTimeout)
						{
							break;
						}
						Thread.Sleep(CrashRecordRetryDelay);
						continue;
					}
					Starved = null;
					Stopwatch Slept = Stopwatch.StartNew();
					try
					{
						Thread.Sleep(Step);
					}
					finally
					{
						// What the step took is charged, an overrun included
						Spend(ref WerFaultWaitSpent, Slept.Elapsed - Step);
					}
				}
			}

			// The dump was made above. A role that exited on its own during the question or the wait, or in the instant before the kill, is left alone by the base kill; its children still get the kill they were due, after it so no instant is missed (a tree the base kill took is gone already)
			base.Kill(false);
			if (bWasRunning)
			{
				KillChildren();
			}
		}

		/// <summary>
		/// Kills what is left of the role's process tree after the role itself exited; the handle Gauntlet holds keeps the tree traversable
		/// </summary>
		private void KillChildren()
		{
			try
			{
				ProcessResult.ProcessObject?.Kill(true);
			}
			catch (Exception Ex) when (Ex is InvalidOperationException || Ex is Win32Exception || Ex is AggregateException)
			{
				Log.Info("Could not kill the children of {AppName} (pid {ProcessId}): {Message}", Path.GetFileName(Install.ExecutablePath), LaunchedProcessId, Ex.Message);
			}
		}

		public void SaveCrashRecords(string ArtifactDirectory)
		{
			// A clean exit, the engine's own exit after reporting a crash and Gauntlet's kill (-1) leave no Windows crash record; a role that crashed in the instant before a kill landed keeps its crash code
			if (!HasExited || !WindowsCrashRecords.IsCrashExitCode(ExitCode))
			{
				return;
			}

			string AppName = Path.GetFileName(Install.ExecutablePath);
			lock (CrashRecordStartLock)
			{
				if (bCrashRecordsLookedUp)
				{
					string EarlierDirectory = CrashRecordDirectory;
					Log.Info("The Windows crash records of {AppName} were looked for at an earlier artifact save{Where}", AppName, EarlierDirectory != null ? $"; any found went to {EarlierDirectory}" : " and none was found");
					// Roles are numbered from the ones running, so a deferred role launching between two saves can move this role to another directory; that one gets a pointer to the records once the collection is done and only if it kept the folder
					string PointerDirectory = ArtifactDirectory;
					Task Collection = CrashRecordCollection;
					if (Collection != null)
					{
						// Chained onto the collection, unwrapped, so the wait at the instance's disposal covers it and any collection it starts
						CrashRecordCollection = Collection.ContinueWith(Done => FinishLaterSave(PointerDirectory), TaskScheduler.Default).Unwrap();
					}
					return;
				}

				// A collection that failed and gave the memo back may still have a later save's pointer write chained onto it; the wait at the instance's disposal covers that and the new collection
				Task Previous = CrashRecordCollection;
				Task Started = StartCollection(ArtifactDirectory, AppName);
				if (Started != null)
				{
					CrashRecordActive = Started;
					CrashRecordCollection = Previous != null && !Previous.IsCompleted ? Task.WhenAll(Previous, Started) : Started;
				}
			}
		}

		/// <summary>
		/// Makes the record folder, takes the memo and starts the collection; null, with the memo not taken, when the folder could not be made
		/// </summary>
		private Task StartCollection(string ArtifactDirectory, string AppName)
		{
			// The pid keeps two roles' records apart when a renumbering lands them in the same directory
			string ExitCodeHex = $"0x{unchecked((uint)ExitCode):X8}";
			string RecordDirectory = Path.Combine(ArtifactDirectory, LaunchedProcessId != 0 ? $"WindowsCrashRecords_{LaunchedProcessId}" : "WindowsCrashRecords");
			try
			{
				Directory.CreateDirectory(RecordDirectory);
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				Log.Info("Could not create {RecordDirectory}: {Message}; the crash of {AppName} ({ExitCode}) goes unrecorded", RecordDirectory, Ex.Message, AppName, ExitCodeHex);
				return null;
			}
			// Given a home, so a later save (a test saving artifacts mid-test, then at the end) does not collect again; a save that could not create the home may
			bCrashRecordsLookedUp = true;
			CrashRecordDirectory = RecordDirectory;

			// The artifact save runs under the executor lock; the lookups, copies and summary run apart from it, and the disposal of the session instance waits for them (WaitForCrashRecords)
			Log.Info("Collecting the Windows crash records of {AppName} (pid {ProcessId}, exit {ExitCode}) into {RecordDirectory}", AppName, LaunchedProcessId, ExitCodeHex, RecordDirectory);
			return Task.Run(() => CollectCrashRecords(AppName, ExitCodeHex, RecordDirectory));
		}

		/// <summary>
		/// Runs once the collection a later save found running is done: the pointer to its records, or, when it failed and gave the memo back, a new collection into the later save's directory, returned so it becomes the chain's tail
		/// </summary>
		private Task FinishLaterSave(string ArtifactDirectory)
		{
			lock (CrashRecordStartLock)
			{
				if (!bCrashRecordsLookedUp)
				{
					Task Started = StartCollection(ArtifactDirectory, Path.GetFileName(Install.ExecutablePath));
					if (Started != null)
					{
						CrashRecordActive = Started;
					}
					return Started ?? Task.CompletedTask;
				}
				// A collection that replaced a failed one may still be running; the pointer waits for it, so it points at records that were kept
				Task Active = CrashRecordActive;
				if (Active != null && !Active.IsCompleted)
				{
					return Active.ContinueWith(Done => WriteCrashRecordPointer(ArtifactDirectory), TaskScheduler.Default);
				}
			}
			WriteCrashRecordPointer(ArtifactDirectory);
			return Task.CompletedTask;
		}

		/// <summary>
		/// Points a later artifact directory at the records, relative so it reads the same in the published artifact; nothing when the records are beside it already or the collection found none and removed the folder
		/// </summary>
		private void WriteCrashRecordPointer(string ArtifactDirectory)
		{
			string RecordDirectory = CrashRecordDirectory;
			if (RecordDirectory == null
				|| string.Equals(Path.GetFullPath(ArtifactDirectory), Path.GetDirectoryName(Path.GetFullPath(RecordDirectory)), StringComparison.OrdinalIgnoreCase))
			{
				return;
			}
			string Pointer = Path.Combine(ArtifactDirectory, Path.GetFileName(RecordDirectory) + ".txt");
			try
			{
				// Only a folder holding a record is pointed at: one kept for a dump WerFault still held at the last look, with nothing else saved, is empty, and one holding only what a copy given up left as .partial has none
				if (!Directory.Exists(RecordDirectory) || !Directory.EnumerateFiles(RecordDirectory, "*", SearchOption.AllDirectories).Any(Saved => !Saved.EndsWith(".partial", StringComparison.OrdinalIgnoreCase)))
				{
					return;
				}
				// The later save's folder may not exist yet: the records start before the role log, whose write creates it
				Directory.CreateDirectory(ArtifactDirectory);
				File.WriteAllText(Pointer, Path.GetRelativePath(ArtifactDirectory, RecordDirectory));
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				Log.Info("Could not write {Pointer}: {Message}", Pointer, Ex.Message);
			}
		}

		public void WaitForCrashRecords()
		{
			Task Collection = CrashRecordCollection;
			if (Collection == null || Collection.IsCompleted)
			{
				return;
			}
			// One wait budget for the run, so the disposals of several crashed roles cannot add up; the analysis runs on its own task and is not waited for
			TimeSpan Wait = Reserve(CrashRecordWaitBudget, ref CrashRecordWaitSpent, CrashRecordWaitBudget);
			string RecordDirectory = CrashRecordDirectory;
			if (Wait <= TimeSpan.Zero)
			{
				Log.Info("The collection into {RecordDirectory} is still running and the run's {Budget} of waiting is spent; the records land there when it finishes, and its summary may be missing from this log", RecordDirectory, CrashRecordWaitBudget);
				return;
			}
			Log.Info("Waiting up to {Wait} for the crash record collection into {RecordDirectory} to finish", Wait, RecordDirectory);
			Stopwatch Waited = Stopwatch.StartNew();
			try
			{
				if (!Collection.Wait(Wait))
				{
					Log.Info("The collection into {RecordDirectory} is still running; the records land there when it finishes, and its summary may be missing from this log", RecordDirectory);
				}
			}
			catch (AggregateException)
			{
				// The collection logs its own failure
			}
			finally
			{
				Spend(ref CrashRecordWaitSpent, (Waited.Elapsed < Wait ? Waited.Elapsed : Wait) - Wait);
			}
		}

		/// <summary>
		/// Finds the role's Windows crash records, copies them into RecordDirectory, logs the summary and hands a dump to cdb on its own task; runs apart from the executor lock
		/// </summary>
		private void CollectCrashRecords(string AppName, string ExitCodeHex, string RecordDirectory)
		{
			try
			{
				FindCrashRecords(AppName, out WindowsCrashRecords.ApplicationErrorEvent CrashEvent, out DirectoryInfo WerReport, out Dictionary<string, string> ReportValues, out FileInfo LocalDump, out FileInfo HeldDump, out bool bEventLogRead);
				if (CrashEvent == null && WerReport == null && LocalDump == null && HeldDump == null)
				{
					if (bEventLogRead)
					{
						Log.Info("{AppName} exited with {ExitCode} and Windows kept no crash record of it: the process ran with SEM_NOGPFAULTERRORBOX, Windows Error Reporting is off, or the status is not an unhandled exception (a loader failure, for one)",
							AppName, ExitCodeHex);
					}
					else
					{
						Log.Info("{AppName} exited with {ExitCode}; the Application event log could not be read and no report or dump was found, so whether Windows kept a crash record is unknown", AppName, ExitCodeHex);
					}
					try
					{
						Directory.Delete(RecordDirectory);
						// A later save of the role says so instead of pointing at a folder that is gone
						CrashRecordDirectory = null;
					}
					catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
					{
						Log.Verbose("Could not remove the empty {RecordDirectory}: {Message}", RecordDirectory, Ex.Message);
					}
					return;
				}

				List<string> Saved = new List<string>();
				List<string> NotSaved = new List<string>();
				if (HeldDump != null)
				{
					Log.Info("WerFault still holds {Dump} after the last look; it stays where Windows is writing it", HeldDump.FullName);
					NotSaved.Add(HeldDump.FullName);
				}
				if (CrashEvent != null)
				{
					string EventFile = Path.Combine(RecordDirectory, "ApplicationError.xml");
					try
					{
						File.WriteAllText(EventFile, CrashEvent.Xml);
						Saved.Add(EventFile);
					}
					catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
					{
						Log.Info("Could not write {EventFile}: {Message}", EventFile, Ex.Message);
						NotSaved.Add(EventFile);
					}
				}

				if (WerReport != null)
				{
					// A short fixed folder name: the report's own name is about 90 characters and the artifact path is already deep
					string ReportDestination = Path.Combine(RecordDirectory, "WerReport");
					List<string> ReportFiles = CopyReport(WerReport, ReportDestination, out List<string> Skipped);
					NotSaved.AddRange(Skipped);
					// Windows moves a queued report to the archive once; a copy that found the folder gone finds the report there by its id, the check and the search in one bounded read of the stores
					string ReportId = string.IsNullOrEmpty(CrashEvent?.ReportId) ? ReportValues.GetValueOrDefault("IntegratorReportIdentifier") : CrashEvent.ReportId;
					if (!string.IsNullOrEmpty(ReportId))
					{
						DirectoryInfo CopiedReport = WerReport;
						bool bChecked = false;
						bool bMoved = false;
						(bool bGone, DirectoryInfo Report, Dictionary<string, string> Values) MovedTo = default;
						// A cancelled run makes no read of the stores for the move, as it makes none after the looks
						if (!Globals.CancelSignalled)
						{
							// Counted as a looker first, then charged to the looking budget like the reads after the looks, made on whatever is left
							Interlocked.Increment(ref LookersCount);
							Spend(ref CrashRecordLookupSpent, EventQueryTimeout);
							Stopwatch MoveTime = Stopwatch.StartNew();
							try
							{
								bChecked = WerStores.TryRead(WerStoresName, EventQueryTimeout, () =>
								{
									Dictionary<string, string> Values = null;
									bool bGone = !Directory.Exists(CopiedReport.FullName);
									DirectoryInfo Moved = bGone ? WindowsCrashRecords.FindWerReport(ReportId, AppName, LaunchTimeUtc, out Values) : null;
									return (bGone, Moved, Values);
								}, out MovedTo, out _);
								bMoved = bChecked && MovedTo.bGone;
							}
							finally
							{
								Spend(ref CrashRecordLookupSpent, MoveTime.Elapsed - EventQueryTimeout);
								Interlocked.Decrement(ref LookersCount);
							}
						}
						// A check not made or not come back says nothing: a copy that found no files may have met the move, so the report is named as not saved
						if (!bChecked && ReportFiles.Count == 0 && !Skipped.Any())
						{
							Log.Info("Could not check whether Windows moved the report {Report}{Cancelled}; it is named as not saved", CopiedReport.FullName, Globals.CancelSignalled ? " (run cancelled)" : "");
							NotSaved.Add(CopiedReport.FullName);
						}
						if (bMoved)
						{
							WerReport = MovedTo.Report;
							if (WerReport != null)
							{
								Log.Info("Windows moved the report to {Report}", WerReport.FullName);
								ReportValues = MovedTo.Values;
								// Files copied before the move stay saved; Windows may have dropped them from the archived report
								ReportFiles = ReportFiles.Union(CopyReport(WerReport, ReportDestination, out Skipped), StringComparer.OrdinalIgnoreCase).ToList();
								NotSaved.RemoveAll(Missing => ReportFiles.Any(Copied => string.Equals(Path.GetFileName(Copied), Path.GetFileName(Missing), StringComparison.OrdinalIgnoreCase)));
								// A file the archive shed that the first copy saved whole is saved
								NotSaved.AddRange(Skipped.Where(Missing => !ReportFiles.Any(Copied => string.Equals(Path.GetFileName(Copied), Path.GetFileName(Missing), StringComparison.OrdinalIgnoreCase))));
							}
							else
							{
								Log.Info("Report {ReportId} is no longer in the Windows Error Reporting stores", ReportId);
								// Nothing copied before it went: the report is named as not saved (files copied whole stand, and the manifest check named the rest)
								if (ReportFiles.Count == 0)
								{
									NotSaved.Add(CopiedReport.FullName);
								}
							}
						}
					}
					Saved.AddRange(ReportFiles);
				}

				string DumpName = null;
				if (LocalDump != null && LocalDump.Length > WindowsCrashRecords.MaxCopyBytes)
				{
					Log.Info("Dump {Dump} ({Size} bytes) is past {Limit} bytes and stays where Windows wrote it", LocalDump.FullName, LocalDump.Length, WindowsCrashRecords.MaxCopyBytes);
					NotSaved.Add(LocalDump.FullName);
				}
				else if (LocalDump != null)
				{
					// Copied under a .partial name until whole, then published, all within a bound like the folder reads and on a turn of its own: a copy from a share that stalls would hold the collection past the disposal wait, and what it left behind stays named partial
					FileInfo Dump = LocalDump;
					string Destination = Path.Combine(RecordDirectory, Dump.Name);
					object Publishing = new object();
					try
					{
						if (RecordCopies.TryRead("the dump copy to " + Destination, CopyTimeout, Abandoned =>
						{
							FileInfo Copied = Dump.CopyTo(Destination + ".partial", true);
							// The check and the publication are one step under the lock the giver-up looks under
							lock (Publishing)
							{
								if (!Abandoned.IsCancellationRequested)
								{
									Copied.MoveTo(Destination, true);
								}
							}
							return Copied;
						}, out FileInfo Published, out _))
						{
							DumpName = Published.FullName;
							Saved.Add(DumpName);
						}
						else
						{
							// Looked at under the lock, within a bound, after the copy was told to stop: a dump published in the instant before stands as saved, anything else stays .partial
							bool bPublished = false;
							if (Monitor.TryEnter(Publishing, EventQueryTimeout))
							{
								try
								{
									bPublished = File.Exists(Destination);
								}
								finally
								{
									Monitor.Exit(Publishing);
								}
							}
							if (bPublished)
							{
								DumpName = Destination;
								Saved.Add(DumpName);
							}
							else
							{
								Log.Info("Copying {Dump} did not finish within {Timeout}; what was copied stays as {Partial}", Dump.FullName, CopyTimeout, Destination + ".partial");
								NotSaved.Add(Dump.FullName);
							}
						}
					}
					catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
					{
						Log.Info("Could not copy {Dump}: {Message}", Dump.FullName, Ex.Message);
						NotSaved.Add(Dump.FullName);
					}
				}
				DumpName ??= Saved.FirstOrDefault(SavedFile => SavedFile.EndsWith(".mdmp", StringComparison.OrdinalIgnoreCase));

				LogCrashSummary(AppName, ExitCodeHex, CrashEvent, bEventLogRead, ReportValues, Saved.Count, RecordDirectory, NotSaved);

				if (DumpName != null)
				{
					Log.Info("Saved crash dump {DumpName}", DumpName);
					// Apart from the collection, so the wait at the instance's disposal does not include cdb; the analysis is saved beside the dump as well as logged, for the case where it ends after the UAT log closed
					string AnalyzedDump = DumpName;
					Task.Run(() => AnalyzeSavedDump(AnalyzedDump));
				}
			}
			catch (Exception Ex)
			{
				// A background collection has no caller to raise to; what was copied before the failure stays in the record folder, and a later save may collect again into it
				Log.Info("Collecting the crash records of {AppName} failed: {Message}", AppName, Ex.Message);
				lock (CrashRecordStartLock)
				{
					bCrashRecordsLookedUp = false;
				}
			}
		}

		/// <summary>
		/// The cdbs running (a crash analysis and GenerateDump's timeout analyses may overlap) and whether UAT's exit has begun, both read and written under CdbLock
		/// </summary>
		private static readonly object CdbLock = new object();
		private static readonly HashSet<Process> RunningCdbs = new HashSet<Process>();
		private static bool bUatExiting;

		static WindowsAppInstance()
		{
			// Subscribed once, when the class loads: a handler subscribed after UAT's exit has begun would never run
			AppDomain.CurrentDomain.ProcessExit += (Sender, Args) => StopCdbAtExit();
		}

		private static void StopCdbAtExit()
		{
			lock (CdbLock)
			{
				bUatExiting = true;
				foreach (Process Cdb in RunningCdbs)
				{
					try
					{
						if (!Cdb.HasExited)
						{
							Cdb.Kill(true);
						}
					}
					catch (Exception Ex) when (Ex is Win32Exception || Ex is InvalidOperationException || Ex is AggregateException)
					{
						Log.Verbose("Could not stop cdb at exit: {Message}", Ex.Message);
					}
				}
			}
		}

		/// <summary>
		/// The analysis goes beside the dump too: it may end after the test's shutdown, the last point with the UAT log open
		/// </summary>
		private static void SaveAnalysis(string DumpName, string Analysis)
		{
			string AnalysisFile = Path.ChangeExtension(DumpName, ".analysis.txt");
			try
			{
				File.WriteAllText(AnalysisFile, Analysis);
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				Log.Info("Could not write {AnalysisFile}: {Message}", AnalysisFile, Ex.Message);
			}
		}

		/// <summary>
		/// One cdb at a time: an analysis takes its allowance when it starts, after the earlier ones gave back what they did not use
		/// </summary>
		private static readonly SemaphoreSlim CdbTurn = new SemaphoreSlim(1, 1);

		/// <summary>
		/// Runs cdb on a saved dump on its own task, apart from the collection and the executor lock, and logs and saves the stack; the analysis is a convenience on top of the saved dump, within what is left of the shared allowance, and a UAT exit before it is done stops cdb and leaves the dump without a stack
		/// </summary>
		private static void AnalyzeSavedDump(string DumpName)
		{
			// Earlier analyses hold the turn for at most the shared budget between them, so a turn that does not come within it has no cdb time left to use
			if (!CdbTurn.Wait(CrashRecordCdbBudget))
			{
				Log.Info("The dump {DumpName} goes without a stack: the run's {Budget} of cdb time went to earlier analyses", DumpName, CrashRecordCdbBudget);
				return;
			}
			try
			{
				TimeSpan Allowance = Reserve(CrashRecordCdbBudget, ref CrashRecordCdbSpent, CdbTimeout);
				if (Globals.CancelSignalled || Allowance <= TimeSpan.Zero)
				{
					Spend(ref CrashRecordCdbSpent, -Allowance);
					Log.Info("The dump {DumpName} goes without a stack: {Reason}", DumpName, Globals.CancelSignalled ? "the run was cancelled" : $"the run's {CrashRecordCdbBudget} of cdb time is spent");
					return;
				}

				const string AnalyzeCommand = "!analyze -v";
				Stopwatch CdbTime = Stopwatch.StartNew();
				try
				{
					List<string> Stack = AnalyzeStack(DumpName, AnalyzeCommand, Allowance);
					if (Stack != null)
					{
						string Analysis = DescribeStack(DumpName, AnalyzeCommand, Stack);
						Log.Info("{Analysis}", Analysis);
						SaveAnalysis(DumpName, Analysis);
					}
				}
				catch (Exception Ex)
				{
					// The analysis has no caller to raise to; the dump is saved either way
					Log.Info("The stack analysis of {DumpName} failed: {Message}", DumpName, Ex.Message);
				}
				finally
				{
					Spend(ref CrashRecordCdbSpent, (CdbTime.Elapsed < Allowance ? CdbTime.Elapsed : Allowance) - Allowance);
				}
			}
			finally
			{
				CdbTurn.Release();
			}
		}

		/// <summary>
		/// CopyReportFiles within the copy bound, the copies keyed by the store the report sits in so a store that stalled gets no second copy; a copy that outlasts the bound names the report as not saved and is told to stop, and what it copied whole before that stays
		/// </summary>
		private static List<string> CopyReport(DirectoryInfo Report, string Destination, out List<string> Skipped)
		{
			DirectoryInfo Source = Report;
			object Publishing = new object();
			// Keyed to the destination, so a copy waits for no other record's copy and a report Windows moved while a copy of it ran on is not written to the same place twice: the bound is the copy's own
			if (RecordCopies.TryRead("the report copy to " + Destination, CopyTimeout, Abandoned =>
			{
				List<string> Copied = WindowsCrashRecords.CopyReportFiles(Source, Destination, WindowsCrashRecords.MaxCopyBytes, out List<string> Left, Abandoned, Publishing);
				return (Copied, Left);
			}, out (List<string> Copied, List<string> Left) Result, out _))
			{
				Skipped = Result.Left;
				return Result.Copied;
			}
			// What was copied whole before the bound stays saved (a report dump among them gets its analysis); the report as a whole is named as not saved. Listed under the publishing lock, after the copy was told to stop: a file it had in hand stays .partial
			Log.Info("Copying the report {Report} did not finish within {Timeout}; what was copied whole stays, the report is named as not saved", Source.FullName, CopyTimeout);
			Skipped = new List<string> { Source.FullName };
			// The lock is taken within a bound too: a publication stalled on the destination holds it, and then nothing is listed
			if (!Monitor.TryEnter(Publishing, EventQueryTimeout))
			{
				Log.Info("Could not list {Destination}: a publication into it is still running", Destination);
				return new List<string>();
			}
			try
			{
				return Directory.Exists(Destination)
					? Directory.EnumerateFiles(Destination).Where(Copied => !Copied.EndsWith(".partial", StringComparison.OrdinalIgnoreCase)).ToList()
					: new List<string>();
			}
			catch (Exception Ex) when (Ex is IOException || Ex is UnauthorizedAccessException)
			{
				Log.Info("Could not list {Destination}: {Message}", Destination, Ex.Message);
				return new List<string>();
			}
			finally
			{
				Monitor.Exit(Publishing);
			}
		}

		/// <summary>
		/// Stores read on a thread of their own, one read of a store at a time, within a bound: a read of a network path that stalls cannot be stopped, so the store keeps that one thread (never a second) and, once that read is found still running past the bound, is not read again in this run, while other stores are
		/// </summary>
		private sealed class BoundedStore
		{
			private readonly Dictionary<string, SemaphoreSlim> Turns = new Dictionary<string, SemaphoreSlim>(StringComparer.OrdinalIgnoreCase);
			private readonly HashSet<string> Unresponsive = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
			private readonly Dictionary<string, (Task Reading, Stopwatch Since)> GivenUp = new Dictionary<string, (Task, Stopwatch)>(StringComparer.OrdinalIgnoreCase);

			/// <summary>
			/// Each store has a turn of its own, so a read waits for no read of another store
			/// </summary>
			private SemaphoreSlim TurnOf(string Store)
			{
				lock (Turns)
				{
					if (!Turns.TryGetValue(Store, out SemaphoreSlim Turn))
					{
						Turn = new SemaphoreSlim(1, 1);
						Turns.Add(Store, Turn);
					}
					return Turn;
				}
			}

			/// <summary>
			/// Reads Store (named as the log says it) within Timeout, the turn and the read on one deadline. False with bGone when a read of the store was found still running past the bound, now or earlier in the run, so the caller drops it; false without it when the turn did not come or the read was given up, which says nothing about the store yet. A read that throws, throws here
			/// </summary>
			public bool TryRead<T>(string Store, TimeSpan Timeout, Func<T> Read, out T Result, out bool bGone)
			{
				return TryRead(Store, Timeout, Abandoned => Read(), out Result, out bGone);
			}

			/// <summary>
			/// As above; Abandoned is signalled to a read that outran the bound, so one that writes stops writing
			/// </summary>
			public bool TryRead<T>(string Store, TimeSpan Timeout, Func<CancellationToken, T> Read, out T Result, out bool bGone)
			{
				Result = default;
				bGone = false;
				Stopwatch Clock = Stopwatch.StartNew();
				SemaphoreSlim Turn = TurnOf(Store);
				if (!Turn.Wait(Timeout))
				{
					Log.Info("No read of {Store}: another read held the turn past {Timeout}", Store, Timeout);
					return false;
				}
				try
				{
					// The memo of all stores is shared, so it is read and written under its own lock, briefly
					lock (GivenUp)
					{
						if (Unresponsive.Contains(Store))
						{
							bGone = true;
							return false;
						}
						// A read given up earlier is judged now, with the whole bound behind it whatever the turn wait left it: done, and the store is read again; still running past the bound, and the store has stalled; still running within it, and no second read is started
						if (GivenUp.TryGetValue(Store, out (Task Reading, Stopwatch Since) Earlier))
						{
							if (Earlier.Reading.IsCompleted)
							{
								GivenUp.Remove(Store);
							}
							else if (Earlier.Since.Elapsed >= Timeout)
							{
								GivenUp.Remove(Store);
								Unresponsive.Add(Store);
								bGone = true;
								Log.Info("No answer from {Store} within {Timeout}; not read again in this run", Store, Timeout);
								return false;
							}
							else
							{
								Log.Info("No read of {Store}: an earlier read of it is still under way", Store);
								return false;
							}
						}
					}
					TimeSpan Left = Timeout - Clock.Elapsed;
					if (Left <= TimeSpan.Zero)
					{
						Log.Info("No read of {Store}: another read held the turn past {Timeout}", Store, Timeout);
						return false;
					}
					CancellationTokenSource Abandon = new CancellationTokenSource();
					Stopwatch Since = Stopwatch.StartNew();
					Task<T> Reading = Task.Factory.StartNew(() => Read(Abandon.Token), CancellationToken.None, TaskCreationOptions.LongRunning, TaskScheduler.Default);
					try
					{
						if (Reading.Wait(Left))
						{
							Result = Reading.Result;
							return true;
						}
					}
					catch (AggregateException Ex) when (Ex.InnerException != null)
					{
						ExceptionDispatchInfo.Capture(Ex.InnerException).Throw();
					}
					Abandon.Cancel();
					lock (GivenUp)
					{
						GivenUp[Store] = (Reading, Since);
					}
					Log.Info("No answer from {Store} within {Left}; the read is given up and judged at the next read", Store, Left);
					return false;
				}
				finally
				{
					Turn.Release();
				}
			}
		}

		private static void Spend(ref TimeSpan Spent, TimeSpan Elapsed)
		{
			lock (CrashRecordBudgetLock)
			{
				Spent += Elapsed;
			}
		}

		/// <summary>
		/// Takes what is left of a budget, up to Cap, in one step; the caller gives back what it did not use
		/// </summary>
		private static TimeSpan Reserve(TimeSpan Budget, ref TimeSpan Spent, TimeSpan Cap)
		{
			lock (CrashRecordBudgetLock)
			{
				TimeSpan Left = Budget - Spent;
				if (Left <= TimeSpan.Zero)
				{
					return TimeSpan.Zero;
				}
				TimeSpan Taken = Left < Cap ? Left : Cap;
				Spent += Taken;
				return Taken;
			}
		}

		/// <summary>
		/// Takes up to Cap of the WerFault allowance and says whether another kill's question holds some of it; a question's reservation is counted under the same lock, so a kill that gets little or nothing either sees the question holding the time or finds the time back
		/// </summary>
		private static TimeSpan ReserveWerFaultWait(TimeSpan Cap, bool bForQuestion, out bool bHeldByQuestion)
		{
			lock (CrashRecordBudgetLock)
			{
				TimeSpan Taken = Reserve(WerFaultWaitBudget, ref WerFaultWaitSpent, Cap);
				bool bCounted = Taken > TimeSpan.Zero && bForQuestion;
				if (bCounted)
				{
					WerFaultAskers++;
				}
				bHeldByQuestion = WerFaultAskers > (bCounted ? 1 : 0);
				return Taken;
			}
		}

		/// <summary>
		/// Charges a question what it took, the unused part of its reservation going back, and stops counting it, under the one lock
		/// </summary>
		private static void AnswerWerFaultQuestion(TimeSpan Reserved, TimeSpan Took)
		{
			lock (CrashRecordBudgetLock)
			{
				WerFaultWaitSpent += Took - Reserved;
				WerFaultAskers--;
			}
		}

		/// <summary>
		/// Looks for the role's Application Error event, the report folder its report id names and its LocalDumps dump until all are found, the looks run out, or the role ran without -AllowWindowsErrorReporting (one look)
		/// </summary>
		private void FindCrashRecords(string AppName, out WindowsCrashRecords.ApplicationErrorEvent CrashEvent, out DirectoryInfo WerReport, out Dictionary<string, string> ReportValues, out FileInfo LocalDump, out FileInfo HeldDump, out bool bEventLogRead)
		{
			CrashEvent = null;
			WerReport = null;
			ReportValues = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
			LocalDump = null;
			HeldDump = null;
			DirectoryInfo DumpFolder = WindowsCrashRecords.GetLocalDumpFolder(AppName);

			// Without the flag the role ran with SEM_NOGPFAULTERRORBOX, so Windows kept nothing to wait for; one look covers a machine configured otherwise. A cancelled run still gets the one look: the record is what a crashed role leaves behind
			int Looks = WindowsAppInstall.HasFlag(CommandLine, "AllowWindowsErrorReporting") ? CrashRecordLookups : 1;
			bool bEventsReadable = true;
			// The stores are read until a read stalled, here or in another collection; a look reads them once, for the report and whether WerFault has released it
			bool bStoresReadable = true;
			// The report is settled once it is found and released, or once there is none to look for; until then a look reads the stores, and a released report stays released
			bool bReportSettled = false;
			bool bReportReleased = false;
			TimeSpan Waiting = TimeSpan.Zero;
			bool bFinalAsk = false;
			for (int Look = 1; Look <= Looks; )
			{
				// A look reserves its time (its wait, its event query, its store read and its dump-folder read, at most) before it runs, so collections looking at the same time cannot all spend the same remainder; what it did not use goes back, what it overran is spent. The dump-folder read is reserved whether or not the pid is known yet: the event query of this look may name it
				TimeSpan LookAllowance = CrashRecordRetryDelay
					+ (CrashEvent == null && bEventsReadable ? EventQueryTimeout : TimeSpan.Zero)
					+ (!bReportSettled && bStoresReadable ? EventQueryTimeout : TimeSpan.Zero)
					+ (LocalDump == null && DumpFolder != null ? EventQueryTimeout : TimeSpan.Zero);
				// Counted as holding a reservation before taking one, so a role short of a look never sees reserved time with no one to give it back
				Interlocked.Increment(ref LookersCount);
				TimeSpan Reserved;
				if (Look == 1)
				{
					// The first look is always made and charged all the same, past the end of the budget if need be, so the roles looking next see it
					Spend(ref CrashRecordLookupSpent, LookAllowance);
					Reserved = LookAllowance;
				}
				else
				{
					Reserved = Reserve(CrashRecordLookupBudget, ref CrashRecordLookupSpent, LookAllowance);
					if (Globals.CancelSignalled || Reserved < LookAllowance)
					{
						// A cancelled run ends the looks. Short of a look, the time goes back and this look waits one delay for a role holding a reservation to give its unused time back, then asks again. What is there is taken as it is
						Spend(ref CrashRecordLookupSpent, -Reserved);
						Interlocked.Decrement(ref LookersCount);
						if (Globals.CancelSignalled)
						{
							break;
						}
						// Waiting is not looking: it does not use up a look, and it lasts no longer than a look can hold its reservation
						if (Volatile.Read(ref LookersCount) > 0 && (Waiting += CrashRecordRetryDelay) <= LongestLook)
						{
							Thread.Sleep(CrashRecordRetryDelay);
							bFinalAsk = false;
							continue;
						}
						// With no reservation held nothing more can come back, except what a holder gave back as it let go: one more ask without a wait, then the looks end
						if (bFinalAsk)
						{
							break;
						}
						bFinalAsk = true;
						continue;
					}
				}
				// A look made starts the next shortage's wait afresh
				Waiting = TimeSpan.Zero;
				bFinalAsk = false;
				Stopwatch LookTime = Stopwatch.StartNew();
				try
				{
					if (Look > 1)
					{
						Thread.Sleep(CrashRecordRetryDelay);
					}

					if (CrashEvent == null && bEventsReadable)
					{
						bEventsReadable = WindowsCrashRecords.TryQueryApplicationErrorEvents(LaunchTimeUtc, EventQueryTimeout, out List<WindowsCrashRecords.ApplicationErrorEvent> Events);
						if (bEventsReadable)
						{
							CrashEvent = WindowsCrashRecords.SelectCrashEvent(Events, LaunchedProcessId, AppName, LaunchTimeUtc, ProcessStartUtc);
						}
					}

					// A cancelled run ends a look under way too, after the one look every crashed role gets; the reads not made give their reserved time back below
					if (Look > 1 && Globals.CancelSignalled)
					{
						break;
					}

					// One read of the stores a look: the report (found again by its id when Windows moved it from the queue to the archive between looks) and whether WerFault has released it
					if (!bReportReleased && !string.IsNullOrEmpty(CrashEvent?.ReportId) && bStoresReadable)
					{
						string ReportId = CrashEvent.ReportId;
						DirectoryInfo KnownReport = WerReport;
						if (WerStores.TryRead(WerStoresName, EventQueryTimeout, () =>
						{
							Dictionary<string, string> Values = null;
							DirectoryInfo Report = KnownReport != null && Directory.Exists(KnownReport.FullName)
								? KnownReport : WindowsCrashRecords.FindWerReport(ReportId, AppName, LaunchTimeUtc, out Values);
							return (Report, Values, Report != null && WindowsCrashRecords.IsReleased(Report));
						}, out (DirectoryInfo Report, Dictionary<string, string> Values, bool bReleased) Found, out bool bStoresGone))
						{
							WerReport = Found.Report;
							ReportValues = Found.Values ?? ReportValues;
							bReportReleased = Found.bReleased;
						}
						else if (bStoresGone)
						{
							bStoresReadable = false;
						}
					}

					if (Look > 1 && Globals.CancelSignalled)
					{
						break;
					}

					int DumpProcessId = CrashEvent?.ProcessId ?? LaunchedProcessId;
					if (LocalDump == null && DumpFolder != null && DumpProcessId != 0)
					{
						DirectoryInfo Folder = DumpFolder;
						if (DumpFolders.TryRead("the dump folder " + Folder.FullName, EventQueryTimeout, () => WindowsCrashRecords.FindLocalDumps(Folder, AppName, DumpProcessId, LaunchTimeUtc), out List<FileInfo> Dumps, out bool bFolderGone))
						{
							LocalDump = Dumps.FirstOrDefault();
						}
						else if (bFolderGone)
						{
							DumpFolder = null;
						}
					}

					// The event log is not asked again after a query failed, nor are the stores after a read stalled; the looks go on for a report WerFault still holds and for the dump
					bool bEventAndReportDone = CrashEvent == null ? !bEventsReadable : string.IsNullOrEmpty(CrashEvent.ReportId) || bReportReleased || !bStoresReadable;
					bReportSettled = bEventAndReportDone;
					bool bComplete = bEventAndReportDone && (LocalDump != null || DumpFolder == null || DumpProcessId == 0);
					if (bComplete)
					{
						break;
					}
					Look++;
				}
				finally
				{
					Spend(ref CrashRecordLookupSpent, LookTime.Elapsed - Reserved);
					Interlocked.Decrement(ref LookersCount);
				}
			}
			bEventLogRead = bEventsReadable;

			// A cancelled run makes no reads after the looks: what the looks found is what it saves
			if (Globals.CancelSignalled)
			{
				return;
			}

			// The reads after the looks are charged to the looking budget as well and hold the looker count like a look, but are made on whatever is left like the first look, not reserved: a role whose looks took long must still get the dump WerFault released late, and each read keeps its own 10 s bound
			bool bReportRead = bStoresReadable && (WerReport != null || !string.IsNullOrEmpty(CrashEvent?.ReportId) || LaunchedProcessId == 0);
			TimeSpan LateReserved = (bReportRead ? EventQueryTimeout : TimeSpan.Zero) + (LocalDump == null && DumpFolder != null ? EventQueryTimeout : TimeSpan.Zero);
			bool bLateLooker = LateReserved > TimeSpan.Zero;
			if (bLateLooker)
			{
				Interlocked.Increment(ref LookersCount);
			}
			Spend(ref CrashRecordLookupSpent, LateReserved);
			Stopwatch LateTime = Stopwatch.StartNew();
			try
			{
				// Report.wer is read again for the summary: the first read may have come before WerFault finished writing it
				if (WerReport != null && bStoresReadable)
				{
					DirectoryInfo SummaryReport = WerReport;
					if (WerStores.TryRead(WerStoresName, EventQueryTimeout, () => WindowsCrashRecords.ReadWerReport(SummaryReport), out Dictionary<string, string> CompleteValues, out _) && CompleteValues.Count >= ReportValues.Count)
					{
						ReportValues = CompleteValues;
					}
				}

				// A report the looks never found is searched once more by its id, as the dump folder is below: Windows may have written it since the last look
				string LateReportId = CrashEvent?.ReportId;
				if (WerReport == null && !string.IsNullOrEmpty(LateReportId) && bStoresReadable)
				{
					if (WerStores.TryRead(WerStoresName, EventQueryTimeout, () =>
					{
						DirectoryInfo LateReport = WindowsCrashRecords.FindWerReport(LateReportId, AppName, LaunchTimeUtc, out Dictionary<string, string> Values);
						return (LateReport, Values);
					}, out (DirectoryInfo Report, Dictionary<string, string> Values) Found, out _) && Found.Report != null)
					{
						WerReport = Found.Report;
						ReportValues = Found.Values;
					}
				}

				// Only a role with no process id may take the executable's newest report or dump, and only when no event named one
				if (WerReport == null && LaunchedProcessId == 0 && string.IsNullOrEmpty(CrashEvent?.ReportId) && bStoresReadable)
				{
					if (WerStores.TryRead(WerStoresName, EventQueryTimeout, () =>
					{
						DirectoryInfo NewestReport = WindowsCrashRecords.FindWerReport(null, AppName, LaunchTimeUtc, out Dictionary<string, string> Values);
						return (NewestReport, Values);
					}, out (DirectoryInfo Report, Dictionary<string, string> Values) Newest, out _))
					{
						WerReport = Newest.Report;
						ReportValues = Newest.Values;
					}
				}

				if (LocalDump == null && LaunchedProcessId == 0 && (CrashEvent?.ProcessId ?? 0) == 0 && DumpFolder != null)
				{
					DirectoryInfo AnyFolder = DumpFolder;
					if (DumpFolders.TryRead("the dump folder " + AnyFolder.FullName, EventQueryTimeout, () => WindowsCrashRecords.FindLocalDumps(AnyFolder, AppName, 0, LaunchTimeUtc), out List<FileInfo> AnyDumps, out bool bAnyFolderGone))
					{
						LocalDump = AnyDumps.FirstOrDefault();
					}
					else if (bAnyFolderGone)
					{
						DumpFolder = null;
					}
				}

				// One last pass finds a dump released since the last look, or names one WerFault is still writing: this instance does not look again
				if (LocalDump == null && DumpFolder != null)
				{
					int LateProcessId = CrashEvent?.ProcessId ?? LaunchedProcessId;
					DirectoryInfo LateFolder = DumpFolder;
					DumpFolders.TryRead("the dump folder " + LateFolder.FullName, EventQueryTimeout, () =>
					{
						FileInfo Dump = WindowsCrashRecords.FindLocalDump(LateFolder, AppName, LateProcessId, LaunchTimeUtc, out bool bHeldNow);
						return (Dump, bHeldNow);
					}, out (FileInfo Dump, bool bHeld) Late, out _);
					FileInfo LateDump = Late.Dump;
					if (Late.bHeld)
					{
						HeldDump = LateDump;
					}
					else
					{
						LocalDump = LateDump;
					}
				}
			}
			finally
			{
				Spend(ref CrashRecordLookupSpent, LateTime.Elapsed - LateReserved);
				if (bLateLooker)
				{
					Interlocked.Decrement(ref LookersCount);
				}
			}
		}

		private static void LogCrashSummary(string AppName, string ExitCodeHex, WindowsCrashRecords.ApplicationErrorEvent CrashEvent, bool bEventLogRead, Dictionary<string, string> ReportValues, int SavedCount, string RecordDirectory, List<string> NotSaved)
		{
			string Incomplete = NotSaved.Count > 0 ? $"; record incomplete, not saved: {string.Join(", ", NotSaved.Select(Path.GetFileName))}" : "";
			if (CrashEvent == null && !bEventLogRead)
			{
				Log.Info("The Application event log could not be read for {AppName} (crash code {ExitCode}); saved {Count} record file(s) to {RecordDirectory}{Incomplete}",
					AppName, ExitCodeHex, SavedCount, RecordDirectory, Incomplete);
				return;
			}
			if (CrashEvent == null)
			{
				Log.Info("Windows logged no Application Error event for {AppName} (crash code {ExitCode}); saved {Count} record file(s) to {RecordDirectory}{Incomplete}",
					AppName, ExitCodeHex, SavedCount, RecordDirectory, Incomplete);
				return;
			}

			// Every fail-fast has the same exception code; the report's fail-fast code says which check failed
			string FailFastCode = WindowsCrashRecords.IsFailFast(CrashEvent.ExceptionCode)
				? WindowsCrashRecords.DescribeFailFastCode(WindowsCrashRecords.GetWerSignature(ReportValues, "Exception Data"))
				: null;
			// Info, not Error: the test decides whether the crash fails it (IgnoreRoleFailures), and Horde fails a step on any Error line
			Log.Info("Windows recorded a crash of {AppName} (pid {ProcessId}): exception {ExceptionCode}{FailFastCode} in {ModuleName} {ModuleVersion} at offset {FaultingOffset} ({ModulePath}). Saved {Count} record file(s) to {RecordDirectory}{Incomplete}",
				CrashEvent.AppName, $"0x{CrashEvent.ProcessId:X}", $"0x{CrashEvent.ExceptionCode:X8}", FailFastCode != null ? $", fail-fast code {FailFastCode}" : "",
				CrashEvent.ModuleName, CrashEvent.ModuleVersion, $"0x{CrashEvent.FaultingOffset:X}", CrashEvent.ModulePath, SavedCount, RecordDirectory, Incomplete);
		}

		protected override void GenerateDump()
		{
			string CrashDumpPath = Path.Combine(Install.DesktopDevice.UserDir, "Saved", "Crashes");
			bool WroteDump = false;
			if (!Directory.Exists(CrashDumpPath))
			{
				Directory.CreateDirectory(CrashDumpPath);
			}

			// ProcessObject is null once StopProcess() has run, so capture it once rather than dereferencing it three times below.
			Process DumpProcess = ProcessResult.ProcessObject;
			if (DumpProcess == null)
			{
				Log.Warning(KnownLogEvents.Gauntlet, "Unable to write minidump: the process handle is no longer available.");
				return;
			}

			string DumpName = Path.Combine(CrashDumpPath, Path.GetFileNameWithoutExtension(DumpProcess.ProcessName) + ".dmp");
			using (FileStream CrashDumpStream = File.Create(DumpName))
			{
				WroteDump = MiniDumpWriteDump(DumpProcess.SafeHandle, (uint)DumpProcess.Id,
					CrashDumpStream.SafeFileHandle, MINIDUMP_TYPE.MiniDumpNormal, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
				if (!WroteDump)
				{
					Int32 Error = Marshal.GetLastWin32Error();
					string ErrorMessage = new Win32Exception(Error).Message;
					Log.Error(KnownLogEvents.Gauntlet, "Failed to write minidump. Error: {Error} (GetLastError={LastError})", ErrorMessage, Error);
				}
			}
			if (!WroteDump)
			{
				File.Delete(DumpName);
			}
			else
			{
				Log.Error(KnownLogEvents.Gauntlet_TestEvent, "Wrote minidump to {FileName}", DumpName);
				const string AnalyzeCommand = "!analyze -v -hang";
				List<string> Stack = AnalyzeStack(DumpName, AnalyzeCommand, CdbTimeout);
				if (Stack != null && Stack.Any())
				{
					Log.Error(KnownLogEvents.Horde_BuildHealth_Ignore, "{Analysis}", DescribeStack(DumpName, AnalyzeCommand, Stack));
				}
				else if (Stack != null)
				{
					Log.Warning(KnownLogEvents.Horde_BuildHealth_Ignore, "Could not find stack analysis from cdb command.");
				}
			}
		}

		/// <summary>
		/// The stack cdb's analysis finds in a dump (empty when it finds none), or null when cdb did not run or did not finish. Only runs on build machines, where AutoSDK provides cdb.
		/// </summary>
		private static List<string> AnalyzeStack(string DumpName, string AnalyzeCommand, TimeSpan Timeout)
		{
			if (!CommandUtils.IsBuildMachine)
			{
				return null;
			}

			FileReference CDB = GetCDBExe();
			if (CDB == null)
			{
				return null;
			}

			// ArgumentList hands cdb the dump path untouched; Utils.RunLocalProcessAndReturnStdOut would rewrite an apostrophe in it
			ProcessStartInfo StartInfo = new ProcessStartInfo(CDB.FullName)
			{
				UseShellExecute = false,
				RedirectStandardOutput = true,
				CreateNoWindow = true
			};
			foreach (string Argument in new[] { "-z", DumpName, "-c", $"{AnalyzeCommand}; q" })
			{
				StartInfo.ArgumentList.Add(Argument);
			}

			// Started under CdbLock so the exit handler sees it, and not at all once UAT's exit has begun
			Process Cdb;
			lock (CdbLock)
			{
				if (bUatExiting)
				{
					return null;
				}
				try
				{
					Cdb = Process.Start(StartInfo);
				}
				catch (Exception Ex) when (Ex is Win32Exception || Ex is InvalidOperationException)
				{
					Log.Verbose("Could not start cdb: {Message}", Ex.Message);
					return null;
				}
				RunningCdbs.Add(Cdb);
			}

			string Output;
			try
			{
				using (Cdb)
				{
					Task<string> OutputTask = Cdb.StandardOutput.ReadToEndAsync();
					// Waited in slices so a cancelled run stops cdb instead of sitting out the timeout
					Stopwatch Waited = Stopwatch.StartNew();
					while (!Cdb.WaitForExit(1000) && Waited.Elapsed < Timeout && !Globals.CancelSignalled)
					{
					}
					if (!Cdb.HasExited)
					{
						try
						{
							Cdb.Kill(true);
						}
						catch (Exception Ex) when (Ex is Win32Exception || Ex is InvalidOperationException || Ex is AggregateException)
						{
							Log.Verbose("Could not stop cdb: {Message}", Ex.Message);
						}

						// An analysis that finished while cdb was being stopped still counts; reading the output of one that survived would wait on its pipe forever
						if (!Cdb.HasExited || Cdb.ExitCode != 0)
						{
							Log.Info("cdb did not finish analyzing {DumpName} within {Timeout}{Cancelled}; no stack is logged for it", DumpName, Timeout, Globals.CancelSignalled ? " (run cancelled)" : "");
							return null;
						}
					}

					Output = OutputTask.Result;
				}
			}
			finally
			{
				lock (CdbLock)
				{
					RunningCdbs.Remove(Cdb);
				}
			}

			return WindowsCrashRecords.ParseCdbStack(Output);
		}

		private static string DescribeStack(string DumpName, string AnalyzeCommand, List<string> Stack)
		{
			return Stack.Any()
				? $"Stack analysis produced with 'cdb -z \"{DumpName}\" -c \"{AnalyzeCommand}; q\"':\n{string.Join('\n', Stack)}"
				: $"cdb found no stack in {DumpName}";
		}

		private static FileReference GetCDBExe()
		{
			// Trying to look for auto sdk latest WindowsKits debugger tools
			DirectoryReference HostAutoSdkDir = null;
			if (UEBuildPlatformSDK.TryGetHostPlatformAutoSDKDir(out HostAutoSdkDir))
			{
				DirectoryReference WindowsKitsDebuggersDirAutoSdk = DirectoryReference.Combine(HostAutoSdkDir, "Win64", "Windows Kits", "Debuggers");
				if (DirectoryReference.Exists(WindowsKitsDebuggersDirAutoSdk))
				{
					FileReference CDBExe64 = FileReference.Combine(WindowsKitsDebuggersDirAutoSdk, "x64", "cdb.exe");
					if (FileReference.Exists(CDBExe64))
					{
						return CDBExe64;
					}
				}
			}

			return null;
		}
	}

	public class Win64DeviceFactory : IDeviceFactory
	{
		public bool CanSupportPlatform(UnrealTargetPlatform? Platform)
		{
			return Platform == UnrealTargetPlatform.Win64;
		}

		public ITargetDevice CreateDevice(string InRef, string InCachePath, string InParam = null)
		{
			if (RemoteWinSupport.IsRemoteDevice(InRef, UnrealTargetPlatform.Win64))
			{
				return new TargetDeviceRemoteWin(InRef, InCachePath, UnrealTargetPlatform.Win64);
			}

			return new TargetDeviceWindows(InRef, InCachePath);
		}
	}

	public class WindowsPlatformSupport : TargetPlatformSupportBase
	{
		public override UnrealTargetPlatform? Platform => UnrealTargetPlatform.Win64;
		public override bool IsHostMountingSupported() => true;
		public override string GetHostMountedPath(string Path) => Path;
	}
}