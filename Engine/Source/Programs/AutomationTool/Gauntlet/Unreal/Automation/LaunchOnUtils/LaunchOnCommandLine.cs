// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using UnrealBuildTool;

namespace Gauntlet
{
	/// <summary>
	/// The switch the node adds to the client's command line so the client's log shows it ran this run's command line
	/// </summary>
	public static class LaunchOnCommandLine
	{
		/// <summary>Name of the switch that carries the run id, without its dash</summary>
		public const string RunIdSwitch = "LaunchOnRunId";
	}

	/// <summary>
	/// Reads the command line Launch On staged for the app in UECommandLine.txt on the client's platform. That is not always the line
	/// Launch On's own run step would launch with (on Android outside Shipping the run step passes its line in the launch intent), and
	/// the run step is canceled after the deploy, so it is not covered.
	/// One implementation per platform, in that platform's Gauntlet folder, found by reflection and chosen with
	/// <see cref="LaunchOnCommandLineSources.Select"/>. Implementations need a public parameterless constructor, otherwise discovery
	/// skips them. They raise <see cref="LaunchOnException"/> when they can't read, and never report a failure themselves.
	/// </summary>
	public interface ILaunchOnCommandLineSource
	{
		/// <summary>True if this source reads the command line Launch On stages for the given platform</summary>
		bool CanSupportPlatform(UnrealTargetPlatform Platform);

		/// <summary>
		/// The command line Launch On staged for the project in ProjectDirectory, from a file written at or after NotBeforeUtc (this run),
		/// trimmed and never empty
		/// </summary>
		string ReadStagedCommandLine(string ProjectDirectory, DateTime NotBeforeUtc);
	}

	/// <summary>
	/// The default for a platform with no command line source of its own. It fails closed: the read raises, so the client is never
	/// launched as if Launch On had staged no arguments.
	/// </summary>
	public sealed class NoLaunchOnCommandLine : ILaunchOnCommandLineSource
	{
		/// <summary>The one instance; it holds no state</summary>
		public static readonly NoLaunchOnCommandLine Instance = new NoLaunchOnCommandLine();

		private NoLaunchOnCommandLine()
		{
		}

		/// <summary>Supports every platform, as the fallback</summary>
		public bool CanSupportPlatform(UnrealTargetPlatform Platform) => true;

		/// <summary>Raises <see cref="LaunchOnException"/>: nothing reads Launch On's command line on this platform</summary>
		public string ReadStagedCommandLine(string ProjectDirectory, DateTime NotBeforeUtc)
		{
			throw new LaunchOnException("There is no Launch On command line source for this platform, so the client can't be launched with Launch On's command line");
		}
	}

	/// <summary>
	/// Discovery and selection of command line sources
	/// </summary>
	public static class LaunchOnCommandLineSources
	{
		/// <summary>
		/// A new instance of every source compiled into the Gauntlet assembly (the engine's and the platform folders'). The default has
		/// no public constructor, so it is never among them.
		/// </summary>
		public static IReadOnlyList<ILaunchOnCommandLineSource> FindAll()
		{
			return Utils.InterfaceHelpers.FindImplementations<ILaunchOnCommandLineSource>().ToList();
		}

		/// <summary>
		/// The source for a platform: the one candidate that supports it, or <see cref="NoLaunchOnCommandLine"/> when none does. Raises
		/// <see cref="LaunchOnException"/> when more than one does.
		/// </summary>
		public static ILaunchOnCommandLineSource Select(IEnumerable<ILaunchOnCommandLineSource> Candidates, UnrealTargetPlatform Platform)
		{
			return LaunchOnPlatformComponents.Select(Candidates, Platform, (Source, InPlatform) => Source.CanSupportPlatform(InPlatform), NoLaunchOnCommandLine.Instance, "command line source");
		}
	}

	/// <summary>
	/// Launch On's staged command line: UAT writes it to UECommandLine.txt in the stage directory at deploy (WriteStageCommandline,
	/// CopyBuildToStagingDirectory.Automation.cs), then pushes it to the device. The node reads the host copy, because Gauntlet pushes
	/// its own command line file when it launches the client. Values in that line can hold host addresses, so log and report messages
	/// name switches only; the node's artifact (a local file, LaunchOn/LaunchOnCommandLine.txt) intentionally keeps the full line.
	/// </summary>
	public static class LaunchOnStagedCommandLine
	{
		/// <summary>The file UAT writes in the stage directory</summary>
		public const string FileName = "UECommandLine.txt";

		/// <summary>Logged by the engine at startup with the command line it runs with</summary>
		public const string LogInitPrefix = "LogInit: Command Line:";

