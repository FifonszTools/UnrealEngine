// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading;
using System.Xml.Linq;
using AutomationTool;
using UnrealBuildTool;
using System.Text.RegularExpressions;
using EpicGames.Core;
using UnrealBuildBase;
using Gauntlet.Utils;
using static AutomationTool.ProcessResult;

namespace Gauntlet
{
	public class TargetDeviceMac : TargetDeviceDesktopCommon
	{
		public TargetDeviceMac(string InName, string InCachePath)
			: base(InName, InCachePath)
		{
			Platform = UnrealTargetPlatform.Mac;
			RunOptions = CommandUtils.ERunOptions.NoWaitForExit;
		}

		public override void InstallBuild(UnrealAppConfig AppConfig)
		{
			IBuild Build = AppConfig.Build;
			switch (Build)
			{
				case NativeStagedBuild:
				case EditorBuild:
				{
					Log.Info("Skipping installation of {BuildType}", Build.GetType().Name);
					break;
				}

				case StagedBuild:
				case MacPackagedBuild:
				{
					string BuildDir;
					if (Build is StagedBuild)
					{
						BuildDir = (Build as StagedBuild).BuildPath;
					}
					else
					{
						BuildDir = (Build as MacPackagedBuild).BuildPath;
					}

					// If the build already exists on this drive, we can skip installation
					string BuildVolume = GetVolumeName(BuildDir);
					string LocalRoot = GetVolumeName(Environment.CurrentDirectory);
					if (!string.IsNullOrEmpty(BuildVolume) && BuildVolume.Equals(LocalRoot, StringComparison.OrdinalIgnoreCase))
					{
						Log.Info("Build exists on desired volume, skipping installation");
						return;
					}

					// Otherwise, determine the desired installation directory and install the build
					string InstallDir = GetTargetBuildDirectory(BuildDir, AppConfig.Sandbox,
						AppConfig.ProjectName, AppConfig.ProcessType.ToString());

					SystemHelpers.CopyDirectory(BuildDir, InstallDir, SystemHelpers.CopyOptions.Mirror);
					break;
				}

				default:
					throw new AutomationException("{0} is not a valid build type for {1}", Build.GetType().Name, Platform);
			}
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
				case MacPackagedBuild:
					Install = CreatePackagedInstall(AppConfig, Build as MacPackagedBuild);
					break;
				default:
					throw new AutomationException("{0} is an invalid build type for {1}!", Build.GetType().Name, Platform);
			}

			return Install;
		}

		public override IAppInstance Run(IAppInstall App)
		{
			MacAppInstall MacInstall = App as MacAppInstall;

			if (MacInstall == null)
			{
				throw new AutomationException("Invalid install type!");
			}

			Log.Info("Launching {0} on {1}", App.Name, ToString());
			Log.Info("\tExecutablePath={0} WorkingDirectory={1}", MacInstall.ExecutablePath, MacInstall.WorkingDirectory);
			Log.Verbose("\t{0}", MacInstall.CommandArguments);

			string ResolvedExecutablePath = GetExecutableIfBundle(MacInstall.ExecutablePath);
			if (!OperatingSystem.IsWindows() && File.Exists(ResolvedExecutablePath))
			{
				// Dedicated server staging/pak runs on a Windows-hosted content agent, and Windows NTFS has no concept
				// of the Unix executable bit to preserve through that hop (SafeCopyFile in Utils.cs explicitly skips
				// Unix-mode preservation when OperatingSystem.IsWindows()). Restore it here instead, on the actual Mac
				// test agent this code runs on, right before launch - this device code already runs natively on the
				// target OS, so a plain chmod-equivalent is simpler than Linux's wrapper-script approach.
				File.SetUnixFileMode(ResolvedExecutablePath,
					UnixFileMode.UserRead | UnixFileMode.UserWrite | UnixFileMode.UserExecute |
					UnixFileMode.GroupRead | UnixFileMode.GroupExecute |
					UnixFileMode.OtherRead | UnixFileMode.OtherExecute);
			}

			ILongProcessResult Result = new LongProcessResult(
				ResolvedExecutablePath,
				MacInstall.CommandArguments,
				MacInstall.RunOptions,
				OutputCallback: MacInstall.FilterLoggingDelegate,
				WorkingDir: MacInstall.WorkingDirectory,
				LocalCache: MacInstall.Device.LocalCachePath
			);

			if (Result.HasExited && Result.ExitCode != 0)
			{
				throw new AutomationException("Failed to launch {0}. Error {1}", MacInstall.ExecutablePath, Result.ExitCode);
			}

			return new MacAppInstance(MacInstall, Result, MacInstall.LogFile);
		}