		/// <summary>Where UAT stages a project's builds by default: one directory per staged platform</summary>
		public static string GetStagedBuildsDirectory(string ProjectDirectory)
		{
			if (string.IsNullOrEmpty(ProjectDirectory))
			{
				throw new LaunchOnException("Launch On's command line can't be found: the build has no project path, so there is no project Saved/StagedBuilds directory to read");
			}
			return Path.Combine(ProjectDirectory, "Saved", "StagedBuilds");
		}

		/// <summary>
		/// The staged command line in the one stage directory under StagedBuildsDirectory that IsPlatformStageDirectory accepts (by
		/// directory name) and whose file was written at or after NotBeforeUtc. Raises <see cref="LaunchOnException"/> when there is no
		/// such file, more than one, or it is empty: a file from an earlier run must never be read as this run's.
		/// </summary>
		public static string ReadNewest(string StagedBuildsDirectory, Func<string, bool> IsPlatformStageDirectory, DateTime NotBeforeUtc)
		{
			if (IsPlatformStageDirectory == null)
			{
				throw new ArgumentNullException(nameof(IsPlatformStageDirectory));
			}
			if (string.IsNullOrEmpty(StagedBuildsDirectory) || !Directory.Exists(StagedBuildsDirectory))
			{
				throw new LaunchOnException($"Launch On's command line can't be read: there is no stage directory at {StagedBuildsDirectory}");
			}

			List<string> Files = Directory.GetDirectories(StagedBuildsDirectory)
				.Where(Dir => IsPlatformStageDirectory(Path.GetFileName(Dir)))
				.Select(Dir => Path.Combine(Dir, FileName))
				.Where(File.Exists)
				.OrderBy(Path => Path, StringComparer.OrdinalIgnoreCase)
				.ToList();
			if (Files.Count == 0)
			{
				throw new LaunchOnException($"Launch On's command line can't be read: no {FileName} in a stage directory under {StagedBuildsDirectory}");
			}

			List<string> Fresh = Files.Where(Path => File.GetLastWriteTimeUtc(Path) >= NotBeforeUtc).ToList();
			if (Fresh.Count == 0)
			{
				throw new LaunchOnException($"Launch On did not stage its command line during this run: {FileName} under {StagedBuildsDirectory} is older than the run ({string.Join(", ", Files.Select(StageDirectoryName))})");
			}
			if (Fresh.Count > 1)
			{
				throw new LaunchOnException($"Launch On's command line can't be told apart: {Fresh.Count} stage directories got a {FileName} during this run ({string.Join(", ", Fresh.Select(StageDirectoryName))})");
			}

			string Line = (File.ReadAllText(Fresh[0]) ?? "").Trim();
			if (Line.Length == 0)
			{
				throw new LaunchOnException($"Launch On staged an empty command line in {StageDirectoryName(Fresh[0])}/{FileName}");
			}
			return Line;
		}

		/// <summary>
		/// Adds Launch On's command line to the client's. Its leading arguments that aren't switches (the project, then the map) replace
		/// the client's; any later ones are kept after the switches, since the switch parser drops them. Its switches are added where the
		/// client has none of the same name, so Gauntlet's own (log, run id) keep their values and a conflict shows in
		/// <see cref="CheckClientCommandLine"/> instead of being hidden; exec commands and console variables are appended, as everywhere
		/// in Gauntlet. Only the switch arguments go to the switch parser, so a hyphen in the project or map adds no switch.
		/// </summary>
		public static void ApplyTo(GauntletCommandLine ClientCommandLine, string LaunchOnLine)
		{
			if (ClientCommandLine == null)
			{
				throw new ArgumentNullException(nameof(ClientCommandLine));
			}

			IReadOnlyList<string> Tokens = Tokenize(LaunchOnLine);
			List<string> Positional = Tokens.Where(Token => !IsSwitch(Token)).Select(Unquote).ToList();
			if (Positional.Count > 0)
			{
				ClientCommandLine.Project = Positional[0];
			}
			if (Positional.Count > 1)
			{
				ClientCommandLine.GameMap = Positional[1];
			}
			if (Positional.Count > 2)
			{
				string Extra = string.Join(" ", Positional.Skip(2).Select(Token => Token.Contains(' ') ? $"\"{Token}\"" : Token));
				ClientCommandLine.AdditionalExplicitCommandLineArgs = string.IsNullOrEmpty(ClientCommandLine.AdditionalExplicitCommandLineArgs) ? Extra : $"{ClientCommandLine.AdditionalExplicitCommandLineArgs} {Extra}";
			}
			ClientCommandLine.AddRawCommandline(string.Join(" ", Tokens.Where(IsSwitch)), false);
		}

		/// <summary>
		/// Sets AppConfig's command line to a fresh copy of PreMerge with Launch On's command line added (<see cref="ApplyTo"/>). PreMerge
		/// is the command line before any merge (<see cref="LaunchOnPreMergeCommandLine"/>): the session keeps a role's configuration
		/// across passes, so merging into it again would keep an earlier pass's switches as if they were Gauntlet's.
		/// </summary>
		public static void MergeInto(UnrealAppConfig AppConfig, GauntletCommandLine PreMerge, string LaunchOnLine)
		{
			if (AppConfig == null)
			{
				throw new ArgumentNullException(nameof(AppConfig));
			}
			if (PreMerge == null)
			{
				throw new ArgumentNullException(nameof(PreMerge));
			}

			GauntletCommandLine Merged = new GauntletCommandLine(PreMerge);
			ApplyTo(Merged, LaunchOnLine);
			AppConfig.CommandLineParams = Merged;
		}

		/// <summary>The map Launch On staged (its second leading argument that isn't a switch), or null when it staged none</summary>
		public static string GetStagedMap(string LaunchOnLine)
		{
			List<string> Positional = Tokenize(LaunchOnLine).Where(Token => !IsSwitch(Token)).Select(Unquote).ToList();
			return Positional.Count > 1 && Positional[1].Length > 0 ? Positional[1] : null;
		}

		/// <summary>
		/// The map the client must load once Launch On's command line is read, and where it came from. The staged map is the one the
		/// client launches with (<see cref="ApplyTo"/>), so it replaces the map chosen at the start from -Map or the role's MapOverride.
		/// An explicit -ExpectedMap is kept when it names the staged map, and raises <see cref="LaunchOnException"/> when it names another:
		/// the client can't load both. With no staged map, the map chosen at the start (StartMap, from StartSource) is kept; both null
		/// when there is none.
		/// </summary>
		public static (string Map, string Source) ChooseExpectedMap(string ExplicitExpectedMap, string StartMap, string StartSource, string LaunchOnLine)
		{
			string StagedMap = UE.PackagedSmokeTestRules.GetShortMapName(GetStagedMap(LaunchOnLine));
			if (StagedMap == null)
			{
				return string.IsNullOrEmpty(StartMap) ? (null, null) : (StartMap, StartSource);
			}

			string Explicit = UE.PackagedSmokeTestRules.GetShortMapName(ExplicitExpectedMap);
			if (Explicit == null)
			{
				return (StagedMap, StagedLineSource);
			}
			if (!string.Equals(Explicit, StagedMap, StringComparison.OrdinalIgnoreCase))
			{
				throw new LaunchOnException($"-ExpectedMap={Explicit} conflicts with the map Launch On staged ({StagedMap}), which the client launches with. Drop -ExpectedMap or open {Explicit} in the editor before Launch On.");
			}
			// The staged spelling: the client loads the map as Launch On staged it, and the LoadMap match is case-sensitive
			return (StagedMap, "-ExpectedMap");
		}

		/// <summary>The source <see cref="ChooseExpectedMap"/> names for a map taken from Launch On's command line</summary>
		public const string StagedLineSource = "the staged Launch On line";

		/// <summary>
		/// Passed when every argument of Launch On's command line is in the client's logged command line (its LogInit line); otherwise
		/// failed, naming the missing switches. Arguments compare without their quotes, switch names ignoring case. A switch that
		/// <see cref="ApplyTo"/> appends to Gauntlet's (exec commands, console variables) passes when each of its comma-separated
		/// elements is an element of the logged switch.
		/// </summary>
		public static LaunchOnCheckResult CheckClientCommandLine(string ClientLog, string LaunchOnLine)
		{
			IReadOnlyList<string> Expected = Tokenize(LaunchOnLine);
			if (Expected.Count == 0)
			{
				return LaunchOnCheckResult.Fail("No Launch On command line was read, so the client's command line can't be checked against it");
			}

			string LogLine = (ClientLog ?? "").Split('\n').FirstOrDefault(Line => Line.Contains(LogInitPrefix, StringComparison.Ordinal));
			if (LogLine == null)
			{
				return LaunchOnCheckResult.Fail($"Client log has no '{LogInitPrefix}' line, so it can't show it ran with Launch On's command line");
			}

			string Logged = LogLine.Substring(LogLine.IndexOf(LogInitPrefix, StringComparison.Ordinal) + LogInitPrefix.Length);
			List<string> LoggedTokens = Tokenize(Logged).Select(Normalize).ToList();
			HashSet<string> Actual = new HashSet<string>(LoggedTokens, StringComparer.Ordinal);
			List<string> Missing = Expected.Select((Token, Position) => (Token, Position)).Where(Item => !IsLogged(Normalize(Item.Token), Actual, LoggedTokens)).Select(Item => DescribeToken(Item.Token, Item.Position)).ToList();
			if (Missing.Count > 0)
			{
				return LaunchOnCheckResult.Fail($"Client did not run with Launch On's command line: {Missing.Count} of its {Expected.Count} arguments are missing from the client's '{LogInitPrefix}' line ({string.Join(", ", Missing)})");
			}
			return LaunchOnCheckResult.Pass();
		}