		protected override IAppInstall CreateNativeStagedInstall(UnrealAppConfig AppConfig, NativeStagedBuild Build)
		{
			PopulateDirectoryMappings(Build.BuildPath);

			MacAppInstall MacApp = new MacAppInstall(AppConfig.Name, AppConfig.ProjectName, this)
			{
				ExecutablePath = Path.Combine(Build.BuildPath, Build.ExecutablePath),
				WorkingDirectory = Build.BuildPath
			};
			MacApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, Build.BuildPath);

			return MacApp;
		}

		protected override IAppInstall CreateStagedInstall(UnrealAppConfig AppConfig, StagedBuild Build)
		{
			string BuildPath = GetTargetBuildDirectory(Build.BuildPath, AppConfig.Sandbox,
				AppConfig.ProjectName, AppConfig.ProcessType.ToString());
			string BundlePath = Path.Combine(BuildPath, Build.ExecutablePath);

			return CreateMacInstall(AppConfig, BuildPath, BundlePath);
		}

		protected override IAppInstall CreateEditorInstall(UnrealAppConfig AppConfig, EditorBuild Build)
		{
			PopulateDirectoryMappings(AppConfig.ProjectFile.Directory.FullName);

			MacAppInstall MacApp = new MacAppInstall(AppConfig.Name, AppConfig.ProjectName, this)
			{
				ExecutablePath = GetExecutableIfBundle(Build.ExecutablePath),
				WorkingDirectory = Path.GetFullPath(Build.ExecutablePath)
			};
			MacApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, Build.ExecutablePath);

			return MacApp;
		}

		protected IAppInstall CreatePackagedInstall(UnrealAppConfig AppConfig, MacPackagedBuild Build)
		{
			string BuildDir = GetTargetBuildDirectory(Build.BuildPath, AppConfig.Sandbox,
				AppConfig.ProjectName, AppConfig.ProcessType.ToString());

			// Packaged builds use the BuildDir as the bundle
			return CreateMacInstall(AppConfig, BuildDir, BuildDir);
		}

		// Creates MacAppInstalls for StagedBuilds and MacPackagedBuilds
		protected IAppInstall CreateMacInstall(UnrealAppConfig AppConfig, string BuildPath, string BundlePath)
		{
			PopulateDirectoryMappings(BuildPath);

			MacAppInstall MacApp = new MacAppInstall(AppConfig.Name, AppConfig.ProjectName, this)
			{
				ExecutablePath = GetExecutableIfBundle(BundlePath),
				WorkingDirectory = BuildPath
			};
			MacApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, BuildPath);


			return MacApp;
		}

		protected string GetVolumeName(string InPath)
		{
			Match M = Regex.Match(InPath, @"/Volumes/(.+?)/");

			if (M.Success)
			{
				return M.Groups[1].ToString();
			}

			return "";
		}

		/// <summary>
		/// If the path is to Foo.app this returns the actual executable to use (e.g. Foo.app/Contents/MacOS/Foo).
		/// </summary>
		/// <param name="InBundlePath"></param>
		/// <returns></returns>
		protected string GetExecutableIfBundle(string InBundlePath)
		{
			if (Path.GetExtension(InBundlePath).Equals(".app", StringComparison.OrdinalIgnoreCase))
			{
				// Technically we should look at the plist, but for now...
				string BaseName = Path.GetFileNameWithoutExtension(InBundlePath);
				return Path.Combine(InBundlePath, "Contents", "MacOS", BaseName);
			}

			return InBundlePath;
		}

		/// <summary>
		/// Copies a build folder (either a package.app or a folder with a staged built) to a local path if necessary.
		/// Necessary is defined as not being on locally attached storage
		/// </summary>
		/// <param name="AppConfig"></param>
		/// <param name="InBuildPath"></param>
		/// <returns></returns>
		protected string CopyBuildIfNecessary(UnrealAppConfig AppConfig, string InBuildPath)
		{
			string BuildDir = InBuildPath;

			string BuildVolume = GetVolumeName(BuildDir);
			string LocalRoot = GetVolumeName(Environment.CurrentDirectory);

			// Must be on our volume to run
			if (!string.IsNullOrEmpty(BuildVolume) && BuildVolume.Equals(LocalRoot, StringComparison.OrdinalIgnoreCase) == false)
			{
				string SubDir = string.IsNullOrEmpty(AppConfig.Sandbox) ? AppConfig.ProjectName : AppConfig.Sandbox;
				string InstallDir = Path.Combine(InstallRoot, SubDir, AppConfig.ProcessType.ToString());

				if (!AppConfig.SkipInstall)
				{
					SystemHelpers.CopyDirectory(BuildDir, InstallDir, SystemHelpers.CopyOptions.Mirror);
				}
				else
				{
					Log.Info("Skipping install of {0} (-SkipInstall)", BuildDir);
				}

				BuildDir = InstallDir;
				SystemHelpers.MarkDirectoryForCleanup(InstallDir);
			}

			return BuildDir;
		}

		private string GetTargetBuildDirectory(string BasePath, string Sandbox, string Project, string ProcessType)
		{
			string TargetDir = BasePath;

			string BuildVolume = GetVolumeName(TargetDir);
			string LocalRoot = GetVolumeName(Environment.CurrentDirectory);
			if (!string.IsNullOrEmpty(BuildVolume) && !BuildVolume.Equals(LocalRoot, StringComparison.OrdinalIgnoreCase))
			{
				string SubDir = string.IsNullOrEmpty(Sandbox) ? Project : Sandbox;
				string InstallDir = Path.Combine(InstallRoot, SubDir, ProcessType);
				TargetDir = InstallDir;
			}

			return TargetDir;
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

				case MacPackagedBuild:
					return InstallPackagedBuild(AppConfig, AppConfig.Build as MacPackagedBuild);

				case EditorBuild:
					return InstallEditorBuild(AppConfig, AppConfig.Build as EditorBuild);

				default:
					throw new AutomationException("{0} is an invalid build type!", AppConfig.Build.ToString());
			}
		}

		protected override IAppInstall InstallNativeStagedBuild(UnrealAppConfig AppConfig, NativeStagedBuild InBuild)
		{
			MacAppInstall MacApp = new MacAppInstall(AppConfig.Name, AppConfig.ProjectName, this);
			MacApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, InBuild.BuildPath);
			MacApp.WorkingDirectory = InBuild.BuildPath;
			MacApp.ExecutablePath = Path.Combine(InBuild.BuildPath, InBuild.ExecutablePath);

			CopyAdditionalFiles(AppConfig.FilesToCopy);

			return MacApp;
		}

		protected override IAppInstall InstallEditorBuild(UnrealAppConfig AppConfig, EditorBuild Build)
		{
			MacAppInstall MacApp = new MacAppInstall(AppConfig.Name, AppConfig.ProjectName, this);
			MacApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, Build.ExecutablePath);
			MacApp.WorkingDirectory = Path.GetFullPath(Build.ExecutablePath);
			MacApp.ExecutablePath = GetExecutableIfBundle(Build.ExecutablePath);

			if (LocalDirectoryMappings.Count == 0)
			{
				PopulateDirectoryMappings(AppConfig.ProjectFile.Directory.FullName);
			}

			CopyAdditionalFiles(AppConfig.FilesToCopy);

			return MacApp;
		}

		protected override IAppInstall InstallStagedBuild(UnrealAppConfig AppConfig, StagedBuild Build)
		{
			string BuildPath = CopyBuildIfNecessary(AppConfig, Build.BuildPath);
			string BundlePath = Path.Combine(BuildPath, Build.ExecutablePath);
			return InstallBuild(AppConfig, BuildPath, BundlePath);
		}

		protected IAppInstall InstallPackagedBuild(UnrealAppConfig AppConfig, MacPackagedBuild Build)
		{
			string BuildPath = CopyBuildIfNecessary(AppConfig, Build.BuildPath);
			return InstallBuild(AppConfig, BuildPath, BuildPath);
		}

		protected IAppInstall InstallBuild(UnrealAppConfig AppConfig, string BuildPath, string BundlePath)
		{
			MacAppInstall MacApp = new MacAppInstall(AppConfig.Name, AppConfig.ProjectName, this);
			MacApp.SetDefaultCommandLineArguments(AppConfig, RunOptions, BuildPath);
			MacApp.WorkingDirectory = BuildPath;
			MacApp.ExecutablePath = GetExecutableIfBundle(BundlePath);

			PopulateDirectoryMappings(BuildPath);

			CopyAdditionalFiles(AppConfig.FilesToCopy);

			// check for a local newer executable
			if (Globals.Params.ParseParam("dev")
				&& AppConfig.ProcessType.UsesEditor() == false
				&& AppConfig.ProjectFile != null)
			{
				// Get project properties
				ProjectProperties Props = ProjectUtils.GetProjectProperties(AppConfig.ProjectFile,
					new List<UnrealTargetPlatform>(new[] { AppConfig.Platform.Value }),
					new List<UnrealTargetConfiguration>(new[] { AppConfig.Configuration }));

				// Would this executable be built under Engine or a Project?
				DirectoryReference WorkingDir = Props.bIsCodeBasedProject ? AppConfig.ProjectFile.Directory : Unreal.EngineDirectory;

				// The bundlepath may be under Binaries/Mac for a staged build, or it could be in any folder for a packaged build so just use the name and
				// build the path ourselves
				string LocalProjectBundle = FileReference.Combine(WorkingDir, "Binaries", "Mac", Path.GetFileName(BundlePath)).FullName;

				string LocalProjectBinary = GetExecutableIfBundle(LocalProjectBundle);

				bool LocalFileExists = File.Exists(LocalProjectBinary);
				bool LocalFileNewer = LocalFileExists && File.GetLastWriteTime(LocalProjectBinary) > File.GetLastWriteTime(MacApp.ExecutablePath);

				Log.Verbose("Checking for newer binary at {0}", LocalProjectBinary);
				Log.Verbose("LocalFile exists: {0}. Newer: {1}", LocalFileExists, LocalFileNewer);

				if (LocalFileExists && LocalFileNewer)
				{
					// need to -basedir to have our exe load content from the path that the bundle sits in
					MacApp.CommandArguments += string.Format(" -basedir={0}", Path.GetDirectoryName(BundlePath));
					MacApp.ExecutablePath = LocalProjectBinary;
				}
			}

			return MacApp;
		}
		#endregion
	}

	public class MacAppInstall : DesktopCommonAppInstall<TargetDeviceMac>
	{
		[Obsolete("Will be removed in a future release. Use WorkingDirectory instead.")]
		public string LocalPath
		{
			get => WorkingDirectory;
			set { } // intentional nop
		}

		public MacAppInstall(string InName, string InProjectName, TargetDeviceMac InDevice)
			: base(InName, InProjectName, InDevice)
		{ }
	}

	public class MacAppInstance : DesktopCommonAppInstance<MacAppInstall, TargetDeviceMac>
	{
		// Both locations are shared by every process on the host: reports are matched by pid, else by executable name (.ips) or the launch -userdir (engine folders), and by launch time
		readonly DateTime LaunchTimeUtc;

		// -userdir exactly as this process was launched with; the device's UserDir can be relocated later by CleanArtifacts
		readonly string LaunchedUserDir;

		// pid of the launched process, or 0 when a concurrent StopProcess() had already nulled or closed the handle; every .ips body records the pid
		readonly int ProcessId;

		// 128 + signal for the signals macOS writes a crash report for (QUIT, ILL, TRAP, ABRT, EMT, FPE, BUS, SEGV, SYS); SIGKILL and clean exits never produce one
		static readonly int[] CrashSignalExitCodes = { 131, 132, 133, 134, 135, 136, 138, 139, 140 };

		// Kill() waits on the sample, so keep it short; lines logged per thread bound the step log
		const int HangSampleSeconds = 5;
		const int MaxHangSampleLines = 60;
		static readonly Regex SampleThreadHeader = new Regex(@"^ {4}\d+ Thread_\d+", RegexOptions.Compiled);

		bool bHaveSavedArtifacts;

		string CrashDir => Path.Combine(Install.ArtifactPath, "Crashes");
		string ProcessName => Path.GetFileNameWithoutExtension(Install.ExecutablePath);

		public MacAppInstance(MacAppInstall InInstall, ILongProcessResult InProcess, string ProcessLogFile = null)
			: base(InInstall, InProcess, ProcessLogFile)
		{
			LaunchTimeUtc = DateTime.UtcNow;
			LaunchedUserDir = UserDirArgument(CommandLine);
			ProcessId = ProcessIdOf(InProcess);
		}

		public override string ArtifactPath
		{
			get
			{
				if (HasExited && !bHaveSavedArtifacts)
				{
					bHaveSavedArtifacts = true;
					try
					{
						SaveCrashReports();
					}
					catch (Exception Ex)
					{
						Log.Warning(KnownLogEvents.Gauntlet, "Crash report collection failed for {Process}: {Message}", ProcessName, Ex.Message);
					}
				}

				return Install.ArtifactPath;
			}
		}

		/// <summary>
		/// Copies the .ips reports written by the macOS crash reporter and the CrashReport/EnsureReport folders written by the engine's own
		/// Mac handler into the artifact folder, so they are archived like any other file. Neither lands under the -userdir tree.
		/// </summary>
		void SaveCrashReports()
		{
			// The system reporter writes the .ips a few seconds after a crash signal: poll until this process's report has settled, then keep only its own
			DateTime Deadline = DateTime.UtcNow.AddSeconds(10);
			List<FileInfo> Candidates = FindSystemCrashReports();
			while (CrashSignalExitCodes.Contains(ExitCode) && DateTime.UtcNow < Deadline && !HaveSettledReport(Candidates))
			{
				Thread.Sleep(1000);
				Candidates = FindSystemCrashReports();
			}
			List<FileInfo> SystemReports = Candidates.Where(IsThisProcessReport).ToList();

			List<DirectoryInfo> EngineReports = FindEngineCrashReports();
			if (SystemReports.Count == 0 && EngineReports.Count == 0)
			{
				// Record the exit code when nothing was collected: a plain error exit and a death that left no report look the same otherwise
				if (ExitCode != 0)
				{
					Log.Info("No macOS or engine crash report found for {Process} (exit code {ExitCode})", ProcessName, ExitCode);
				}
				return;
			}

			foreach (FileInfo Report in SystemReports)
			{
				if (TryCollect(Report.FullName, () => Report.CopyTo(Path.Combine(CrashDir, Report.Name), true)))
				{
					LogCrashReportSummary(Report);
				}
			}

			foreach (DirectoryInfo Report in EngineReports)
			{
				TryCollect(Report.FullName, () => SystemHelpers.CopyDirectory(Report.FullName, Path.Combine(CrashDir, Report.Name)));
			}
		}

		/// <summary>
		/// Samples the live process before Kill() ends it: a SIGKILLed hang writes no crash report, so this is the only record of where it was stuck.
		/// </summary>
		protected override void GenerateDump()
		{
			if (ProcessId == 0)
			{
				Log.Warning(KnownLogEvents.Gauntlet, "Unable to sample {Process}: the process handle is no longer available.", ProcessName);
				return;
			}

			Directory.CreateDirectory(CrashDir);
			string SamplePath = Path.Combine(CrashDir, $"{ProcessName}-{ProcessId}-hang.sample.txt");
			System.Diagnostics.ProcessStartInfo StartInfo = new System.Diagnostics.ProcessStartInfo("/usr/bin/sample", new[] { ProcessId.ToString(), HangSampleSeconds.ToString(), "-file", SamplePath })
			{
				RedirectStandardOutput = true,
				RedirectStandardError = true,
				UseShellExecute = false
			};

			using (System.Diagnostics.Process Sampler = System.Diagnostics.Process.Start(StartInfo))
			{
				// Drain both pipes so a chatty sample cannot block on a full buffer
				System.Threading.Tasks.Task<string> StdOut = Sampler.StandardOutput.ReadToEndAsync();
				System.Threading.Tasks.Task<string> StdErr = Sampler.StandardError.ReadToEndAsync();
				if (!Sampler.WaitForExit((HangSampleSeconds + 30) * 1000))
				{
					Sampler.Kill(true);
					Log.Warning(KnownLogEvents.Gauntlet, "Timed out sampling {Process} (pid {Pid})", ProcessName, ProcessId);
					return;
				}
				Sampler.WaitForExit();

				if (Sampler.ExitCode != 0 || !File.Exists(SamplePath))
				{
					Log.Warning(KnownLogEvents.Gauntlet, "Could not sample {Process} (pid {Pid}, exit code {ExitCode}): {Message}", ProcessName, ProcessId, Sampler.ExitCode, StdErr.Result.Trim());
					return;
				}
			}

			Log.Info("Wrote hang sample to {FileName}", SamplePath);
			LogSampleSummary(SamplePath);
		}

		/// <summary>
		/// Logs the call graph of the main and game threads from a sample report so the step log shows where the hang was stuck
		/// </summary>
		static void LogSampleSummary(string SamplePath)
		{
			try
			{
				bool bInCallGraph = false;
				bool bLogThread = false;
				int LoggedLines = 0;
				foreach (string Line in File.ReadLines(SamplePath))
				{
					if (!bInCallGraph)
					{
						bInCallGraph = Line.StartsWith("Call graph:");
						continue;
					}

					if (Line.StartsWith("Total number in stack"))
					{
						break;
					}

					// Thread headers read "    <samples> Thread_<id>[: name]"; frame lines share the indent but start with the tree markers
					if (SampleThreadHeader.IsMatch(Line))
					{
						bLogThread = Line.Contains("GameThread") || Line.Contains("com.apple.main-thread");
						LoggedLines = 0;
					}

					if (bLogThread && LoggedLines++ < MaxHangSampleLines)
					{
						Log.Info("Hang: {Line}", Line.TrimEnd());
					}
				}
			}
			catch (Exception Ex)
			{
				Log.Warning(KnownLogEvents.Gauntlet, "Could not summarize hang sample {Sample}: {Message}", SamplePath, Ex.Message);
			}
		}

		/// <summary>
		/// .ips reports for this executable written since launch, from the system and user DiagnosticReports folders. Same-executable roles on one
		/// host share this set; IsThisProcessReport narrows it to this pid once the reports have settled.
		/// </summary>
		List<FileInfo> FindSystemCrashReports()
		{
			try
			{
				return MacCrashReportUtils.FindCrashReports(LaunchTimeUtc, ProcessName);
			}
			catch (Exception Ex)
			{
				Log.Warning(KnownLogEvents.Gauntlet, "Could not search DiagnosticReports: {Message}", Ex.Message);
				return new List<FileInfo>();
			}
		}

		/// <summary>
		/// True once this process's report is readable and has been quiet for a second, or, when the pid is unknown, once every candidate is
		/// </summary>
		bool HaveSettledReport(List<FileInfo> Reports)
		{
			bool IsQuiet(FileInfo Report) => Report.LastWriteTimeUtc < DateTime.UtcNow.AddSeconds(-1);
			if (ProcessId != 0)
			{
				return Reports.Any(Report => IsQuiet(Report) && IpsProcessId(Report) == ProcessId);
			}
			return Reports.Count > 0 && Reports.All(Report => IsQuiet(Report) && IpsProcessId(Report) != 0);
		}

		/// <summary>
		/// Pid match when the pid is known; otherwise the executable-name match stands and same-executable roles share attribution
		/// </summary>
		bool IsThisProcessReport(FileInfo Report) => ProcessId == 0 || IpsProcessId(Report) == ProcessId;

		/// <summary>
		/// Pid recorded in a .ips body, or 0 when the file cannot be read or parsed yet
		/// </summary>
		static int IpsProcessId(FileInfo Report)
		{
			try
			{
				using JsonDocument Body = JsonDocument.Parse(string.Join('\n', File.ReadAllLines(Report.FullName).Skip(1)));
				return Body.RootElement.TryGetProperty("pid", out JsonElement Pid) && Pid.TryGetInt32(out int Value) ? Value : 0;
			}
			catch (Exception)
			{
				return 0;
			}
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
		/// CrashReport/EnsureReport folders written since launch by this process. With -userdir the Mac engine writes them to
		/// FPaths::GameAgnosticSavedDir()/Crashes, i.e. FPlatformProcess::UserSettingsDir()/<Product>/<Version>/Saved/Crashes.
		/// </summary>
		List<DirectoryInfo> FindEngineCrashReports()
		{
			List<DirectoryInfo> Reports = new List<DirectoryInfo>();
			// Without a pid or a -userdir on the launch command line there is no per-role key to attribute a folder by
			if (ProcessId == 0 && LaunchedUserDir == null)
			{
				return Reports;
			}

			// The engine's Mac UserSettingsDir is Apple's Application Support folder plus the company folder (ApplePlatformProcess::ApplicationSettingsDir);
			// EpicGames.Build's UserSettingDirectory follows the XDG layout (~/.config) on macOS, so only its company folder name is reused here
			string HomeDir = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
			DirectoryInfo SettingsDir = new DirectoryInfo(Path.Combine(HomeDir, "Library", "Application Support", Unreal.UserSettingDirectory.GetDirectoryName()));

			// One folder at a time: the settings tree holds other engine installs too, and an unreadable one must not end the search
			foreach (DirectoryInfo ProductDir in Subdirectories(SettingsDir, "*"))
			{
				foreach (DirectoryInfo VersionDir in Subdirectories(ProductDir, "*"))
				{
					DirectoryInfo CrashesDir = new DirectoryInfo(Path.Combine(VersionDir.FullName, "Saved", "Crashes"));
					Reports.AddRange(Subdirectories(CrashesDir, "*Report-UE-*").Where(Report => Report.LastWriteTimeUtc >= LaunchTimeUtc && IsThisRolesReport(Report)));
				}
			}
			return Reports;
		}

		/// <summary>
		/// Subdirectories matching a pattern, or none when the folder is missing or unreadable
		/// </summary>
		static DirectoryInfo[] Subdirectories(DirectoryInfo Dir, string Pattern)
		{
			try
			{
				return Dir.Exists ? Dir.GetDirectories(Pattern) : Array.Empty<DirectoryInfo>();
			}
			catch (Exception Ex)
			{
				Log.Warning(KnownLogEvents.Gauntlet, "Could not list {Dir}: {Message}", Dir.FullName, Ex.Message);
				return Array.Empty<DirectoryInfo>();
			}
		}

		/// <summary>
		/// True when the folder's CrashContext.runtime-xml records this pid, or, when the pid is unknown, a command line carrying exactly the -userdir this
		/// process was launched with. The engine caps that command line at CR_MAX_COMMANDLINE_CHARS with -userdir at its end, so the fallback can miss a long launch line.
		/// </summary>
		bool IsThisRolesReport(DirectoryInfo Report)
		{
			string ContextPath = Path.Combine(Report.FullName, "CrashContext.runtime-xml");
			if (!File.Exists(ContextPath))
			{
				return false;
			}

			try
			{
				XDocument Context = XDocument.Load(ContextPath);
				if (ProcessId != 0)
				{
					return Context.Descendants("ProcessId").Any(Element => Element.Value.Trim() == ProcessId.ToString());
				}

				string ReportUserDir = Context.Descendants("CommandLine").Select(Element => UserDirArgument(Element.Value)).FirstOrDefault(Value => Value != null);
				if (ReportUserDir == null)
				{
					Log.Info("Cannot attribute {Report}: its recorded command line carries no -userdir", Report.FullName);
					return false;
				}
				return ReportUserDir == LaunchedUserDir;
			}
			catch (Exception Ex)
			{
				Log.Warning(KnownLogEvents.Gauntlet, "Could not read {Context}: {Message}", ContextPath, Ex.Message);
				return false;
			}
		}

		/// <summary>
		/// Value of the -userdir argument in a command line (bare, or quoted when it holds a space), or null when absent.
		/// Compared whole because a substring test would let UserDir match a relocated sibling such as UserDir_1.
		/// </summary>
		static string UserDirArgument(string CommandLine)
		{
			Match UserDirMatch = Regex.Match(CommandLine, "(?<!\\S)-userdir=(?:\"([^\"]*)\"|(\\S+))", RegexOptions.IgnoreCase);
			if (!UserDirMatch.Success)
			{
				return null;
			}
			return UserDirMatch.Groups[1].Success ? UserDirMatch.Groups[1].Value : UserDirMatch.Groups[2].Value;
		}

		/// <summary>
		/// Copies one report into the artifact folder's Crashes directory, logging instead of throwing so one unreadable report does not drop the rest
		/// </summary>
		bool TryCollect(string Source, Action Copy)
		{
			try
			{
				Directory.CreateDirectory(CrashDir);
				Copy();
				Log.Info("Collected crash report {Report}", Source);
				return true;
			}
			catch (Exception Ex)
			{
				Log.Warning(KnownLogEvents.Gauntlet, "Could not collect crash report {Report}: {Message}", Source, Ex.Message);
				return false;
			}
		}

		/// <summary>
		/// Logs the exception and the faulting thread of a .ips report (one JSON header line, then a JSON body) so the step log shows the callstack
		/// </summary>
		static void LogCrashReportSummary(FileInfo Report)
		{
			try
			{
				using JsonDocument Body = JsonDocument.Parse(string.Join('\n', File.ReadAllLines(Report.FullName).Skip(1)));
				JsonElement Root = Body.RootElement;
				string ExceptionInfo = Root.TryGetProperty("exception", out JsonElement ExceptionElement) ? ExceptionElement.GetRawText() : "unknown";
				string TerminationInfo = Root.TryGetProperty("termination", out JsonElement TerminationElement) ? TerminationElement.GetRawText() : "unknown";
				Log.Info("Crash: exception={ExceptionInfo} termination={TerminationInfo}", ExceptionInfo, TerminationInfo);

				if (!TryGetFaultingFrames(Root, out JsonElement Frames))
				{
					Log.Info("Crash: no faulting thread recorded");
					return;
				}

				JsonElement Images = Root.TryGetProperty("usedImages", out JsonElement ImagesElement) ? ImagesElement : default;
				foreach (JsonElement Frame in Frames.EnumerateArray())
				{
					LogFrame(Frame, Images);
				}
			}
			catch (Exception Ex)
			{
				Log.Warning(KnownLogEvents.Gauntlet, "Could not summarize crash report {Report}: {Message}", Report.Name, Ex.Message);
			}
		}

		/// <summary>
		/// Logs one frame; a malformed frame is logged raw so the rest of the stack still prints
		/// </summary>
		static void LogFrame(JsonElement Frame, JsonElement Images)
		{
			try
			{
				Log.Info("Crash:   {Image} + 0x{Offset}{Symbol}", ImageNameOf(Frame, Images), ImageOffsetOf(Frame), SymbolOf(Frame));
			}
			catch (InvalidOperationException)
			{
				// System.Text.Json throws this when a field is present with an unexpected kind
				Log.Info("Crash:   {Frame}", Frame.GetRawText());
			}
		}

		/// <summary>
		/// Frames of the thread that raised the exception, when the report records one
		/// </summary>
		static bool TryGetFaultingFrames(JsonElement Root, out JsonElement Frames)
		{
			Frames = default;
			if (!Root.TryGetProperty("faultingThread", out JsonElement FaultingThread) || !FaultingThread.TryGetInt32(out int ThreadIndex))
			{
				return false;
			}
			if (!Root.TryGetProperty("threads", out JsonElement Threads) || ThreadIndex < 0 || ThreadIndex >= Threads.GetArrayLength())
			{
				return false;
			}
			return Threads[ThreadIndex].TryGetProperty("frames", out Frames);
		}

		/// <summary>
		/// Name of the image a frame belongs to, or "?" when the frame or the image table lacks it
		/// </summary>
		static string ImageNameOf(JsonElement Frame, JsonElement Images)
		{
			if (!Frame.TryGetProperty("imageIndex", out JsonElement IndexElement) || !IndexElement.TryGetInt32(out int Index))
			{
				return "?";
			}
			if (Images.ValueKind != JsonValueKind.Array || Index < 0 || Index >= Images.GetArrayLength())
			{
				return "?";
			}
			return Images[Index].TryGetProperty("name", out JsonElement NameElement) ? NameElement.GetString() : "?";
		}

		/// <summary>
		/// Hex offset of a frame within its image, or "?"
		/// </summary>
		static string ImageOffsetOf(JsonElement Frame)
		{
			if (Frame.TryGetProperty("imageOffset", out JsonElement OffsetElement) && OffsetElement.TryGetInt64(out long Offset))
			{
				return Offset.ToString("X");
			}
			return "?";
		}

		/// <summary>
		/// " symbol + location" for a symbolicated frame, empty otherwise
		/// </summary>
		static string SymbolOf(JsonElement Frame)
		{
			if (Frame.TryGetProperty("symbol", out JsonElement SymbolElement) && Frame.TryGetProperty("symbolLocation", out JsonElement LocationElement))
			{
				return $" {SymbolElement.GetString()} + {LocationElement.GetRawText()}";
			}
			return string.Empty;
		}
	}

	public class MacDeviceFactory : IDeviceFactory
	{
		public bool CanSupportPlatform(UnrealTargetPlatform? Platform)
		{
			return Platform == UnrealTargetPlatform.Mac;
		}

		public ITargetDevice CreateDevice(string InRef, string InCachePath, string InParam = null)
		{
			return new TargetDeviceMac(InRef, InCachePath);
		}
	}

	public class MacPlatformSupport : TargetPlatformSupportBase
	{
		public override UnrealTargetPlatform? Platform => UnrealTargetPlatform.Mac;
		public override bool IsHostMountingSupported() => true;
		public override string GetHostMountedPath(string Path) => Path;
	}
}