		/// <summary>The arguments of a command line, with quoted values kept whole</summary>
		internal static IReadOnlyList<string> Tokenize(string Line)
		{
			return GauntletCommandLine.CommandLineRegex.Matches(Line ?? "").Select(Match => Match.Value.Trim()).Where(Token => Token.Length > 0).ToList();
		}

		/// <summary>
		/// True when a normalized argument is in the logged line: the same argument, or for a switch ApplyTo appends, a logged switch of
		/// the same name holding each of its comma-separated elements
		/// </summary>
		private static bool IsLogged(string Expected, HashSet<string> Actual, IReadOnlyList<string> LoggedTokens)
		{
			if (Actual.Contains(Expected))
			{
				return true;
			}
			if (!TrySplitAppendedSwitch(Expected, out string Name, out string[] Elements))
			{
				return false;
			}
			return LoggedTokens.Any(Logged => TrySplitAppendedSwitch(Logged, out string LoggedName, out string[] LoggedElements)
				&& string.Equals(LoggedName, Name, StringComparison.Ordinal)
				&& Elements.All(Element => LoggedElements.Contains(Element, StringComparer.Ordinal)));
		}

		/// <summary>
		/// A normalized switch that Gauntlet appends to instead of replacing (GauntletCommandLine.AddUnique: ExecCmds, DPCVars), split
		/// into its lower-case name and its comma-separated elements; false for any other argument
		/// </summary>
		private static bool TrySplitAppendedSwitch(string Normalized, out string Name, out string[] Elements)
		{
			Name = null;
			Elements = null;
			int Equals = Normalized.IndexOf('=');
			if (!IsSwitch(Normalized) || Equals < 0)
			{
				return false;
			}

			string SwitchName = Normalized.Substring(0, Equals);
			if (SwitchName != "-execcmds" && SwitchName != "-dpcvars")
			{
				return false;
			}

			string[] Split = Normalized.Substring(Equals + 1).Split(',').Select(Element => Element.Trim()).Where(Element => Element.Length > 0).ToArray();
			if (Split.Length == 0)
			{
				return false;
			}
			Name = SwitchName;
			Elements = Split;
			return true;
		}

		/// <summary>An argument without quotes, with a switch's name in lower case so names compare ignoring case</summary>
		private static string Normalize(string Token)
		{
			string Plain = Unquote(Token).Replace("\"", "");
			if (!IsSwitch(Plain))
			{
				return Plain;
			}
			int Equals = Plain.IndexOf('=');
			return Equals < 0 ? Plain.ToLowerInvariant() : Plain.Substring(0, Equals).ToLowerInvariant() + Plain.Substring(Equals);
		}

		/// <summary>A switch by its name, any other argument by its place: the values can hold host addresses</summary>
		private static string DescribeToken(string Token, int Position)
		{
			string Plain = Unquote(Token);
			if (!IsSwitch(Plain))
			{
				return Position == 0 ? "the project argument" : $"argument {Position + 1}";
			}
			int Equals = Plain.IndexOf('=');
			return Equals < 0 ? Plain : Plain.Substring(0, Equals);
		}

		private static bool IsSwitch(string Token)
		{
			return Token.StartsWith("-", StringComparison.Ordinal);
		}

		private static string Unquote(string Token)
		{
			string Trimmed = (Token ?? "").Trim();
			return Trimmed.Length >= 2 && Trimmed[0] == '"' && Trimmed[Trimmed.Length - 1] == '"' ? Trimmed.Substring(1, Trimmed.Length - 2) : Trimmed;
		}

		private static string StageDirectoryName(string FilePath)
		{
			return Path.GetFileName(Path.GetDirectoryName(FilePath) ?? "");
		}
	}

	/// <summary>
	/// The client's command line before Launch On's was merged into it, taken once per session configuration. The session reuses a
	/// role's configuration across passes unless each pass reinstalls, so every launch merges into a fresh copy of this one
	/// (<see cref="LaunchOnStagedCommandLine.MergeInto"/>), never into the previous launch's result.
	/// </summary>
	public sealed class LaunchOnPreMergeCommandLine
	{
		private UnrealAppConfig Owner = null;
		private GauntletCommandLine PreMerge = null;

		/// <summary>AppConfig's command line as it was the first time this configuration was seen (a copy), the same copy afterwards</summary>
		public GauntletCommandLine Capture(UnrealAppConfig AppConfig)
		{
			if (AppConfig == null)
			{
				throw new ArgumentNullException(nameof(AppConfig));
			}

			if (!ReferenceEquals(AppConfig, Owner))
			{
				Owner = AppConfig;
				PreMerge = new GauntletCommandLine(AppConfig.CommandLineParams ?? new GauntletCommandLine());
			}
			return PreMerge;
		}
	}
}
