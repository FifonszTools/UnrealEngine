// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Concurrent;
using System.Collections.Immutable;
using System.Diagnostics;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.CompilerServices;
using System.Text;
using System.Text.Json;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using OpenTelemetry.Trace;
using UnrealBuildBase;
using UnrealBuildTool.Actions.ResultStore;
using UnrealBuildTool.Storage.Impl;

// IWYUMode is a mode that can be used to clean up includes in source code. It uses the clang based tool WhyInclude (Engine/Binaries/<HostPlatform>/WhyInclude/WhyInclude)
// to figure out what is needed in each .h/.cpp file and then cleans up accordingly. This mode can be used to clean up unreal as well as plugins and projects on top of unreal.
// When WhyInclude for some reason removes includes you want to keep, there are ways to anotate the code. WhyInclude honors the IWYU pragmas in the link below.
//
// IWYU Pragmas: https://github.com/include-what-you-use/include-what-you-use/blob/master/docs/IWYUPragmas.md
//
// Here are examples of how a commandline could look (using ushell)
//
//  1. Will build lyra editor target using WhyInclude instead of clang.exe, and preview how WhyInclude would update module LyraGame and all the modules depending on it
//  
//   .build target LyraEditor win64 development -- -Mode=IWYU -ModuleToUpdate=LyraGame -UpdateDependents
//   
//  2. Same as 1 but will check out files from p4 and modify them
//  
//   .build target LyraEditor win64 development -- -Mode=IWYU -ModuleToUpdate=LyraGame -UpdateDependents -Write
//   
//  3. Will build and then update all modules that has Lyra/Plugins in its path. Note it will only include modules that are part of LyraEditor target.
// 
//   .build target LyraEditor win64 development -- -Mode=IWYU -PathToUpdate=Lyra/Plugins -Write
//   
//  4. Update Niagara plugins private code (not public api) with preview
// 
//   .build target UnrealEditor win64 development -- -Mode=IWYU -PathToUpdate=Engine/Plugins/FX/Niagara -UpdateOnlyPrivate
//
//  5. Only generates the ISPC headers and writes all the other actions of the target to a yaml file (outdated or not) for UbaCli to run.
//     -ModuleToUpdate/-PathToUpdate are not needed here. Afterwards, run 1 again with -NoCompile to update the files.
//
//   .build target LyraEditor win64 development -- -Mode=IWYU -WriteActionsYaml=d:/LyraEditor.yaml

namespace UnrealBuildTool
{
	// Representing an #include inside a code file
	class IWYUIncludeEntry
	{
		// Full path using forward paths, eg: d:/dev/folder/file.h
		public string Full { get; set; } = "";

		// Printable path for actual include
		public string Printable { get; set; } = "";

		// All symbols that caused this header to be included
		public IReadOnlyList<string> Reasons { get; set; } = [];

		// Reference to file info
		public IWYUInfo? Resolved;

		// For a file without a record of its own, what it includes in the translation units' include graphs
		public List<IWYUIncludeEntry>? UnrecordedIncludes;

		// For a kept include of a file without a record, the seen closure of UnrecordedIncludes
		public (HashSet<string> Includes, HashSet<string> ForwardDeclarations)? UnrecordedSeenClosure;

		// For a toolchain header the units enter only inside the Windows SDK's Windows.h, the Unreal header entering Windows.h, added in its place
		public IWYUIncludeEntry? WrittenThrough;

		// Decides if printable should be #include quote or angle bracket
		public bool System { get; set; }

		// If true #include was found inside a declaration such as a namespace or class/struct/function
		public bool InsideDecl { get; set; }

		// 1-based line of the first use of what this kept include delivers when an #include sits on or after it, else 0; the include stays above it
		public int RequiredBeforeLine { get; set; }

		// The headers whose uses, earlier than the include's own provider's, set RequiredBeforeLine, each with its use's line
		public (string Header, int Line)[] RequiredBeforeBy { get; set; } = [];

		// 1-based last line of this file's own text that the included text read in the original compile, else 0; the include stays below it
		public int AfterLine { get; set; }

		// 1-based #if/#ifdef/#ifndef/#elif/#else lines, outermost first, enclosing every use of this include; empty when any use is unconditional
		public int[] ConditionLines { get; set; } = [];

		// The condition lines of each separate conditional block holding uses; ConditionLines is their common prefix
		public int[][] ConditionChains { get; set; } = [];

		// 1-based line of the #include this seen include is, 0 when the .wio does not state it
		public int Line { get; set; }

		// The file's other needs that export this one
		public string[] Facades { get; set; } = [];

		// The file's other needs this one must precede
		public string[] Before { get; set; } = [];

		// The entries of Before that stand for an add covering a provider this need precedes, not for a need it precedes itself
		public string[] CoveringBefore { get; set; } = [];

		// For an include the record keeps, the exact providers whose demands it covers; the file's needs on them are supplied through it
		public string[] CoverageProviders { get; set; } = [];

		// For a need the record does not keep, the record's kept includes whose RequiredBeforeBy names it, so carrying its uses, each with the providers that include covers
		public (string Carrier, string[] Providers)[] SuppliedThrough { get; set; } = [];

		// Closure facts: identifiers the text of this need or of a file it enters spelled while they were not macros when the unit first parsed it, each with a file of the unit whose text #defines it (never the need itself)
		public (string Name, string Definer, bool Undefiner)[] EntryUndefinedSpellings { get; set; } = [];

		// Per EntryUndefinedSpellings row, the files of the need's closure (the need included) whose own text spelled the name
		public Dictionary<(string Name, string Definer, bool Undefiner), string[]>? EntryUndefinedSpelledBy { get; set; }

		public bool InPath(string path) => Full.StartsWith(path, StringComparison.OrdinalIgnoreCase);
	}

	// Comparer for include entries using full path to compare
	class IWYUIncludeEntryFullPathComparer : IEqualityComparer<IWYUIncludeEntry>
	{
		public bool Equals(IWYUIncludeEntry? x, IWYUIncludeEntry? y) => x!.Full == y!.Full;

		public int GetHashCode(IWYUIncludeEntry x) => x.Full.GetHashCode(StringComparison.Ordinal);
	}

	// Representing a forward declaration inside a code file. eg: class MyClass
	struct IWYUForwardEntry
	{
		// The string to add to the file
		public string Printable { get; set; }

		// True if forward declaration has already been seen in the file
		public bool Present { get; set; }

		// Files of the translation unit that declare or define the entity before the use
		public string[] Providers { get; set; }

		// The condition lines of each separate conditional block holding uses, as IWYUIncludeEntry's; null or empty when one use is unconditional
		public int[][]? ConditionChains { get; set; }

		// 1-based line in the file's own text of the first use it serves, the line entering the text for a use in entered text; 0 when unknown
		public int UseLine { get; set; }
	}

	// Representing an include that the code file needs that is missing in the include list
	struct IWYUMissingInclude
	{
		// Full path using forward paths, eg: d:/dev/folder/file.h
		public string Full { get; set; }
	}

	// The languages compile units compile their text as, from the language argument of their compile actions
	[Flags]
	enum CompileLanguages
	{
		// No argument states the language
		None = 0,
		// C or Objective-C, without C++
		C = 1,
		// C++ or Objective-C++
		Cpp = 2,
	}

	// Representing a file (header or source)
	class IWYUInfo
	{
		// Full path of file using forward paths, eg: d:/dev/folder/file.h
		public string File { get; set; } = "";

		// Includes that this file needs
		public List<IWYUIncludeEntry> Includes { get; set; } = [];

		// Forward declarations that this file needs
		public List<IWYUForwardEntry> ForwardDeclarations { get; set; } = [];

		public List<IWYUIncludeEntry> IncludesSeenInFile { get; set; } = [];

		// Seen includes the file keeps exactly as written (toolchain, third party, the Windows type guards); no other include excuses them
		public HashSet<string>? KeptAsWritten;

		// For a header parsed from its text, the includes written under a condition the text does not settle
		public HashSet<string>? ConditionalTextIncludes;

		// Includes that didnt end up in the Includes list but is needed by the code file
		public List<IWYUMissingInclude> MissingIncludes { get; set; } = [];

		public HashSet<string> TransitiveIncludes = [];

		// Transitive includes through the includes the file will actually have after this pass, unlike TransitiveIncludes which follows recommendations
		public HashSet<string> SeenTransitiveIncludes = [];

		// Forward declarations written along the SeenTransitiveIncludes walk
		public HashSet<string> SeenTransitiveForwardDeclarations = [];

		// Full paths of Includes; when Projected, a seen include missing from here and from PlannedKeeps, or in PlannedRemovals, is deleted by its rewrite
		public HashSet<string> RecommendedIncludePaths = [];

		// True if this pass rewrites the file
		public bool Projected;

		// True if UpdateFiles writes this file this pass; the same files as Projected
		public bool RewrittenThisPass;

		// The skip outcome when a tool generated this file, which is then never rewritten; null otherwise
		public string? GeneratedContentOutcome;

		// The CompileLanguages of the units entering this file, from their compile actions' language arguments; 0 when none stated one
		public CompileLanguages EnteringLanguages;

		// True if its .wio marks it a monolithic header (FILES flag MonolithicHeader: it expands a macro the project option monolithicHeaderMacros lists)
		public bool MonolithicHeader;

		// True if the .wio states needs and seen include lines (schema revision 63): Includes are then the needs, and only seen includes are removed
		public bool HasNeeds;

		// True if a projected file recommends this one, the only case where SeenTransitiveIncludes is read
		public bool NeedsSeenClosure;

		// For a rewritten cpp, the seen include of its matching header when no recommended include names it; always kept
		public IWYUIncludeEntry? SeenMatchingHeader;

		// Full paths of seen includes UpdateFiles would remove but keeps, because a file that is never rewritten reaches a provider it needs only through them
		public HashSet<string>? KeptForDependents;

		// Full paths of seen includes outside RecommendedIncludePaths that this pass's plan still writes (a pragma, the matching header, a dependent that is never rewritten)
		public HashSet<string>? PlannedKeeps;

		// Full paths in RecommendedIncludePaths that this pass's plan does not write (excused, or moved into the deprecated include scope); null when there are none
		public HashSet<string>? PlannedRemovals;

		// Whether the file's rewrite deletes the seen include, so the closure through this file does not walk it
		public bool IsPendingRemoval(string full) => Projected && (RecommendedIncludePaths.Contains(full) ? PlannedRemovals?.Contains(full) == true : PlannedKeeps?.Contains(full) != true);

		// Includes a generated source inlined into this file needs and the file does not include, mapped to that generated source
		public Dictionary<string, string>? GeneratedSourceNeeds;

		// ThirdParty/toolchain includes the .wio keeps that this file does not spell, kept out of Includes
		public List<IWYUIncludeEntry>? UnspelledExternalIncludes;

		// Which .wio file that produced this info
		public IWYUFile? Source;

		// Module that this file belongs to
		public UEBuildModule? Module;

		// Is true if this file ends with .cpp
		public bool IsCpp;

		// Is true for a .cpp or a file under a Private folder
		public bool IsPrivate => IsCpp || File.Contains("/Private/", StringComparison.Ordinal);
	}

	// The .wio record WhyInclude writes for each action, which FromWio parses into these instances
	class IWYUFile
	{
		// The reader of a .wio record, as WhyIncludeLibrary.ReadWio
		internal delegate void WioReader(string path, Action<WhyIncludeLibrary.WioFile> onFile, Action<WhyIncludeLibrary.WioInclude> onInclude, Action<string>? onReason, Action<WhyIncludeLibrary.WioForward> onForward, Action<string> onMissing, Action<string, string> onEdge, Action<WhyIncludeLibrary.WioNeed>? onNeed, Action<WhyIncludeLibrary.WioEntryUndefined>? onEntryUndefined, Action<string, int>? onRequiredBeforeBy);

		// The different headers and source files that was covered by this execution of WhyInclude
		public List<IWYUInfo> Files { get; set; } = [];

		// Name of .wio file
		public string? Name;

		// Reads the .wio record of one action through WhyInclude.Ubt.dll
		public static IWYUFile FromWio(string wioPath, bool readReasons, ConcurrentDictionary<string, ConcurrentDictionary<string, StrongBox<int>>> includeGraph, ConcurrentDictionary<string, StrongBox<int>> enteredUnits, WioReader? readWio = null, ConcurrentDictionary<string, StrongBox<int>>? enteringLanguages = null, CompileLanguages language = CompileLanguages.None)
		{
			readWio ??= WhyIncludeLibrary.ReadWio;
			IWYUFile result = new() { Name = wioPath };
			IWYUInfo? info = null;
			IWYUIncludeEntry? entry = null;
			List<string>? reasons = null;
			Dictionary<IWYUInfo, List<IWYUIncludeEntry>> needs = [];
			HashSet<string> entered = new(StringComparer.Ordinal);
			bool statesLines = false;
			readWio(wioPath, file =>
				{
					info = new() { File = file.File, MonolithicHeader = file.MonolithicHeader };
					info.Includes.Capacity = file.IncludeCount;
					info.ForwardDeclarations.Capacity = file.ForwardCount;
					info.IncludesSeenInFile.Capacity = file.SeenCount;
					info.MissingIncludes.Capacity = file.MissingCount;
					result.Files.Add(info);
				},
				include =>
				{
					statesLines |= include.Line > 0;
					entry = new IWYUIncludeEntry { Full = include.FullPath, Printable = include.Printable, Reasons = readReasons ? reasons = [] : [], System = include.Angled, InsideDecl = include.InsideDeclaration, RequiredBeforeLine = include.RequiredBeforeLine, ConditionLines = include.ConditionLines ?? [], ConditionChains = include.ConditionChains ?? [], Line = include.Line, CoverageProviders = include.CoverageProviders ?? [] };
					(include.List == 0 ? info!.Includes : info!.IncludesSeenInFile).Add(entry);
				},
				readReasons ? reason => reasons!.Add(reason) : null,
				forward => info!.ForwardDeclarations.Add(new IWYUForwardEntry { Printable = forward.Printable, Present = forward.Present, Providers = forward.Providers, ConditionChains = forward.ConditionChains, UseLine = forward.UseLine }),
				missing => info!.MissingIncludes.Add(new IWYUMissingInclude { Full = missing }),
				(includer, included) =>
				{
					// A record states each edge once
					ConcurrentDictionary<string, StrongBox<int>> includedFiles = includeGraph.GetOrAdd(includer, static _ => new());
					Interlocked.Increment(ref includedFiles.GetOrAdd(included, static _ => new()).Value);
					entered.Add(included);
				},
				need =>
				{
					if (!needs.TryGetValue(info!, out List<IWYUIncludeEntry>? fileNeeds))
					{
						needs[info!] = fileNeeds = [];
					}
					fileNeeds.Add(new IWYUIncludeEntry { Full = need.FullPath, Printable = need.Printable, System = need.Angled, RequiredBeforeLine = need.RequiredBeforeLine, AfterLine = need.AfterLine, ConditionLines = need.ConditionLines, ConditionChains = need.ConditionChains ?? [], Facades = need.Facades, Before = need.Before ?? [] });
				},
				// A row follows the include it belongs to, before that include's reasons
				spelling =>
				{
					(string Name, string Definer, bool Undefiner) row = (spelling.Name, spelling.Definer, spelling.Undefiner);
					entry!.EntryUndefinedSpellings = [.. entry.EntryUndefinedSpellings, row];
					if (spelling.SpelledBy is { Length: > 0 } spelledBy)
					{
						entry.EntryUndefinedSpelledBy ??= [];
						entry.EntryUndefinedSpelledBy[row] = entry.EntryUndefinedSpelledBy.TryGetValue(row, out string[]? earlier)
							? [.. earlier.Union(spelledBy, StringComparer.Ordinal).Order(StringComparer.Ordinal)] : spelledBy;
					}
				},
				(header, line) => entry!.RequiredBeforeBy = [.. entry.RequiredBeforeBy, (header, line)]);
			foreach (string file in entered)
			{
				Interlocked.Increment(ref enteredUnits.GetOrAdd(file, static _ => new()).Value);
				if (enteringLanguages != null && language != CompileLanguages.None)
				{
					Interlocked.Or(ref enteringLanguages.GetOrAdd(file, static _ => new()).Value, (int)language);
				}
			}
			// A record that states lines or needs states every file's needs, so a file without one needs nothing
			if (statesLines || needs.Count != 0)
			{
				foreach (IWYUInfo file in result.Files)
				{
					UseNeeds(file, needs.GetValueOrDefault(file) ?? []);
				}
			}
			return result;
		}

		// Makes a file's needs its Includes, keeping the reasons, spelling and the earlier required line of a kept include of the same file (unless the file itself includes every header whose use set that line before the use) and the entry-undefined spellings of a kept or else seen one
		internal static void UseNeeds(IWYUInfo info, List<IWYUIncludeEntry> needs)
		{
			Dictionary<string, IWYUIncludeEntry> kept = [];
			foreach (IWYUIncludeEntry include in info.Includes)
			{
				kept.TryAdd(include.Full, include);
			}
			Dictionary<string, IWYUIncludeEntry> seen = [];
			foreach (IWYUIncludeEntry include in info.IncludesSeenInFile)
			{
				seen.TryAdd(include.Full, include);
			}
			Dictionary<string, int> needLines = [];
			foreach (IWYUIncludeEntry need in needs)
			{
				needLines.TryAdd(need.Full, need.RequiredBeforeLine);
			}
			// The kept include's earlier line came from other headers' uses; it binds unless the file includes each of them itself before that use
			bool IsIncludedBefore((string Header, int Line) use) => needLines.TryGetValue(use.Header, out int needLine)
				? needLine > 0 && needLine <= use.Line
				: kept.TryGetValue(use.Header, out IWYUIncludeEntry? asWritten) && asWritten.Line > 0 && asWritten.Line < use.Line;
			HashSet<string> needed = [];
			foreach (IWYUIncludeEntry need in needs)
			{
				needed.Add(need.Full);
				if (kept.TryGetValue(need.Full, out IWYUIncludeEntry? include))
				{
					need.Reasons = include.Reasons;
					need.InsideDecl = include.InsideDecl;
					need.Printable = include.Printable;
					need.System = include.System;
					if (include.RequiredBeforeLine > 0 && (need.RequiredBeforeLine == 0 || include.RequiredBeforeLine < need.RequiredBeforeLine)
						&& !(include.RequiredBeforeBy.Length > 0 && include.RequiredBeforeBy.All(IsIncludedBefore)))
					{
						need.RequiredBeforeLine = include.RequiredBeforeLine;
					}
				}
				else
				{
					need.SuppliedThrough = [.. info.Includes.Where(carrier => carrier.RequiredBeforeBy.Any(use => use.Header == need.Full)).Select(carrier => (carrier.Full, carrier.CoverageProviders))];
				}
				if (need.EntryUndefinedSpellings.Length == 0)
				{
					if (include == null || include.EntryUndefinedSpellings.Length == 0)
					{
						seen.TryGetValue(need.Full, out include);
					}
					need.EntryUndefinedSpellings = include?.EntryUndefinedSpellings ?? [];
					need.EntryUndefinedSpelledBy = include?.EntryUndefinedSpelledBy;
				}
			}
			// A provider the record includes itself is written as its own include, so only an add covering some other provider supplies anything
			bool IsCoveredProvider(IWYUIncludeEntry include, string provider) => provider != include.Full && !kept.ContainsKey(provider);
			bool CoversOthers(IWYUIncludeEntry include) => include.Line == 0 && include.CoverageProviders.Any(provider => IsCoveredProvider(include, provider));
			static int[][] ChainsOf(IWYUIncludeEntry include) => include.ConditionChains.Length > 1 ? include.ConditionChains : include.ConditionLines.Length > 0 ? [include.ConditionLines] : [];
			foreach (IWYUIncludeEntry include in info.Includes)
			{
				if ((include.InsideDecl || include.Line > 0 || CoversOthers(include)) && needed.Add(include.Full))
				{
					needs.Add(include);
					if (include.Line > 0)
					{
						(info.KeptAsWritten ??= []).Add(include.Full);
					}
				}
			}
			Dictionary<string, IWYUIncludeEntry> coveredBy = [];
			foreach (IWYUIncludeEntry include in info.Includes)
			{
				// An include the file writes stays where it is, so only an add takes over the needs it covers
				if (CoversOthers(include) && needs.Find(need => need.Full == include.Full) is IWYUIncludeEntry covering)
				{
					foreach (string provider in include.CoverageProviders)
					{
						if (IsCoveredProvider(covering, provider))
						{
							coveredBy.TryAdd(provider, covering);
						}
					}
				}
			}
			if (coveredBy.Count > 0)
			{
				foreach (IWYUIncludeEntry need in needs)
				{
					if (coveredBy.TryGetValue(need.Full, out IWYUIncludeEntry? covering) && !coveredBy.ContainsKey(covering.Full))
					{
						if (need.RequiredBeforeLine > 0 && (covering.RequiredBeforeLine == 0 || need.RequiredBeforeLine < covering.RequiredBeforeLine))
						{
							covering.RequiredBeforeLine = need.RequiredBeforeLine;
						}
						covering.AfterLine = Math.Max(covering.AfterLine, need.AfterLine);
						covering.Before = [.. covering.Before.Union(need.Before, StringComparer.Ordinal).Where(before => before != covering.Full)];
						// The add now also stands for the need's uses, so it is conditional only where both are
						int[][] coveringChains = ChainsOf(covering), needChains = ChainsOf(need);
						if (coveringChains.Length > 0 && (needChains.Length == 0 || !needChains.All(chain => coveringChains.Any(chain.SequenceEqual))))
						{
							int[][] chains = needChains.Length == 0 ? [] : [.. coveringChains.Concat(needChains.Where(chain => !coveringChains.Any(chain.SequenceEqual)))];
							int common = 0;
							while (chains.Length > 0 && chains.All(chain => common < chain.Length && chain[common] == chains[0][common]))
							{
								common++;
							}
							covering.ConditionLines = chains.Length == 0 ? [] : chains[0][..common];
							covering.ConditionChains = chains.Length > 1 ? chains : [];
						}
					}
				}
				needs.RemoveAll(need => coveredBy.TryGetValue(need.Full, out IWYUIncludeEntry? covering) && !coveredBy.ContainsKey(covering.Full));
				foreach (IWYUIncludeEntry need in needs)
				{
					if (need.Before.Any(coveredBy.ContainsKey))
					{
						need.CoveringBefore = [.. need.Before.Where(coveredBy.ContainsKey).Select(before => coveredBy[before].Full)
							.Where(covering => covering != need.Full && Array.IndexOf(need.Before, covering) < 0).Distinct(StringComparer.Ordinal)];
						need.Before = [.. need.Before.Select(before => coveredBy.TryGetValue(before, out IWYUIncludeEntry? covering) ? covering.Full : before).Where(before => before != need.Full).Distinct(StringComparer.Ordinal)];
					}
				}
			}
			info.Includes = needs;
			info.HasNeeds = true;
		}
	}

	/// <summary>
	/// Exception when formatting of file not supported
	/// </summary>
	public class IWYUUnsupportedFormattingException : Exception
	{
		internal IWYUUnsupportedFormattingException(string? message, Exception? exception = null) : base(message, exception)
		{
		}
	}

	// Profiles different unity sizes and prints out the different size and its timings
	internal sealed class IWYUMode : IToolMode<IWYUMode>
	{
		public static string Name => "IWYU";
		public static ToolModeOptions Options => ToolModeOptions.XmlConfig | ToolModeOptions.BuildPlatforms | ToolModeOptions.SingleInstance | ToolModeOptions.StartPrefetchingEngine | ToolModeOptions.ShowExecutionTime;
		public static string? BaseLogName => "IWYULog";

		/// <summary>
		/// Will check out files from p4 and write to disk
		/// </summary>
		[CommandLine("-Write")]
		public bool Write = false;

		/// <summary>
		/// Update only includes in cpp files and don't touch headers
		/// </summary>
		[CommandLine("-UpdateOnlyPrivate")]
		public bool UpdateOnlyPrivate = false;

		/// <summary>
		/// Which module to run IWYU on. Will also include all modules depending on this module
		/// </summary>
		[CommandLine("-ModuleToUpdate")]
		public string ModuleToUpdate = "";

		/// <summary>
		/// Which directory to run IWYU on. Will search for modules that has module directory matching this string
		/// If no module is found in -PathToUpdate it handles this for individual files instead.
		/// Note this can be combined with -ModuleToUpdate to double filter
		/// PathToUpdate supports multiple paths using semi colon separation
		/// </summary>
		[CommandLine("-PathToUpdate")]
		public string PathToUpdate = "";

		/// <summary>
		/// Same as PathToUpdate but provide the list of paths in a text file instead.
		/// Add all the desired paths on a separate line
		/// </summary>
		[CommandLine("-PathToUpdateFile")]
		public string PathToUpdateFile = "";

		/// <summary>
		/// Also update modules that are depending on the module we are updating
		/// </summary>
		[CommandLine("-UpdateDependents")]
		public bool UpdateDependents = false;

		/// <summary>
		/// Will check out files from p4 and write to disk
		/// </summary>
		[CommandLine("-NoP4")]
		public bool NoP4 = false;

		/// <summary>
		/// Allow files to not add includes if they are transitively included by other includes
		/// </summary>
		[CommandLine("-NoTransitive")]
		public bool NoTransitiveIncludes = false;

		/// <summary>
		/// Will remove headers that are needed but redundant because they are included through other needed includes
		/// </summary>
		[CommandLine("-RemoveRedundant")]
		public bool RemoveRedundantIncludes = false;

		/// <summary>
		/// Will skip compiling before updating. Handle with care, this is dangerous since files might not match .wio files
		/// </summary>
		[CommandLine("-NoCompile")]
		public bool NoCompile = false;

		/// <summary>
		/// Goes on after units failed to compile, warning about them, and leaves out their missing .wio. Without it any failed unit stops
		/// IWYU before it updates a file.
		/// </summary>
		[CommandLine("-IgnoreErrors")]
		public bool IgnoreErrors = false;

		/// <summary>
		/// Builds only the header generating actions (ISPC) and writes every other action to this UbaCli yaml file, outdated or not, then exits.
		/// Run the yaml with UbaCli and then run this mode again with -NoCompile.
		/// </summary>
		[CommandLine("-WriteActionsYaml=")]
		public FileReference? WriteActionsYaml = null;

		/// <summary>
		/// Does not tell a WhyIncludeService serving the target's WhyInclude.json which .wio files this run rewrote
		/// </summary>
		[CommandLine("-NoWhyIncludeNotify")]
		public bool NoWhyIncludeNotify = false;

		/// <summary>
		/// Seconds to wait for a WhyIncludeService to answer from the rewritten .wio files before warning that it may be stale
		/// </summary>
		[CommandLine("-WhyIncludeNotifyTimeout=")]
		public int WhyIncludeNotifyTimeout = 120;

		/// <summary>
		/// Runs the IWYU actions longest first, by the timings earlier runs recorded (Foreman's policy, kept by WhyInclude.Ubt.dll), and
		/// records this run's timings. On by default, -NoWhyIncludeOrderByDuration keeps BuildAsync's order. Needs a WhyInclude.Ubt.dll that
		/// has the duration entries.
		/// </summary>
		[CommandLine("-WhyIncludeOrderByDuration")]
		[CommandLine("-NoWhyIncludeOrderByDuration", Value = "false")]
		public bool WhyIncludeOrderByDuration = true;

		/// <summary>
		/// The timings file -WhyIncludeOrderByDuration reads and updates, by default Engine/Saved/UnrealBuildTool/WhyIncludeDurations.json
		/// </summary>
		[CommandLine("-WhyIncludeDurationHistory=")]
		public FileReference? WhyIncludeDurationHistory = null;

		// Tells the WhyIncludeService serving manifest, if one listens, which .wio files changed, and waits until it answers from them
		async Task NotifyWhyIncludeServiceAsync(FileReference manifest, IReadOnlyCollection<string> changedWio, CppRootPaths? vfsRoots, bool manifestChanged, ILogger logger)
		{
			if (NoWhyIncludeNotify)
			{
				logger.LogInformation("Not notifying WhyIncludeService (-NoWhyIncludeNotify)");
				return;
			}
			double? buildSeconds = await WhyIncludeLibrary.NotifyAsync(manifest.FullName, [.. changedWio.Select(x => ToWhyIncludePath(x, vfsRoots))], manifestChanged, Math.Max(1, WhyIncludeNotifyTimeout), WhyIncludeLog(logger));
			_loopTimes.ServiceBuild = buildSeconds ?? 0.0;
		}

		// Where <Target>.WhyInclude.json goes, the manifest WhyIncludeService loads (--target name=<manifest>)
		static FileReference GetWhyIncludeManifestLocation(TargetMakefile makefile, UEBuildTarget target) =>
			FileReference.Combine(makefile.ProjectIntermediateDirectory, $"{target.TargetName}.WhyInclude.json");

		// UnrealBuildTool's part of the key the dll keeps beside the manifest
		static string GetWhyIncludeKeyHeader(TargetMakefile makefile, List<WhyIncludeLibrary.Unit> units, TargetDescriptor descriptor, CppRootPaths? vfsRoots, string? workingDirectory)
		{
			string normalMakefiles = String.Join(" ", new[] { descriptor.Configuration, UnrealTargetConfiguration.Development }.Distinct().Select(configuration =>
			{
				FileInfo normal = TargetMakefile.GetLocation(descriptor.ProjectFile, descriptor.Name, descriptor.Platform, descriptor.Architectures, configuration, UnrealIntermediateEnvironment.Default).ToFileInfo();
				return $"{configuration}={(normal.Exists ? normal.LastWriteTimeUtc.Ticks : 0)}";
			}));
			string keyHeader = $"UnrealBuildTool {typeof(IWYUMode).Assembly.ManifestModule.ModuleVersionId}\nRootDirectory {Unreal.RootDirectory.FullName}\nMakefileCreated {makefile.CreateTimeUtc.Ticks}\nUnits {units.Count}\nNormalMakefiles {normalMakefiles}\n";
			if (workingDirectory != null && WhyIncludeLibrary.WritesWorkingDirectory)
			{
				keyHeader += $"WorkingDirectory {workingDirectory}\n";
			}
			return vfsRoots == null ? keyHeader : keyHeader + String.Concat(GetWhyIncludeVfsRoots(vfsRoots).Select(x => $"VfsRoot {x.Id} {x.Vfs} {x.Local}\n"));
		}

		// The directory the compile actions producing a .wio run in, in the spelling their paths use (the virtual one under VFS), forward slashes and no
		// trailing slash; null when there is none. The service resolves the relative include and dependency file paths of the response files against it.
		internal static string? FindWhyIncludeWorkingDirectory(IEnumerable<IExternalAction> actions)
		{
			foreach (IExternalAction action in actions)
			{
				if (action.ProducedItems.Any(x => x.Name.EndsWith(".wio", StringComparison.Ordinal)))
				{
					string directory = action.RootPaths.UseVfs && action.RootPaths.GetVfsOverlayPath(action.WorkingDirectory, out string? vfsPath) ? vfsPath : action.WorkingDirectory.FullName;
					return directory.Replace('\\', '/').TrimEnd('/');
				}
			}
			return null;
		}

		// The VFS roots the compile actions producing a .wio were spelled with, null when they do not use VFS
		internal static CppRootPaths? FindWhyIncludeVfsRoots(IEnumerable<IExternalAction> actions)
		{
			CppRootPaths? vfsRoots = null;
			HashSet<CppRootPaths> merged = new(ReferenceEqualityComparer.Instance);
			foreach (IExternalAction action in actions)
			{
				if (action.RootPaths.UseVfs && action.ProducedItems.Any(x => x.Name.EndsWith(".wio", StringComparison.Ordinal)) && merged.Add(action.RootPaths))
				{
					if (vfsRoots == null)
					{
						vfsRoots = new CppRootPaths(action.RootPaths);
					}
					else
					{
						vfsRoots.Merge(action.RootPaths);
					}
				}
			}
			return vfsRoots;
		}

		// Each VFS root's name and its virtual and local directory, with forward slashes and no trailing slash
		internal static List<(string Id, string Vfs, string Local)> GetWhyIncludeVfsRoots(CppRootPaths vfsRoots) =>
			[.. vfsRoots.Select(x => (x.vfs.GetDirectoryName(), x.vfs.FullName.Replace('\\', '/').TrimEnd('/'), x.local.FullName.Replace('\\', '/').TrimEnd('/')))];

		// How the target's .wio files spell a path: its virtual path when it is under a VFS root, else the path itself
		internal static string ToWhyIncludePath(FileSystemReference reference, CppRootPaths? vfsRoots) =>
			vfsRoots != null && vfsRoots.GetVfsOverlayPath(reference, out string? vfsPath) ? vfsPath : reference.FullName;

		[return: NotNullIfNotNull(nameof(path))]
		static string? ToWhyIncludePath(string? path, CppRootPaths? vfsRoots) =>
			path == null || vfsRoots == null ? path : ToWhyIncludePath(new FileReference(path), vfsRoots);

		// Where <Target>.WhyInclude.Vfs.json goes, beside the manifest: the VFS roots WhyIncludeService maps the manifest's and the .wio files' virtual paths with
		internal static FileReference GetWhyIncludeVfsRootsLocation(FileReference manifest) => manifest.ChangeExtension(".Vfs.json");

		// The content of <Target>.WhyInclude.Vfs.json
		internal static byte[] GetWhyIncludeVfsRootsJson(CppRootPaths vfsRoots)
		{
			using MemoryStream stream = new();
			using (Utf8JsonWriter writer = new(stream))
			{
				writer.WriteStartObject();
				writer.WriteNumber("SchemaVersion", 1);
				writer.WriteStartArray("Roots");
				foreach ((string id, string vfs, string local) in GetWhyIncludeVfsRoots(vfsRoots))
				{
					writer.WriteStartObject();
					writer.WriteString("Id", id);
					writer.WriteString("Vfs", vfs);
					writer.WriteString("Local", local);
					writer.WriteEndObject();
				}
				writer.WriteEndArray();
				writer.WriteEndObject();
			}
			return stream.ToArray();
		}

		// Writes <Target>.WhyInclude.Vfs.json beside the manifest if its content differs from the file on disk, and deletes it when the target does not use VFS
		internal static void WriteWhyIncludeVfsRoots(FileReference manifest, CppRootPaths? vfsRoots, ILogger logger)
		{
			FileReference location = GetWhyIncludeVfsRootsLocation(manifest);
			if (vfsRoots == null)
			{
				if (FileReference.Exists(location))
				{
					FileReference.Delete(location);
					logger.LogInformation("Deleted {Location}: the target does not use VFS", location);
				}
				return;
			}
			byte[] content = GetWhyIncludeVfsRootsJson(vfsRoots);
			if (!FileReference.Exists(location) || !FileReference.ReadAllBytes(location).AsSpan().SequenceEqual(content))
			{
				DirectoryReference.CreateDirectory(location.Directory);
				FileReference.WriteAllBytes(location, content);
				logger.LogInformation("Wrote {Location}", location);
			}
		}

		// Gives the dll the VFS roots before it reads any .wio, so the paths it reports are local
		static void SetWhyIncludeVfsRoots(CppRootPaths vfsRoots)
		{
			if (!WhyIncludeLibrary.MapsVfsRoots)
			{
				throw new BuildException("{0} has no SetVfsRoots, which reading the .wio files of a target using VFS (bUseVFS) needs; update Engine/Extras/WhyInclude or run with -NoVFS", WhyIncludeLibrary.FileName);
			}
			List<(string Id, string Vfs, string Local)> roots = GetWhyIncludeVfsRoots(vfsRoots);
			WhyIncludeLibrary.SetVfsRoots([.. roots.Select(x => x.Vfs)], [.. roots.Select(x => x.Local)]);
		}

		// Finds every compile action of the makefile producing a .wio, whether it is outdated or not, with its source file and whether it is a header check
		static List<WhyIncludeLibrary.Unit> FindWhyIncludeUnits(TargetMakefile makefile)
		{
			List<WhyIncludeLibrary.Unit> units = [];
			foreach (IExternalAction action in makefile.Actions)
			{
				foreach (FileItem producedItem in action.ProducedItems)
				{
					if (producedItem.Name.EndsWith(".wio", StringComparison.Ordinal))
					{
						// The same test as IWYUToolChain's, limited to sources UBT itself wrote
						FileItem? source = FindWhyIncludeSourceFile(action, producedItem);
						bool headerCheck = source != null && source.Name.EndsWith(".h.cpp", StringComparison.Ordinal) && makefile.InternalDependencies.Contains(source);
						units.Add(new WhyIncludeLibrary.Unit(producedItem.AbsolutePath, source?.AbsolutePath, headerCheck));
					}
				}
			}
			return units;
		}

		// The language each compile action producing a .wio compiles its source as, by the .wio's path; see GetCompileLanguage
		static Dictionary<string, CompileLanguages> FindWioLanguages(TargetMakefile makefile)
		{
			Dictionary<string, CompileLanguages> languages = new(StringComparer.Ordinal);
			foreach (IExternalAction action in makefile.Actions)
			{
				foreach (FileItem producedItem in action.ProducedItems)
				{
					if (producedItem.Name.EndsWith(".wio", StringComparison.Ordinal))
					{
						languages[producedItem.AbsolutePath] = action.ResponseFileContents.IsDefault ? CompileLanguages.None : GetCompileLanguage(action.ResponseFileContents);
					}
				}
			}
			return languages;
		}

		// Finds the source file a .wio was compiled from
		static FileItem? FindWhyIncludeSourceFile(IExternalAction action, FileItem wio)
		{
			string outputName = wio.Name[..^".wio".Length];
			foreach (FileItem item in action.PrerequisiteItems)
			{
				if (item.Name == outputName)
				{
					return item;
				}
			}
			return null;
		}

		// Writes the target's WhyInclude.json if its content differs from the file on disk, and logs where it is
		static bool WriteWhyIncludeManifest(Func<UEBuildTarget> getTarget, TargetDescriptor descriptor, BuildConfiguration buildConfiguration, TargetMakefile makefile, List<WhyIncludeLibrary.Unit> units, CppRootPaths? vfsRoots, WhyIncludeLibrary.ReusableManifest? reuse, ILogger logger)
		{
			if (reuse != null && WhyIncludeLibrary.IsManifestUnchanged(reuse, units.Count, WhyIncludeLog(logger)))
			{
				return false;
			}
			UEBuildTarget target = getTarget();
			// Every module of the target: those linked into a binary and everything they reference, external modules included
			Dictionary<string, UEBuildModule> nameToModule = new(StringComparer.Ordinal);
			Stack<UEBuildModule> pending = new(target.Binaries.SelectMany(x => x.Modules));
			while (pending.TryPop(out UEBuildModule? module))
			{
				if (nameToModule.TryAdd(module.Name, module))
				{
					foreach (UEBuildModule dependency in GetWhyIncludeDependencyLists(module).SelectMany(x => x))
					{
						pending.Push(dependency);
					}
				}
			}
			// Modules with UObjects, which UHT generates code for (the makefile knows this, the target does not until UHT has run)
			Dictionary<string, DirectoryReference> moduleToGeneratedCodeDir = makefile.UObjectModules.ToDictionary(x => x.ModuleName, x => x.GeneratedCodeDirectory.Location, StringComparer.Ordinal);
			List<WhyIncludeLibrary.ManifestPch>? pch = WhyIncludeLibrary.WritesPch ? GetWhyIncludePchDecisions(descriptor, buildConfiguration, logger) : null;
			HashSet<string> unitSources = new(units.Select(x => x.Source).OfType<string>(), StringComparer.Ordinal);
			// With VFS the manifest spells every path the way the .wio files do, virtually; <Target>.WhyInclude.Vfs.json maps them back
			string Spell(FileSystemReference reference) => ToWhyIncludePath(reference, vfsRoots);
			string? SpellOptional(FileSystemReference? reference) => reference == null ? null : Spell(reference);
			if (vfsRoots != null)
			{
				units = units.ConvertAll(x => x with { Wio = ToWhyIncludePath(x.Wio, vfsRoots), Source = ToWhyIncludePath(x.Source, vfsRoots) });
				pch = pch?.ConvertAll(x => x with { PrivatePCH = ToWhyIncludePath(x.PrivatePCH, vfsRoots), SharedPCH = ToWhyIncludePath(x.SharedPCH, vfsRoots),
					PrivatePCHDependencies = ToWhyIncludePath(x.PrivatePCHDependencies, vfsRoots), SharedPCHDependencies = ToWhyIncludePath(x.SharedPCHDependencies, vfsRoots) });
			}
			return WhyIncludeLibrary.WriteManifest(GetWhyIncludeManifestLocation(makefile, target).FullName, GetWhyIncludeKeyHeader(makefile, units, descriptor, vfsRoots, FindWhyIncludeWorkingDirectory(makefile.Actions)),
				new WhyIncludeLibrary.ManifestTarget(target.TargetName, target.TargetType.ToString(), target.Platform.ToString(), target.Configuration.ToString(), target.Architectures.ToString(), IWYUToolChain.WioFormatVersion,
					Spell(Unreal.RootDirectory), Spell(Unreal.EngineDirectory), SpellOptional(target.ProjectFile), target.ShouldCompileMonolithic(), target.Rules.bMergeModules),
				target.Binaries.Select(x => new WhyIncludeLibrary.ManifestBinary(Spell(x.OutputFilePath), x.Type.ToString(), x.AllowExports, [.. x.Modules.Select(module => module.Name)])),
				nameToModule.Values.Select(x => new WhyIncludeLibrary.ManifestModule(x.Name, x.Rules.Type.ToString(), GetWhyIncludeHostType(x, target), x.Rules._plugin?.Name, Spell(x.ModuleDirectory), Spell(x.IntermediateDirectory),
					[.. x.GetEmptyApiMacros()], SpellOptional(moduleToGeneratedCodeDir.GetValueOrDefault(x.Name)), SpellOptional(x.Binary?.OutputFilePath), x.Rules.Type == ModuleRules.ModuleType.CPlusPlus,
					[.. GetWhyIncludeDependencyLists(x).Select(list => list.Select(module => module.Name).ToArray())], [.. x.Rules.CircularlyReferencedDependentModules],
					[.. GetWhyIncludeUnrecordedSources(x, target, unitSources, logger).Select(source => ToWhyIncludePath(source, vfsRoots))], [.. x.ModuleDirectories.Select(directory => Spell(directory.Location))],
					SpellOptional(x is UEBuildModuleCPP { HasVerse: true } cpp ? cpp.GeneratedCodeDirectoryVNI : null))),
				units, pch, WhyIncludeLog(logger));
		}

		// The precompiled header decisions UBT makes for the target in a normal build
		static List<WhyIncludeLibrary.ManifestPch>? GetWhyIncludePchDecisions(TargetDescriptor descriptor, BuildConfiguration buildConfiguration, ILogger logger)
		{
			try
			{
				TargetDescriptor pchDescriptor = descriptor with { EnableIWYU = false, IntermediateEnvironment = UnrealIntermediateEnvironment.Query };
				logger.LogInformation("Evaluating precompiled header decisions for {Target}...", pchDescriptor.Name);
				UEBuildTarget target = UEBuildTarget.Create(pchDescriptor, buildConfiguration, logger);
				CppCompileEnvironment globalCompileEnvironment = new(target.Platform, UEBuildTarget.GetCppConfiguration(target.Configuration), target.Architectures, SourceFileMetadataCache.CreateHierarchy(null, logger));
				LinkEnvironment globalLinkEnvironment = new(globalCompileEnvironment.Platform, globalCompileEnvironment.Configuration, globalCompileEnvironment.Architectures);
				UEToolChain targetToolChain = target.CreateToolchain(target.Platform, logger);
				targetToolChain.SetEnvironmentVariables();
				target.SetupGlobalEnvironment(targetToolChain, globalCompileEnvironment, globalLinkEnvironment);
				if (target.Rules.bUseSharedPCHs)
				{
					target.FindSharedPCHs(target.Binaries, globalCompileEnvironment, logger);
					UEBuildTarget.CreateSharedPCHInstances(target.Rules, null!, target.Binaries, globalCompileEnvironment, new NullActionGraphBuilder(logger), logger);
				}
				ConcurrentDictionary<UEBuildModuleCPP, CppCompileEnvironment> moduleToCompileEnvironment = new();
				Parallel.ForEach(target.Binaries, binary =>
				{
					CppCompileEnvironment binaryCompileEnvironment = binary.CreateBinaryCompileEnvironment(globalCompileEnvironment);
					Parallel.ForEach(binary.Modules.OfType<UEBuildModuleCPP>().Where(x => x.Binary == binary), module =>
						moduleToCompileEnvironment[module] = module.CreateCompileEnvironmentForIntellisense(target.Rules, binaryCompileEnvironment, logger));
				});
				Dictionary<UEBuildModuleCPP, PrecompiledHeaderTemplate> moduleToTemplate = globalCompileEnvironment.SharedPCHs.ToDictionary(x => x.Module);
				Dictionary<PrecompiledHeaderInstance, PrecompiledHeaderTemplate> instanceToTemplate = new(ReferenceEqualityComparer.Instance);
				foreach (PrecompiledHeaderTemplate template in globalCompileEnvironment.SharedPCHs)
				{
					foreach (PrecompiledHeaderInstance instance in template.Instances)
					{
						instanceToTemplate[instance] = template;
					}
				}
				UnrealTargetConfiguration? dependenciesConfiguration = GetWhyIncludePchDependenciesConfiguration(target);
				Dictionary<PrecompiledHeaderInstance, int> instanceToUsers = new(ReferenceEqualityComparer.Instance);
				foreach (PrecompiledHeaderInstance instance in moduleToCompileEnvironment.Values.Select(x => x.PCHInstance).OfType<PrecompiledHeaderInstance>())
				{
					instanceToUsers[instance] = instanceToUsers.GetValueOrDefault(instance) + 1;
				}
				List<WhyIncludeLibrary.ManifestPch> decisions = [];
				foreach ((UEBuildModuleCPP module, CppCompileEnvironment compileEnvironment) in moduleToCompileEnvironment)
				{
					PrecompiledHeaderInstance? instance = compileEnvironment.PCHInstance;
					PrecompiledHeaderTemplate? usedTemplate = instance == null ? null : instanceToTemplate.GetValueOrDefault(instance);
					string? privatePCH = instance != null && usedTemplate == null ? FileReference.Combine(module.ModuleDirectory, module.Rules.PrivatePCHHeaderFile!).FullName : null;
					string? sharedPCH = target.Rules.bUsePCHFiles && moduleToTemplate.TryGetValue(module, out PrecompiledHeaderTemplate? ownTemplate) ? ownTemplate.HeaderFile.AbsolutePath : null;
					// The variant is the suffix UEBuildModuleCPP.FindOrCreateSharedPCH puts into the instance's wrapper name, SharedPCH.<Module><Variant>.h
					string? variant = null;
					if (instance != null && usedTemplate != null)
					{
						string wrapperName = instance.HeaderFile.Location.GetFileName();
						string prefix = $"SharedPCH.{usedTemplate.Module.Name}";
						if (!wrapperName.StartsWith(prefix, StringComparison.Ordinal) || !wrapperName.EndsWith(".h", StringComparison.Ordinal))
						{
							throw new BuildException("Unexpected shared PCH wrapper {0} for {1}", instance.HeaderFile.Location, module.Name);
						}
						variant = wrapperName[prefix.Length..^2];
					}
					string? privatePCHDependencies = instance != null && usedTemplate == null ? GetWhyIncludePchDependencies(instance.HeaderFile.Location, target, dependenciesConfiguration) : null;
					PrecompiledHeaderInstance? providedInstance = sharedPCH == null ? null : moduleToTemplate[module].Instances
						.OrderByDescending(x => instanceToUsers.GetValueOrDefault(x)).ThenBy(x => x.HeaderFile.Location.GetFileName(), StringComparer.Ordinal).FirstOrDefault();
					string? sharedPCHDependencies = providedInstance == null ? null : GetWhyIncludePchDependencies(providedInstance.HeaderFile.Location, target, dependenciesConfiguration);
					decisions.Add(new WhyIncludeLibrary.ManifestPch(module.Name, module.Rules.PCHUsage.ToString(), privatePCH, sharedPCH, usedTemplate?.Module.Name, variant,
						privatePCHDependencies, sharedPCHDependencies, privatePCHDependencies != null || sharedPCHDependencies != null ? dependenciesConfiguration?.ToString() : null));
				}
				return decisions;
			}
			catch (Exception ex)
			{
				logger.LogWarning(ex, "Precompiled header decisions left out of the WhyInclude manifest: {Message}", ex.Message);
				return null;
			}
		}

		// The configuration whose normal build's precompiled header dependency files the manifest names
		static UnrealTargetConfiguration? GetWhyIncludePchDependenciesConfiguration(UEBuildTarget target)
		{
			UnrealTargetConfiguration? newest = null;
			DateTime newestTime = DateTime.MinValue;
			foreach (UnrealTargetConfiguration configuration in new[] { target.Configuration, UnrealTargetConfiguration.Development }.Distinct())
			{
				FileInfo makefile = TargetMakefile.GetLocation(target.ProjectFile, target.TargetName, target.Platform, target.Architectures, configuration, UnrealIntermediateEnvironment.Default).ToFileInfo();
				if (makefile.Exists && makefile.LastWriteTimeUtc > newestTime)
				{
					newest = configuration;
					newestTime = makefile.LastWriteTimeUtc;
				}
			}
			return newest;
		}

		// Extensions VCToolChain gives a compile's dependency list: .dep.json for MSVC, .d for clang
		private static readonly ImmutableArray<string> s_dependencyListExtensions = [".dep.json", ".d"];

		// The dependency file a normal build in the given configuration wrote for the precompiled header compiled from a wrapper of the query environment
		static string? GetWhyIncludePchDependencies(FileReference wrapper, UEBuildTarget target, UnrealTargetConfiguration? configuration)
		{
			if (configuration == null)
			{
				return null;
			}
			Dictionary<string, string> queryToDefault = new[] { target.AppName, target.TargetName }.Distinct(StringComparer.OrdinalIgnoreCase).ToDictionary(
				x => UEBuildTarget.GetTargetIntermediateFolderName(x, UnrealIntermediateEnvironment.Query), x => UEBuildTarget.GetTargetIntermediateFolderName(x, UnrealIntermediateEnvironment.Default), StringComparer.OrdinalIgnoreCase);
			for (DirectoryReference? configurationDir = wrapper.Directory; configurationDir != null; configurationDir = configurationDir.ParentDirectory)
			{
				DirectoryReference? queryDir = configurationDir.ParentDirectory;
				if (queryDir?.ParentDirectory != null && queryToDefault.TryGetValue(queryDir.GetDirectoryName(), out string? defaultName))
				{
					string configurationName = configuration == target.Configuration ? configurationDir.GetDirectoryName() : configuration.Value.ToString();
					FileReference normal = FileReference.Combine(queryDir.ParentDirectory, defaultName, configurationName, wrapper.MakeRelativeTo(configurationDir));
					return s_dependencyListExtensions.Select(x => new FileInfo(normal.FullName + x)).Where(x => x.Exists).MaxBy(x => x.LastWriteTimeUtc)?.FullName;
				}
			}
			return null;
		}

		// The source files a module without IWYU support compiles in a normal build that no unit of the IWYU run compiles, yet its binary defines what they define
		static string[] GetWhyIncludeUnrecordedSources(UEBuildModule module, UEBuildTarget target, HashSet<string> unitSources, ILogger logger)
		{
			if (module is not UEBuildModuleCPP cppModule || module.Rules.IWYUSupport != IWYUSupport.None || module.Binary == null)
			{
				return [];
			}
			Dictionary<DirectoryItem, FileItem[]> directoryToSourceFiles = [];
			UEBuildModuleCPP.InputFileCollection inputFiles = module.Rules.Target.IsTestTarget
				? cppModule.FindInputFilesTests(target.Platform, directoryToSourceFiles, logger)
				: cppModule.FindInputFiles(target.Platform, directoryToSourceFiles, logger, module.Rules.bForceIncludeTestsFolder);
			return [.. inputFiles.AllCompiledFiles.Select(x => x.AbsolutePath).Where(x => !unitSources.Contains(x))];
		}

		// The failed actions of actionOutputs, those with an output not produced (or that never ran): their .wio, or their first output when they produce none
		internal static List<string> FindFailedUnits(IEnumerable<string[]> actionOutputs, Func<string, bool> produced) =>
			[.. actionOutputs.Where(x => !x.All(produced)).Select(x => x.FirstOrDefault(output => output.EndsWith(".wio", StringComparison.Ordinal)) ?? x[0])];

		// Whether path exists and was written at or after startTimeUtc
		internal static bool IsWrittenSince(string path, DateTime startTimeUtc) => File.Exists(path) && File.GetLastWriteTimeUtc(path) >= startTimeUtc;

		// The module's public, public include path, private, private include path and dynamically loaded modules
		static IEnumerable<IEnumerable<UEBuildModule>> GetWhyIncludeDependencyLists(UEBuildModule module)
		{
			yield return module.PublicDependencyModules ?? [];
			yield return module.PublicIncludePathModules ?? [];
			yield return module.PrivateDependencyModules ?? [];
			yield return module.PrivateIncludePathModules ?? [];
			yield return module.DynamicallyLoadedModules ?? [];
		}

		// Host type of the module: from its plugin or project descriptor when it has one, otherwise from where the engine keeps it (Runtime, Editor, Developer, ...), as UHT classifies it
		static string? GetWhyIncludeHostType(UEBuildModule module, UEBuildTarget target)
		{
			ModuleRules rules = module.Rules;
			if (rules.Type == ModuleRules.ModuleType.External)
			{
				return "ThirdParty";
			}
			ModuleDescriptor? descriptor = null;
			if (rules._plugin != null)
			{
				string descriptorName = rules.IsTestModule ? TargetDescriptor.GetTestedName(rules.Name) : rules.Name;
				descriptor = rules._plugin.Descriptor.Modules?.FirstOrDefault(x => x.Name == descriptorName);
			}
			else if (target.ProjectFile != null && module.RulesFile.IsUnderDirectory(target.ProjectFile.Directory))
			{
				descriptor = target.ProjectDescriptor?.Modules?.FirstOrDefault(x => x.Name == rules.Name);
			}
			if (descriptor != null)
			{
				return descriptor.Type.ToString();
			}
			return rules.Context.DefaultUHTModuleType switch
			{
				UHTModuleType.Program => "Program",
				UHTModuleType.EngineRuntime or UHTModuleType.GameRuntime => "Runtime",
				UHTModuleType.EngineUncooked or UHTModuleType.GameUncooked => "UncookedOnly",
				UHTModuleType.EngineDeveloper or UHTModuleType.GameDeveloper => "Developer",
				UHTModuleType.EngineEditor or UHTModuleType.GameEditor => "Editor",
				UHTModuleType.EngineThirdParty or UHTModuleType.GameThirdParty => "ThirdParty",
				_ => null,
			};
		}

		// Logs what WhyInclude.Ubt.dll reports: level 1 is a warning, anything else information
		static Action<int, string> WhyIncludeLog(ILogger logger) => (level, message) => logger.Log(level == 1 ? LogLevel.Warning : LogLevel.Information, "{Message}", message);

		// The timings file to order the actions by and record them in, null under -NoWhyIncludeOrderByDuration or when the loaded WhyInclude.Ubt.dll can't do it
		string? GetDurationHistory(ILogger logger)
		{
			if (!WhyIncludeOrderByDuration)
			{
				return null;
			}
			if (!WhyIncludeLibrary.OrdersByDuration)
			{
				logger.LogDebug("Not ordering actions by duration: this WhyInclude.Ubt.dll can't");
				return null;
			}
			return (WhyIncludeDurationHistory ?? FileReference.Combine(Unreal.EngineDirectory, "Saved", "UnrealBuildTool", "WhyIncludeDurations.json")).FullName;
		}

		// Passed to BuildMode.BuildAsync as its executor
		sealed class RecordingExecutor : ActionExecutor
		{
			readonly BuildConfiguration _buildConfiguration;
			readonly List<TargetDescriptor> _targetDescriptors;
			readonly string? _durationHistory;
			readonly ILogger _logger;
			ActionExecutor? _inner;

			// Full paths of the .wio files the executed actions produce, how many actions ran, and Stopwatch timestamps of the start and end of the execution (zero when it did not run)
			public List<string> ChangedWio { get; } = [];
			public int ExecutedActionCount { get; private set; }
			public long StartTimestamp { get; private set; }
			public long EndTimestamp { get; private set; }

			// Whether failed units let the run go on (-IgnoreErrors)
			public bool IgnoreErrors { get; set; }

			// disposed by this one
			public RecordingExecutor(BuildConfiguration buildConfiguration, List<TargetDescriptor> targetDescriptors, ActionExecutor? precreated, string? durationHistory, ILogger logger)
				: base(logger)
			{
				_buildConfiguration = buildConfiguration;
				_targetDescriptors = targetDescriptors;
				_durationHistory = durationHistory;
				_logger = logger;
				_inner = precreated;
			}

			// <inheritdoc/>
			public override string Name => _inner?.Name ?? "WhyInclude recording";

			// <inheritdoc/>
			public override bool VerifyOutputs => _inner?.VerifyOutputs ?? true;

			// <inheritdoc/>
			public override async Task<bool> ExecuteActionsAsync(IEnumerable<LinkedAction> actionsToExecute, ILogger logger)
			{
				StartTimestamp = Stopwatch.GetTimestamp();
				DateTime startTimeUtc = DateTime.UtcNow;
				List<LinkedAction> actions = [.. actionsToExecute];
				ExecutedActionCount = actions.Count;
				foreach (LinkedAction action in actions)
				{
					foreach (FileItem producedItem in action.ProducedItems)
					{
						if (producedItem.Name.EndsWith(".wio", StringComparison.Ordinal))
						{
							ChangedWio.Add(producedItem.AbsolutePath);
						}
					}
				}
				try
				{
					if (_inner == null)
					{
						if (actions.Count == 0)
						{
							return true;
						}
						_inner = Executors.ExecutorFactory.Instance.GetExecutor(_buildConfiguration, actions.Count, _targetDescriptors, _logger);
					}
					bool success;
					if (_durationHistory == null || actions.Count == 0)
					{
						// A precreated executor also gets an empty list, which stops its startup (eg. UBA's Horde connect) as in a plain build
						success = await _inner.ExecuteActionsAsync(actions, logger);
					}
					else
					{
						(actions, string?[] wio) = OrderByDuration(actions, [.. actions.Select(GetWio)], _durationHistory, _logger);
						success = await _inner.ExecuteActionsAsync(actions, logger);
						await RecordDurationsAsync(actions, wio, _durationHistory, _logger);
					}
					return success || IsIgnoredFailure(actions, startTimeUtc);
				}
				finally
				{
					EndTimestamp = Stopwatch.GetTimestamp();
				}
			}

			// Whether the run goes on after the failed execution of actions: with IgnoreErrors set, warning about the failed units
			bool IsIgnoredFailure(List<LinkedAction> actions, DateTime startTimeUtc)
			{
				if (!IgnoreErrors)
				{
					return false;
				}
				List<string> failed = FindFailedUnits(actions.Select(x => x.ProducedItems.Select(item => item.AbsolutePath).ToArray()), path => IsWrittenSince(path, startTimeUtc));
				_logger.LogWarning("{Count} unit(s) failed to compile, -IgnoreErrors goes on without them: {Outputs}", failed.Count, String.Join(", ", failed));
				return true;
			}

			// Returns actions and their wio longest first
			static (List<LinkedAction>, string?[]) OrderByDuration(List<LinkedAction> actions, string?[] wio, string durationHistory, ILogger logger)
			{
				int[] order;
				try
				{
					order = WhyIncludeLibrary.OrderByDuration(durationHistory, wio, WhyIncludeLog(logger));
				}
				catch (Exception ex)
				{
					logger.LogWarning("Not ordering actions by duration: {Message}", ex.Message);
					return (actions, wio);
				}
				if (order.Length != actions.Count)
				{
					logger.LogWarning("Not ordering actions by duration: WhyInclude.Ubt.dll returned {Count} places for {ActionCount} actions", order.Length, actions.Count);
					return (actions, wio);
				}
				int[] place = new int[actions.Count];
				for (int index = 0; index < order.Length; ++index)
				{
					place[order[index]] = index;
				}
				Dictionary<LinkedAction, int> indexOf = new(actions.Count, ReferenceEqualityComparer.Instance);
				for (int index = 0; index < actions.Count; ++index)
				{
					indexOf[actions[index]] = index;
				}
				// An action's rank is the latest place among it and the prerequisites being executed with it (up-to-date ones don't wait)
				int[] rank = new int[actions.Count];
				Array.Fill(rank, -1);
				int Rank(int index)
				{
					if (rank[index] < 0)
					{
						int value = place[index];
						foreach (LinkedAction prerequisite in actions[index].PrerequisiteActions)
						{
							if (indexOf.TryGetValue(prerequisite, out int prerequisiteIndex))
							{
								value = Math.Max(value, Rank(prerequisiteIndex));
							}
						}
						rank[index] = value;
					}
					return rank[index];
				}
				// OrderBy is stable, so equal ranks keep BuildAsync's order
				int[] sorted = [.. Enumerable.Range(0, actions.Count).OrderBy(Rank)];
				return ([.. sorted.Select(index => actions[index])], [.. sorted.Select(index => wio[index])]);
			}

			// Hands WhyInclude.Ubt.dll how long each action with a .wio took this run, and where it ran, from the results UBA stored
			static async Task RecordDurationsAsync(List<LinkedAction> actions, string?[] wio, string durationHistory, ILogger logger)
			{
				try
				{
					(string Key, double Milliseconds, string? ExecutingHost, bool bSucceeded)?[] rows = new (string, double, string?, bool)?[actions.Count];
					await using ContentAddressableActionResultStore resultStore = new(new FileSystemStorageProvider(), logger);
					await Parallel.ForAsync(0, actions.Count, async (index, cancellationToken) =>
					{
						string? key = wio[index];
						if (key == null || !File.Exists(key))
						{
							return;
						}
						ActionResult? result = null;
						try
						{
							result = await resultStore.LoadResultAsync(actions[index], cancellationToken);
						}
						catch (Exception ex) when (ex is not OperationCanceledException)
						{
						}
						if (result != null && result.Metrics.ExecutionTime > TimeSpan.Zero)
						{
							rows[index] = (key, result.Metrics.ExecutionTime.TotalMilliseconds, GetExecutingHost(result.Description), result.Success);
						}
					});
					WhyIncludeLibrary.RecordDurations(durationHistory, [.. rows.OfType<(string, double, string?, bool)>()], WhyIncludeLog(logger));
				}
				catch (Exception ex) when (ex is not OperationCanceledException)
				{
					logger.LogWarning("Not recording action durations: {Message}", ex.Message);
				}
			}

			// The .wio an action produces, which keys its timings, null when it produces none
			static string? GetWio(LinkedAction action) => action.ProducedItems.FirstOrDefault(x => x.Name.EndsWith(".wio", StringComparison.Ordinal))?.AbsolutePath;

			// The remote host UBA's "[RemoteExecutor: host]" description suffix names, null for an action that ran on this machine
			static string? GetExecutingHost(string description)
			{
				const string Prefix = "[RemoteExecutor: ";
				int start = description.LastIndexOf(Prefix, StringComparison.Ordinal);
				if (start < 0)
				{
					return null;
				}
				start += Prefix.Length;
				int end = description.IndexOf(']', start);
				return end < 0 ? null : description[start..end];
			}

			// <inheritdoc/>
			public override TelemetryExecutorEvent? GetTelemetryEvent() => _inner?.GetTelemetryEvent();

			// Disposes the executor the actions ran on, once the build is done; DisposeAsync does the same
			public async Task ReleaseExecutorAsync()
			{
				if (_inner != null)
				{
					await _inner.DisposeAsync();
				}
				_inner = null;
			}

			// <inheritdoc/>
			protected override async ValueTask DisposeAsyncCore()
			{
				await ReleaseExecutorAsync();
				await base.DisposeAsyncCore();
			}
		}

		// Where an IWYU run with WhyInclude spends its time, logged as one line so an agent's edit loop can be measured from the log
		readonly LoopTimings _loopTimes = new();

		sealed class LoopTimings
		{
			public double Startup;
			public double Target;
			public double Makefile;
			public double UpToDate;
			public double Execute;
			public double Build;
			public double Manifest;
			public double Notify;
			public double ServiceBuild;
			public int ExecutedActions;
			public bool ManifestWritten;

			public static double Lap(ref long start)
			{
				long now = Stopwatch.GetTimestamp();
				double seconds = Stopwatch.GetElapsedTime(start, now).TotalSeconds;
				start = now;
				return seconds;
			}

			public void Log(ILogger logger)
			{
				logger.LogInformation("WhyInclude loop: startup {Startup:0.000} s, target {Target:0.000} s, makefile {Makefile:0.000} s, build {Build:0.000} s (up-to-date check {UpToDate:0.000} s, {ExecutedActions} action(s) in {Execute:0.000} s), manifest {Manifest:0.000} s ({ManifestState}), notify {Notify:0.000} s (service build {ServiceBuild:0.000} s)",
					Startup, Target, Makefile, Build, UpToDate, ExecutedActions, Execute, Manifest, ManifestWritten ? "written" : "unchanged", Notify, ServiceBuild);
			}
		}

		// Cuts the makefile down to the actions generating headers (eg. ISPC) and the actions they depend on, so building it only produces the headers
		static List<LinkedAction> SplitOutHeaderGeneratingActions(TargetDescriptor descriptor, TargetMakefile makefile, ILogger logger)
		{
			List<LinkedAction> actions = makefile.Actions.ConvertAll(x => new LinkedAction(x, descriptor));
			ActionGraph.Link(actions, logger, sort: false);
			List<LinkedAction> prerequisiteActions = ActionGraph.GatherPrerequisiteActions(actions, [.. makefile.OutputItems]);
			HashSet<LinkedAction> headerActions = [];
			Stack<LinkedAction> pending = new(prerequisiteActions.Where(x => x.ProducedItems.Any(y => y.HasExtension(".h"))));
			while (pending.TryPop(out LinkedAction? action))
			{
				if (headerActions.Add(action))
				{
					foreach (LinkedAction prerequisiteAction in action.PrerequisiteActions)
					{
						pending.Push(prerequisiteAction);
					}
				}
			}
			makefile.Actions = [.. headerActions.Select(x => x.Inner)];
			makefile.OutputItems = [.. headerActions.SelectMany(x => x.ProducedItems).Where(x => x.HasExtension(".h"))];
			return [.. prerequisiteActions.Where(x => !headerActions.Contains(x))];
		}

		/// <summary>
		/// Will ignore update check that .wio is newer than source files.
		/// </summary>
		[CommandLine("-IgnoreUpToDateCheck")]
		public bool IgnoreUpToDateCheck = false;

		/// <summary>
		/// If set, this will keep removed includes in #if/#endif scope at the end of updated file.
		/// Applied to non-private headers that are part of the Engine folder.
		/// </summary>
		[CommandLine("-DeprecateTag")]
		private string? _headerDeprecationTagOverride;

		public string HeaderDeprecationTag
		{
			get
			{
				if (!String.IsNullOrEmpty(_headerDeprecationTagOverride))
				{
					return _headerDeprecationTagOverride;
				}
				return EngineIncludeOrderHelper.GetLatestDeprecationDefine();
			}
			set => _headerDeprecationTagOverride = value;
		}

		/// <summary>
		/// Compare current include structure with how it would look like if WhyInclude was applied on all files
		/// </summary>
		[CommandLine("-Compare")]
		public bool Compare = false;

		/// <summary>
		/// For Development only - Will write a toc referencing all .wio files. Toc can be used by -ReadToc
		/// </summary>
		[CommandLine("-WriteToc")]
		public bool WriteToc = false;

		/// <summary>
		/// For Development only - Will read a toc to find all .wio files instead of building the code.
		/// </summary>
		[CommandLine("-ReadToc")]
		public bool ReadToc = false;

		/// <summary>
		/// Will print out info about the file in question. Transitive includes etc
		/// </summary>
		[CommandLine("-PrintInfo")]
		public string PrintInfo = "";

		/// <summary>
		/// For development: logs every need's decision and excusing chain for files whose path contains one of these ';'-separated texts
		/// </summary>
		[CommandLine("-ExplainFile=")]
		public string ExplainFile = "";

		/// <summary>
		/// Export resolved IWYU metadata to a JSON file for external tools.
		/// </summary>
		[CommandLine("-ExportMetadata=")]
		public string? ExportMetadataPath;

		// Without -ModuleToUpdate every -Module is updated (-Module=A+B builds and updates both)
		internal static List<string> GetModuleToUpdateNames(string? moduleToUpdate, IEnumerable<string> onlyModuleNames)
		{
			if (!String.IsNullOrEmpty(moduleToUpdate))
			{
				return [moduleToUpdate];
			}
			return [.. onlyModuleNames];
		}

		private static string AdjustModulePathForMatching(string modulePath)
		{
			string newModulePath = modulePath.Replace('\\', '/');
			if (!newModulePath.EndsWith('/'))
			{
				newModulePath += '/';
			}
			return newModulePath;
		}

		[SuppressMessage("Maintainability", "CA1505:Avoid unmaintainable code", Justification = "@TODO Refactor into smaller methods")]
		public async Task<int> ExecuteAsync(CommandLineArguments arguments, ILogger logger)
		{
			arguments.ApplyTo(this);
			_loopTimes.Startup = (DateTime.Now - Process.GetCurrentProcess().StartTime).TotalSeconds;
			long phaseStart = Stopwatch.GetTimestamp();
			logger.LogInformation($"====================================================");
			logger.LogInformation("Running IWYU. {PreviewMode}", Write ? "" : "(Preview mode. Add -Write to write modifications to files)");
			logger.LogInformation($"====================================================");
			IWYUToolChain.LoadWhyInclude();
			// Create the build configuration object, and read the settings
			CommandLineArguments buildArguments = arguments.Append(["-IWYU"]); // Add in case it is not added (it is needed for the IWYU toolchain)
			BuildConfiguration buildConfiguration = new();
			XmlConfig.ApplyTo(buildConfiguration);
			buildArguments.ApplyTo(buildConfiguration);
			buildConfiguration.MaxNestedPathLength = 220; // For now since the path is slightly longer
			List<TargetDescriptor> targetDescriptors = TargetDescriptor.ParseCommandLine(buildArguments, buildConfiguration, logger);
			if (targetDescriptors.Count != 1)
			{
				logger.LogError("IWYUMode can only handle command lines that produce one target (Cmdline: {CommandLine})", arguments);
				return -1;
			}
			targetDescriptors[0].IntermediateEnvironment = UnrealIntermediateEnvironment.IWYU;
			List<string> moduleToUpdateNames = GetModuleToUpdateNames(ModuleToUpdate, targetDescriptors[0].OnlyModuleNames);
			if (!String.IsNullOrEmpty(ModuleToUpdate) && targetDescriptors[0].OnlyModuleNames.Count > 0 && !targetDescriptors[0].OnlyModuleNames.Contains(ModuleToUpdate))
			{
				logger.LogError("ModuleToUpdate '{ModuleToUpdate}' was not in list of specified modules: {Modules}", ModuleToUpdate, String.Join(", ", targetDescriptors[0].OnlyModuleNames));
				return -1;
			}
			string[] pathToUpdateList = !String.IsNullOrEmpty(PathToUpdate) ? PathToUpdate.Split(";")
				: !String.IsNullOrEmpty(PathToUpdateFile) ? await File.ReadAllLinesAsync(PathToUpdateFile) : [];
			for (int i = 0; i != pathToUpdateList.Length; ++i)
			{
				pathToUpdateList[i] = pathToUpdateList[i].Replace('\\', '/');
			}
			string targetName = $"{targetDescriptors[0].Name}_{targetDescriptors[0].Configuration}_{targetDescriptors[0].Platform}";
			// The value the compile environment gives PLATFORM_HEADER_NAME, needed to resolve includes written with the COMPILED_PLATFORM_HEADER macro family
			string platformHeaderName = UEBuildPlatform.GetBuildPlatform(targetDescriptors[0].Platform).GetPlatformName();
			// Calculate file paths filter to figure out which files that IWYU will run on
			HashSet<string> validPaths = [];
			Dictionary<string, UEBuildModule> pathToModule = [];
			Dictionary<string, UEBuildModule> nameToModule = [];
			List<string> systemPaths = [];
			// The target's modules go into its WhyInclude.json once the makefile is built
			UEBuildTarget? manifestTarget = null;
			// Set when no module or path is given: build and write the WhyInclude.json, update nothing
			bool manifestOnly = false;
			// Bringing the whole target's .wio up to date needs the target only to write its WhyInclude.json, so the target is only created once the makefile is known, and not at all when the manifest on disk is the one this makefile gives (see FindReusableManifest)
			bool deferTarget = moduleToUpdateNames.Count == 0 && pathToUpdateList.Length == 0
				&& WriteActionsYaml == null && String.IsNullOrEmpty(ExportMetadataPath) && !ReadToc;
			if (deferTarget)
			{
				manifestOnly = true;
				logger.LogInformation("No -ModuleToUpdate or -PathToUpdate specified. Will bring every .wio of the target up to date and write its WhyInclude.json.");
			}
			else
			{
				using TelemetrySpan _ = UbtTracer.StartActiveSpan("CreatingTargets");
				// Create target to be able to traverse all existing modules
				logger.LogInformation("Creating BuildTarget for {Target}...", targetName);
				UEBuildTarget target = UEBuildTarget.Create(targetDescriptors[0], buildConfiguration, logger);
				_loopTimes.Target = LoopTimings.Lap(ref phaseStart);
				manifestTarget = target;
				if (targetDescriptors[0].Platform.IsInGroup(UnrealPlatformGroup.Microsoft))
				{
					VCEnvironment env = target.Rules.WindowsPlatform.Environment!;
					systemPaths.Add(env.ToolChainDir.FullName.Replace('\\', '/'));
					systemPaths.Add(env.WindowsSdkDir.FullName.Replace('\\', '/'));
					// WhyInclude always compiles with clang, whose intrinsic headers live in its own resource directory rather than under either of the paths above
					if (env.Compiler.IsClang())
					{
						systemPaths.Add(env.ClangResourceDir.FullName.Replace('\\', '/'));
					}
				}
				else if (targetDescriptors[0].Platform == UnrealTargetPlatform.Linux)
				{
					// The sysroot holds libc, libc++ and clang's resource directory
					DirectoryReference? baseLinuxPath = new LinuxPlatformSDK(logger).GetBaseLinuxPathForArchitecture(target.Architectures.SingleArchitecture);
					if (baseLinuxPath != null)
					{
						systemPaths.Add(baseLinuxPath.FullName.Replace('\\', '/'));
					}
				}
				else if (targetDescriptors[0].Platform == UnrealTargetPlatform.Mac || targetDescriptors[0].Platform == UnrealTargetPlatform.IOS)
				{
					// Xcode's Developer directory holds the SDKs and the toolchain's libc++; WhyInclude's own resource directory holds the clang builtins
					DirectoryReference? developerDir = ApplePlatformSDK.s_developerDir.Value;
					if (developerDir != null)
					{
						systemPaths.Add(developerDir.FullName);
					}
					systemPaths.Add(IWYUToolChain.WhyIncludeDirectory.FullName);
				}
				logger.LogInformation("Toolchain include roots: {Roots}", String.Join("; ", systemPaths));
				logger.LogInformation($"Calculating file filter for IWYU...");
				List<UEBuildModule> ueModulesToUpdate = [];
				// Turn provided module strings into UEBuildModule references
				foreach (string moduleToUpdateName in moduleToUpdateNames)
				{
					UEBuildModule? ueModuleToUpdate = target.GetModuleByName(moduleToUpdateName);
					if (ueModuleToUpdate == null)
					{
						logger.LogError("Can't find module with name {ModuleToUpdate}", moduleToUpdateName);
						return -1;
					}
					ueModulesToUpdate.Add(ueModuleToUpdate);
				}
				if (pathToUpdateList.Length == 0 && ueModulesToUpdate.Count == 0)
				{
					if (WriteActionsYaml != null)
					{
						// The yaml holds every action of the target whatever the filter, it only matters for the -NoCompile run
						logger.LogInformation("No -ModuleToUpdate or -PathToUpdate specified. Will only write the actions yaml.");
					}
					else if (String.IsNullOrEmpty(ExportMetadataPath))
					{
						// WhyIncludeService reads the target's .wio files through its WhyInclude.json, so the whole target is brought up to date
						manifestOnly = true;
						logger.LogInformation("No -ModuleToUpdate or -PathToUpdate specified. Will bring every .wio of the target up to date and write its WhyInclude.json.");
					}
					else
					{
						logger.LogInformation("No -ModuleToUpdate or -PathToUpdate specified. Will analyze all modules for metadata export.");
					}
				}
				int modulesToUpdateCount = 0;
				int modulesSkippedCount = 0;
				// Traverse all modules to figure out which ones should be updated
				List<UEBuildModule> referencedModules = [];
				HashSet<UEBuildModule> ignoreReferencedModules = [];
				foreach (UEBuildBinary binary in target.Binaries)
				{
					foreach (UEBuildModule module in binary.Modules)
					{
						if (ignoreReferencedModules.Add(module))
						{
							referencedModules.Add(module);
							module.GetAllDependencyModules(referencedModules, ignoreReferencedModules, true, false, false);
						}
					}
				}
				foreach (UEBuildModule module in referencedModules)
				{
					nameToModule.TryAdd(module.Name, module);
					foreach (UEBuildModule module2 in module.GetDependencies(true, true))
					{
						nameToModule.TryAdd(module2.Name, module2);
					}
				}
				Queue<UEBuildModule> toUpdateQueue = [];
				HashSet<UEBuildModule> toUpdateHandled = [];
				foreach (UEBuildModule ueModuleToUpdate in ueModulesToUpdate)
				{
					if (toUpdateHandled.Add(ueModuleToUpdate))
					{
						toUpdateQueue.Enqueue(ueModuleToUpdate);
					}
				}
				foreach (UEBuildModule module in nameToModule.Values)
				{
					string moduleDir = module.ModuleDirectory.FullName.Replace('\\', '/');
					if (!pathToModule.TryAdd(moduleDir, module))
					{
						continue;
					}
					foreach (DirectoryItem additionalDir in module.ModuleDirectories)
					{
						if (additionalDir.Location != module.ModuleDirectory)
						{
							pathToModule.TryAdd(additionalDir.FullName.Replace('\\', '/'), module);
						}
					}
					if (module.Rules.Type != ModuleRules.ModuleType.CPlusPlus)
					{
						continue;
					}
					if (pathToUpdateList.Any(path => moduleDir.Contains(path, StringComparison.OrdinalIgnoreCase)) && toUpdateHandled.Add(module))
					{
						toUpdateQueue.Enqueue(module);
					}
				}
				void AddModuleDirs(UEBuildModule module)
				{
					if (module.Rules.IWYUSupport == IWYUSupport.None)
					{
						++modulesSkippedCount;
						return;
					}
					++modulesToUpdateCount;
					string moduleDir = module.ModuleDirectory.FullName.Replace('\\', '/');
					// When adding to ValidPaths, make sure the Module directory ends in a / so we match the exact folder later
					validPaths.Add(AdjustModulePathForMatching(moduleDir));
					foreach (DirectoryItem additionalDir in module.ModuleDirectories)
					{
						if (additionalDir.Location != module.ModuleDirectory)
						{
							validPaths.Add(AdjustModulePathForMatching(additionalDir.FullName));
						}
					}
				}
				while (toUpdateQueue.Count != 0)
				{
					UEBuildModule module = toUpdateQueue.Dequeue();
					AddModuleDirs(module);
					if (UpdateDependents)
					{
						// A module whose own dependencies were never created (only reached through another module's dependency list) has no set, and so no recorded dependents
						foreach (UEBuildModule refModule in module.ReferenceStackParentModules ?? [])
						{
							if (toUpdateHandled.Add(refModule))
							{
								toUpdateQueue.Enqueue(refModule);
							}
						}
					}
				}
				if (validPaths.Count == 0 && pathToUpdateList.Length > 0)
				{
					validPaths.UnionWith(pathToUpdateList);
					logger.LogInformation("Will update files matching {PathToUpdate}. Note, path is case sensitive", PathToUpdate);
				}
				else
				{
					logger.LogInformation(
						"Will update {ModulesToUpdateCount} module(s) using IWYU. ({ModulesSkippedCount} skipped because of bEnforceIWYU=false)...",
						modulesToUpdateCount,
						modulesSkippedCount);
				}
			}
			Dictionary<string, IWYUInfo> infos = [];
			// Only appended to by the single threaded registration pass below, so a plain list is enough and keeps the order the entries are processed in stable from run to run
			List<(IWYUInfo, List<IWYUIncludeEntry>)> generatedCppInfos = [];
			ConcurrentDictionary<string, ConcurrentDictionary<string, StrongBox<int>>> includeGraph = new(StringComparer.Ordinal);
			ConcurrentDictionary<string, StrongBox<int>> enteredUnits = new(StringComparer.Ordinal);
			ConcurrentDictionary<string, StrongBox<int>> enteringLanguages = new(StringComparer.Ordinal);
			// The compile language of each .wio's unit; null when the .wio list comes from a TOC without a makefile
			Dictionary<string, CompileLanguages>? wioLanguages = null;
			using (ISourceFileWorkingSet workingSet = new EmptySourceFileWorkingSet())
			{
				List<string>? tocContent = null;
				int readSuccess = 1;
				if (ReadToc)
				{
					string tocName = targetName + ".txt";
					FileReference tocReference = FileReference.Combine(Unreal.EngineDirectory, "Intermediate", "IWYU", tocName);
					logger.LogInformation("Reading TOC from {TOCPath}...", tocReference.FullName);
					if (FileReference.Exists(tocReference))
					{
						tocContent = [.. await FileReference.ReadAllLinesAsync(tocReference)];
					}
				}
				if (tocContent == null)
				{
					TargetDescriptor descriptor = targetDescriptors.First();
					// Create the make file that contains all the actions we will use to find .wio files
					logger.LogInformation($"Creating MakeFile for target...");
					// Use the make file to build unless -NoCompile is set. -WriteActionsYaml builds only the generated headers and writes the rest to the yaml
					CppDependencyCache? dependencyCache = (!NoCompile || WriteActionsYaml != null) ? new() : null;
					// Like BuildMode, start the executor ahead of the build: UBA's startup (storage database, server, Horde connect) then overlaps creating and checking the makefile
					bool whyInclude = manifestTarget != null || deferTarget;
					bool canRecord = dependencyCache != null && WriteActionsYaml == null;
					string? durationHistory = canRecord ? GetDurationHistory(logger) : null;
					await using RecordingExecutor? recorder = canRecord && (whyInclude || durationHistory != null)
						? new(buildConfiguration, targetDescriptors, Executors.ExecutorFactory.Instance.PrecreateExecutor(buildConfiguration, targetDescriptors, logger), durationHistory, logger) : null;
					TargetMakefile makefile;
					try
					{
						makefile = await BuildMode.CreateMakefileAsync(buildConfiguration, descriptor, workingSet, logger, dependencyCache);
					}
					finally
					{
						SourceFileMetadataCache.SaveAll();
					}
					_loopTimes.Makefile = LoopTimings.Lap(ref phaseStart);
					// Every compile unit goes into the WhyInclude.json, whatever is built or filtered below
					List<WhyIncludeLibrary.Unit>? manifestUnits = whyInclude ? FindWhyIncludeUnits(makefile) : null;
					wioLanguages = FindWioLanguages(makefile);
					CppRootPaths? vfsRoots = FindWhyIncludeVfsRoots(makefile.Actions);
					if (vfsRoots != null && (!manifestOnly || WhyIncludeLibrary.MapsVfsRoots))
					{
						SetWhyIncludeVfsRoots(vfsRoots);
					}
					string? whyIncludeWorkingDirectory = FindWhyIncludeWorkingDirectory(makefile.Actions);
					WhyIncludeLibrary.SetManifestWorkingDirectory(whyIncludeWorkingDirectory);
					// The manifest on disk when it is what writing it again gives; a deferred target is then never needed
					WhyIncludeLibrary.ReusableManifest? reusableManifest = manifestUnits != null
						? WhyIncludeLibrary.FindReusableManifest(makefile.ProjectIntermediateDirectory.FullName, GetWhyIncludeKeyHeader(makefile, manifestUnits, descriptor, vfsRoots, whyIncludeWorkingDirectory)) : null;
					UEBuildTarget GetManifestTarget()
					{
						if (manifestTarget == null)
						{
							using TelemetrySpan creatingTargetsSpan = UbtTracer.StartActiveSpan("CreatingTargets");
							logger.LogInformation("Creating BuildTarget for {Target}...", targetName);
							manifestTarget = UEBuildTarget.Create(targetDescriptors[0], buildConfiguration, logger);
						}
						return manifestTarget;
					}
					if (recorder != null)
					{
						recorder.IgnoreErrors = IgnoreErrors;
					}
					if (deferTarget)
					{
						if (reusableManifest == null)
						{
							GetManifestTarget();
						}
						// The time to find the manifest reusable or to create the target
						_loopTimes.Target += LoopTimings.Lap(ref phaseStart);
					}
					FileReference? manifestLocation = manifestTarget != null ? GetWhyIncludeManifestLocation(makefile, manifestTarget)
						: reusableManifest != null ? new FileReference(reusableManifest.Manifest) : null;
					if (manifestLocation != null)
					{
						WriteWhyIncludeVfsRoots(manifestLocation, vfsRoots, logger);
					}
					// The .wio files the build rewrote or deleted, null when nothing was built
					List<string>? changedWio = null;
					if (dependencyCache != null)
					{
						// With -WriteActionsYaml the makefile is cut down to the header generating actions, which are the only ones built here
						List<LinkedAction>? actionsForYaml = WriteActionsYaml != null ? SplitOutHeaderGeneratingActions(descriptor, makefile, logger) : null;
						try
						{
							await BuildMode.BuildAsync([(descriptor, makefile)], buildConfiguration, BuildOptions.None, null, dependencyCache, logger, executor: recorder);
						}
						catch when (recorder != null && manifestLocation != null)
						{
							// The failed actions' .wio are gone or rewritten; the service must not keep answering from the deleted ones
							bool manifestChanged = WriteWhyIncludeManifest(GetManifestTarget, targetDescriptors[0], buildConfiguration, makefile, manifestUnits!, vfsRoots, reusableManifest, logger);
							await NotifyWhyIncludeServiceAsync(manifestLocation, recorder.ChangedWio, vfsRoots, manifestChanged, logger);
							throw;
						}
						finally
						{
							dependencyCache.SaveAll();
						}
						if (recorder != null)
						{
							_loopTimes.ExecutedActions = recorder.ExecutedActionCount;
							if (recorder.StartTimestamp != 0)
							{
								_loopTimes.UpToDate = Stopwatch.GetElapsedTime(phaseStart, recorder.StartTimestamp).TotalSeconds;
								_loopTimes.Execute = Stopwatch.GetElapsedTime(recorder.StartTimestamp, recorder.EndTimestamp).TotalSeconds;
							}
						}
						_loopTimes.Build = LoopTimings.Lap(ref phaseStart);
						if (WriteActionsYaml != null && actionsForYaml != null)
						{
							// Linking the remaining actions on their own drops the dependencies on the headers that were just generated
							ActionGraph.Link(actionsForYaml, logger);
							ActionGraph.CreateDirectoriesForProducedItems(actionsForYaml);
							await UBAExecutor.WriteActionsYamlAsync(WriteActionsYaml.FullName, actionsForYaml, UBAExecutor.GetAppliedConfig([descriptor]), logger);
							logger.LogInformation("Wrote {ActionCount} action(s) to {WriteActionsYaml}", actionsForYaml.Count, WriteActionsYaml);
							logger.LogInformation("Run {WriteActionsYaml} with UbaCli, then run IWYU mode again with -NoCompile", WriteActionsYaml);
							if (whyInclude)
							{
								WriteWhyIncludeManifest(GetManifestTarget, targetDescriptors[0], buildConfiguration, makefile, manifestUnits!, vfsRoots, reusableManifest, logger);
								// No .wio was produced yet; the -NoCompile run after UbaCli tells the service
								logger.LogInformation("Not notifying WhyIncludeService: the .wio files are produced by the actions yaml");
							}
							return 0;
						}
						if (recorder != null)
						{
							changedWio = recorder.ChangedWio;
							// The build is done: end the executor (eg. UBA's session) now rather than after the .wio files are read
							await recorder.ReleaseExecutorAsync();
						}
					}
					if (whyInclude)
					{
						bool manifestChanged = WriteWhyIncludeManifest(GetManifestTarget, targetDescriptors[0], buildConfiguration, makefile, manifestUnits!, vfsRoots, reusableManifest, logger);
						_loopTimes.Manifest = LoopTimings.Lap(ref phaseStart);
						_loopTimes.ManifestWritten = manifestChanged;
						// Without a build (-NoCompile, eg. after running the actions yaml with UbaCli) this run does not know which .wio changed, so the service compares them all
						await NotifyWhyIncludeServiceAsync(manifestLocation!, changedWio ?? manifestUnits!.ConvertAll(x => x.Wio), vfsRoots, manifestChanged, logger);
						_loopTimes.Notify = LoopTimings.Lap(ref phaseStart);
						_loopTimes.Log(logger);
					}
					if (manifestOnly)
					{
						return 0;
					}
					HashSet<FileItem> outputItems = [];
					if (descriptor.OnlyModuleNames.Count > 0)
					{
						foreach (string onlyModuleName in descriptor.OnlyModuleNames)
						{
							if (!makefile.ModuleNameToOutputItems.TryGetValue(onlyModuleName, out FileItem[]? outputItemsForModule))
							{
								throw new BuildException("Unable to find output items for module '{0}'", onlyModuleName);
							}
							outputItems.UnionWith(outputItemsForModule);
						}
					}
					else
					{
						// Use all the output items from the target
						outputItems.UnionWith(makefile.OutputItems);
					}
					tocContent = [.. outputItems.Where(x => x.Name.EndsWith(".wio", StringComparison.Ordinal)).Select(x => x.AbsolutePath)];
				}
				// First parse all .wio files and add main entry to lookup (that is the last entry in each file)
				logger.LogInformation("Parsing {WioFileCount} .wio files...", tocContent.Count);
				using TelemetrySpan parsingWio = UbtTracer.StartActiveSpan("ParsingWio");
				// Sort the toc to maintain determinism across runs
				tocContent.Sort(StringComparer.Ordinal);
				IWYUFile?[] parsedFiles = new IWYUFile?[tocContent.Count];
				bool readReasons = !String.IsNullOrEmpty(ExportMetadataPath);
				ConcurrentBag<string> missingWio = [];
				Parallel2.For(0, tocContent.Count, (index) =>
				{
					string wioFilePath = tocContent[index];
					try
					{
						IWYUFile wioFile = IWYUFile.FromWio(wioFilePath, readReasons, includeGraph, enteredUnits, null, enteringLanguages, wioLanguages?.GetValueOrDefault(wioFilePath) ?? CompileLanguages.None);
						if (wioFile.Files.Count == 0)
						{
							logger.LogError("No files found in {WioFilePath}", wioFilePath);
							Interlocked.Exchange(ref readSuccess, 0);
							return;
						}
						wioFile.Name = wioFilePath;
						parsedFiles[index] = wioFile;
					}
					catch (Exception) when (IgnoreErrors && !File.Exists(wioFilePath))
					{
						missingWio.Add(wioFilePath);
					}
					catch (Exception e)
					{
						logger.LogError(e, "Failed to parse {WioFilePath}: {Message} - File will be deleted", wioFilePath, e.Message);
						Interlocked.Exchange(ref readSuccess, 0);
						return;
					}
				});
				// A unit that failed to compile has no .wio, or the one of the last run it compiled in (see RecordingExecutor.IsIgnoredFailure)
				foreach (string wioFilePath in missingWio.Order(StringComparer.Ordinal))
				{
					logger.LogWarning("Missing {WioFilePath}: its unit failed to compile and -IgnoreErrors goes on without it", wioFilePath);
				}
				// Single-threaded for determinism
				List<IWYUInfo> mainInfos = new(parsedFiles.Length);
				foreach (IWYUFile? parsedFile in parsedFiles)
				{
					if (parsedFile == null)
					{
						continue;
					}
					IWYUInfo mainInfo = parsedFile.Files.Last();
					mainInfo.Source = parsedFile;
					if (infos.TryAdd(mainInfo.File, mainInfo))
					{
						mainInfos.Add(mainInfo);
					}
					else
					{
						// Any record marking the file monolithic marks the kept entry
						infos[mainInfo.File].MonolithicHeader |= mainInfo.MonolithicHeader;
						logger.LogWarning("Found {IWYUFilePath} multiple times, keeping first entry", mainInfo.File);
					}
				}
				parsingWio.End();
				List<(IWYUInfo mainInfo, List<IWYUInfo> generatedHeaders)> generatedHeadersToFixup = [];
				// Now traverse main infos and find additional infos and fix them up
				logger.LogInformation($"Adding additional infos...");
				// Normalizing an info only writes to infos owned by the same .wio file, and no two .wio files share an info, so this pass is safe to run in parallel
				Parallel2.ForEach(mainInfos, (mainInfo) =>
				{
					foreach (IWYUInfo info in mainInfo.Source!.Files)
					{
						info.IsCpp = info.File.EndsWith(".cpp", StringComparison.Ordinal);
						info.Module = GetModule(info.File, pathToModule);
						foreach (IWYUIncludeEntry entry in info.IncludesSeenInFile)
						{
							if (entry.Printable[0] == '<')
							{
								entry.Printable = entry.Printable.Substring(1, entry.Printable.Length - 2);
								entry.System = true;
							}
						}
						if (info == mainInfo)
						{
							break;
						}
					}
				});
				foreach (IWYUInfo mainInfo in mainInfos)
				{
					IWYUFile iwyuFile = mainInfo.Source!;
					IWYUInfo? headerAsMain = null;
					IWYUInfo? headerInCpp = null;
					List<IWYUInfo>? generatedHeaders = null;
					List<IWYUInfo>? generatedSourceFiles = null;
					// Go through all infos in iwyu
					foreach (IWYUInfo info in iwyuFile.Files)
					{
						if (info == mainInfo)
						{
							break;
						}
						bool isCpp = info.IsCpp;
						if ((isCpp && info.File.EndsWith(".gen.cpp", StringComparison.Ordinal)) || info.File.EndsWith(".ipp", StringComparison.Ordinal))
						{
							info.Source = iwyuFile;
							generatedSourceFiles ??= [];
							generatedSourceFiles.Add(info);
							continue;
						}
						bool isHeader = !isCpp && info.File.EndsWith(".h", StringComparison.Ordinal);
						bool isGeneratedHeader = isHeader && (info.File.EndsWith(".generated.h", StringComparison.Ordinal) || info.File.EndsWith(".gen.h", StringComparison.Ordinal));
						// Set Source on regular headers so they pass the Source != null check in IsValidForUpdate and get processed by UpdateFile
						if (isHeader && !isGeneratedHeader)
						{
							info.Source = iwyuFile;
						}
						if (!infos.TryAdd(info.File, info))
						{
							// Any record marking the file monolithic marks the kept entry
							infos[info.File].MonolithicHeader |= info.MonolithicHeader;
							if (isHeader && !isGeneratedHeader)
							{
								headerInCpp = info;
								headerAsMain = infos[info.File];
								continue;
							}
							// TODO: Lots of .inl files here
						}
						if (isGeneratedHeader)
						{
							generatedHeaders ??= [];
							generatedHeaders.Add(info);
						}
					}
					// Fix up main file
					if (!mainInfo.IsCpp && generatedHeaders != null)
					{
						generatedHeadersToFixup.Add((mainInfo!, generatedHeaders!));
					}
					// We want to resolve reference to generated source already here to make sure transitive includes end up correctly .. so we will swap Includes and IncludesSeenInFile
					if (generatedSourceFiles != null)
					{
						foreach (IWYUInfo generatedFile in generatedSourceFiles)
						{
							generatedCppInfos.Add((generatedFile, generatedFile.Includes));
							// Copy instead of aliasing IncludesSeenInFile as later phases mutate it, which would be unsafe
							generatedFile.Includes = [.. generatedFile.IncludesSeenInFile];
						}
						if (mainInfo.IsCpp)
						{
							List<IWYUIncludeEntry> generatedIncludes = [];
							foreach (IWYUIncludeEntry include in mainInfo.IncludesSeenInFile)
							{
								foreach (IWYUInfo generatedFile in generatedSourceFiles)
								{
									if (include.Full == generatedFile.File)
									{
										include.Resolved = generatedFile;
										generatedIncludes.Add(include);
										break;
									}
								}
							}
							foreach (IWYUIncludeEntry generatedInclude in generatedIncludes)
							{
								bool included = false;
								foreach (IWYUIncludeEntry include in mainInfo.Includes)
								{
									if (include.Full == generatedInclude.Full)
									{
										include.Resolved = generatedInclude.Resolved;
										included = true;
										break;
									}
								}
								if (!included)
								{
									mainInfo.Includes.Add(generatedInclude);
								}
							}
						}
					}
					// This is annoying
					if (mainInfo.IsCpp && headerInCpp != null && headerInCpp.Includes.Count != headerAsMain!.Includes.Count)
					{
						HashSet<IWYUIncludeEntry> exists = new(mainInfo.Includes, new IWYUIncludeEntryFullPathComparer());
						exists.UnionWith(headerAsMain.Includes);
						// TODO: Note that h and cpp might have different printable include paths since h and cpp are often not in same folder
						mainInfo.Includes.AddRange(headerInCpp.Includes.Where(i => !exists.Contains(i)));
					}
				}
				// Generated headers will never be modified and will keep the includes seen in file
				Parallel2.ForEach(generatedHeadersToFixup, (entry) =>
				{
					IWYUInfo mainInfo = entry.mainInfo;
					List<IWYUInfo> generatedHeaders = entry.generatedHeaders;
					HashSet<IWYUIncludeEntry> exists = new(mainInfo.Includes, new IWYUIncludeEntryFullPathComparer());
					foreach (IWYUInfo generatedHeader in generatedHeaders)
					{
						exists.UnionWith(generatedHeader.IncludesSeenInFile);
					}
					foreach (IWYUInfo generatedHeader in generatedHeaders)
					{
						foreach (IWYUIncludeEntry i in generatedHeader.Includes)
						{
							// Add to exists as we go, otherwise two generated headers wanting the same include both add it
							if (exists.Add(i))
							{
								mainInfo.Includes.Add(i);
							}
						}
						// Copy rather than alias, for the same reason as the generated source files above
						generatedHeader.Includes = [.. generatedHeader.IncludesSeenInFile];
					}
				});
				// Something went wrong parsing .wio files
				if (readSuccess == 0)
				{
					return -1;
				}
				if (WriteToc)
				{
					logger.LogInformation($"Writing TOC that references all .wio files ");
					DirectoryReference tocDir = DirectoryReference.Combine(Unreal.EngineDirectory, "Intermediate", "IWYU");
					DirectoryReference.CreateDirectory(tocDir);
					string tocName = targetName + ".txt";
					FileReference tocReference = FileReference.Combine(tocDir, tocName);
					await FileReference.WriteAllLinesAsync(tocReference, tocContent);
				}
			}
			KeyValuePair<string, IWYUIncludeEntry?> GetInfo(string include, string path)
			{
				string fullPath = DirectoryReference.Combine(Unreal.EngineDirectory, path).FullName.Replace('\\', '/');
				return new(include, infos.TryGetValue(fullPath, out IWYUInfo? result) ? new IWYUIncludeEntry { Printable = include, Full = fullPath, Resolved = result } : null);
			}
			// Always keep
			Dictionary<string, IWYUIncludeEntry?> specialIncludes = new([
					GetInfo("UObject/ObjectMacros.h", "Source/Runtime/CoreUObject/Public/UObject/ObjectMacros.h"),
					GetInfo("UObject/ScriptMacros.h", "Source/Runtime/CoreUObject/Public/UObject/ScriptMacros.h"),
					GetInfo("VerseInteropUtils.h", "Source/Runtime/Solaris/VerseNative/Public/VerseInteropTypes.h"),
					GetInfo("Containers/ContainersFwd.h", "Source/Runtime/Core/Public/Containers/ContainersFwd.h"),
					GetInfo("Containers/EnumAsByteFwd.h", "Source/Runtime/Core/Public/Containers/EnumAsByteFwd.h"),
					GetInfo("Misc/OptionalFwd.h", "Source/Runtime/Core/Public/Misc/OptionalFwd.h"),
					GetInfo("Templates/SharedPointerFwd.h", "Source/Runtime/Core/Public/Templates/SharedPointerFwd.h"),
					GetInfo("Misc/ExpressionParserTypesFwd.h", "Source/Runtime/Core/Public/Misc/ExpressionParserTypesFwd.h"),
					GetInfo("Misc/NotNull.h", "Source/Runtime/Core/Public/Misc/NotNull.h"),
					GetInfo("UObject/StrongObjectPtrTemplatesFwd.h", "Source/Runtime/Core/Public/UObject/StrongObjectPtrTemplatesFwd.h"),
					GetInfo("Delegates/Delegate.h", "Source/Runtime/Core/Public/Delegates/Delegate.h"),
					GetInfo("Templates/PimplPtr.h", "Source/Runtime/Core/Public/Templates/PimplPtr.h"),
				]
			);
			Dictionary<string, IWYUIncludeEntry?> forwardingHeaders = new()
			{
				{ "TMap", specialIncludes["Containers/ContainersFwd.h"] },
				{ "TSet", specialIncludes["Containers/ContainersFwd.h"] },
				{ "TArray", specialIncludes["Containers/ContainersFwd.h"] },
				{ "TArrayView", specialIncludes["Containers/ContainersFwd.h"] },
				{ "TEnumAsByte", specialIncludes["Containers/EnumAsByteFwd.h"] },
				{ "TOptional", specialIncludes["Misc/OptionalFwd.h"] },
				{ "TSharedPtr", specialIncludes["Templates/SharedPointerFwd.h"] },
				{ "TSharedRef", specialIncludes["Templates/SharedPointerFwd.h"] },
				{ "TWeakPtr", specialIncludes["Templates/SharedPointerFwd.h"] },
				{ "TSharedFromThis", specialIncludes["Templates/SharedPointerFwd.h"] },
				{ "TCompiledToken", specialIncludes["Misc/ExpressionParserTypesFwd.h"] },
				{ "TExpressionToken", specialIncludes["Misc/ExpressionParserTypesFwd.h"] },
				{ "TStrongObjectPtr", specialIncludes["UObject/StrongObjectPtrTemplatesFwd.h"] },
				{ "TNotNull", specialIncludes["Misc/NotNull.h"] },
				{ "TMulticastDelegateRegistration", specialIncludes["Delegates/Delegate.h"] },
				// Has a defaulted template parameter, so a hand-written declaration collides with the real one
				{ "TPimplPtr", specialIncludes["Templates/PimplPtr.h"] },
			};
			logger.LogInformation("Found {IWYUEntryCount} IWYU entries...", infos.Count);
			logger.LogInformation($"Resolving Includes...");
			using TelemetrySpan resolvingIncludes = UbtTracer.StartActiveSpan("ResolvingIncludes");
			ConcurrentDictionary<IWYUInfo, IWYUInfo> includedInsideDecl = new();
			Dictionary<string, IWYUInfo> skippedHeaders = [];
			Parallel2.ForEach(infos.Values, info =>
			{
				// If KeepAsIs we transfer all "seen includes" into the include list
				if (info.Module != null && info.Module.Rules.IWYUSupport == IWYUSupport.KeepAsIs)
				{
					foreach (IWYUIncludeEntry entry in info.IncludesSeenInFile)
					{
						// Special hack, we don't want CoreMinimal to be the reason we remove includes transitively
						if (!entry.Printable.Contains("CoreMinimal.h", StringComparison.Ordinal))
						{
							info.Includes.Add(entry);
						}
					}
				}
				if (!info.IsCpp)
				{
					ReplaceForwardDeclarationsWithForwardingHeaders(info, forwardingHeaders);
				}
				// We don't want to mess around with third party includes.. since we can't see the hierarchy we just assumes that they are optimally included
				info.Includes.RemoveAll(entry =>
				{
					if (!entry.Full.Contains("/ThirdParty/", StringComparison.Ordinal) && !IsToolchainInclude(entry, systemPaths))
					{
						return false;
					}
					if (!info.IncludesSeenInFile.Exists(seen => seen.Full == entry.Full))
					{
						(info.UnspelledExternalIncludes ??= []).Add(entry);
					}
					return true;
				});
				foreach (IWYUIncludeEntry entry in info.IncludesSeenInFile)
				{
					if (entry.Full.Contains("/ThirdParty/", StringComparison.Ordinal) || IsToolchainInclude(entry, systemPaths))
					{
						info.Includes.Add(entry);
						(info.KeptAsWritten ??= []).Add(entry.Full);
					}
					if (entry.InsideDecl && infos.TryGetValue(entry.Full, out entry.Resolved))
					{
						// Several files can include the same header inside a declaration
						includedInsideDecl.AddOrUpdate(entry.Resolved, info, (_, existing) => String.CompareOrdinal(info.File, existing.File) < 0 ? info : existing);
						info.Includes.Add(entry);
					}
					// We don't want to remove these because they enable includes of windows headers
					if (entry.Printable.StartsWith("Windows/AllowWindows", StringComparison.Ordinal) ||
						entry.Printable.StartsWith("Windows/HideWindows", StringComparison.Ordinal) ||
						entry.Printable.StartsWith("Windows/WindowsHWrapper.h", StringComparison.Ordinal))
					{
						info.Includes.Add(entry);
						(info.KeptAsWritten ??= []).Add(entry.Full);
					}
				}
				foreach (IWYUIncludeEntry include in info.Includes)
				{
					if (include.Resolved == null && !infos.TryGetValue(include.Full, out include.Resolved) &&
						!include.Full.Contains(".gen.cpp", StringComparison.Ordinal) &&
						!include.Full.Contains("/ThirdParty/", StringComparison.Ordinal) &&
						!include.Full.Contains("/AutoSDK/", StringComparison.Ordinal) &&
						!include.Full.Contains("/VNI/", StringComparison.Ordinal))
					{
						lock (skippedHeaders)
						{
							if (!skippedHeaders.TryGetValue(include.Full, out include.Resolved))
							{
								skippedHeaders.Add(include.Full, include.Resolved = new() { File = include.Full });
							}
						}
					}
				}
			});
			// Resolving includes inside generated files
			Parallel2.ForEach(generatedCppInfos, entry =>
			{
				foreach (IWYUIncludeEntry include in entry.Item1.Includes)
				{
					infos.TryGetValue(include.Full, out include.Resolved);
				}
			});
			resolvingIncludes.End();
			using TelemetrySpan parsingSkipped = UbtTracer.StartActiveSpan("ParsingSkippedHeaders");
			int infosCount = infos.Count;
			logger.LogInformation($"Parsing included headers not supporting being compiled...");
			ParseSkippedHeaders(skippedHeaders, infos, pathToModule, nameToModule, platformHeaderName);
			logger.LogInformation("Added {IWYUEntryCount} more read-only IWYU entries...", infos.Count - infosCount);
			foreach ((IWYUInfo info, IWYUInfo from) in includedInsideDecl.OrderBy(kvp => kvp.Key.File, StringComparer.Ordinal))
			{
				if (info.IncludesSeenInFile.Count != 0)
				{
					logger.LogWarning("{IWYUFilePath} - Included inside declaration in {FromIWYUFilePath} but has includes itself.", info.File, from.File);
				}
			}
			parsingSkipped.End();
			Dictionary<string, List<IWYUIncludeEntry>> unrecordedIncludes = ResolveUnrecordedIncludes(includeGraph, enteredUnits, infos);
			IWYUIncludeEntry? windowsEntry = GetInfo("Windows/WindowsHWrapper.h", "Source/Runtime/Core/Public/Windows/WindowsHWrapper.h").Value;
			HashSet<string> windowsSdkInternals = windowsEntry != null ? GetEnteredOnlyInside("windows.h", includeGraph, enteredUnits, systemPaths) : [];
			includeGraph.Clear();
			enteredUnits.Clear();
			foreach ((string file, StrongBox<int> languages) in enteringLanguages)
			{
				if (infos.TryGetValue(file, out IWYUInfo? enteredInfo))
				{
					enteredInfo.EnteringLanguages = (CompileLanguages)languages.Value;
				}
			}
			enteringLanguages.Clear();
			// Must finish for every file first; the seen walk reads this state on each file it crosses
			Parallel2.ForEach(infos.Values, info =>
			{
				// Resolve every seen include; a file without a record continues the walk through the include graphs
				foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
				{
					if (seen.Resolved == null && !infos.TryGetValue(seen.Full, out seen.Resolved))
					{
						seen.UnrecordedIncludes = unrecordedIncludes.GetValueOrDefault(seen.Full);
					}
				}
				foreach (IWYUIncludeEntry include in info.Includes)
				{
					if (include.Resolved == null)
					{
						include.UnrecordedIncludes = unrecordedIncludes.GetValueOrDefault(include.Full);
					}
				}
				// An unspelled external need the file may add delivers what the graphs show it including, as a need without a record does
				foreach (IWYUIncludeEntry external in info.UnspelledExternalIncludes ?? [])
				{
					if (external.Resolved == null && !infos.ContainsKey(external.Full))
					{
						external.UnrecordedIncludes = unrecordedIncludes.GetValueOrDefault(external.Full);
						external.WrittenThrough = windowsSdkInternals.Contains(external.Full) ? windowsEntry : null;
					}
				}
				if (IsValidForUpdate(info, null, true))
				{
					info.GeneratedContentOutcome = GetGeneratedContentOutcome(File.ReadAllLines(info.File));
				}
				info.Projected = IsProjected(info) && IsValidForUpdate(info, validPaths, true);
				info.RewrittenThisPass = info.Projected;
			});
			// Once per monolithic header that would otherwise be rewritten, in path order
			foreach (string monolithicHeader in infos.Values.Where(info => info.MonolithicHeader && IsValidForUpdate(info, validPaths, true)).Select(info => info.File).Order(StringComparer.Ordinal))
			{
				logger.LogInformation("{IWYUFilePath} - Not rewritten: its .wio marks it a monolithic header (FILES flag MonolithicHeader, project option monolithicHeaderMacros); the files including it are rewritten instead", monolithicHeader);
			}
			logger.LogInformation($"Generating transitive include lists and forward declaration lists...");
			using (TelemetrySpan generateTransitive = UbtTracer.StartActiveSpan("GenerateTransitiveIncludeLists"))
			{
				Parallel2.ForEach(infos.Values, info =>
				{
					info.TransitiveIncludes.EnsureCapacity(300);
					CalculateTransitive(info, info, info.TransitiveIncludes, null, false, false);
				});
			}
			logger.LogInformation($"Promoting missing includes...");
			using (TelemetrySpan promoteMissing = UbtTracer.StartActiveSpan("PromoteMissingIncludes"))
			{
				Parallel2.ForEach(infos.Values, info =>
				{
					foreach (IWYUMissingInclude missingInclude in info.MissingIncludes)
					{
						if (!info.TransitiveIncludes.Contains(missingInclude.Full) && infos.TryGetValue(missingInclude.Full, out IWYUInfo? value) && GetModuleIncludeSpelling(value) is string printable)
						{
							info.Includes.Add(new() { Full = missingInclude.Full, Printable = printable, System = false, Resolved = value, });
						}
					}
				});
			}
			// If we have built .gen.cpp it means that it is not inlined in another cpp file
			logger.LogInformation($"Transferring needed includes from .gen.cpp to owning file...");
			// Calculate transitive includes for .gen.cpp/ipp files because they are not in Infos.Values list
			Parallel2.ForEach(generatedCppInfos, entry =>
			{
				IWYUInfo generatedCpp = entry.Item1;
				generatedCpp.TransitiveIncludes.EnsureCapacity(10);
				CalculateTransitive(generatedCpp, generatedCpp, generatedCpp.TransitiveIncludes, null, false, false);
			});
			// Single threaded for determinism: every generated source file inlined into the same cpp resolves to that one cpp
			foreach ((IWYUInfo generatedCpp, List<IWYUIncludeEntry> neededIncludes) in generatedCppInfos)
			{
				IWYUInfo? includerInfo = null;
				// If there is only one file in .wio it means that .gen.cpp was compiled separately
				if (generatedCpp.Source!.Files.Count == 1)
				{
					int nameStart = generatedCpp.File.LastIndexOf('/');
					string headerName = String.Concat(generatedCpp.File.AsSpan(nameStart + 1, generatedCpp.File.Length - nameStart - ".gen.cpp".Length), "h");
					foreach (IWYUIncludeEntry include in generatedCpp.Includes)
					{
						if (headerName == include.Full[(include.Full.LastIndexOf('/') + 1)..])
						{
							infos.TryGetValue(include.Full, out includerInfo);
							break;
						}
					}
				}
				else // this .gen.cpp is inlined in a cpp..
				{
					includerInfo = generatedCpp.Source.Files.FirstOrDefault(i => i.File.Contains(".cpp", StringComparison.Ordinal) && !i.File.Contains(".gen", StringComparison.Ordinal));
				}
				if (includerInfo == null)
				{
					continue;
				}
				bool inlined = generatedCpp.Source.Files.Count != 1;
				// Walked on first need, which comes before any include of this pass is added or resolved, and the walk never enters the owner
				HashSet<string>? generatedReach = null;
				IWYUInfo owner = includerInfo;
				bool GeneratedReaches(string full) => (generatedReach ??= GeneratedSourceReach(generatedCpp, owner, unrecordedIncludes)).Contains(full);
				foreach (IWYUIncludeEntry include in neededIncludes)
				{
					bool isExcluded = include.Full.Contains("/ThirdParty/", StringComparison.Ordinal) || IsToolchainInclude(include, systemPaths);
					if (inlined && !isExcluded && !generatedCpp.TransitiveIncludes.Contains(include.Full) && !GeneratedReaches(include.Full))
					{
						includerInfo.GeneratedSourceNeeds ??= new(StringComparer.Ordinal);
						includerInfo.GeneratedSourceNeeds.TryAdd(include.Full, generatedCpp.File);
					}
					// Only an include neither the owning file nor the generated source's own other includes supply has to be added
					if (includerInfo.TransitiveIncludes.Contains(include.Full) || GeneratedReaches(include.Full))
					{
						continue;
					}
					if (!isExcluded)
					{
						include.Resolved ??= infos.GetValueOrDefault(include.Full);
						includerInfo.Includes.Add(WithSpellingSeenInFile(include, includerInfo));
					}
				}
			}
			// Built only once the include lists are final, since promoted and transferred includes are written too
			Parallel2.ForEach(infos.Values, info =>
			{
				info.RecommendedIncludePaths.EnsureCapacity(info.Includes.Count);
				info.RecommendedIncludePaths.UnionWith(info.Includes.Select(recommended => recommended.Full));
			});
			// Costly, so only built where UpdateFile reads it
			Parallel2.ForEach(infos.Values, info =>
			{
				if (!info.Projected)
				{
					return;
				}
				info.SeenMatchingHeader = FindSeenMatchingHeader(info);
				MarkSeenClosuresRead(info, !RemoveRedundantIncludes);
			});
			using (TelemetrySpan generateSeenTransitive = UbtTracer.StartActiveSpan("GenerateSeenTransitiveIncludeLists"))
			{
				Parallel2.ForEach(infos.Values, info =>
				{
					if (info.NeedsSeenClosure)
					{
						CalculateTransitive(info, info, info.SeenTransitiveIncludes, info.SeenTransitiveForwardDeclarations, true, true);
					}
					if (info.Projected)
					{
						CalculateUnrecordedSeenClosures(info, !RemoveRedundantIncludes);
					}
				});
				Parallel2.ForEach(infos.Values, info =>
				{
					if (info.Projected)
					{
						DropCoveringBeforesDelivered(info);
					}
				});
			}
			if (!String.IsNullOrEmpty(PrintInfo))
			{
				PrintInfo = PrintInfo.Replace('\\', '/');
				bool found = false;
				// Sort for determinism
				foreach (IWYUInfo info in infos.Values.OrderBy(info => info.File, StringComparer.Ordinal))
				{
					if (info.File.Contains(PrintInfo, StringComparison.OrdinalIgnoreCase))
					{
						logger.LogInformation("--- {IWYUFilePath} ---", info.File);
						logger.LogInformation($"  Transitive includes");
						foreach (string transitiveInclude in info.TransitiveIncludes.Order(StringComparer.Ordinal))
						{
							logger.LogInformation("    {TransitiveInclude}", transitiveInclude);
						}
						found = true;
					}
				}
				if (found)
				{
					return 0;
				}
				logger.LogError("PrintInfo file not found ({PrintInfoPath})", PrintInfo);
				return 1;
			}
			if (!String.IsNullOrEmpty(ExportMetadataPath))
			{
				using TelemetrySpan exportEvent = UbtTracer.StartActiveSpan("ExportMetadata");
				ExportMetadata(ExportMetadataPath, infos, nameToModule, systemPaths, targetDescriptors[0], HeaderDeprecationTag);
				logger.LogInformation("Exported IWYU metadata to {Path}", Path.GetFullPath(ExportMetadataPath));
				// If only exporting metadata (no -Write or -Compare), skip the update/compare step
				if (!Write && !Compare)
				{
					return 0;
				}
			}
			if (Compare)
			{
				using TelemetrySpan compareFiles = UbtTracer.StartActiveSpan("CompareFiles");
				return CompareFiles(infos, validPaths, pathToModule, nameToModule, platformHeaderName, logger);
			}
			// Files no record of this pass can be used for are never rewritten and still rely on the includes their text enters
			List<string> unrecordedSources = manifestTarget is not UEBuildTarget moduleTarget ? []
				: [.. nameToModule.Values.SelectMany(module => GetWhyIncludeUnrecordedSources(module, moduleTarget, [], logger))];
			List<OpaqueDependent> opaqueDependents = FindOpaqueDependents(infos, unrecordedSources, pathToModule, nameToModule, platformHeaderName);
			if (opaqueDependents.Count != 0)
			{
				logger.LogWarning("{Count} files have no usable record (IWYUSupport.None or preprocessed away), so the planned include removals along their include closures are kept: {Files}", opaqueDependents.Count, String.Join(", ", opaqueDependents.Select(opaque => opaque.File).Take(20)));
			}
			using TelemetrySpan updateFiles = UbtTracer.StartActiveSpan("UpdateFiles");
			return UpdateFiles(infos, platformHeaderName, opaqueDependents, logger);
		}

		static UEBuildModule? GetModule(string file, Dictionary<string, UEBuildModule> pathToModule)
		{
			string filePath = file;
			while (true)
			{
				int lastIndexOfSlash = filePath.LastIndexOf('/');
				if (lastIndexOfSlash == -1)
				{
					break;
				}
				filePath = filePath.Substring(0, lastIndexOfSlash);
				if (pathToModule.TryGetValue(filePath, out UEBuildModule? module))
				{
					return module;
				}
			}
			return null;
		}

		static string? GetFullName(string include, string from, UEBuildModule? module, Dictionary<string, UEBuildModule> nameToModule, HashSet<UEBuildModule>? visited = null)
		{
			if (module == null)
			{
				return null;
			}
			foreach (DirectoryReference? dir in module.PublicIncludePaths.Union(module.PrivateIncludePaths).Union(module.PublicSystemIncludePaths))
			{
				FileReference fileReference = FileReference.Combine(dir, include);
				FileItem fileItem = FileItem.GetItemByFileReference(fileReference);
				if (fileItem.Exists)
				{
					return fileItem.Location.FullName.Replace('\\', '/');
				}
			}
			bool nested = visited != null;
			if (!nested)
			{
				FileReference fileReference = FileReference.Combine(new FileReference(from).Directory, include);
				FileItem fileItem = FileItem.GetItemByFileReference(fileReference);
				if (fileItem.Exists)
				{
					return fileItem.Location.FullName.Replace('\\', '/');
				}
			}
			foreach (string? publicModule in module.Rules.PublicDependencyModuleNames.Union(module.Rules.PublicIncludePathModuleNames).Union(module.Rules.PrivateIncludePathModuleNames).Union(module.Rules.PrivateDependencyModuleNames))
			{
				if (nameToModule.TryGetValue(publicModule, out UEBuildModule? dependencyModule))
				{
					if (visited == null)
					{
						visited = [module, dependencyModule];
					}
					else if (!visited.Add(dependencyModule))
					{
						continue;
					}
					string? str = GetFullName(include, from, dependencyModule, nameToModule, visited);
					if (str != null)
					{
						return str;
					}
				}
			}
			return null;
		}

		// The C standard library headers, from https://en.cppreference.com/c/header
		private static readonly HashSet<string> s_cStandardLibraryHeaders = new(StringComparer.OrdinalIgnoreCase)
		{
			"assert.h", "complex.h", "ctype.h", "errno.h", "fenv.h", "float.h", "inttypes.h", "iso646.h",
			"limits.h", "locale.h", "math.h", "setjmp.h", "signal.h", "stdalign.h", "stdarg.h", "stdatomic.h",
			"stdbit.h", "stdbool.h", "stdckdint.h", "stddef.h", "stdint.h", "stdio.h", "stdlib.h", "stdmchar.h",
			"stdnoreturn.h", "string.h", "tgmath.h", "threads.h", "time.h", "uchar.h", "wchar.h", "wctype.h",
		};

		// True if an include belongs to the toolchain rather than to the code being analysed, and so should be left exactly as the file already has it rather than being suggested or removed
		private static bool IsToolchainInclude(IWYUIncludeEntry entry, List<string> systemPaths)
		{
			// Judged on the include as it would be written
			if (!entry.System || s_cStandardLibraryHeaders.Contains(Path.GetFileName(entry.Full)))
			{
				return false;
			}
			return systemPaths.Any(systemPath => entry.InPath(systemPath));
		}

		// Expands an include written with the COMPILED_PLATFORM_HEADER macro family into the paths it can name
		internal static string[] GetCompiledPlatformHeaderCandidates(ReadOnlySpan<char> includeSpan, string platformHeaderName)
		{
			const string MacroName = "COMPILED_PLATFORM_HEADER";
			int macroIndex = includeSpan.IndexOf(MacroName);
			if (macroIndex == -1)
			{
				return [];
			}
			ReadOnlySpan<char> macroSpan = includeSpan.Slice(macroIndex + MacroName.Length);
			int open = macroSpan.IndexOf('(');
			int close = macroSpan.IndexOf(')');
			if (open == -1 || close < open)
			{
				return [];
			}
			ReadOnlySpan<char> variant = macroSpan.Slice(0, open).Trim();
			ReadOnlySpan<char> arguments = macroSpan.Slice(open + 1, close - open - 1);
			// COMPILED_PLATFORM_HEADER(Suffix) -> "Platform/PlatformSuffix" or "PlatformSuffix"
			if (variant.IsEmpty)
			{
				ReadOnlySpan<char> suffix = arguments.Trim();
				return [$"{platformHeaderName}/{platformHeaderName}{suffix}", $"{platformHeaderName}{suffix}"];
			}
			// COMPILED_PLATFORM_HEADER_GENERATED(Suffix) -> "PlatformSuffix", never in a directory
			if (variant.SequenceEqual("_GENERATED"))
			{
				return [$"{platformHeaderName}{arguments.Trim()}"];
			}
			// COMPILED_PLATFORM_HEADER_WITH_PREFIX(Prefix, Suffix) -> "Prefix/Platform/PlatformSuffix" or "Prefix/PlatformSuffix"
			if (variant.SequenceEqual("_WITH_PREFIX"))
			{
				int comma = arguments.IndexOf(',');
				if (comma == -1)
				{
					return [];
				}
				ReadOnlySpan<char> prefix = arguments.Slice(0, comma).Trim();
				ReadOnlySpan<char> suffix = arguments.Slice(comma + 1).Trim();
				return [$"{prefix}/{platformHeaderName}/{platformHeaderName}{suffix}", $"{prefix}/{platformHeaderName}{suffix}"];
			}
			return [];
		}

		// What each file without an info includes in the include graphs, resolved to infos
		internal static Dictionary<string, List<IWYUIncludeEntry>> ResolveUnrecordedIncludes(IReadOnlyDictionary<string, ConcurrentDictionary<string, StrongBox<int>>> includeGraph, IReadOnlyDictionary<string, StrongBox<int>> enteredUnits, Dictionary<string, IWYUInfo> infos)
		{
			Dictionary<string, List<IWYUIncludeEntry>> unrecordedIncludes = new(StringComparer.Ordinal);
			List<IWYUIncludeEntry> textParsedIncludes = [];
			foreach ((string includer, ConcurrentDictionary<string, StrongBox<int>> includedFiles) in includeGraph)
			{
				if (infos.TryGetValue(includer, out IWYUInfo? info))
				{
					if (info.Source == null)
					{
						HashSet<string> seenFiles = info.IncludesSeenInFile.Select(seen => seen.Full).ToHashSet(StringComparer.Ordinal);
						int includerUnits = enteredUnits.GetValueOrDefault(includer)?.Value ?? 0;
						foreach (string included in includedFiles.Keys.Order(StringComparer.Ordinal))
						{
							// An include the text writes under an unsettled condition is seen only when every unit entering the file states its edge, since then the condition held throughout the build
							if ((info.ConditionalTextIncludes?.Contains(included) != true || (includerUnits > 0 && includedFiles[included].Value == includerUnits)) && seenFiles.Add(included))
							{
								IWYUIncludeEntry seen = new() { Full = included, Printable = included, Resolved = infos.GetValueOrDefault(included) };
								info.IncludesSeenInFile.Add(seen);
								textParsedIncludes.Add(seen);
							}
						}
					}
					continue;
				}
				List<IWYUIncludeEntry> includes = new(includedFiles.Count);
				foreach (string included in includedFiles.Keys.Order(StringComparer.Ordinal))
				{
					includes.Add(new IWYUIncludeEntry { Full = included, Printable = included, Resolved = infos.GetValueOrDefault(included) });
				}
				unrecordedIncludes.Add(includer, includes);
			}
			foreach (IWYUIncludeEntry include in unrecordedIncludes.Values.SelectMany(includes => includes).Concat(textParsedIncludes))
			{
				if (include.Resolved == null)
				{
					include.UnrecordedIncludes = unrecordedIncludes.GetValueOrDefault(include.Full);
				}
			}
			return unrecordedIncludes;
		}

		// The files a toolchain header named umbrellaName enters through edges every unit entering the includer states, below it in its own toolchain directory
		internal static HashSet<string> GetEnteredOnlyInside(string umbrellaName, IReadOnlyDictionary<string, ConcurrentDictionary<string, StrongBox<int>>> includeGraph, IReadOnlyDictionary<string, StrongBox<int>> enteredUnits, List<string> systemPaths)
		{
			HashSet<string> internals = new(StringComparer.Ordinal);
			foreach (string umbrella in includeGraph.Keys)
			{
				if (!Path.GetFileName(umbrella).Equals(umbrellaName, StringComparison.OrdinalIgnoreCase)
					|| systemPaths.Find(systemPath => umbrella.StartsWith(systemPath, StringComparison.OrdinalIgnoreCase)) is not string root)
				{
					continue;
				}
				Stack<string> pending = new([umbrella]);
				while (pending.TryPop(out string? includer))
				{
					if (!includeGraph.TryGetValue(includer, out ConcurrentDictionary<string, StrongBox<int>>? includedFiles))
					{
						continue;
					}
					int includerUnits = enteredUnits.GetValueOrDefault(includer)?.Value ?? 0;
					foreach ((string included, StrongBox<int> units) in includedFiles)
					{
						if (includerUnits > 0 && units.Value == includerUnits && included != umbrella && included.StartsWith(root, StringComparison.OrdinalIgnoreCase) && internals.Add(included))
						{
							pending.Push(included);
						}
					}
				}
			}
			return internals;
		}

		struct SkippedHeaderBlock
		{
			public bool? Taken;
			public bool Inherited;
			public bool AnyTaken;
			public bool AnyUnsettled;
		}

		// The directive on a line, without the '#', or empty if the line holds none
		static ReadOnlySpan<char> GetDirective(string line)
		{
			ReadOnlySpan<char> lineSpan = line.AsSpan().TrimStart();
			return lineSpan.Length == 0 || lineSpan[0] != '#' ? [] : lineSpan.Slice(1).TrimStart();
		}

		static void ParseSkippedHeaders(Dictionary<string, IWYUInfo> skippedHeaders, Dictionary<string, IWYUInfo> infos, Dictionary<string, UEBuildModule> pathToModule, Dictionary<string, UEBuildModule> nameToModule, string platformHeaderName)
		{
			foreach (KeyValuePair<string, IWYUInfo> kvp in skippedHeaders)
			{
				infos.Add(kvp.Key, kvp.Value);
			}
			while (true)
			{
				Dictionary<string, IWYUInfo> newSkippedHeaders = [];
				Parallel2.ForEach(skippedHeaders.Values, info =>
				{
					info.Module = GetModule(info.File, pathToModule);
					// One entry per open conditional block: the branch the text settles as taken (true), not taken (false), or neither (null)
					List<SkippedHeaderBlock> blocks = [];
					bool guardChecked = false;
					string[] lines = File.ReadAllLines(info.File);
					for (int lineIndex = 0; lineIndex < lines.Length; lineIndex++)
					{
						ReadOnlySpan<char> lineSpan = GetDirective(lines[lineIndex]);
						if (lineSpan.IsEmpty)
						{
							continue;
						}
						bool insideFalse = blocks.Exists(block => block.Taken == false);
						if (lineSpan.StartsWith("if"))
						{
							ReadOnlySpan<char> condition = lineSpan.StartsWith("if ") ? lineSpan.Slice(3).Trim()
								: lineSpan.StartsWith("ifdef ") ? lineSpan.Slice(6).Trim()
								: [];
							bool? taken = null;
							if (insideFalse || condition.SequenceEqual("0") || condition.StartsWith("UE_ENABLE_INCLUDE_ORDER_DEPRECATED_IN_"))
							{
								taken = false;
							}
							else if (!guardChecked && blocks.Count == 0 && lineSpan.StartsWith("ifndef "))
							{
								// The include guard: the file's first conditional tests a macro the next directive defines
								ReadOnlySpan<char> guard = lineSpan.Slice(7).Trim();
								for (int nextIndex = lineIndex + 1; nextIndex < lines.Length; nextIndex++)
								{
									ReadOnlySpan<char> next = GetDirective(lines[nextIndex]);
									if (!next.IsEmpty)
									{
										taken = next.StartsWith("define ") && next.Slice(7).Trim().SequenceEqual(guard) ? true : null;
										break;
									}
								}
							}
							guardChecked = true;
							blocks.Add(new SkippedHeaderBlock { Taken = taken, Inherited = insideFalse, AnyTaken = taken == true, AnyUnsettled = taken == null });
						}
						else if ((lineSpan.StartsWith("elif") || lineSpan.StartsWith("else")) && blocks.Count != 0)
						{
							SkippedHeaderBlock block = blocks[^1];
							if (!block.Inherited)
							{
								// An #elif condition is never settled; an #else is settled only when every earlier branch is
								block.Taken = block.AnyTaken ? false : lineSpan.StartsWith("else") && !block.AnyUnsettled ? true : null;
								block.AnyTaken |= block.Taken == true;
								block.AnyUnsettled |= block.Taken == null;
								blocks[^1] = block;
							}
						}
						else if (lineSpan.StartsWith("endif"))
						{
							if (blocks.Count != 0)
							{
								blocks.RemoveAt(blocks.Count - 1);
							}
						}
						else if (lineSpan.StartsWith("include"))
						{
							if (insideFalse)
							{
								continue;
							}
							bool conditional = blocks.Exists(block => block.Taken == null);
							ReadOnlySpan<char> includeSpan = lineSpan.Slice("include".Length).TrimStart();
							char leadingIncludeChar = includeSpan[0];
							bool isSystemInclude = leadingIncludeChar == '<';
							string[] candidates;
							if (leadingIncludeChar == '"' || isSystemInclude)
							{
								ReadOnlySpan<char> start = includeSpan.Slice(1);
								int endIndex = start.IndexOf(isSystemInclude ? '>' : '"');
								ReadOnlySpan<char> fileSpan = start.Slice(0, endIndex);
								candidates = [fileSpan.ToString()];
							}
							else
							{
								// Platform headers are included through a macro, and dropping those includes here truncates the include graph of every file above them
								candidates = GetCompiledPlatformHeaderCandidates(includeSpan, platformHeaderName);
							}
							foreach (string include in candidates)
							{
								string? file = GetFullName(include, info.File, info.Module, nameToModule);
								if (file == null)
								{
									continue;
								}
								IWYUInfo? includeInfo;
								lock (infos)
								{
									if (!infos.TryGetValue(file, out includeInfo) && !skippedHeaders.TryGetValue(file, out includeInfo))
									{
										includeInfo = new() { File = file };
										newSkippedHeaders.Add(file, includeInfo);
										infos.Add(file, includeInfo);
									}
								}
								if (includeInfo != null)
								{
									IWYUIncludeEntry entry = new() { Full = file, Printable = include, System = isSystemInclude, Resolved = includeInfo };
									if (conditional)
									{
										(info.ConditionalTextIncludes ??= []).Add(file);
									}
									else
									{
										info.IncludesSeenInFile.Add(entry);
									}
									info.Includes.Add(entry);
								}
								break;
							}
						}
					}
				});
				if (newSkippedHeaders.Count == 0)
				{
					return;
				}
				skippedHeaders = newSkippedHeaders;
			}
		}

		// True if an update covering this file rewrites it; the update scope is checked by the caller
		bool IsProjected(IWYUInfo info)
		{
			if (!IsValidForUpdate(info, null, true))
			{
				return false;
			}
			// A monolithic header keeps its includes as written; its includers get the exact providers instead
			if (info.MonolithicHeader)
			{
				return false;
			}
			// A tool's output is never rewritten, so it keeps needing what its includes supply today
			if (info.GeneratedContentOutcome != null)
			{
				return false;
			}
			// One record plans the file for every unit entering it, so a file units compile both as C and as C++ keeps its includes
			if (IsEnteredInMoreThanOneLanguage(info))
			{
				return false;
			}
			// If we only want to update private files we early out for non-private headers
			return info.IsPrivate || !(UpdateOnlyPrivate || info.Module?.Rules.IWYUSupport == IWYUSupport.KeepPublicAsIsForNow);
		}

		// The skip outcome if a tool generated the file's text, null otherwise
		internal static string? GetGeneratedContentOutcome(string[] lines)
		{
			if (lines.Length > 1 && lines[0].Contains("automatically generated", StringComparison.Ordinal))
			{
				return "skipped-automatically-generated";
			}
			return lines.Any(line => line.Contains("AUTO GENERATED CONTENT, DO NOT MODIFY", StringComparison.Ordinal)) ? "skipped-auto-generated-content" : null;
		}

		// True if units compiling it as C and units compiling it as C++ both enter the file
		internal static bool IsEnteredInMoreThanOneLanguage(IWYUInfo info) => info.EnteringLanguages == (CompileLanguages.C | CompileLanguages.Cpp);

		// The language a compile action's arguments compile its source as: the last /TC, /TP, -TC, -TP or -x argument decides
		internal static CompileLanguages GetCompileLanguage(IReadOnlyList<string> arguments)
		{
			for (int index = arguments.Count - 1; index >= 0; --index)
			{
				ReadOnlySpan<char> argument = arguments[index].AsSpan().Trim();
				if (argument.Length == 3 && (argument[0] == '/' || argument[0] == '-') && argument[1] == 'T' && (argument[2] == 'C' || argument[2] == 'P'))
				{
					return argument[2] == 'C' ? CompileLanguages.C : CompileLanguages.Cpp;
				}
				if (argument.StartsWith("-x", StringComparison.Ordinal) && argument.Length > 2 && (argument[2] == ' ' || argument[2] == '='))
				{
					return argument.Slice(3).Trim().Contains("c++", StringComparison.Ordinal) ? CompileLanguages.Cpp : CompileLanguages.C;
				}
			}
			return CompileLanguages.None;
		}

		// True if the file may be updated and lies under one of validPaths; a null validPaths covers every path
		internal static bool IsValidForUpdate(IWYUInfo info, HashSet<string>? validPaths, bool obeyModuleRules)
		{
			if (info.Source == null) // .generated.h is also in this list, ignore them
			{
				return false;
			}
			if (obeyModuleRules && info.Module?.Rules.IWYUSupport != IWYUSupport.Full)
			{
				return false;
			}
			// There are some codegen files with these names
			if (info.File.Contains(".gen.h", StringComparison.Ordinal) || info.File.EndsWith(".gen.cpp", StringComparison.Ordinal))
			{
				return false;
			}
			// Skip ThirdParty files if there is a thirdparty sub folder inside a module
			if (info.File.Contains("/ThirdParty/", StringComparison.Ordinal))
			{
				return false;
			}
			// A header none of the include paths its module declares holds is no header of the module
			if (info.Module != null && !info.IsCpp && GetModuleIncludeSpelling(info) == null)
			{
				return false;
			}
			if (validPaths == null)
			{
				return true;
			}
			// Filter out files
			return validPaths.Any(validPath => info.File.Contains(validPath, StringComparison.Ordinal));
		}

		// The include changes UpdateFiles plans for one rewritten file, by full path
		internal sealed class PlannedIncludeEdits
		{
			public HashSet<string> Removed = [];
			public List<string> Added = [];
			public HashSet<string> ForwardsAdded = [];
			// The needs left unwritten because an add the plan writes excuses them; the plan bounds their entry as an add's own
			public HashSet<string> ExcusedByAdds = [];

			internal bool SameEdits(PlannedIncludeEdits? other) => other != null && Removed.SetEquals(other.Removed) && Added.ToHashSet(StringComparer.Ordinal).SetEquals(other.Added) && ForwardsAdded.SetEquals(other.ForwardsAdded);
		}

		// A file the target compiles that has no record this pass can use, so what it relies on is known only from its text
		internal sealed record OpaqueDependent(string File, string[] Entries);

		// The units whose record sees no include, as when the preprocessor of the IWYU compile drops all of the file's text
		internal static List<IWYUInfo> GetUnitsWithoutSeenIncludes(Dictionary<string, IWYUInfo> infos) =>
			[.. infos.Values.Where(info => info.Source is { Files.Count: > 0 } source && ReferenceEquals(source.Files[^1], info) && info.IncludesSeenInFile.Count == 0)];

		// The opaque dependents among opaqueFiles, each with the files of infos the text in textInfos enters first
		internal static List<OpaqueDependent> GetOpaqueDependents(Dictionary<string, IWYUInfo> infos, Dictionary<string, IWYUInfo> textInfos, IEnumerable<string> opaqueFiles)
		{
			HashSet<string> opaque = new(opaqueFiles, StringComparer.Ordinal);
			List<OpaqueDependent> result = [];
			foreach (string file in opaque.Order(StringComparer.Ordinal))
			{
				SortedSet<string> entries = new(StringComparer.Ordinal);
				HashSet<string> visited = new(StringComparer.Ordinal) { file };
				Stack<string> pending = new([file]);
				while (pending.TryPop(out string? current))
				{
					if (!textInfos.TryGetValue(current, out IWYUInfo? textInfo))
					{
						continue;
					}
					foreach (string included in textInfo.IncludesSeenInFile.Select(seen => seen.Full).Concat(textInfo.ConditionalTextIncludes ?? []))
					{
						if (!visited.Add(included))
						{
							continue;
						}
						if (infos.ContainsKey(included) && !opaque.Contains(included))
						{
							entries.Add(included);
						}
						else
						{
							pending.Push(included);
						}
					}
				}
				if (entries.Count > 0)
				{
					result.Add(new OpaqueDependent(file, [.. entries]));
				}
			}
			return result;
		}

		// The opaque dependents of the target
		static List<OpaqueDependent> FindOpaqueDependents(Dictionary<string, IWYUInfo> infos, IEnumerable<string> unrecordedSources, Dictionary<string, UEBuildModule> pathToModule, Dictionary<string, UEBuildModule> nameToModule, string platformHeaderName)
		{
			Dictionary<string, IWYUInfo> textInfos = new(infos, infos.Comparer);
			Dictionary<string, IWYUInfo> unparsed = new(infos.Comparer);
			List<string> opaqueFiles = [];
			foreach (IWYUInfo unit in GetUnitsWithoutSeenIncludes(infos))
			{
				textInfos.Remove(unit.File);
				unparsed.Add(unit.File, new IWYUInfo { File = unit.File });
				opaqueFiles.Add(unit.File);
			}
			foreach (string source in unrecordedSources)
			{
				string file = source.Replace('\\', '/');
				opaqueFiles.Add(file);
				if (!textInfos.ContainsKey(file))
				{
					unparsed.TryAdd(file, new IWYUInfo { File = file });
				}
			}
			ParseSkippedHeaders(unparsed, textInfos, pathToModule, nameToModule, platformHeaderName);
			return GetOpaqueDependents(infos, textInfos, opaqueFiles);
		}

		// One thread's visited marks and walk stack over indexed nodes; a node is visited in the current walk when its mark equals Stamp
		sealed class VisitMarks(int nodeCount)
		{
			public readonly int[] Marks = new int[nodeCount];
			public readonly int[] Stack = new int[nodeCount];
			public int Stamp;
		}

		// One thread's walk in include order over indexed nodes
		sealed class EntryMarks(int nodeCount)
		{
			public readonly int[] Marks = new int[nodeCount];
			public readonly int[] Entry = new int[nodeCount];
			public readonly int[] Parent = new int[nodeCount];
			public readonly int[] StackNodes = new int[nodeCount];
			public readonly int[] StackEdges = new int[nodeCount];
			public int Stamp;
			public int Start = -1;
			public int Line = -1;
			public bool AsWritten;
		}

		// A file may rely on what its includes include
		[SuppressMessage("Maintainability", "CA1505:Avoid unmaintainable code", Justification = "@TODO Refactor into smaller methods")]
		internal static void KeepIncludesForDependents(Dictionary<string, IWYUInfo> infos, ConcurrentDictionary<IWYUInfo, PlannedIncludeEdits> plans, ILogger logger, string[]? explainFiles = null, IReadOnlyList<OpaqueDependent>? opaqueDependents = null)
		{
			Dictionary<string, PlannedIncludeEdits> plansByFile = new(StringComparer.Ordinal);
			foreach (KeyValuePair<IWYUInfo, PlannedIncludeEdits> pair in plans)
			{
				plansByFile[pair.Key.File] = pair.Value;
			}
			// A rewritten file whose plan adds a forward declaration spells it once the edits are written, so it provides it like a file declaring it today
			Dictionary<string, List<string>> plannedForwardDeclarers = new(StringComparer.Ordinal);
			foreach (KeyValuePair<string, PlannedIncludeEdits> pair in plansByFile)
			{
				foreach (string printable in pair.Value.ForwardsAdded)
				{
					if (!plannedForwardDeclarers.TryGetValue(printable, out List<string>? declarers))
					{
						plannedForwardDeclarers.Add(printable, declarers = []);
					}
					declarers.Add(pair.Key);
				}
			}
			ConcurrentDictionary<(string Printable, string[] Providers), string[]> forwardProviders = new();
			string[] ForwardProvidersOf(IWYUForwardEntry forward) => !plannedForwardDeclarers.TryGetValue(forward.Printable, out List<string>? declarers) ? forward.Providers!
				: forwardProviders.GetOrAdd((forward.Printable, forward.Providers!), (key, files) => [.. key.Providers, .. files.Where(file => !key.Providers.Contains(file, StringComparer.Ordinal)).Order(StringComparer.Ordinal)], declarers);
			// The infos in the dictionary's order, which the include graph below numbers its first nodes in
			int infoCount = infos.Count;
			string[] infoFiles = new string[infoCount];
			IWYUInfo[] infoValues = new IWYUInfo[infoCount];
			{
				int infoIndex = 0;
				foreach (KeyValuePair<string, IWYUInfo> pair in infos)
				{
					infoFiles[infoIndex] = pair.Key;
					infoValues[infoIndex] = pair.Value;
					++infoIndex;
				}
			}
			static bool IsUndeclaredWithProviders(IWYUForwardEntry forward) => !forward.Present && forward.Providers is { Length: > 0 };
			// An include on or after the line a need is required above is read after the use; a line of 0 is not stated
			static bool IsBeforeLine(int includeLine, int requiredLine) => requiredLine == 0 || includeLine == 0 || includeLine < requiredLine;
			string? ProviderSpelling(string provider) => infos.TryGetValue(provider, out IWYUInfo? providerInfo) && !providerInfo.IsCpp ? GetModuleIncludeSpelling(providerInfo) : null;
			// The line of the topmost include a source file spells that its unspelled need must precede, when that include is spelled at or above the lowest line an add goes (the first include, or the matching header below it), so no add can precede it
			static int GetUnslottableBeforeLine(IWYUInfo info, IWYUIncludeEntry need)
			{
				if (!info.IsCpp || need.Before.Length == 0 || info.IncludesSeenInFile.Any(seen => seen.Full == need.Full && seen.Line > 0))
				{
					return 0;
				}
				int boundLine = info.IncludesSeenInFile.Where(seen => seen.Line > 0 && need.Before.Contains(seen.Full, StringComparer.Ordinal)).Select(seen => seen.Line).DefaultIfEmpty(0).Min();
				int lowestAddLine = Math.Max(info.IncludesSeenInFile.Where(seen => seen.Line > 0).Select(seen => seen.Line).DefaultIfEmpty(0).Min(), info.SeenMatchingHeader?.Line ?? 0);
				return boundLine > 0 && boundLine <= lowestAddLine ? boundLine : 0;
			}
			// Each need of a dependent's record as the providers any one of which supplies it and the line it is required above
			static string[] GetBefore(string full, IEnumerable<IWYUIncludeEntry> entries) => [.. entries.SelectMany(entry => entry.Before).Where(before => before != full).Distinct(StringComparer.Ordinal).Order(StringComparer.Ordinal)];
			List<(string[] Providers, int Line, string[] Before)> GetNeededProviders(IWYUInfo info)
			{
				List<(string[] Providers, int Line, string[] Before)> result = [];
				if (info.Projected)
				{
					foreach (IGrouping<string, IWYUIncludeEntry> include in info.Includes.GroupBy(include => include.Full, StringComparer.Ordinal).OrderBy(group => group.Key, StringComparer.Ordinal))
					{
						IWYUIncludeEntry[] unslottable = [.. include.Where(entry => GetUnslottableBeforeLine(info, entry) > 0)];
						if (unslottable.Length > 0)
						{
							result.Add(([include.Key], unslottable.Min(entry => GetUnslottableBeforeLine(info, entry)) + 1, GetBefore(include.Key, unslottable)));
						}
					}
					foreach (IWYUForwardEntry forward in info.ForwardDeclarations.Where(forward => IsUndeclaredWithProviders(forward)
						&& (info.IsCpp || IsMemberlessNamespaceDeclaration(forward.Printable)) && GetForwardProviderInclude(info, forward, ProviderSpelling, out _) == null)
						.OrderBy(forward => forward.Printable, StringComparer.Ordinal))
					{
						result.Add((ForwardProvidersOf(forward), 0, []));
					}
					return result;
				}
				foreach (IGrouping<string, IWYUIncludeEntry> include in info.Includes.GroupBy(include => include.Full, StringComparer.Ordinal).OrderBy(group => group.Key, StringComparer.Ordinal))
				{
					result.Add(([include.Key], include.Select(entry => entry.RequiredBeforeLine).Where(line => line > 0).DefaultIfEmpty(0).Min(), GetBefore(include.Key, include)));
				}
				foreach (IWYUForwardEntry forward in info.ForwardDeclarations.Where(IsUndeclaredWithProviders).OrderBy(forward => forward.Printable, StringComparer.Ordinal))
				{
					result.Add((ForwardProvidersOf(forward), 0, []));
				}
				return result;
			}
			ConcurrentDictionary<IWYUInfo, List<(string[] Providers, int Line, string[] Before)>> unreached = new();
			// Per dependent, the paths as written, as includer and included nodes, that enter a need ahead of its Before files the edits enter first
			ConcurrentDictionary<IWYUInfo, List<((int From, int Target)[] Path, string[] Providers, string[] Before)>> entryPaths = new();
			// The include graph by index, so the walks and routes below hash no paths
			Dictionary<string, int> nodeIndex = new(infoCount, StringComparer.Ordinal);
			List<string> nodeFiles = new(infoCount);
			int IndexOf(string file)
			{
				if (!nodeIndex.TryGetValue(file, out int index))
				{
					index = nodeIndex.Count;
					nodeIndex.Add(file, index);
					nodeFiles.Add(file);
				}
				return index;
			}
			foreach (string file in infoFiles)
			{
				IndexOf(file);
			}
			// Each file's plan, and whether it includes a file with no node yet
			PlannedIncludeEdits?[] infoPlans = new PlannedIncludeEdits?[infoCount];
			bool[] includesUnnumbered = new bool[infoCount];
			int filesDifferFromKeys = 0;
			Parallel2.For(0, infoCount, infoIndex =>
			{
				plansByFile.TryGetValue(infoFiles[infoIndex], out infoPlans[infoIndex]);
				foreach (IWYUIncludeEntry seen in infoValues[infoIndex].IncludesSeenInFile)
				{
					if (!nodeIndex.ContainsKey(seen.Full))
					{
						includesUnnumbered[infoIndex] = true;
						break;
					}
				}
				if (!string.Equals(infoValues[infoIndex].File, infoFiles[infoIndex], StringComparison.Ordinal))
				{
					Interlocked.Exchange(ref filesDifferFromKeys, 1);
				}
			});
			for (int infoIndex = 0; infoIndex < infoCount; ++infoIndex)
			{
				if (includesUnnumbered[infoIndex])
				{
					foreach (IWYUIncludeEntry seen in infoValues[infoIndex].IncludesSeenInFile)
					{
						IndexOf(seen.Full);
					}
				}
				if (infoPlans[infoIndex] is PlannedIncludeEdits addingPlan)
				{
					foreach (string added in addingPlan.Added)
					{
						IndexOf(added);
					}
				}
			}
			// Edges of the include graph after the planned edits, with the seen include's line (0 for an add or when the .wio does not state it)
			(int Target, int Line, bool Removed)[][] includeEdges = new (int, int, bool)[infoCount][];
			int[][] keptEdges = new int[infoCount][];
			Parallel2.For(0, infoCount, infoIndex =>
			{
				IWYUInfo info = infoValues[infoIndex];
				PlannedIncludeEdits? plan = infoPlans[infoIndex];
				List<IWYUIncludeEntry> seenIncludes = info.IncludesSeenInFile;
				(int Target, int Line, bool Removed)[] edges = new (int, int, bool)[seenIncludes.Count + (plan != null ? plan.Added.Count : 0)];
				int edgeCount = 0;
				int keptEdgeCount = 0;
				foreach (IWYUIncludeEntry seen in seenIncludes)
				{
					bool removed = plan != null && plan.Removed.Contains(seen.Full) && !(info.KeptForDependents?.Contains(seen.Full) ?? false);
					edges[edgeCount++] = (nodeIndex[seen.Full], seen.Line, removed);
					keptEdgeCount += removed ? 0 : 1;
				}
				// An add written under a condition is an edge too: its branch is live in this compile, so the next run sees it as a seen include
				if (plan != null)
				{
					foreach (string added in plan.Added)
					{
						edges[edgeCount++] = (nodeIndex[added], 0, false);
						++keptEdgeCount;
					}
				}
				int[] kept = new int[keptEdgeCount];
				keptEdgeCount = 0;
				foreach ((int target, int _, bool removed) in edges)
				{
					if (!removed)
					{
						kept[keptEdgeCount++] = target;
					}
				}
				includeEdges[infoIndex] = edges;
				keptEdges[infoIndex] = kept;
			});
			// The keeps for opaque dependents follow the includes as written only, never the plans, so every round and every release keeps the same ones
			bool explaining = explainFiles is { Length: > 0 };
			if (opaqueDependents != null)
			{
				int opaqueRemovedCount = 0;
				int[] reachedBy = new int[infoCount];
				Array.Fill(reachedBy, -1);
				Stack<int> walk = new();
				for (int opaqueIndex = 0; opaqueIndex < opaqueDependents.Count; ++opaqueIndex)
				{
					foreach (string entry in opaqueDependents[opaqueIndex].Entries)
					{
						if (nodeIndex.TryGetValue(entry, out int entryNode) && entryNode < infoCount && reachedBy[entryNode] == -1)
						{
							reachedBy[entryNode] = opaqueIndex;
							walk.Push(entryNode);
						}
					}
				}
				while (walk.TryPop(out int node))
				{
					IWYUInfo includer = infoValues[node];
					(int Target, int Line, bool Removed)[] edges = includeEdges[node];
					bool keptRemoval = false;
					for (int edgeIndex = 0, seenCount = includer.IncludesSeenInFile.Count; edgeIndex < seenCount; ++edgeIndex)
					{
						int target = edges[edgeIndex].Target;
						bool added = (includer.KeptForDependents ??= new(StringComparer.Ordinal)).Add(nodeFiles[target]);
						if (edges[edgeIndex].Removed)
						{
							++opaqueRemovedCount;
							edges[edgeIndex].Removed = false;
							keptRemoval = true;
							if (added && explaining && explainFiles!.Any(e => includer.File.Contains(e, StringComparison.OrdinalIgnoreCase)))
							{
								logger.LogInformation("{Explain}", $"explain {includer.File}: kept {nodeFiles[target]} for {opaqueDependents[reachedBy[node]].File}, which has no usable record");
							}
						}
						if (target < infoCount && reachedBy[target] == -1)
						{
							reachedBy[target] = reachedBy[node];
							walk.Push(target);
						}
					}
					if (keptRemoval)
					{
						keptEdges[node] = [.. edges.Where(edge => !edge.Removed).Select(edge => edge.Target)];
					}
				}
				logger.LogInformation("Kept {KeptCount} planned include removals along the include closure of {FileCount} files that have no usable record (IWYUSupport.None or preprocessed away)", opaqueRemovedCount, opaqueDependents.Count);
			}
			// The files that reach a planned removal through what they include today
			bool[] infoReachesRemoval = new bool[infoCount];
			if (filesDifferFromKeys == 0)
			{
				// Each file's node is its index, so the walk goes up the seen includes by node
				int[] includerStarts = new int[nodeIndex.Count + 1];
				for (int infoIndex = 0; infoIndex < infoCount; ++infoIndex)
				{
					(int Target, int Line, bool Removed)[] edges = includeEdges[infoIndex];
					for (int edgeIndex = 0, seenCount = infoValues[infoIndex].IncludesSeenInFile.Count; edgeIndex < seenCount; ++edgeIndex)
					{
						++includerStarts[edges[edgeIndex].Target + 1];
					}
				}
				for (int node = 0; node < nodeIndex.Count; ++node)
				{
					includerStarts[node + 1] += includerStarts[node];
				}
				int[] includerNodes = new int[includerStarts[nodeIndex.Count]];
				int[] includerFill = (int[])includerStarts.Clone();
				for (int infoIndex = 0; infoIndex < infoCount; ++infoIndex)
				{
					(int Target, int Line, bool Removed)[] edges = includeEdges[infoIndex];
					for (int edgeIndex = 0, seenCount = infoValues[infoIndex].IncludesSeenInFile.Count; edgeIndex < seenCount; ++edgeIndex)
					{
						includerNodes[includerFill[edges[edgeIndex].Target]++] = infoIndex;
					}
				}
				bool[] reached = new bool[nodeIndex.Count];
				Stack<int> pendingNodes = new();
				foreach (KeyValuePair<string, PlannedIncludeEdits> pair in plansByFile)
				{
					if (pair.Value.Removed.Count > 0 && nodeIndex.TryGetValue(pair.Key, out int planNode) && !reached[planNode])
					{
						reached[planNode] = true;
						pendingNodes.Push(planNode);
					}
				}
				while (pendingNodes.TryPop(out int pendingNode))
				{
					for (int includerIndex = includerStarts[pendingNode]; includerIndex < includerStarts[pendingNode + 1]; ++includerIndex)
					{
						int includer = includerNodes[includerIndex];
						if (!reached[includer])
						{
							reached[includer] = true;
							pendingNodes.Push(includer);
						}
					}
				}
				Array.Copy(reached, infoReachesRemoval, infoCount);
			}
			else
			{
				Dictionary<string, List<string>> includers = new(StringComparer.Ordinal);
				foreach (IWYUInfo info in infoValues)
				{
					foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
					{
						if (!includers.TryGetValue(seen.Full, out List<string>? seenIncluders))
						{
							seenIncluders = [];
							includers.Add(seen.Full, seenIncluders);
						}
						seenIncluders.Add(info.File);
					}
				}
				HashSet<string> reachesRemoval = new(StringComparer.Ordinal);
				Queue<string> pending = new();
				foreach (KeyValuePair<string, PlannedIncludeEdits> pair in plansByFile)
				{
					if (pair.Value.Removed.Count > 0 && reachesRemoval.Add(pair.Key))
					{
						pending.Enqueue(pair.Key);
					}
				}
				while (pending.TryDequeue(out string? pendingFile))
				{
					if (includers.TryGetValue(pendingFile, out List<string>? fileIncluders))
					{
						foreach (string includer in fileIncluders)
						{
							if (reachesRemoval.Add(includer))
							{
								pending.Enqueue(includer);
							}
						}
					}
				}
				for (int infoIndex = 0; infoIndex < infoCount; ++infoIndex)
				{
					infoReachesRemoval[infoIndex] = reachesRemoval.Contains(infoValues[infoIndex].File);
				}
			}
			// The infos by file, as a stable sort orders them
			int[] infosByFile = new int[infoCount];
			for (int infoIndex = 0; infoIndex < infoCount; ++infoIndex)
			{
				infosByFile[infoIndex] = infoIndex;
			}
			Array.Sort(infosByFile, (first, second) =>
			{
				int order = String.CompareOrdinal(infoValues[first].File, infoValues[second].File);
				return order != 0 ? order : first.CompareTo(second);
			});
			bool[] isDependent = new bool[infoCount];
			Parallel2.For(0, infoCount, infoIndex =>
			{
				IWYUInfo info = infoValues[infoIndex];
				isDependent[infoIndex] = info.Source != null && infoReachesRemoval[infoIndex]
					&& (info.Projected ? GetNeededProviders(info).Count > 0 : info.Includes.Count > 0 || info.ForwardDeclarations.Exists(IsUndeclaredWithProviders));
			});
			List<IWYUInfo> dependents = [.. infosByFile.Where(infoIndex => isDependent[infoIndex]).Select(infoIndex => infoValues[infoIndex])];
			int[] startIndexes = [.. dependents.Select(info => IndexOf(info.File))];
			// A dependent's own kept edges with their lines, so a need's walk enters only through the includes above its line
			(int Target, int Line)[][] firstEdges = [.. startIndexes.Select(start => start < includeEdges.Length
				? includeEdges[start].Where(edge => !edge.Removed).Select(edge => (edge.Target, edge.Line)).ToArray()
				: [])];
			int nodeCount = nodeIndex.Count;
			// Each file's edges in the order its text enters them
			int[]?[] edgeOrders = new int[]?[infoCount];
			int[] EdgeOrder(int node)
			{
				if (edgeOrders[node] is int[] order)
				{
					return order;
				}
				(int Target, int Line, bool Removed)[] edges = includeEdges[node];
				int seenCount = infoValues[node].IncludesSeenInFile.Count;
				order = [.. Enumerable.Range(0, edges.Length).OrderBy(edgeIndex => edgeIndex >= seenCount ? 2 : edges[edgeIndex].Line > 0 ? 0 : 1).ThenBy(edgeIndex => edges[edgeIndex].Line)];
				edgeOrders[node] = order;
				return order;
			}
			// Enters the files from start in include order, each at its first include: start's own includes above line, then each file's in EdgeOrder
			void EnterInOrder(EntryMarks marks, int start, int line, bool asWritten)
			{
				int stamp = ++marks.Stamp;
				int entered = 0;
				marks.Start = start;
				marks.Line = line;
				marks.AsWritten = asWritten;
				marks.Marks[start] = stamp;
				marks.Entry[start] = entered++;
				marks.Parent[start] = -1;
				marks.StackNodes[0] = start;
				marks.StackEdges[0] = 0;
				int depth = 1;
				while (depth > 0)
				{
					int node = marks.StackNodes[depth - 1];
					if (node >= includeEdges.Length)
					{
						--depth;
						continue;
					}
					int[] order = EdgeOrder(node);
					int seenCount = infoValues[node].IncludesSeenInFile.Count;
					int next = -1;
					while (next < 0 && marks.StackEdges[depth - 1] < order.Length)
					{
						int edgeIndex = order[marks.StackEdges[depth - 1]++];
						(int target, int edgeLine, bool removed) = includeEdges[node][edgeIndex];
						if (marks.Marks[target] != stamp && (asWritten ? edgeIndex < seenCount : !removed) && (node != start || IsBeforeLine(edgeLine, line)))
						{
							next = target;
						}
					}
					if (next < 0)
					{
						--depth;
						continue;
					}
					marks.Marks[next] = stamp;
					marks.Entry[next] = entered++;
					marks.Parent[next] = node;
					marks.StackNodes[depth] = next;
					marks.StackEdges[depth] = 0;
					++depth;
				}
			}
			// The first entered of the providers when it is entered ahead of each Before file the walk enters, or from inside it; -1 otherwise
			int GetProviderEnteredAhead(EntryMarks marks, string[] providers, string[] before)
			{
				int stamp = marks.Stamp;
				int provider = -1;
				foreach (string full in providers)
				{
					if (nodeIndex.TryGetValue(full, out int node) && marks.Marks[node] == stamp && (provider < 0 || marks.Entry[node] < marks.Entry[provider]))
					{
						provider = node;
					}
				}
				if (provider < 0)
				{
					return -1;
				}
				foreach (string full in before)
				{
					if (nodeIndex.TryGetValue(full, out int node) && marks.Marks[node] == stamp && marks.Entry[node] < marks.Entry[provider])
					{
						int enclosing = marks.Parent[provider];
						while (enclosing >= 0 && enclosing != node)
						{
							enclosing = marks.Parent[enclosing];
						}
						if (enclosing < 0)
						{
							return -1;
						}
					}
				}
				return provider;
			}
			// The walk a thread entered last, reused while the next need walks the same
			using ThreadLocal<EntryMarks> entryMarks = new(() => new EntryMarks(nodeCount));
			EntryMarks EnteredInOrder(int start, int line, bool asWritten)
			{
				EntryMarks marks = entryMarks.Value!;
				if (marks.Start != start || marks.Line != line || marks.AsWritten != asWritten)
				{
					EnterInOrder(marks, start, line, asWritten);
				}
				return marks;
			}
			using ThreadLocal<VisitMarks> visitMarks = new(() => new VisitMarks(nodeCount));
			Parallel2.For(0, dependents.Count, dependentIndex =>
			{
				IWYUInfo info = dependents[dependentIndex];
				VisitMarks marks = visitMarks.Value!;
				int start = startIndexes[dependentIndex];
				(int Target, int Line)[] edges = firstEdges[dependentIndex];
				List<(string[] Providers, int Line, string[] Before)> needs = GetNeededProviders(info);
				// A line no kept include of the dependent sits on or after admits every include, as a need without a line does
				int WalkLine(int line) => edges.Any(edge => !IsBeforeLine(edge.Line, line)) ? line : 0;
				bool[] reached = new bool[needs.Count];
				foreach (int line in needs.Select(need => WalkLine(need.Line)).Distinct())
				{
					int stamp = ++marks.Stamp;
					marks.Marks[start] = stamp;
					int stackCount = 0;
					foreach ((int target, int edgeLine) in edges)
					{
						if (IsBeforeLine(edgeLine, line) && marks.Marks[target] != stamp)
						{
							marks.Marks[target] = stamp;
							marks.Stack[stackCount++] = target;
						}
					}
					while (stackCount > 0)
					{
						int node = marks.Stack[--stackCount];
						if (node >= keptEdges.Length)
						{
							continue;
						}
						foreach (int target in keptEdges[node])
						{
							if (marks.Marks[target] != stamp)
							{
								marks.Marks[target] = stamp;
								marks.Stack[stackCount++] = target;
							}
						}
					}
					for (int needIndex = 0; needIndex < needs.Count; ++needIndex)
					{
						if (WalkLine(needs[needIndex].Line) == line)
						{
							reached[needIndex] = needs[needIndex].Providers.Any(full => nodeIndex.TryGetValue(full, out int index) && marks.Marks[index] == stamp);
						}
					}
				}
				List<(string[] Providers, int Line, string[] Before)> unreachedNeeds = [.. needs.Where((need, needIndex) => !reached[needIndex])];
				if (unreachedNeeds.Count > 0)
				{
					unreached[info] = unreachedNeeds;
				}
				// A reached need entered behind one of its Before files after the edits keeps the path that enters it ahead today
				List<((int From, int Target)[] Path, string[] Providers, string[] Before)>? paths = null;
				for (int needIndex = 0; needIndex < needs.Count; ++needIndex)
				{
					if (!reached[needIndex] || needs[needIndex].Before.Length == 0)
					{
						continue;
					}
					int line = WalkLine(needs[needIndex].Line);
					if (GetProviderEnteredAhead(EnteredInOrder(start, line, false), needs[needIndex].Providers, needs[needIndex].Before) >= 0)
					{
						continue;
					}
					EntryMarks written = EnteredInOrder(start, line, true);
					int provider = GetProviderEnteredAhead(written, needs[needIndex].Providers, needs[needIndex].Before);
					if (provider < 0)
					{
						continue;
					}
					List<(int From, int Target)> path = [];
					for (int node = provider; written.Parent[node] >= 0; node = written.Parent[node])
					{
						path.Add((written.Parent[node], node));
					}
					(paths ??= []).Add((path.ToArray(), needs[needIndex].Providers, needs[needIndex].Before));
				}
				if (paths != null)
				{
					entryPaths[info] = paths;
				}
			});
			// 0-1 breadth first search over the graph as it is today, where taking a planned removal costs one, to the nearest of the providers
			int[] routeStamps = new int[nodeCount];
			int[] routeDistance = new int[nodeCount];
			(int From, bool Removed)[] routeParent = new (int, bool)[nodeCount];
			int[] providerStamps = new int[nodeCount];
			int routeStamp = 0;
			int[] toVisit = new int[1024];
			int toVisitHead = 0;
			int toVisitCount = 0;
			void AddToVisit(int node, bool last)
			{
				if (toVisitCount == toVisit.Length)
				{
					int[] grown = new int[toVisit.Length * 2];
					for (int index = 0; index < toVisitCount; ++index)
					{
						grown[index] = toVisit[(toVisitHead + index) % toVisit.Length];
					}
					toVisit = grown;
					toVisitHead = 0;
				}
				if (last)
				{
					toVisit[(toVisitHead + toVisitCount) % toVisit.Length] = node;
				}
				else
				{
					toVisitHead = (toVisitHead + toVisit.Length - 1) % toVisit.Length;
					toVisit[toVisitHead] = node;
				}
				++toVisitCount;
			}
			(int Provider, int Distance)? FindRoute(int start, string[] providers, Func<int, bool> enters)
			{
				int stamp = ++routeStamp;
				foreach (string provider in providers)
				{
					if (nodeIndex.TryGetValue(provider, out int providerNode))
					{
						providerStamps[providerNode] = stamp;
					}
				}
				routeStamps[start] = stamp;
				routeDistance[start] = 0;
				toVisitHead = 0;
				toVisitCount = 0;
				AddToVisit(start, false);
				while (toVisitCount > 0)
				{
					int visited = toVisit[toVisitHead];
					toVisitHead = (toVisitHead + 1) % toVisit.Length;
					--toVisitCount;
					if (providerStamps[visited] == stamp)
					{
						return (visited, routeDistance[visited]);
					}
					if (visited >= includeEdges.Length)
					{
						continue;
					}
					int visitedDistance = routeDistance[visited];
					foreach ((int target, int line, bool removed) in includeEdges[visited])
					{
						if (visited == start && !enters(line))
						{
							continue;
						}
						int targetDistance = visitedDistance + (removed ? 1 : 0);
						if (routeStamps[target] != stamp || targetDistance < routeDistance[target])
						{
							routeStamps[target] = stamp;
							routeDistance[target] = targetDistance;
							routeParent[target] = (visited, removed);
							AddToVisit(target, removed);
						}
					}
				}
				return null;
			}
			// The route FindRoute finds entering through the first of lines, in order, whose includes of start lead to a provider
			int[] walkStack = new int[nodeCount];
			(int Provider, int Distance)? FindFirstRoute(int start, string[] providers, IEnumerable<int> lines)
			{
				int stamp = ++routeStamp;
				foreach (string provider in providers)
				{
					if (nodeIndex.TryGetValue(provider, out int providerNode))
					{
						providerStamps[providerNode] = stamp;
					}
				}
				bool startProvides = providerStamps[start] == stamp;
				routeStamps[start] = stamp;
				foreach (int line in lines)
				{
					if (startProvides)
					{
						return FindRoute(start, providers, entered => entered == line);
					}
					if (start >= includeEdges.Length)
					{
						continue;
					}
					int stackCount = 0;
					foreach ((int target, int edgeLine, bool _) in includeEdges[start])
					{
						if (edgeLine == line && routeStamps[target] != stamp)
						{
							routeStamps[target] = stamp;
							walkStack[stackCount++] = target;
						}
					}
					while (stackCount > 0)
					{
						int node = walkStack[--stackCount];
						if (providerStamps[node] == stamp)
						{
							return FindRoute(start, providers, entered => entered == line);
						}
						if (node >= includeEdges.Length)
						{
							continue;
						}
						foreach ((int target, int _, bool _) in includeEdges[node])
						{
							if (routeStamps[target] != stamp)
							{
								routeStamps[target] = stamp;
								walkStack[stackCount++] = target;
							}
						}
					}
				}
				return null;
			}
			int keptCount = 0;
			HashSet<string> keptForFiles = new(StringComparer.Ordinal);
			// For -ExplainFile, the dependent and the need the keeps that follow are made for
			IWYUInfo? keepDependent = null;
			string keepNeed = "";
			string DescribeNeed(string[] providers, string reason) => $"{(providers.Length == 1 ? providers[0] : $"one of {String.Join(", ", providers)}")} ({reason})";
			string DescribeUnreached(IWYUInfo dependent, string[] providers, int requiredLine)
			{
				int forwardIndex = dependent.ForwardDeclarations.FindIndex(forward => forward.Providers != null && ReferenceEquals(ForwardProvidersOf(forward), providers));
				if (forwardIndex >= 0)
				{
					return DescribeNeed(providers, $"forward use {dependent.ForwardDeclarations[forwardIndex].Printable}");
				}
				if (dependent.Projected && requiredLine > 0)
				{
					return DescribeNeed(providers, $"unslottable before {dependent.IncludesSeenInFile.FirstOrDefault(seen => seen.Line == requiredLine - 1)?.Full ?? $"line {requiredLine - 1}"}");
				}
				return DescribeNeed(providers, requiredLine > 0 ? $"needed above line {requiredLine}" : "needed");
			}
			// Keeps the planned removal of the include of node from, so the routes after it take it as kept
			bool KeepEdge(int from, int node)
			{
				IWYUInfo includer = infos[nodeFiles[from]];
				includer.KeptForDependents ??= new(StringComparer.Ordinal);
				if (!includer.KeptForDependents.Add(nodeFiles[node]))
				{
					return false;
				}
				++keptCount;
				if (keepDependent != null && explainFiles!.Any(e => includer.File.Contains(e, StringComparison.OrdinalIgnoreCase)))
				{
					logger.LogInformation("{Explain}", $"explain {includer.File}: kept {nodeFiles[node]} for dependent {keepDependent.File}, which needs {keepNeed}");
				}
				(int Target, int Line, bool Removed)[] edges = includeEdges[from];
				for (int edgeIndex = 0; edgeIndex < edges.Length; ++edgeIndex)
				{
					if (edges[edgeIndex].Target == node)
					{
						edges[edgeIndex].Removed = false;
					}
				}
				return true;
			}
			// Keeps the planned removals along the route FindRoute last found from start
			void KeepRoute(int start, int provider)
			{
				for (int node = provider; node != start;)
				{
					(int from, bool removed) = routeParent[node];
					if (removed)
					{
						KeepEdge(from, node);
					}
					node = from;
				}
			}
			foreach (IWYUInfo info in entryPaths.Keys.OrderBy(info => info.File, StringComparer.Ordinal))
			{
				foreach (((int From, int Target)[] path, string[] pathProviders, string[] pathBefore) in entryPaths[info])
				{
					if (explaining)
					{
						keepDependent = info;
						keepNeed = DescribeNeed(pathProviders, $"entered after {String.Join(", ", pathBefore)} via order");
					}
					foreach ((int from, int target) in path)
					{
						if (Array.Exists(includeEdges[from], edge => edge.Target == target && edge.Removed) && KeepEdge(from, target))
						{
							keptForFiles.Add(info.File);
						}
					}
				}
			}
			foreach (IWYUInfo info in unreached.Keys.OrderBy(info => info.File, StringComparer.Ordinal))
			{
				int start = IndexOf(info.File);
				foreach ((string[] neededProviders, int requiredLine, string[] _) in unreached[info])
				{
					(int Provider, int Distance)? route = FindRoute(start, neededProviders, line => IsBeforeLine(line, requiredLine));
					// When no route enters a provider above the line, the one through the earliest include that enters one today is kept
					route ??= FindFirstRoute(start, neededProviders, info.IncludesSeenInFile.Select(seen => seen.Line).Where(line => !IsBeforeLine(line, requiredLine)).Distinct().Order());
					if (route is not (int provider, int providerDistance) || providerDistance == 0)
					{
						continue;
					}
					if (explaining)
					{
						keepDependent = info;
						keepNeed = DescribeUnreached(info, neededProviders, requiredLine);
					}
					KeepRoute(start, provider);
					keptForFiles.Add(info.File);
				}
			}
			// A need whose text spells a name an include of the dependent later #defines must stay entered ahead of that definer
			int? FirstRouteLine(VisitMarks marks, int start, string provider, IEnumerable<int> lines)
			{
				int providerNode = nodeIndex.TryGetValue(provider, out int node) ? node : -1;
				bool startProvides = providerNode == start;
				int stamp = ++marks.Stamp;
				marks.Marks[start] = stamp;
				foreach (int line in lines)
				{
					if (startProvides)
					{
						return line;
					}
					if (start >= includeEdges.Length)
					{
						continue;
					}
					int stackCount = 0;
					foreach ((int target, int edgeLine, bool _) in includeEdges[start])
					{
						if (edgeLine == line && marks.Marks[target] != stamp)
						{
							marks.Marks[target] = stamp;
							marks.Stack[stackCount++] = target;
						}
					}
					if (StackReaches(marks, stamp, stackCount, providerNode, false))
					{
						return line;
					}
				}
				return null;
			}
			// Walks the include edges from the stack pushed under stamp, skipping removed edges when asked, until node is reached
			bool StackReaches(VisitMarks marks, int stamp, int stackCount, int node, bool skipRemoved)
			{
				while (stackCount > 0)
				{
					int visited = marks.Stack[--stackCount];
					if (visited == node)
					{
						return true;
					}
					if (visited >= includeEdges.Length)
					{
						continue;
					}
					foreach ((int target, int _, bool removed) in includeEdges[visited])
					{
						if (!(skipRemoved && removed) && marks.Marks[target] != stamp)
						{
							marks.Marks[target] = stamp;
							marks.Stack[stackCount++] = target;
						}
					}
				}
				return false;
			}
			// The closures a need has once the plans are written and as written, by which UpdateFile drops an entry-undefined row the need's own rewrite stops spelling (EntryUndefinedRowBinds)
			ConcurrentDictionary<IWYUInfo, HashSet<string>> rowPostEditClosures = new();
			ConcurrentDictionary<IWYUInfo, HashSet<string>> rowAsWrittenClosures = new();
			Dictionary<IWYUInfo, PlannedIncludeEdits> rowNoPlans = [];
			HashSet<string>? RowPostEditClosureOf(IWYUIncludeEntry closureEntry) => ClosureAfterEditsOf(closureEntry, plans, rowPostEditClosures);
			HashSet<string>? RowAsWrittenClosureOf(IWYUIncludeEntry closureEntry) => ClosureAfterEditsOf(closureEntry, rowNoPlans, rowAsWrittenClosures);
			// Whether an include the rewritten file's plan adds is written above definer, as UpdateFile bounds an unspelled need over a seen definer (GetEntryStateBounds), and enters need through the includes left after the edits
			bool AddEntersAheadOfDefiner(VisitMarks marks, IWYUInfo info, PlannedIncludeEdits plan, string need, string definer)
			{
				if (info.IncludesSeenInFile.FirstOrDefault(seen => seen.Full == definer) is not IWYUIncludeEntry seenDefiner
					|| !nodeIndex.TryGetValue(need, out int needNode))
				{
					return false;
				}
				HashSet<string>? definerClosure = SeenClosureOf(seenDefiner, false);
				foreach (string added in plan.Added)
				{
					if (added == definer || definerClosure?.Contains(added) == true || !nodeIndex.TryGetValue(added, out int addedNode)
						|| info.IncludesSeenInFile.Any(seen => seen.Full == added) || info.Includes.FirstOrDefault(include => include.Full == added) is not IWYUIncludeEntry add
						|| !add.EntryUndefinedSpellings.Any(row => !row.Undefiner && row.Definer == definer && EntryUndefinedRowBinds(add, row, RowPostEditClosureOf, RowAsWrittenClosureOf)))
					{
						continue;
					}
					if (SeenClosureOf(add, false)?.Contains(definer) == true)
					{
						return true;
					}
					int stamp = ++marks.Stamp;
					marks.Marks[addedNode] = stamp;
					marks.Stack[0] = addedNode;
					if (StackReaches(marks, stamp, 1, needNode, true))
					{
						return true;
					}
				}
				return false;
			}
			// Whether an include start keeps above definerLine enters need through edges no plan removes, as it does once the plans are written
			bool KeptRouteEntersAhead(VisitMarks marks, int start, string need, int definerLine)
			{
				if (start >= includeEdges.Length || !nodeIndex.TryGetValue(need, out int needNode))
				{
					return false;
				}
				int stamp = ++marks.Stamp;
				marks.Marks[start] = stamp;
				int stackCount = 0;
				foreach ((int target, int edgeLine, bool removed) in includeEdges[start])
				{
					if (!removed && edgeLine > 0 && edgeLine < definerLine && marks.Marks[target] != stamp)
					{
						marks.Marks[target] = stamp;
						marks.Stack[stackCount++] = target;
					}
				}
				return StackReaches(marks, stamp, stackCount, needNode, true);
			}
			IEnumerable<int> DefinerRouteLines(IWYUInfo definerInfo) => definerInfo.IncludesSeenInFile.Select(seen => seen.Line).Where(line => line > 0).Distinct().Order();
			int[] definerCandidates = [.. infosByFile.Where(infoIndex => infoValues[infoIndex].Source != null && infoReachesRemoval[infoIndex])];
			List<(string Need, string Definer, string Name, int InfoStart, int? InfoLine, int DefinerStart, int? DefinerLine)>?[] definerRoutes = new List<(string, string, string, int, int?, int, int?)>?[definerCandidates.Length];
			Parallel2.For(0, definerCandidates.Length, candidateIndex =>
			{
				IWYUInfo info = infoValues[definerCandidates[candidateIndex]];
				HashSet<(string Need, string Definer)>? bounded = null;
				foreach (IWYUIncludeEntry need in info.Includes)
				{
					foreach ((string name, string definer, bool undefiner) in need.EntryUndefinedSpellings)
					{
						if (undefiner || definer == info.File || definer == need.Full
							|| (info.Projected && info.SeenMatchingHeader?.Full != definer && !info.IncludesSeenInFile.Any(seen => seen.Full == need.Full && seen.Line > 0)
								&& plansByFile.TryGetValue(info.File, out PlannedIncludeEdits? ownPlan) && ownPlan.Added.Contains(need.Full))
							|| !infos.TryGetValue(definer, out IWYUInfo? definerInfo) || !EntryUndefinedRowBinds(need, (name, definer, undefiner), RowPostEditClosureOf, RowAsWrittenClosureOf)
							|| !(bounded ??= []).Add((need.Full, definer)))
						{
							continue;
						}
						int definerLine = info.IncludesSeenInFile.Where(seen => seen.Full == definer && seen.Line > 0).Select(seen => seen.Line).DefaultIfEmpty(0).Min();
						VisitMarks marks = visitMarks.Value!;
						if (definerLine == 0
							|| (info.Projected && info.SeenMatchingHeader?.Full != definer && plansByFile.TryGetValue(info.File, out PlannedIncludeEdits? addingPlan)
								&& (addingPlan.ExcusedByAdds.Contains(need.Full) || AddEntersAheadOfDefiner(marks, info, addingPlan, need.Full, definer)
									|| KeptRouteEntersAhead(marks, nodeIndex[info.File], need.Full, definerLine))))
						{
							continue;
						}
						int infoStart = nodeIndex[info.File];
						int? infoLine = FirstRouteLine(marks, infoStart, need.Full, info.IncludesSeenInFile.Select(seen => seen.Line).Where(line => line > 0 && line < definerLine).Distinct().Order());
						int definerStart = -1;
						int? definerRouteLine = null;
						if (infoLine == null)
						{
							definerStart = nodeIndex[definerInfo.File];
							definerRouteLine = FirstRouteLine(marks, definerStart, need.Full, DefinerRouteLines(definerInfo));
						}
						(definerRoutes[candidateIndex] ??= []).Add((need.Full, definer, name, infoStart, infoLine, definerStart, definerRouteLine));
					}
				}
			});
			VisitMarks? serialMarks = null;
			for (int candidateIndex = 0; candidateIndex < definerCandidates.Length; ++candidateIndex)
			{
				if (definerRoutes[candidateIndex] is not List<(string Need, string Definer, string Name, int InfoStart, int? InfoLine, int DefinerStart, int? DefinerLine)> routes)
				{
					continue;
				}
				IWYUInfo info = infoValues[definerCandidates[candidateIndex]];
				foreach ((string need, string definer, string name, int infoStart, int? infoLine, int definerStart, int? definerRouteLine) in routes)
				{
					string[] providers = [need];
					int routeStart = infoStart;
					(int Provider, int Distance)? route = infoLine is int enteredLine ? FindRoute(routeStart, providers, entered => entered == enteredLine) : null;
					if (!route.HasValue)
					{
						routeStart = infoLine == null ? definerStart : nodeIndex[infos[definer].File];
						int? definerLine = infoLine == null ? definerRouteLine : FirstRouteLine(serialMarks ??= new VisitMarks(nodeCount), routeStart, need, DefinerRouteLines(infos[definer]));
						route = definerLine is int definerEnteredLine ? FindRoute(routeStart, providers, entered => entered == definerEnteredLine) : null;
					}
					if (route is not (int provider, int providerDistance))
					{
						logger.LogInformation("{File}: no include enters {Need} ahead of {Definer}, which #defines {Name} it spells", info.File, need, definer, name);
						continue;
					}
					if (providerDistance == 0)
					{
						continue;
					}
					if (explaining)
					{
						keepDependent = info;
						keepNeed = DescribeNeed(providers, $"entered ahead of {definer}, which #defines {name}{(routeStart != infoStart ? " (definer's route)" : "")}");
					}
					KeepRoute(routeStart, provider);
					keptForFiles.Add(info.File);
				}
			}
			logger.LogInformation("Kept {KeptCount} planned include removals that {FileCount} files never rewritten rely on transitively", keptCount, keptForFiles.Count);
		}

		// Index of the last #define or #undef in the first include block that an include after it can rely on, or -1
		internal static int GetLastConfigurationLineInFirstIncludeBlock(string[] lines, out int firstIncludeBlockEnd)
		{
			firstIncludeBlockEnd = lines.Length;
			int result = -1;
			int pendingConfigurationLine = -1;
			int contiguousNonIncludeLineCount = 0;
			bool seenInclude = false;
			for (int index = 0; index < lines.Length; ++index)
			{
				ReadOnlySpan<char> trimmedLine = lines[index].AsSpan().TrimStart();
				ReadOnlySpan<char> directive = trimmedLine;
				bool startsWithHash = directive.Length > 0 && directive[0] == '#';
				if (startsWithHash)
				{
					directive = directive.Slice(1).TrimStart();
				}
				if (!startsWithHash || !directive.StartsWith("include", StringComparison.Ordinal))
				{
					if (!trimmedLine.IsEmpty)
					{
						++contiguousNonIncludeLineCount;
					}
					if (seenInclude && (contiguousNonIncludeLineCount > 10 || trimmedLine.StartsWith("#if", StringComparison.Ordinal)))
					{
						firstIncludeBlockEnd = index;
						break;
					}
					if (startsWithHash && (directive.StartsWith("define", StringComparison.Ordinal) || directive.StartsWith("undef", StringComparison.Ordinal)))
					{
						pendingConfigurationLine = index;
					}
					continue;
				}
				contiguousNonIncludeLineCount = 0;
				seenInclude = true;
				result = pendingConfigurationLine;
				ReadOnlySpan<char> includeSpan = directive.Slice("include".Length).TrimStart();
				if (includeSpan.IsEmpty || (includeSpan[0] != '"' && includeSpan[0] != '<'))
				{
					firstIncludeBlockEnd = index;
					break;
				}
			}
			return result;
		}

		// Index of the last kept #include, after the first include block and before any code, that follows a #define or #undef there and sits in the #if branch of the file's first include, or -1
		static int GetConfiguredIncludeAfterFirstIncludeBlock(string[] lines, int firstIncludeBlockEnd, Func<string, bool> isRemoved)
		{
			int result = -1;
			// Every #if, #elif and #else opens a branch of its own, so an include in another branch at the same depth
			List<int> openBranches = [];
			int nextBranch = 1;
			int firstIncludeBranch = -1;
			bool configured = false;
			for (int index = 0; index < lines.Length; ++index)
			{
				ReadOnlySpan<char> trimmedLine = lines[index].AsSpan().Trim();
				if (trimmedLine.Length > 0 && trimmedLine[0] == '#')
				{
					ReadOnlySpan<char> directive = trimmedLine.Slice(1).TrimStart();
					if (directive.StartsWith("if", StringComparison.Ordinal))
					{
						openBranches.Add(nextBranch++);
					}
					else if (directive.StartsWith("el", StringComparison.Ordinal))
					{
						if (openBranches.Count > 0)
						{
							openBranches[^1] = nextBranch++;
						}
					}
					else if (directive.StartsWith("endif", StringComparison.Ordinal))
					{
						if (openBranches.Count > 0)
						{
							openBranches.RemoveAt(openBranches.Count - 1);
						}
					}
					else if (directive.StartsWith("include", StringComparison.Ordinal))
					{
						int branch = openBranches.Count > 0 ? openBranches[^1] : 0;
						firstIncludeBranch = firstIncludeBranch == -1 ? branch : firstIncludeBranch;
						ReadOnlySpan<char> includeSpan = directive.Slice("include".Length).TrimStart();
						bool quotedOrAngled = !includeSpan.IsEmpty && (includeSpan[0] == '"' || includeSpan[0] == '<');
						if (index >= firstIncludeBlockEnd && configured && quotedOrAngled && branch == firstIncludeBranch && !isRemoved(lines[index]))
						{
							result = index;
						}
					}
					else if (index >= firstIncludeBlockEnd && (directive.StartsWith("define", StringComparison.Ordinal) || directive.StartsWith("undef", StringComparison.Ordinal)))
					{
						configured = true;
					}
					continue;
				}
				bool comment = trimmedLine.StartsWith("//", StringComparison.Ordinal) || trimmedLine.StartsWith("/*", StringComparison.Ordinal) || trimmedLine.StartsWith("*", StringComparison.Ordinal);
				if (index >= firstIncludeBlockEnd && !comment && trimmedLine.IndexOfAny(';', '{', '}') != -1)
				{
					break;
				}
			}
			return result;
		}

		int UpdateFiles(Dictionary<string, IWYUInfo> infos, string platformHeaderName, IReadOnlyList<OpaqueDependent> opaqueDependents, ILogger logger)
		{
			return new IncludeFilesUpdate(this, infos, platformHeaderName, opaqueDependents, logger).Run();
		}

		// One UpdateFiles call: plans the files until their keeps for dependents settle, confirms the plans against the closures they leave, then rewrites and writes the files
		sealed class IncludeFilesUpdate
		{
			readonly IWYUMode _mode;
			readonly Dictionary<string, IWYUInfo> _infos;
			readonly string _platformHeaderName;
			readonly IReadOnlyList<OpaqueDependent> _opaqueDependents;
			readonly ILogger _logger;
			readonly SortedDictionary<string, List<string>>? _sortedLog;
			readonly List<(IWYUInfo, List<string>)> _updatedFiles = []; // <FilePath>, <NewLines>
			readonly HashSet<IWYUFile> _skippedFiles = [];
			int _outOfDateCount;
			// Totals over the updated files, logged as a summary after the parse
			int _statHeadersUpdated;
			int _statCppsUpdated;
			int _statIncludesAdded;
			int _statIncludesRemoved;
			int _statIncludesRemovedTransitive;
			int _statForwardDeclarationsAdded;
			int _statAfterLineFloored;
			int _statAfterLineFiles;
			int _statAfterLineSlotted;
			int _statAfterLineUnslotted;
			int _statUnsatisfiableForwardUses;
			int _statUnsatisfiableForwardFiles;
			uint _filesParseCount;
			int _processSuccess = 1;
			readonly string[] _explainFiles;
			// Files and needs stay as they are through every plan and the write, so each file is read and its delivered needs walked once
			readonly ConcurrentDictionary<IWYUInfo, (string[] Lines, string[] DirectiveLines)> _fileLines = new();
			readonly ConcurrentDictionary<IWYUInfo, HashSet<string>> _deliveredByNeedsOf = new();
			// Set once planning ends: the write judges what an include supplies by the closure the written files leave, not the planned one
			ConcurrentDictionary<IWYUInfo, PlannedIncludeEdits>? _writtenPlans;
			Dictionary<string, List<string>>? _writtenForwardDeclarers;
			readonly ConcurrentDictionary<IWYUInfo, HashSet<string>> _postEditClosures = new();
			readonly ConcurrentDictionary<IWYUInfo, HashSet<string>> _asWrittenClosures = new();
			readonly Dictionary<IWYUInfo, PlannedIncludeEdits> _noPlans = [];
			// A projected file's planned closure holds what its plan writes, inside the update or not
			readonly ConcurrentDictionary<IWYUInfo, PlannedIncludeEdits> _plans = new();
			readonly Dictionary<IWYUInfo, HashSet<string>> _releasedBefore = [];
			readonly List<Process> _p4Processes = [];
			bool _p4Success = true;
			const int MaxP4Processes = 32;

			// Holds one UpdateFiles call of mode over infos
			public IncludeFilesUpdate(IWYUMode mode, Dictionary<string, IWYUInfo> infos, string platformHeaderName, IReadOnlyList<OpaqueDependent> opaqueDependents, ILogger logger)
			{
				_mode = mode;
				_infos = infos;
				_platformHeaderName = platformHeaderName;
				_opaqueDependents = opaqueDependents;
				_logger = logger;
				_sortedLog = mode.Write ? null : [];
				_explainFiles = mode.ExplainFile.Replace('\\', '/').Split(';', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
			}

			// Updates the files; 0 when they are up to date or written, -1 on a failure
			public int Run()
			{
				_logger.LogInformation($"Updating code files (in memory)...");
				PlanUntilKeepsSettle();
				ConfirmPlansAgainstWrittenClosures();
				RewriteFiles();
				// Something went wrong processing code files
				if (_processSuccess == 0)
				{
					return -1;
				}
				LogStats();
				// Wooohoo, all files are up-to-date
				if (_updatedFiles.Count == 0)
				{
					_logger.LogInformation($"All files are up to date!");
					return 0;
				}
				// If we have been logging we can exit now since we don't want to write any files to disk
				if (_sortedLog != null)
				{
					foreach (KeyValuePair<string, List<string>> kv in _sortedLog)
					{
						_logger.LogInformation("{File}", kv.Key);
						foreach (string line in kv.Value)
						{
							_logger.LogInformation("{Line}", line);
						}
						_logger.LogInformation("");
					}
					return 0;
				}
				if (!_mode.NoP4 && !OpenReadOnlyFilesForEdit())
				{
					return -1;
				}
				return WriteFiles();
			}

			// Plans every file, again while the keeps for dependents change
			void PlanUntilKeepsSettle()
			{
				ICollection<IWYUInfo> toPlan = _infos.Values;
				while (toPlan.Count != 0)
				{
					Parallel2.ForEach(toPlan, info =>
					{
						_plans.TryRemove(info, out _);
						try
						{
							UpdateFile(info, _plans);
						}
						catch (Exception)
						{
							// Reported by the rewrite below
						}
					});
					KeepIncludesForDependents(_infos, _plans, _logger, _explainFiles, _opaqueDependents);
					List<IWYUInfo> keepsChanged = [.. _infos.Values.Where(info => info.Projected && RecordPlannedKeeps(info, _plans.TryGetValue(info, out PlannedIncludeEdits? plan) ? plan.Removed : null))];
					toPlan = keepsChanged.Count != 0 ? RecalculateSeenClosures(_infos.Values, keepsChanged, !_mode.RemoveRedundantIncludes) : [];
				}
			}

			// Confirms the plans against the closures the planned files leave once written
			void ConfirmPlansAgainstWrittenClosures()
			{
				// The planned closures claim what each rewritten file needs, so a plan can differ from what the write does against the closures the plans leave
				_writtenPlans = _plans;
				_writtenForwardDeclarers = GetWrittenForwardDeclarers(_infos.Values, _plans);
				Dictionary<string, List<string>> plannedForwardDeclarers = _writtenForwardDeclarers;
				ConcurrentBag<IWYUInfo> diverging = [];
				Parallel2.ForEach(_infos.Values, info =>
				{
					if (info.Projected && PlannedSupplyDiverges(info, PostEditClosureOf, (include, printable) => SuppliesForwardAfterEdits(include, printable, plannedForwardDeclarers, PostEditClosureOf)))
					{
						diverging.Add(info);
					}
				});
				const int MaxConfirmRounds = 8;
				List<IWYUInfo> unconfirmed = ConfirmPlans([.. diverging.OrderBy(info => info.File, StringComparer.Ordinal)], MaxConfirmRounds, ConfirmRound, ReleaseKeeps);
				if (unconfirmed.Count != 0)
				{
					_logger.LogWarning("IWYU plans of {Count} files still changed after {Rounds} rounds of confirming them against the written closures; the next run may plan more edits: {Files}", unconfirmed.Count, MaxConfirmRounds, String.Join(", ", unconfirmed.Select(info => info.File).Take(20)));
				}
			}

			HashSet<string>? PostEditClosureOf(IWYUIncludeEntry include) => ClosureAfterEditsOf(include, _plans, _postEditClosures);

			// Once edits change: the planned closures through a file whose keeps changed are built again, and every rewritten file one of them may excuse for, or one of whose includes reaches a changed file once written, is confirmed again
			List<IWYUInfo> Propagate(HashSet<IWYUInfo> changed, HashSet<IWYUInfo> toReplan)
			{
				List<IWYUInfo> keepsChanged = [.. _infos.Values.Where(info => info.Projected && RecordPlannedKeeps(info, _plans.TryGetValue(info, out PlannedIncludeEdits? plan) ? plan.Removed : null))];
				if (keepsChanged.Count != 0)
				{
					toReplan.UnionWith(RecalculateSeenClosures(_infos.Values, keepsChanged, !_mode.RemoveRedundantIncludes));
				}
				_writtenForwardDeclarers = GetWrittenForwardDeclarers(_infos.Values, _plans);
				HashSet<string> changedFiles = changed.Select(info => info.File).ToHashSet(StringComparer.Ordinal);
				bool ReachesChanged(HashSet<string> closure) => closure.Count < changedFiles.Count ? closure.Any(changedFiles.Contains) : changedFiles.Any(closure.Contains);
				HashSet<IWYUInfo> stale = [.. _postEditClosures.Where(pair => changedFiles.Contains(pair.Key.File) || ReachesChanged(pair.Value)).Select(pair => pair.Key)];
				foreach (IWYUInfo info in stale)
				{
					_postEditClosures.TryRemove(info, out _);
				}
				ConcurrentBag<IWYUInfo> reaching = [];
				Parallel2.ForEach(_infos.Values, info =>
				{
					if (info.Projected && info.Includes.Concat(info.IncludesSeenInFile).Any(include => changedFiles.Contains(include.Full)
						|| (include.Resolved != null ? stale.Contains(include.Resolved) : include.UnrecordedIncludes != null && ReachesChanged(PostEditClosureOf(include)!))))
					{
						reaching.Add(info);
					}
				});
				toReplan.UnionWith(reaching);
				return [.. toReplan.Where(info => info.Projected).OrderBy(info => info.File, StringComparer.Ordinal)];
			}

			List<IWYUInfo>? ConfirmRound(List<IWYUInfo> toConfirm)
			{
				ConcurrentDictionary<IWYUInfo, PlannedIncludeEdits> confirmed = new();
				Parallel2.ForEach(toConfirm, info =>
				{
					try
					{
						UpdateFile(info, confirmed);
					}
					catch (Exception)
					{
						// Reported by the rewrite below
					}
				});
				HashSet<IWYUInfo> changed = [];
				foreach (IWYUInfo info in toConfirm)
				{
					confirmed.TryGetValue(info, out PlannedIncludeEdits? confirmedPlan);
					_plans.TryGetValue(info, out PlannedIncludeEdits? plan);
					if (confirmedPlan == null ? plan != null : !confirmedPlan.SameEdits(plan))
					{
						changed.Add(info);
						if (confirmedPlan == null)
						{
							_plans.TryRemove(info, out _);
						}
						else
						{
							_plans[info] = confirmedPlan;
						}
					}
				}
				if (changed.Count == 0)
				{
					return null;
				}
				// A changed plan may cut a dependent's route; the file keeping one for it changes its edits too
				Dictionary<IWYUInfo, HashSet<string>> keptBefore = _infos.Values.Where(info => info.KeptForDependents is { Count: > 0 }).ToDictionary(info => info, info => new HashSet<string>(info.KeptForDependents!, StringComparer.Ordinal));
				KeepIncludesForDependents(_infos, _plans, _logger, _explainFiles, _opaqueDependents);
				HashSet<IWYUInfo> toReplan = [];
				foreach (IWYUInfo info in _infos.Values)
				{
					if (keptBefore.TryGetValue(info, out HashSet<string>? before) ? info.KeptForDependents == null || !info.KeptForDependents.SetEquals(before) : info.KeptForDependents is { Count: > 0 })
					{
						changed.Add(info);
						toReplan.Add(info);
					}
				}
				return Propagate(changed, toReplan);
			}

			List<IWYUInfo> ReleaseKeeps()
			{
				List<IWYUInfo> released = ReleaseUnneededKeeps(_infos, _plans, _logger, _explainFiles, _opaqueDependents, _releasedBefore);
				return released.Count == 0 ? [] : Propagate([.. released], [.. released]);
			}

			// Rewrites every file in memory against the confirmed plans
			void RewriteFiles()
			{
				Parallel2.ForEach(_infos.Values, info =>
				{
					try
					{
						UpdateFile(info, null);
					}
					catch (IWYUUnsupportedFormattingException ex)
					{
						_logger.LogError(ex, "{Message}", ex.Message);
						Interlocked.Exchange(ref _processSuccess, 0);
					}
					catch (Exception ex)
					{
						_logger.LogError(ex, "Exception while processing {File} {Exception}", info.File, ex.ToString());
						Interlocked.Exchange(ref _processSuccess, 0);
					}
				});
				// Sort for determinism
				_updatedFiles.Sort((a, b) => String.CompareOrdinal(a.Item1.File, b.Item1.File));
			}

			// Logs the totals over the updated files
			void LogStats()
			{
				_logger.LogInformation("Parsed {FilesParseCount} and updated {UpdatedFilesCount} files (Found {OutOfDateCount} .wio files out of date)",
					_filesParseCount,
					_updatedFiles.Count,
					_outOfDateCount);
				_logger.LogInformation(
					"IWYU stats: {UpdatedFilesCount} files to update ({HeadersUpdated} headers, {CppsUpdated} cpps), {IncludesRemoved} includes to remove ({IncludesRemovedTransitive} transitively included), {IncludesAdded} includes to add, {ForwardDeclarationsAdded} forward declarations to add, net {NetIncludes} includes",
					_statHeadersUpdated + _statCppsUpdated,
					_statHeadersUpdated,
					_statCppsUpdated,
					_statIncludesRemoved,
					_statIncludesRemovedTransitive,
					_statIncludesAdded,
					_statForwardDeclarationsAdded,
					_statIncludesAdded - _statIncludesRemoved);
				if (_statAfterLineFloored != 0)
				{
					_logger.LogInformation("IWYU after lines: {AfterLineFloored} includes in {AfterLineFiles} files read their file's own text, {AfterLineSlotted} adds slotted below the last line their text read, {AfterLineUnslotted} with no slot satisfying both bounds",
						_statAfterLineFloored, _statAfterLineFiles, _statAfterLineSlotted, _statAfterLineUnslotted);
				}
				if (_statUnsatisfiableForwardUses != 0)
				{
					_logger.LogWarning("{UnsatisfiableForwardUses} unsatisfiable forward uses in source files ({UnsatisfiableForwardFiles} files, memberless namespace uses in headers included): no kept include supplies their declaration and no include of a provider is added, so each file is written without it",
						_statUnsatisfiableForwardUses, _statUnsatisfiableForwardFiles);
				}
			}

			// Opens the read-only files to update for edit in P4; false when an edit failed
			bool OpenReadOnlyFilesForEdit()
			{
				List<IWYUInfo> readOnlyFileInfos = [];
				foreach ((IWYUInfo info, List<string> newLines) in _updatedFiles)
				{
					if (new FileInfo(info.File).IsReadOnly)
					{
						readOnlyFileInfos.Add(info);
					}
				}
				if (readOnlyFileInfos.Count > 0 && LoreWorkspace.IsLore)
				{
					foreach (IWYUInfo info in readOnlyFileInfos)
					{
						LoreWorkspace.MakeWritable(new FileReference(info.File));
					}
				}
				else if (readOnlyFileInfos.Count > 0)
				{
					// Check out files in batches
					_logger.LogInformation("Opening {ReadOnlyCount} files for edit in P4...", readOnlyFileInfos.Count);
					int showCount = 8;
					foreach (IWYUInfo info in readOnlyFileInfos)
					{
						_logger.LogInformation("   edit {IWYUFilePath}", info.File);
						if (--showCount == 0)
						{
							break;
						}
					}
					if (readOnlyFileInfos.Count > 5)
					{
						_logger.LogInformation("   ... and {RemainingReadOnlyCount} more.", readOnlyFileInfos.Count - 5);
					}
					// Each p4 command costs a server round trip and the server takes a client's commands one at a time, so the files go in a few argument files, each one p4 process sending them in large batches
					List<string> editFiles = [.. readOnlyFileInfos.Where(info => !_skippedFiles.Contains(info.Source!)).Select(info => info.File)];
					const int MaxEditProcesses = 4;
					const int MinFilesPerEditProcess = 1000;
					int editProcessCount = Math.Clamp(editFiles.Count / MinFilesPerEditProcess, 1, MaxEditProcesses);
					int filesPerEditProcess = (editFiles.Count + editProcessCount - 1) / editProcessCount;
					List<string> editListFiles = [];
					try
					{
						for (int start = 0; start < editFiles.Count; start += filesPerEditProcess)
						{
							string editListFile = Path.Combine(Path.GetTempPath(), $"UBT-IWYU-edit-{Environment.ProcessId}-{editListFiles.Count}.txt");
							File.WriteAllLines(editListFile, editFiles.Skip(start).Take(filesPerEditProcess));
							editListFiles.Add(editListFile);
							AddP4Process($"-q -b 1000 -x \"{editListFile}\" edit");
						}
						// Waiting for edit
						if (!WaitForP4())
						{
							return false;
						}
					}
					finally
					{
						foreach (string editListFile in editListFiles)
						{
							File.Delete(editListFile);
						}
					}
				}
				return true;
			}

			void WaitForOldestP4()
			{
				Process p4Process = _p4Processes[0];
				_p4Processes.RemoveAt(0);
				p4Process.WaitForExit();
				if (p4Process.ExitCode != 0)
				{
					_p4Success = false;
					_logger.LogError("p4 edit failed - {P4Arguments}", p4Process.StartInfo.Arguments);
				}
				p4Process.Close();
			}

			void AddP4Process(string arguments)
			{
				if (_p4Processes.Count >= MaxP4Processes)
				{
					WaitForOldestP4();
				}
				Process process = new();
				process.StartInfo.WindowStyle = ProcessWindowStyle.Hidden;
				process.StartInfo.CreateNoWindow = true;
				process.StartInfo.FileName = OperatingSystem.IsWindows() ? "p4.exe" : "p4";
				process.StartInfo.Arguments = arguments;
				process.Start();
				_p4Processes.Add(process);
			}

			bool WaitForP4()
			{
				while (_p4Processes.Count > 0)
				{
					WaitForOldestP4();
				}
				bool success = _p4Success;
				_p4Success = true;
				return success;
			}

			// Writes the updated files, reverting the sources of any that fail; 0 on success, -1 on a failure
			int WriteFiles()
			{
				bool writeSuccess = true;
				_logger.LogInformation("Writing {WriteCount} files to disk...", _updatedFiles.Count);
				// Every file is written once and on its own, so they go in parallel; a failed source is reverted once all are written
				object skippedFilesLock = new();
				List<IWYUFile> failedSources = [];
				Parallel.ForEach(_updatedFiles, update =>
				{
					(IWYUInfo info, List<string> newLines) = update;
					lock (skippedFilesLock)
					{
						if (_skippedFiles.Contains(info.Source!))
						{
							return;
						}
					}
					try
					{
						WriteAllLinesRetrying(info.File, newLines, _logger);
					}
					catch (Exception e)
					{
						_logger.LogError("Failed to write {IWYUFilePath}: {Message} - File will be reverted", info.File, e.Message);
						lock (skippedFilesLock)
						{
							// In case other entries from same file is queued
							if (_skippedFiles.Add(info.Source!))
							{
								failedSources.Add(info.Source!);
							}
							writeSuccess = false;
						}
					}
				});
				if (!writeSuccess)
				{
					foreach (IWYUFile failedSource in failedSources)
					{
						if (LoreWorkspace.IsLore)
						{
							_logger.LogError("Lore workspace: not reverted, restore with 'lore reset': {Files}", String.Join(' ', failedSource.Files.Select(f => f.File)));
						}
						else
						{
							AddP4Process($"revert {String.Join(' ', failedSource.Files.Select(f => f.File))}");
						}
					}
				}
				// Waiting for reverts
				if (!WaitForP4() || !writeSuccess)
				{
					return -1;
				}
				_logger.LogInformation($"Done!");
				return 0;
			}

			// With Plans set, only records which seen includes the rewrite would remove and which includes it would add. movedBeforeLines holds the lines moved includes named in a Before are written above, once an earlier pass decided those moves
			void UpdateFile(IWYUInfo info, ConcurrentDictionary<IWYUInfo, PlannedIncludeEdits>? plans, IReadOnlyDictionary<string, int>? movedBeforeLines = null)
				=> new IncludeFileUpdate(this, info, plans, movedBeforeLines).Run();

			// One file's update; its phases share what the update decides about the file
			sealed class IncludeFileUpdate
			{
				readonly IncludeFilesUpdate _files;
				readonly IWYUMode _mode;
				readonly IWYUInfo _info;
				readonly ConcurrentDictionary<IWYUInfo, PlannedIncludeEdits>? _plans;
				readonly IReadOnlyDictionary<string, int>? _movedBeforeLines;
				// What the phases decide and edit, set again when the needs are decided again
				StringBuilder? _explain;
				bool _isCpp;
				bool _isInternal;
				string _matchingH = null!;
				Func<IWYUIncludeEntry, HashSet<string>?>? _postEditClosureOf;
				Func<IWYUIncludeEntry, string, bool>? _forwardAfterEdits;
				HashSet<string>? _beforesNotKept;
				HashSet<string>? _carrierExcusers;
				int _explainDecideStart;
				Dictionary<string, string> _transitivelyIncluded = null!;
				SortedSet<string> _cleanedupIncludes = null!;
				Dictionary<string, string> _cleanedupIncludePaths = null!;
				SortedSet<string> _forwardDeclarationsToAdd = null!;
				Dictionary<string, int[][]> _forwardUseChains = null!;
				Dictionary<string, int>? _requiredBeforeLines;
				HashSet<string> _liveIncludePaths = null!;
				List<IWYUIncludeEntry> _excusingIncludes = null!;
				HashSet<string>? _deliveredByNeeds;
				List<IWYUIncludeEntry>? _excusingCarriers;
				Dictionary<string, IWYUIncludeEntry>? _needsByFull;
				string[] _existingLines = null!;
				string[] _directiveLines = null!;
				Dictionary<string, int> _spelledLines = null!;
				int _spelledMatchingHeaderLine;
				int _firstCodeLine;
				int _includeBlockCodeLine;
				int[] _conditionalBlocks = null!;
				List<int> _blockParents = null!;
				int _codeBlock;
				int _addedBlock;
				int _addChainBlock;
				Dictionary<string, int>? _generatedSourceRequiredLines;
				Dictionary<string, (int DefinitionLine, string[] Definers)>? _entryStateBounds;
				Dictionary<string, string[]>? _addedEntryStateDefiners;
				Dictionary<string, int>? _excusedRequiredLines;
				Dictionary<string, int>? _excuserFloors;
				Dictionary<string, string>? _excusingAdds;
				Dictionary<string, List<string>>? _keptAsWrittenExcuses;
				HashSet<string> _keptIncludePaths = null!;
				HashSet<string> _undecidedIncludePaths = null!;
				HashSet<string>? _beforesAssumedKept;
				Dictionary<string, int>? _normalGroupAddLines;
				Dictionary<(string Before, int EntryLine), int>? _followingGroupAddLines;
				Dictionary<(string Add, int RequiredBeforeLine, int NormalGroupLine, int PredecessorFloor), int>? _addWrittenLines;
				Dictionary<string, List<string>>? _writtenPredecessors;
				bool _writtenPredecessorsRead;
				Dictionary<string, (int DefinitionLine, string[] Definers)>? _retainedEntryStateBounds;
				Dictionary<string, string?>? _firstEnterers;
				(Func<string, string?> EntererOf, Func<string, int> EntererLineOf, Func<string, int> BoundingLineOf)? _needEnterers;
				Func<string, string, string, bool>? _suppliesFirstOnceWrittenOf;
				Dictionary<string, int>? _conditionalAddBlocks;
				Dictionary<int, int> _addedBlocksByRequiredLine = null!;
				Dictionary<int, (ConditionElement[]? Chain, int OpeningLine)>? _blockChains;
				Dictionary<IWYUIncludeEntry, (ConditionElement[]? Chain, int LastConditionLine)>? _useChains;
				HashSet<string> _unplacedIncludes = null!;
				Dictionary<string, ConditionalIncludePlacement>? _conditionalPlacements;
				List<(string Full, ConditionalIncludePlacement Placement)>? _extraConditionalPlacements;
				HashSet<int> _computedIncludeLines = null!;
				int _matchingHeaderLine;
				int _addGroupBlockEnd;
				Dictionary<string, int>? _addFloorLines;
				Dictionary<string, (int UndefinitionLine, string[] Undefiners)>? _excuseEntryStateFloors;
				List<(string Full, string Quoted, string Decision, List<string> Details)>? _explainNeeds;
				Dictionary<string, string>? _explainKeptBy;
				Dictionary<string, string>? _explainDroppedBy;
				Dictionary<string, string>? _explainSpelledKeeps;
				Dictionary<string, (ConditionElement[] Chain, int OpeningLine)>? _keptConditionalAdds;
				Dictionary<string, (int UndefinitionLine, string[] Undefiners)>? _entryStateFloors;
				Dictionary<string, List<string>>? _predecessorsByInclude;
				SortedDictionary<string, string> _linesToRemove = null!;
				SortedSet<string> _includesToAdd = null!;
				bool _hasIncludes;
				string? _firstForwardDeclareLine;
				HashSet<string> _seenIncludes = null!;
				Dictionary<string, string> _seenIncludePaths = null!;
				HashSet<int>? _seenLines;
				HashSet<int> _removedLineIndexes = null!;
				HashSet<string>? _movedIncludes;
				bool _forceKeepScope;
				bool _errorOnMoreIncludes;
				int _lineIndex;
				bool _containsApi;
				bool _lookForApi;
				int _includeCounter;
				int _matchingHeaderLineIndex;
				List<(int LineIndex, string Include)>? _untakenBranchIncludes;
				List<(int Opener, int Closer)> _platformTypesPairLines = null!;
				SortedSet<string> _linesToAdd = null!;
				Dictionary<int, string>? _replacedPlatformTypesLines;
				Dictionary<int, string>? _platformTypesClosersAfter;
				PendingPlatformTypesClosers? _pendingPlatformTypesClosers;
				List<string> _platformTypesCloserLines = null!;
				Dictionary<string, List<string>>? _linePredecessors;
				Dictionary<string, int>? _lineFloors;
				Dictionary<string, int>? _afterLineFloors;
				List<(string Line, ConditionalIncludePlacement Placement)>? _conditionalLines;
				List<string> _newLines = null!;
				List<string> _linesRemoved = null!;

				// Holds the update of info; with plans set it only records the edits the rewrite would make
				public IncludeFileUpdate(IncludeFilesUpdate files, IWYUInfo info, ConcurrentDictionary<IWYUInfo, PlannedIncludeEdits>? plans, IReadOnlyDictionary<string, int>? movedBeforeLines)
				{
					_files = files;
					_mode = files._mode;
					_info = info;
					_plans = plans;
					_movedBeforeLines = movedBeforeLines;
				}

				// Updates the file, or with plans set records its edits
				public void Run()
				{
					if (!Begin())
					{
						return;
					}
					// A need placed above an add that was not kept, or a carrier kept as an excuser, has the needs decided again
					while (!DecideNeeds())
					{
					}
					ReadAddsThroughDeliveringAdds();
					DropNeedsDeliveredByKeptCarriers();
					PlanForwardDeclarations();
					StartLineScan();
					if (!ScanIncludeLines())
					{
						return;
					}
					KeepPlatformHeaderForApi();
					KeepPlatformTypesPairs();
					RemoveUntakenBranchCopies();
					ClearMoveOnlyEdits();
					if (!EditsRemain())
					{
						return;
					}
					FlushExplain(_plans != null ? "planned" : "rewritten");
					if (_plans != null)
					{
						StorePlan();
						return;
					}
					PrepareAddedLines();
					PrepareLineFloors();
					CountAndLogEdits();
					CollectConditionalLines();
					_newLines = new(_existingLines.Length);
					_linesRemoved = [];
					if (!_hasIncludes)
					{
						EditFileWithoutIncludes();
					}
					else
					{
						EditIncludeLines();
					}
					AddDeprecationScope();
					RemoveCreatedBlankLinePairs(_existingLines, _newLines);
					lock (_files._updatedFiles)
					{
						_files._updatedFiles.Add(new(_info, _newLines));
					}
				}

				// Starts the explain and the per-file state; false when the file is not projected
				bool Begin()
				{
					_explain = null;
					if (_files._explainFiles.Any(e => _info.File.Contains(e, StringComparison.OrdinalIgnoreCase)))
					{
						_explain = new();
						_explain.AppendLine($"--- explain {_info.File} --- Projected={_info.Projected} RewrittenThisPass={_info.RewrittenThisPass} Phase={(_plans != null ? "plan" : "write")}");
					}
					if (!_info.Projected)
					{
						if (_explain != null)
						{
							_files._logger.LogInformation("{Explain}", _explain.Append($"  outcome {_info.GeneratedContentOutcome ?? (IsEnteredInMoreThanOneLanguage(_info) ? "skipped-entered-as-c-and-cpp" : "not-rewritten")}").ToString());
						}
						return false;
					}
					_isCpp = _info.IsCpp;
					_isInternal = _info.File.Contains("/Internal/", StringComparison.Ordinal);
					if (_plans == null && _movedBeforeLines == null)
					{
						Interlocked.Increment(ref _files._filesParseCount);
					}
					_matchingH = "";
					if (_isCpp)
					{
						int lastSlash = _info.File.LastIndexOf('/') + 1;
						_matchingH = String.Concat(_info.File.AsSpan(lastSlash, _info.File.Length - lastSlash - 4), ".h");
					}
					// Once planning ends, the plans confirmed and the write check a supply against each include's post-edit closure as well; planning keeps to the planned closures
					_postEditClosureOf = null;
					_forwardAfterEdits = null;
					if (_files._writtenPlans is { } editPlans && _files._writtenForwardDeclarers is { } declarers)
					{
						// The plans hold still while the file is updated, so an include without a record walks its graph once
						Dictionary<List<IWYUIncludeEntry>, HashSet<string>?> unrecordedClosures = new(ReferenceEqualityComparer.Instance);
						_postEditClosureOf = closureEntry => ClosureAfterEditsOf(closureEntry, editPlans, _files._postEditClosures, unrecordedClosures);
						_forwardAfterEdits = (closureEntry, printable) => SuppliesForwardAfterEdits(closureEntry, printable, declarers, _postEditClosureOf);
					}
					// Adds a need was placed above while undecided, then not kept; the needs are decided again without them
					_beforesNotKept = null;
					// Spelled includes kept only to carry an unspelled external that reach a kept need; the needs are decided again with them as excusers
					_carrierExcusers = null;
					_explainDecideStart = _explain?.Length ?? 0;
					return true;
				}

				HashSet<string>? AsWrittenClosureOf(IWYUIncludeEntry closureEntry) => ClosureAfterEditsOf(closureEntry, _files._noPlans, _files._asWrittenClosures);

				// Decides which needs are kept; false when they are decided again
				bool DecideNeeds()
				{
					StartDecision();
					PlaceConditionalAdds();
					DecideEachNeed();
					// A need placed above an add before it was decided is decided again if the add was not kept, as the next run sees it absent
					if (AddBeforesNotKept(_beforesAssumedKept, _keptIncludePaths, ref _beforesNotKept))
					{
						return false;
					}
					KeepSeenIncludes();
					return KeepUnspelledExternals();
				}

				// Reads the file and the needs, and resets what the decision of the needs builds
				void StartDecision()
				{
					_transitivelyIncluded = [];
					_cleanedupIncludes = [];
					_cleanedupIncludePaths = [];
					_forwardDeclarationsToAdd = [];
					_forwardUseChains = [];
					_requiredBeforeLines = null;
					// Includes still going to be written; only these may excuse another, so nothing is skipped in favor of a header that is itself skipped
					_liveIncludePaths = [];
					_excusingIncludes = GetExcusingIncludes(_info, !_mode.RemoveRedundantIncludes, _carrierExcusers);
					_deliveredByNeeds = null;
					// The carrier excusers that excused a need, written whichever externals they carry once decided again
					_excusingCarriers = null;
					int ownExcusingCount = _info.Includes.Count + (_info.SeenMatchingHeader != null ? 1 : 0);
					for (int index = 0; index < _excusingIncludes.Count; ++index)
					{
						IWYUIncludeEntry recommended = _excusingIncludes[index];
						bool skipped = _info.File == recommended.Full || (_isCpp && IsUhtGeneratedHeader(recommended.Full));
						// A redundant seen include is live only if the redundant-seen step below writes it, by the same delivered-by-needs test
						if (!skipped && index >= ownExcusingCount && _carrierExcusers?.Contains(recommended.Full) != true)
						{
							skipped = !IsKeptRedundantSeen(_info, recommended, _deliveredByNeeds ??= _files._deliveredByNeedsOf.GetOrAdd(_info, GetDeliveredByNeeds));
						}
						if (!skipped)
						{
							_liveIncludePaths.Add(recommended.Full);
						}
					}
					_needsByFull = _info.HasNeeds ? _info.Includes.DistinctBy(need => need.Full).ToDictionary(need => need.Full) : null;
					(_existingLines, _directiveLines) = _files._fileLines.GetOrAdd(_info, read =>
					{
						string[] lines = File.ReadAllLines(read.File);
						return (lines, MaskBlockCommentLines(lines));
					});
					CutConditionsAtSiblingBranches(_directiveLines, _info.Includes);
					_spelledLines = GetSpelledIncludeLines(_directiveLines, _info.IncludesSeenInFile);
					_spelledMatchingHeaderLine = _isCpp ? GetMatchingHeaderLine(_spelledLines, _matchingH) : 0;
					_firstCodeLine = GetFirstCodeLine(_existingLines);
					_includeBlockCodeLine = GetIncludeBlockCodeLine(_existingLines, _directiveLines, _firstCodeLine);
					_conditionalBlocks = GetConditionalBlocks(_directiveLines, out _blockParents);
					_codeBlock = GetCodeEnclosingBlock(_existingLines, _conditionalBlocks, _blockParents);
					_addedBlock = GetAddedIncludeBlock(_spelledLines, _conditionalBlocks, _includeBlockCodeLine);
					_addChainBlock = GetAddChainBlock(_codeBlock, _addedBlock, _blockParents);
					_generatedSourceRequiredLines = GetGeneratedSourceRequiredLines(_info, _directiveLines, _spelledLines);
					_entryStateBounds = GetEntryStateBounds(_info, _directiveLines, _postEditClosureOf, AsWrittenClosureOf);
					_addedEntryStateDefiners = GetAddedEntryStateDefiners(_info, _postEditClosureOf, AsWrittenClosureOf);
					// An excuser stays above the excused one's required line too, so only an include placed above that can excuse it in turn
					_excusedRequiredLines = null;
					// The old line index of the spelled excuser an add bounding an excused need's required line is written below
					_excuserFloors = null;
					// For each need an add excuses, the add that excuses it
					_excusingAdds = null;
					// The needs each spelled include the records keep as written excuses
					_keptAsWrittenExcuses = null;
					_keptIncludePaths = [];
					_undecidedIncludePaths = [.. _info.Includes.Select(include => include.Full)];
					_beforesAssumedKept = null;
					_normalGroupAddLines = null;
					_followingGroupAddLines = null;
					_addWrittenLines = null;
					// The includes that have to precede each need once written, by full path, as UpdateFile reads them for the needs it keeps
					_writtenPredecessors = null;
					_writtenPredecessorsRead = false;
					// A need a spelled include still enters where it first entered as written keeps its entry state, so only the file's own #define bounds it there
					_retainedEntryStateBounds = _entryStateBounds?.ToDictionary(pair => pair.Key, pair => (pair.Value.DefinitionLine, Array.Empty<string>()));
					_firstEnterers = null;
					_needEnterers = null;
					// At write time, a supplier inside which the file once written first reads an unspelled before of a need enters the need ahead of it
					_suppliesFirstOnceWrittenOf = _postEditClosureOf is { } writtenClosureOf
						? (supplier, need, before) => SuppliesFirstOnceWritten(_info, _spelledLines, supplier, need, before, writtenClosureOf) : null;
					_conditionalAddBlocks = null;
					_addedBlocksByRequiredLine = [];
					// An include in a branch whose condition every use of an add meets excuses the add
					_blockChains = null;
					_useChains = null;
				}

				int PredecessorSlotFloorOf(string add, string decided)
				{
					if (!_writtenPredecessorsRead)
					{
						_writtenPredecessorsRead = true;
						Dictionary<string, string> needPaths = [];
						foreach (IWYUIncludeEntry include in _info.Includes)
						{
							needPaths.TryAdd(include.Full, include.Full);
						}
						_writtenPredecessors = GetKeptPredecessors(_info.Includes, needPaths,
							include => _spelledLines.ContainsKey(include.Full) ? null : _postEditClosureOf != null ? _postEditClosureOf(include) : SeenClosureOf(include, false), GetEntryStateFloors(_info, _directiveLines), _addedEntryStateDefiners);
					}
					return GetPredecessorSlotFloor(_writtenPredecessors?.GetValueOrDefault(add), _spelledLines, decided, _keptIncludePaths, _undecidedIncludePaths, _beforesNotKept, ref _beforesAssumedKept);
				}

				bool IsRetainedEntry(string excuser, IWYUIncludeEntry excused)
				{
					if (_entryStateBounds?.ContainsKey(excused.Full) != true || !_spelledLines.ContainsKey(excuser))
					{
						return false;
					}
					_firstEnterers ??= [];
					if (!_firstEnterers.TryGetValue(excused.Full, out string? firstEnterer))
					{
						_firstEnterers[excused.Full] = firstEnterer = GetFirstAsWrittenEnterer(_info, _spelledLines, excused.Full);
					}
					return firstEnterer == excuser;
				}

				(Func<string, string?> EntererOf, Func<string, int> EntererLineOf, Func<string, int> BoundingLineOf) FirstEnterers()
					=> _needEnterers ??= GetFirstEnterers(_info, _spelledLines, _spelledMatchingHeaderLine, _postEditClosureOf, AsWrittenClosureOf);

				string? EntererOf(string need) => FirstEnterers().EntererOf(need);

				int EntererLineOf(string need) => FirstEnterers().EntererLineOf(need);

				int BoundingLineOf(string need) => FirstEnterers().BoundingLineOf(need);

				bool IsEnteredByAdd(string entry, string add) => _needsByFull != null && _needsByFull.TryGetValue(add, out IWYUIncludeEntry? addEntry)
					&& IsEnteredBySupplierAdd(entry, add, _spelledLines, _postEditClosureOf != null ? _postEditClosureOf(addEntry) : SeenClosureOf(addEntry, false));

				int RequiredBeforeLineOf(IWYUIncludeEntry entry, bool retainedEntry = false, string? supplier = null, int? ownRequiredBeforeLine = null,
					List<(string Add, int WrittenLine)>? boundingAdds = null, Func<string, string, string, bool>? suppliesFirst = null)
				{
					// An add supplying the entry through its own closure enters it ahead of its text, so it doesn't bound the entry as one of its befores
					bool addSupplierEnters = supplier != null && IsEnteredByAdd(entry.Full, supplier);
					int requiredBeforeLine = GetRequiredBeforeLine(entry, _generatedSourceRequiredLines, _spelledLines, _movedBeforeLines, retainedEntry ? _retainedEntryStateBounds : _entryStateBounds,
						_spelledLines.ContainsKey(entry.Full) ? null : before => addSupplierEnters && before == supplier ? 0 : GetUnspelledBeforeLine(entry.Full, before, supplier, EntererOf, BoundingLineOf, suppliesFirst ?? _suppliesFirstOnceWrittenOf), ownRequiredBeforeLine,
						supplier, EntererOf);
					// A need written before an add kept, or not decided yet, goes above the line that add is written at, as it will once the add is spelled
					string[]? addedDefiners = _addedEntryStateDefiners?.GetValueOrDefault(entry.Full);
					foreach (string before in addedDefiners != null ? entry.Before.Concat(addedDefiners) : entry.Before)
					{
						if (addSupplierEnters && before == supplier && addedDefiners?.Contains(before) != true)
						{
							continue;
						}
						if (before != entry.Full && !_spelledLines.ContainsKey(before)
							&& (_keptIncludePaths.Contains(before) || (_undecidedIncludePaths.Contains(before) && _beforesNotKept?.Contains(before) != true))
							&& _needsByFull != null && _needsByFull.TryGetValue(before, out IWYUIncludeEntry? add))
						{
							if (!_keptIncludePaths.Contains(before))
							{
								(_beforesAssumedKept ??= []).Add(before);
							}
							int addLine = GetBoundingAddRequiredBeforeLine(add, _generatedSourceRequiredLines, _spelledLines, _movedBeforeLines, _entryStateBounds, EntererOf, BoundingLineOf,
								_excusedRequiredLines?.GetValueOrDefault(before) ?? 0);
							_normalGroupAddLines ??= [];
							int matchingHeaderIndex = _isCpp ? _spelledMatchingHeaderLine - 1 : -1;
							string addText = "#include " + (add.System ? $"<{add.Printable}>" : $"\"{add.Printable}\"");
							if (!_normalGroupAddLines.TryGetValue(before, out int normalGroupLine))
							{
								_normalGroupAddLines[before] = normalGroupLine = GetNormalGroupAddLine(_directiveLines, _conditionalBlocks, _blockParents, _codeBlock, _isCpp, matchingHeaderIndex, _includeBlockCodeLine, addText);
							}
							// A spelled need stays where it is when the add slots below it, as UpdateFile slots an add after the spelled includes it follows
							if (_spelledLines.TryGetValue(entry.Full, out int entryLine) && normalGroupLine > 0 && normalGroupLine <= entryLine)
							{
								_followingGroupAddLines ??= [];
								if (!_followingGroupAddLines.TryGetValue((before, entryLine), out int followingLine))
								{
									_followingGroupAddLines[(before, entryLine)] = followingLine = GetNormalGroupAddLine(_directiveLines, _conditionalBlocks, _blockParents, _codeBlock, _isCpp, matchingHeaderIndex, _includeBlockCodeLine, addText, entryLine - 1);
								}
								if (followingLine > entryLine)
								{
									normalGroupLine = followingLine;
								}
							}
							_addWrittenLines ??= [];
							int predecessorFloor = PredecessorSlotFloorOf(before, entry.Full);
							if (!_addWrittenLines.TryGetValue((before, addLine, normalGroupLine, predecessorFloor), out int writtenLine))
							{
								_addWrittenLines[(before, addLine, normalGroupLine, predecessorFloor)] = writtenLine = GetAddWrittenLine(_directiveLines, _conditionalBlocks, _blockParents, addLine, normalGroupLine,
									matchingHeaderIndex, addText, _isCpp, predecessorFloor);
							}
							addLine = writtenLine;
							boundingAdds?.Add((before, addLine));
							requiredBeforeLine = GetExcuserRequiredBeforeLine(requiredBeforeLine, addLine);
						}
					}
					return GetExcuserRequiredBeforeLine(requiredBeforeLine, _excusedRequiredLines?.GetValueOrDefault(entry.Full) ?? 0);
				}

				// The beforesAssumedKept additions of RequiredBeforeLineOf(entry), without its line
				void NoteBeforesAssumedKept(IWYUIncludeEntry entry)
				{
					foreach (string before in _addedEntryStateDefiners?.GetValueOrDefault(entry.Full) is string[] addedDefiners ? entry.Before.Concat(addedDefiners) : entry.Before)
					{
						if (before != entry.Full && !_spelledLines.ContainsKey(before)
							&& (_keptIncludePaths.Contains(before) || (_undecidedIncludePaths.Contains(before) && _beforesNotKept?.Contains(before) != true)) && _needsByFull != null && _needsByFull.ContainsKey(before))
						{
							if (!_keptIncludePaths.Contains(before))
							{
								(_beforesAssumedKept ??= []).Add(before);
							}
							PredecessorSlotFloorOf(before, entry.Full);
						}
					}
				}

				void NoteExcused(IWYUIncludeEntry excuser, IWYUIncludeEntry excused)
				{
					int excuserLine = RequiredBeforeLineOf(excuser);
					int line = GetExcuserRequiredBeforeLine(excuserLine, RequiredBeforeLineOf(excused, IsRetainedEntry(excuser.Full, excused), excuser.Full));
					if (line != excuserLine)
					{
						(_excusedRequiredLines ??= [])[excuser.Full] = line;
					}
					// The adds bounding the excused one's required line stay below the spelled excuser, where the excuse took them to be written
					if (_spelledLines.TryGetValue(excuser.Full, out int spelledLine))
					{
						List<(string Add, int WrittenLine)> boundingAdds = [];
						ExcusedRequiredBeforeLineOf(excuser, excused, boundingAdds);
						HoldAddsBelowExcuser(spelledLine, _conditionalBlocks[spelledLine - 1], boundingAdds, AddedBlockAt, _excuserFloors ??= []);
						if (_info.KeptAsWritten?.Contains(excuser.Full) == true)
						{
							_keptAsWrittenExcuses ??= [];
							if (!_keptAsWrittenExcuses.TryGetValue(excuser.Full, out List<string>? excusedFulls))
							{
								_keptAsWrittenExcuses[excuser.Full] = excusedFulls = [];
							}
							excusedFulls.Add(excused.Full);
						}
					}
					else
					{
						(_excusingAdds ??= [])[excused.Full] = excuser.Full;
					}
				}

				int AddedBlockOf(IWYUIncludeEntry entry)
				{
					if (_conditionalAddBlocks != null && _conditionalAddBlocks.TryGetValue(entry.Full, out int block))
					{
						return block;
					}
					return AddedBlockAt(RequiredBeforeLineOf(entry));
				}

				int AddedBlockAt(int requiredBeforeLine)
				{
					if (!_addedBlocksByRequiredLine.TryGetValue(requiredBeforeLine, out int block))
					{
						_addedBlocksByRequiredLine[requiredBeforeLine] = block = GetAddedIncludeBlock(_directiveLines, _conditionalBlocks, _blockParents, requiredBeforeLine, _addedBlock);
					}
					return block;
				}

				int BlockOf(IWYUIncludeEntry entry) => _spelledLines.TryGetValue(entry.Full, out int line) ? _conditionalBlocks[line - 1] : AddedBlockOf(entry);

				bool ExcusesFrom(IWYUIncludeEntry excuser, IWYUIncludeEntry excused)
				{
					int excuserBlock = BlockOf(excuser);
					bool excusedIsSpelled = _spelledLines.ContainsKey(excused.Full);
					if (ExcusesFromBlock(excuserBlock, BlockOf(excused), excusedIsSpelled, _codeBlock, _blockParents))
					{
						// A spelled include dropped for an excuser in its own branch must stay excused, or the next run adds it back
						return !excusedIsSpelled || excuserBlock == 0 || ExcusesFromBlock(excuserBlock, AddedBlockOf(excused), false, _codeBlock, _blockParents)
							|| ExcusesUsesFromBranch(excuserBlock, excused);
					}
					return !excusedIsSpelled && excuserBlock != 0 && ExcusesUsesFromBranch(excuserBlock, excused);
				}

				bool ExcusesUsesFromBranch(int excuserBlock, IWYUIncludeEntry excused)
				{
					if (excused.ConditionLines.Length == 0 && excused.ConditionChains.Length <= 1)
					{
						return false;
					}
					_blockChains ??= [];
					if (!_blockChains.TryGetValue(excuserBlock, out (ConditionElement[]? Chain, int OpeningLine) block))
					{
						ConditionElement[]? chain = GetBlockConditionChain(_directiveLines, _conditionalBlocks, _blockParents, excuserBlock, out int openingLine);
						_blockChains[excuserBlock] = block = (chain, openingLine);
					}
					if (block.Chain == null)
					{
						return false;
					}
					_useChains ??= new(ReferenceEqualityComparer.Instance);
					if (!_useChains.TryGetValue(excused, out (ConditionElement[]? Chain, int LastConditionLine) use))
					{
						ConditionElement[]? chain = GetAddConditionChain(_directiveLines, _conditionalBlocks, _blockParents, 0, excused.ConditionLines, excused.ConditionChains, out int lastConditionLine);
						_useChains[excused] = use = (chain, lastConditionLine);
					}
					return (use.Chain != null && IsConditionImpliedByUse(_directiveLines, block.Chain, block.OpeningLine, use.Chain, use.LastConditionLine))
						|| IsConditionImpliedByEveryUse(_directiveLines, _conditionalBlocks, _blockParents, block.Chain, block.OpeningLine, excused.ConditionChains);
				}

				// Places the adds a conditional use needs inside its branch
				void PlaceConditionalAdds()
				{
					_unplacedIncludes = [];
					foreach ((string full, int line) in _spelledLines)
					{
						if (line >= _firstCodeLine || !IsSameOrNestedBlock(_codeBlock, _conditionalBlocks[line - 1], _blockParents))
						{
							_unplacedIncludes.Add(full);
						}
					}
					// An add whose every use is conditional goes into a branch with the same condition chain, and is unplaced like a spelled one
					_conditionalPlacements = null;
					_extraConditionalPlacements = null;
					List<(int Line, IWYUIncludeEntry Include)>? branchSuppliers = GetSpelledIncludesByLine(_spelledLines, [.. _excusingIncludes, .. _info.IncludesSeenInFile]);
					if (!branchSuppliers.Exists(spelled => !IsSameOrNestedBlock(_codeBlock, _conditionalBlocks[spelled.Line - 1], _blockParents)))
					{
						branchSuppliers = null;
					}
					if (branchSuppliers != null || _info.Includes.Exists(include => include.ConditionLines.Length != 0 || include.ConditionChains.Length > 1))
					{
						Dictionary<string, (List<(ConditionElement[] Chain, int LastConditionLine)> Chains, string Key, int RequiredBeforeLine, bool IntoRequiredBranch)> conditionalAdds = [];
						HashSet<string> unconditionalAdds = [];
						Dictionary<string, int>? supplierLines = null;
						foreach (IWYUIncludeEntry include in _info.Includes)
						{
							if (_spelledLines.ContainsKey(include.Full) || unconditionalAdds.Contains(include.Full))
							{
								continue;
							}
							List<(ConditionElement[] Chain, int LastConditionLine)>? chains;
							bool intoRequiredBranch = false;
							if (GetSupplierBranchChain(_directiveLines, include, branchSuppliers, _conditionalBlocks, _blockParents, _codeBlock, _liveIncludePaths, AsWrittenClosureOf, out int supplierLine) is ConditionElement[] supplierChain)
							{
								chains = [(supplierChain, supplierLine)];
								(supplierLines ??= [])[include.Full] = supplierLine;
								_explain?.AppendLine($"  supplier-branch {include.Full} line {supplierLine}");
							}
							else
							{
								// Without separate chains the one given may be just what the uses share, so a required line deeper in it tells their branch
								chains = GetAddConditionChains(_directiveLines, _conditionalBlocks, _blockParents, _addChainBlock, include.ConditionLines, include.ConditionChains);
								intoRequiredBranch = include.ConditionChains.Length <= 1;
							}
							chains?.Sort((a, b) => String.CompareOrdinal(GetConditionChainKey(a.Chain), GetConditionChainKey(b.Chain)));
							string? key = chains is { Count: > 0 } ? String.Join("\n\n", chains.Select(chain => GetConditionChainKey(chain.Chain))) : null;
							int requiredBeforeLine = RequiredBeforeLineOf(include);
							bool hasOther = conditionalAdds.TryGetValue(include.Full, out (List<(ConditionElement[] Chain, int LastConditionLine)> Chains, string Key, int RequiredBeforeLine, bool IntoRequiredBranch) other);
							if (key == null || (hasOther && other.Key != key))
							{
								unconditionalAdds.Add(include.Full);
								conditionalAdds.Remove(include.Full);
								continue;
							}
							if (hasOther && other.RequiredBeforeLine > 0 && (requiredBeforeLine == 0 || other.RequiredBeforeLine < requiredBeforeLine))
							{
								requiredBeforeLine = other.RequiredBeforeLine;
							}
							if (hasOther)
							{
								chains = [.. chains!.Zip(other.Chains, (chain, otherChain) => (chain.Chain, Math.Max(chain.LastConditionLine, otherChain.LastConditionLine)))];
							}
							conditionalAdds[include.Full] = (chains!, key, requiredBeforeLine, intoRequiredBranch && (!hasOther || other.IntoRequiredBranch));
						}
						if (conditionalAdds.Count != 0)
						{
							Dictionary<string, ConditionalIncludeBranch> conditionalBranches = GetConditionalIncludeBranches(_directiveLines, _conditionalBlocks, _blockParents, _addChainBlock, _includeBlockCodeLine);
							Dictionary<(int Anchor, string Key), int> groupBlocks = [];
							_conditionalPlacements = [];
							_conditionalAddBlocks = [];
							GetLastConfigurationLineInFirstIncludeBlock(_directiveLines, out int firstIncludeBlockEnd);
							foreach ((string full, (List<(ConditionElement[] Chain, int LastConditionLine)> chains, string _, int requiredBeforeLine, bool intoRequiredBranch)) in conditionalAdds)
							{
								// An add from a supplier's branch goes right after that supplier, in its own block, not the first branch with its chain
								List<ConditionElement[]> unplacedChains = [];
								List<ConditionalIncludePlacement>? placements = supplierLines != null && supplierLines.TryGetValue(full, out int supplierLine)
									? [new ConditionalIncludePlacement(supplierLine - 1, _conditionalBlocks[supplierLine - 1], GetConditionChainKey(chains[0].Chain), chains[0].Chain, [])]
									: GetConditionalAddPlacements(_directiveLines, _conditionalBlocks, _blockParents, chains, conditionalBranches, requiredBeforeLine, _addedBlock, firstIncludeBlockEnd, intoRequiredBranch, unplacedChains);
								// One with no slot under any of its chains is written unconditionally: the build still needs it under its chains
								if (placements == null)
								{
									continue;
								}
								if (unplacedChains.Count != 0)
								{
									_unplacedIncludes.Add(full);
									if (_plans == null)
									{
										_files._logger.LogWarning("{IWYUFilePath} - No slot for {Include} under {Chains}; written under its other branches only", _info.File, full,
											String.Join(" / ", unplacedChains.Select(chain => GetConditionChainKey(chain))));
									}
								}
								for (int index = 0; index < placements.Count; ++index)
								{
									ConditionalIncludePlacement placement = placements[index];
									int block = placement.Block;
									if (placement.Opened.Length != 0 && !groupBlocks.TryGetValue((placement.Anchor, placement.Key), out block))
									{
										_blockParents.Add(placement.Block);
										block = _blockParents.Count - 1;
										groupBlocks[(placement.Anchor, placement.Key)] = block;
									}
									if (index == 0)
									{
										_conditionalPlacements[full] = placement;
										_conditionalAddBlocks[full] = block;
									}
									else
									{
										(_extraConditionalPlacements ??= []).Add((full, placement));
									}
									if (!IsSameOrNestedBlock(_codeBlock, block, _blockParents))
									{
										_unplacedIncludes.Add(full);
									}
								}
							}
						}
					}
				}

				// Keeps, adds or drops each need
				void DecideEachNeed()
				{
					_computedIncludeLines = GetComputedIncludeLines(_directiveLines);
					// An unconditional add takes the required line of the include it excuses unless that moves it to another block
					_matchingHeaderLine = -1;
					_addGroupBlockEnd = -1;
					_addFloorLines = null;
					_excuseEntryStateFloors = null;
					_explainNeeds = _explain != null ? [] : null;
					_explainKeptBy = _explain != null ? [] : null;
					// Why a need once kept was not written after all
					_explainDroppedBy = _explain != null ? [] : null;
					_explainSpelledKeeps = _explain != null ? [] : null;
					HashSet<string>? enteredAsWritten = null;
					foreach (IWYUIncludeEntry include in ExcusersFirst(_info.Includes))
					{
						_undecidedIncludePaths.Remove(include.Full);
						// We never remove a spelled header with name matching cpp
						string nameWithoutPath = include.Printable;
						int lastSlash = nameWithoutPath.LastIndexOf('/');
						if (lastSlash != -1)
						{
							nameWithoutPath = nameWithoutPath.Substring(lastSlash + 1);
						}
						string quotedPrintable = GetQuotedSpellingInFile(include, _info);
						if (_isCpp && IsUhtGeneratedHeader(include.Full))
						{
							_explainNeeds?.Add((include.Full, quotedPrintable, "skipped-generated-h", []));
							continue;
						}
						bool keep = true;
						string? explainDecision = null;
						List<string>? explainDetails = _explainNeeds != null ? [] : null;
						if (_info.File == include.Full) // Sometimes WhyInclude outputs include to the same file if .gen.cpp is inlined and includes file with slightly different path. just skip those
						{
							keep = false;
							explainDecision = "skipped-self-include";
						}
						else if (IsKeptMatchingHeader(_isCpp, _matchingH, nameWithoutPath, include.Full, _spelledLines))
						{
							keep = true;
							explainDecision = "matching-header";
						}
						else if (_info.KeptAsWritten?.Contains(include.Full) == true)
						{
							keep = true;
							explainDecision = "kept-as-written";
						}
						else if (IsUnenteredNeedAheadOfKeptExternals(_info, include, _spelledLines, ref enteredAsWritten))
						{
							keep = false;
							_liveIncludePaths.Remove(include.Full);
							explainDecision = "unentered-ahead-of-kept-externals";
						}
						else if (!_mode.NoTransitiveIncludes)
						{
							// An add only takes over the required line of a need no include already written above that line excuses
							for (int pass = 0; pass < 2 && keep; pass++)
							{
								bool addTakesRequiredLine = pass == 1;
								// A need exported by another live need of the file is supplied by it, whatever either one's own cleanup drops
								foreach (string facadeFull in include.Facades)
								{
									if (_needsByFull != null && _needsByFull.TryGetValue(facadeFull, out IWYUIncludeEntry? facade) && facade.Full != include.Full
										&& _liveIncludePaths.Contains(facade.Full) && !IsSwappedForAdd(facade, include) && IsWrittenAboveRequiredLine(facade, include, addTakesRequiredLine)
										&& ExcusesFrom(facade, include))
									{
										_transitivelyIncluded.TryAdd(quotedPrintable, facade.Printable);
										keep = false;
										NoteExcused(facade, include);
										if (_mode.RemoveRedundantIncludes || !_spelledLines.ContainsKey(include.Full) || !IsKeptRedundantSeen(_info, include, _deliveredByNeeds ??= _files._deliveredByNeedsOf.GetOrAdd(_info, GetDeliveredByNeeds)))
										{
											_liveIncludePaths.Remove(include.Full);
										}
										explainDecision = $"excused-by-facade {facade.Full}";
										break;
									}
								}
								if (keep && FindClosureExcuser(include, _excusingIncludes, _spelledLines, _mode.RemoveRedundantIncludes, _postEditClosureOf,
									include2 => _liveIncludePaths.Contains(include2.Full) && !IsSwappedForAdd(include2, include) && IsWrittenAboveRequiredLine(include2, include, addTakesRequiredLine)
										&& ExcusesFrom(include2, include),
									include2 =>
									{
										// mayExcuse's only lasting effect: RequiredBeforeLineOf of both, which IsWrittenAboveRequiredLine computes past its first return
										if (_liveIncludePaths.Contains(include2.Full) && !IsSwappedForAdd(include2, include)
											&& !(Array.IndexOf(include.Before, include2.Full) >= 0 && !_spelledLines.ContainsKey(include2.Full)))
										{
											NoteBeforesAssumedKept(include2);
											NoteBeforesAssumedKept(include);
										}
									}) is IWYUIncludeEntry closureExcuser)
								{
									// HashSet drops the provenance chain; the immediate includer is enough for the diagnostic log
									_transitivelyIncluded.TryAdd(quotedPrintable, closureExcuser.Printable);
									keep = false;
									NoteExcused(closureExcuser, include);
									_liveIncludePaths.Remove(include.Full);
									if (_carrierExcusers?.Contains(closureExcuser.Full) == true && _excusingCarriers?.Contains(closureExcuser) != true)
									{
										(_excusingCarriers ??= []).Add(closureExcuser);
									}
									if (explainDetails != null)
									{
										explainDecision = $"excused-by {closureExcuser.Full}";
										List<string>? chain = FindSeenClosurePath(_info, closureExcuser, include.Full);
										explainDetails.Add(chain != null ? $"chain {String.Join(" > ", chain)}" : "chain not-found");
										explainDetails.Add($"via {(SeenClosureOf(closureExcuser, false)?.Contains(include.Full) != true ? "record-supplied" : closureExcuser.Resolved != null ? "seen-transitive" : closureExcuser.UnrecordedSeenClosure != null ? "unrecorded-seen-closure" : "none")}, excuser {(_spelledLines.ContainsKey(closureExcuser.Full) ? "spelled" : "unspelled")}");
									}
								}
							}
							if (keep && explainDetails != null)
							{
								foreach (IWYUIncludeEntry include2 in _excusingIncludes)
								{
									if (include2.Full != include.Full && ReachesNeed(include2, include, SeenClosureOf(include2, false)))
									{
										string rejected = !IsClosureExcusable(include, _spelledLines, _mode.RemoveRedundantIncludes) ? "spelled-need"
											: !_liveIncludePaths.Contains(include2.Full) ? "not-live"
											: IsSwappedForAdd(include2, include) ? "spelled-need-unspelled-excuser"
											: !IsWrittenAboveRequiredLine(include2, include) ? $"not-above-required-line spelled={_spelledLines.GetValueOrDefault(include2.Full)} required={RequiredBeforeLineOf(include2)} excused-required={ExcusedRequiredBeforeLineOf(include2, include)} code={_includeBlockCodeLine}"
											: _postEditClosureOf != null && !ReachesNeed(include2, include, _postEditClosureOf(include2), SeenClosureOf(include2, false)) ? "not-supplied-post-edit"
											: "block";
										explainDetails.Add($"not-excused-by {include2.Full} ({rejected})");
									}
								}
							}
						}
						if (explainDetails != null && (include.RequiredBeforeLine != 0 || include.Before.Length != 0))
						{
							explainDetails.Add($"required own={include.RequiredBeforeLine} before=[{String.Join(", ", include.Before.Select(before => $"{before}@{_spelledLines.GetValueOrDefault(before)}"))}] effective={RequiredBeforeLineOf(include)}");
						}
						if (explainDetails != null && include.EntryUndefinedSpellings.Length != 0)
						{
							(int DefinitionLine, string[] Definers) entryStateBound = _entryStateBounds != null && _entryStateBounds.TryGetValue(include.Full, out (int DefinitionLine, string[] Definers) explainedBound) ? explainedBound : (0, []);
							explainDetails.Add($"entry-undefined [{String.Join(", ", include.EntryUndefinedSpellings.Select(row => $"{row.Name}{(row.Undefiner ? " undefined" : " defined")} by {row.Definer}@{_spelledLines.GetValueOrDefault(row.Definer)}{(include.EntryUndefinedSpelledBy is { } spelledByRows && spelledByRows.TryGetValue(row, out string[]? spelledBy) ? $" spelled in [{String.Join(", ", spelledBy)}]{(EntryUndefinedRowBinds(include, row, _postEditClosureOf, AsWrittenClosureOf) ? "" : " unbound")}" : "")}"))}] bound line={entryStateBound.DefinitionLine} definers=[{String.Join(", ", entryStateBound.Definers)}] effective={RequiredBeforeLineOf(include)}");
						}
						_explainNeeds?.Add((include.Full, quotedPrintable, explainDecision ?? "needed", explainDetails!));
						if (keep)
						{
							_keptIncludePaths.Add(include.Full);
							_cleanedupIncludes.Add(quotedPrintable);
							_cleanedupIncludePaths.TryAdd(quotedPrintable, include.Full);
							int requiredBeforeLine = RequiredBeforeLineOf(include);
							if (requiredBeforeLine > 0)
							{
								_requiredBeforeLines ??= [];
								_requiredBeforeLines[quotedPrintable] = _requiredBeforeLines.TryGetValue(quotedPrintable, out int other) ? Math.Min(other, requiredBeforeLine) : requiredBeforeLine;
							}
						}
					}
				}

				int ExcusedRequiredBeforeLineOf(IWYUIncludeEntry excuser, IWYUIncludeEntry excused, List<(string Add, int WrittenLine)>? boundingAdds = null) =>
					RequiredBeforeLineOf(excused, IsRetainedEntry(excuser.Full, excused), excuser.Full, GetSuppliedRequiredBeforeLine(excused, excuser.Full, _spelledLines, EntererOf, _computedIncludeLines),
						boundingAdds);

				int AddFloorLineOf(IWYUIncludeEntry add)
				{
					if (_addFloorLines == null)
					{
						_addFloorLines = [];
						_excuseEntryStateFloors = GetEntryStateFloors(_info, _directiveLines);
					}
					if (!_addFloorLines.TryGetValue(add.Full, out int floorLine))
					{
						_addFloorLines[add.Full] = floorLine = GetAddFloorLine(add, _info.Includes, _postEditClosureOf != null ? _postEditClosureOf(add) : SeenClosureOf(add, false),
							_excuseEntryStateFloors, _spelledLines);
					}
					return floorLine;
				}

				bool IsWrittenAboveRequiredLine(IWYUIncludeEntry excuser, IWYUIncludeEntry excused, bool addTakesRequiredLine = true)
				{
					// An add the excused one is written before stays below it, as it does once spelled, unless it enters the excused one ahead of its text
					if (Array.IndexOf(excused.Before, excuser.Full) >= 0 && !_spelledLines.ContainsKey(excuser.Full) && !IsEnteredByAdd(excused.Full, excuser.Full))
					{
						return false;
					}
					int excuserLine = RequiredBeforeLineOf(excuser);
					int spelledLine = _spelledLines.GetValueOrDefault(excuser.Full);
					ConditionalIncludePlacement? excuserPlacement = spelledLine == 0 ? _conditionalPlacements?.GetValueOrDefault(excuser.Full) : null;
					List<(string Add, int WrittenLine)>? boundingAdds = spelledLine > 0 || excuserPlacement != null ? [] : null;
					int excusedLine = ExcusedRequiredBeforeLineOf(excuser, excused, boundingAdds);
					// An add the writer floors at or below the excused one's required line is written after its use
					if (spelledLine == 0 && excusedLine > 0 && AddFloorLineOf(excuser) >= excusedLine || excuserPlacement != null && IsBoundedAtConditionalAddAnchor(excuserPlacement.Anchor, excusedLine, boundingAdds!, _conditionalPlacements!.ContainsKey))
					{
						return false;
					}
					if ((IsPlacedAboveRequiredLine(excuserLine, spelledLine, excusedLine, _includeBlockCodeLine, _spelledMatchingHeaderLine)
							&& (spelledLine == 0 || HoldAddsBelowExcuser(spelledLine, _conditionalBlocks[spelledLine - 1], boundingAdds!, AddedBlockAt, null)))
						|| IsSuppliedAtRequiredLine(excuser, spelledLine, excused, excusedLine, _computedIncludeLines))
					{
						return true;
					}
					if (!addTakesRequiredLine || !_keptIncludePaths.Contains(excuser.Full))
					{
						return false;
					}
					if (_matchingHeaderLine == -1)
					{
						_matchingHeaderLine = _spelledMatchingHeaderLine;
					}
					// A conditional add never takes another's required line; it is written after its placement's anchor
					if (_conditionalPlacements != null && _conditionalPlacements.TryGetValue(excuser.Full, out ConditionalIncludePlacement? placement))
					{
						if (placement.Anchor == AfterIncludeBlockAnchor && _addGroupBlockEnd == -1)
						{
							GetLastConfigurationLineInFirstIncludeBlock(_directiveLines, out _addGroupBlockEnd);
						}
						return IsConditionalAddWrittenAboveRequiredLine(placement.Anchor, _addGroupBlockEnd, excusedLine, _matchingHeaderLine);
					}
					return IsAddWrittenAboveRequiredLine(spelledLine, _conditionalAddBlocks?.ContainsKey(excuser.Full) == true, excusedLine, _matchingHeaderLine)
						&& BlockOf(excuser) == AddedBlockAt(GetExcuserRequiredBeforeLine(excuserLine, excusedLine));
				}

				bool IsSwappedForAdd(IWYUIncludeEntry excuser, IWYUIncludeEntry excused) => IsSpelledNeedSwappedForAdd(_spelledLines, excuser, excused, _keptIncludePaths);

				void ExplainStage(string stage)
				{
					if (_explainKeptBy != null)
					{
						foreach (string kept in _cleanedupIncludes)
						{
							_explainKeptBy.TryAdd(kept, stage);
						}
					}
				}

				// Keeps the seen includes the kept needs still require
				void KeepSeenIncludes()
				{
					ExplainStage("needed");
					if (_excusingCarriers != null)
					{
						foreach (IWYUIncludeEntry carrier in _excusingCarriers)
						{
							string quotedCarrier = carrier.System ? $"<{carrier.Printable}>" : $"\"{carrier.Printable}\"";
							_cleanedupIncludes.Add(quotedCarrier);
							_cleanedupIncludePaths.TryAdd(quotedCarrier, carrier.Full);
						}
						ExplainStage("excusing-carrier");
					}
					// An include kept before it excused a later one takes that one's required line too
					if (_excusedRequiredLines != null)
					{
						foreach ((string quoted, string full) in _cleanedupIncludePaths)
						{
							if (_excusedRequiredLines.TryGetValue(full, out int excusedLine))
							{
								_requiredBeforeLines ??= [];
								_requiredBeforeLines[quoted] = _requiredBeforeLines.TryGetValue(quoted, out int other) ? Math.Min(other, excusedLine) : excusedLine;
							}
						}
					}
					if (_info.SeenMatchingHeader != null)
					{
						string quotedMatchingHeader = _info.SeenMatchingHeader.System ? $"<{_info.SeenMatchingHeader.Printable}>" : $"\"{_info.SeenMatchingHeader.Printable}\"";
						_cleanedupIncludes.Add(quotedMatchingHeader);
						_cleanedupIncludePaths.TryAdd(quotedMatchingHeader, _info.SeenMatchingHeader.Full);
					}
					ExplainStage("seen-matching-header");
					// We don't remove seen includes that are redundant because they are included through other includes that are needed
					if (!_mode.RemoveRedundantIncludes)
					{
						List<string> toReadd = [];
						foreach (IWYUIncludeEntry seen in _info.IncludesSeenInFile)
						{
							string quotedPrintable = seen.System ? $"<{seen.Printable}>" : $"\"{seen.Printable}\"";
							if (!_cleanedupIncludes.Contains(quotedPrintable) && IsKeptRedundantSeen(_info, seen, _deliveredByNeeds ??= _files._deliveredByNeedsOf.GetOrAdd(_info, GetDeliveredByNeeds)))
							{
								_cleanedupIncludes.Add(quotedPrintable);
								_cleanedupIncludePaths.TryAdd(quotedPrintable, seen.Full);
								if (_explain != null && FindDeliveringNeedPath(_info, seen.Full) is List<string> delivering)
								{
									_explain.AppendLine($"  redundant-seen {seen.Full} delivered-by {String.Join(" > ", delivering)}");
								}
							}
						}
					}
					ExplainStage("redundant-seen");
				}

				// Keeps the carriers of unspelled externals a kept need reaches; false when they become excusers and the needs are decided again
				bool KeepUnspelledExternals()
				{
					if (_info.UnspelledExternalIncludes != null)
					{
						// Taken anew for each need, as keeping one adds the carriers it keeps
						HashSet<string>? writtenPaths = null;
						HashSet<int>? pragmaKeptLines = null;
						// The spelled includes the writer keeps once this plan is written: kept needs, carriers and the matching header, those kept for dependents and those an IWYU pragma keeps
						bool IsPlannedWritten(IWYUIncludeEntry seen) => (writtenPaths ??= [.. _cleanedupIncludePaths.Values]).Contains(seen.Full) || _info.KeptForDependents?.Contains(seen.Full) == true
							|| seen.Full == _info.SeenMatchingHeader?.Full || (_spelledLines.TryGetValue(seen.Full, out int seenLine) && (pragmaKeptLines ??= GetPragmaKeptIncludeLines(_directiveLines)).Contains(seenLine));
						HashSet<string>? ExternalClosureOf(IWYUIncludeEntry include) => _postEditClosureOf != null ? _postEditClosureOf(include) : SeenClosureOf(include, false);
						HashSet<string> keptBeforeExternals = [.. _cleanedupIncludePaths.Values];
						foreach (IWYUIncludeEntry external in _info.UnspelledExternalIncludes)
						{
							writtenPaths = null;
							// An include spelled on or after the line the need is required above is read after the use, so it supplies nothing
							string? enterer = EntererOf(external.Full);
							HashSet<string>? readAfterUse = GetIncludesReadAfterUse(_info, _spelledLines, RequiredBeforeLineOf(external), _keptIncludePaths, add => IsWrittenAboveRequiredLine(add, external),
								enterer, enterer != null ? RequiredBeforeLineOf(GetNeedAsFirstEntered(external, _spelledLines, _movedBeforeLines), false, enterer) : 0);
							// A spelled include that enters the need is read in time when the need's bound with it as the supplier, once the plan is written, lies below it
							List<(string Supplier, int Bound)>? inTimeSuppliers = _explain != null ? [] : null;
							RemoveSuppliersReadInTime(_info, _spelledLines, external.Full, readAfterUse, ExternalClosureOf, supplier => RequiredBeforeLineOf(external, false, supplier,
								GetSuppliedRequiredBeforeLine(external, supplier, _spelledLines, need => GetFirstWrittenEnterer(_info, _spelledLines, need, ExternalClosureOf, IsPlannedWritten), _computedIncludeLines),
								null, (written, need, before) => SuppliesFirstOnceWritten(_info, _spelledLines, written, need, before, ExternalClosureOf, IsPlannedWritten)), inTimeSuppliers);
							if (_explain != null)
							{
								foreach ((string inTimeSupplier, int bound) in inTimeSuppliers!)
								{
									_explain.AppendLine($"  unspelled-external-need {external.Full} read-in-time-through {inTimeSupplier}@{_spelledLines[inTimeSupplier]} bound={bound}");
								}
								IWYUIncludeEntry? supplier = _info.Includes.Find(include => readAfterUse?.Contains(include.Full) != true && _keptIncludePaths.Contains(include.Full)
									&& (_postEditClosureOf != null ? _postEditClosureOf(include) : SeenClosureOf(include, false))?.Contains(external.Full) == true);
								_explain.AppendLine($"  unspelled-external-need {external.Full} supplied-by {supplier?.Full ?? "none"}");
								_explain.AppendLine($"    required own={external.RequiredBeforeLine} before=[{String.Join(", ", external.Before.Select(before => $"{before}@{_spelledLines.GetValueOrDefault(before, BoundingLineOf(before))}"))}] effective={RequiredBeforeLineOf(external)} first-entered-by={EntererOf(external.Full) ?? "none"}");
							}
							IWYUIncludeEntry written = WrittenEntryOf(_info, external);
							string externalQuoted = written.System ? $"<{written.Printable}>" : $"\"{written.Printable}\"";
							bool externalWasKept = _cleanedupIncludes.Contains(externalQuoted);
							KeepUnspelledExternalInclude(_info, external, _cleanedupIncludes, _cleanedupIncludePaths, _postEditClosureOf, _keptIncludePaths, AsWrittenClosureOf, readAfterUse);
							// One added for itself goes above its use and the needs it precedes, as any kept need does
							if (!externalWasKept && _cleanedupIncludePaths.GetValueOrDefault(externalQuoted) == written.Full && RequiredBeforeLineOf(external) is int externalLine && externalLine > 0)
							{
								_requiredBeforeLines ??= [];
								_requiredBeforeLines[externalQuoted] = _requiredBeforeLines.TryGetValue(externalQuoted, out int other) ? Math.Min(other, externalLine) : externalLine;
							}
							ExplainStage($"unspelled-external {external.Full}");
						}
						// A carrier written above a kept need it reaches delivers it as a kept need would, so it excuses that need too
						if (!_mode.NoTransitiveIncludes)
						{
							IEnumerable<IWYUIncludeEntry> carriers = _info.IncludesSeenInFile.Where(seen => seen.Full != _info.File && !keptBeforeExternals.Contains(seen.Full)
								&& _carrierExcusers?.Contains(seen.Full) != true && _needsByFull?.ContainsKey(seen.Full) != true && _cleanedupIncludePaths.ContainsValue(seen.Full));
							List<IWYUIncludeEntry> reaching = GetCarriersReachingKeptNeeds(carriers, _info.Includes.FindAll(include => _keptIncludePaths.Contains(include.Full)), _spelledLines,
								_mode.RemoveRedundantIncludes, _postEditClosureOf, include => RequiredBeforeLineOf(include), _includeBlockCodeLine);
							if (reaching.Count > 0)
							{
								_carrierExcusers ??= [];
								_carrierExcusers.UnionWith(reaching.Select(carrier => carrier.Full));
								if (_explain != null)
								{
									_explain.Length = _explainDecideStart;
									_explain.AppendLine($"  carrier-excusers {String.Join(", ", _carrierExcusers)}");
									_explainDecideStart = _explain.Length;
								}
								return false;
							}
						}
					}
					return true;
				}

				// Reads what the adds deliver through the adds that carry them
				void ReadAddsThroughDeliveringAdds()
				{
					// An unconditional add another one written no lower in its block delivers is read through that one, as a need it would excuse is
					if (_requiredBeforeLines != null)
					{
						List<(IWYUIncludeEntry Entry, int Line, int Block)> adds = [];
						foreach ((string quoted, string full) in _cleanedupIncludePaths)
						{
							if (!_spelledLines.ContainsKey(full) && _requiredBeforeLines.TryGetValue(quoted, out int line) && line > 0
								&& (!_unplacedIncludes.Contains(full) || _conditionalPlacements?.ContainsKey(full) == true)
								&& GetDeliverableAddBlock(line, _conditionalPlacements?.GetValueOrDefault(full), _extraConditionalPlacements?.Exists(extra => extra.Full == full) == true, AddedBlockAt(line)) is int block
								&& (_info.Includes.Find(include => include.Full == full) ?? _info.UnspelledExternalIncludes?.Find(external => external.Full == full)) is IWYUIncludeEntry entry)
							{
								adds.Add((entry, line, block));
							}
						}
						List<(IWYUIncludeEntry Entry, int Line, int Block)> keptSpelled = [];
						if (adds.Count > 0 && _info.KeptForDependents is { Count: > 0 } keptForDependentsPaths)
						{
							HashSet<string> keptNeeds = [.. _cleanedupIncludePaths.Values];
							foreach (IWYUIncludeEntry seen in _info.IncludesSeenInFile)
							{
								if (keptForDependentsPaths.Contains(seen.Full) && !keptNeeds.Contains(seen.Full) && _spelledLines.TryGetValue(seen.Full, out int seenLine) && seenLine > 0
									&& !keptSpelled.Exists(kept => kept.Entry.Full == seen.Full))
								{
									keptSpelled.Add((seen, seenLine, _conditionalBlocks[seenLine - 1]));
								}
							}
						}
						if (adds.Count > 1 || (adds.Count > 0 && keptSpelled.Count > 0))
						{
							adds.Sort((a, b) => a.Line.CompareTo(b.Line));
							Dictionary<string, HashSet<string>?> addClosures = [];
							HashSet<string>? ClosureOfWritten(string full)
							{
								if (!addClosures.TryGetValue(full, out HashSet<string>? closure))
								{
									IWYUIncludeEntry? entry = _info.Includes.Find(include => include.Full == full) ?? _info.IncludesSeenInFile.Find(seen => seen.Full == full)
										?? _info.UnspelledExternalIncludes?.Find(external => external.Full == full);
									addClosures[full] = closure = entry == null ? null : GetKeptCarrierClosure(entry, _spelledLines.ContainsKey(full), _postEditClosureOf, AsWrittenClosureOf);
								}
								return closure;
							}
							int WrittenLineOf(string full) => _spelledLines.TryGetValue(full, out int spelledLine) ? spelledLine
								: _cleanedupIncludePaths.FirstOrDefault(kept => kept.Value == full).Key is string quoted && _requiredBeforeLines?.TryGetValue(quoted, out int requiredLine) == true ? requiredLine : 0;
							foreach ((string delivered, string supplier) in GetAddsDeliveredByWrittenIncludes(adds, keptSpelled, ClosureOfWritten, WrittenLineOf, _spelledMatchingHeaderLine))
							{
								string quoted = _cleanedupIncludePaths.First(kept => kept.Value == delivered).Key;
								if (_explainDroppedBy != null)
								{
									_explainDroppedBy[delivered] = $"{(_spelledLines.ContainsKey(supplier) ? "delivered-by-kept-spelled" : "delivered-by-add")} {supplier} written={WrittenLineOf(supplier)}"
										+ $" required={_requiredBeforeLines.GetValueOrDefault(quoted)}";
								}
								_cleanedupIncludes.Remove(quoted);
								_cleanedupIncludePaths.Remove(quoted);
								_requiredBeforeLines.Remove(quoted);
								_keptIncludePaths.Remove(delivered);
								_conditionalPlacements?.Remove(delivered);
								_conditionalAddBlocks?.Remove(delivered);
								_explain?.AppendLine($"  {(_spelledLines.ContainsKey(supplier) ? "add-delivered-by-kept-spelled" : "add-delivered-by-add")} {delivered} by {supplier}");
							}
						}
					}
				}

				// Drops the needs a kept carrier already delivers
				void DropNeedsDeliveredByKeptCarriers()
				{
					// A need kept to precede includes the file does not write itself is not added when the kept carriers delivering those includes deliver it with them
					if (_info.HasNeeds)
					{
						Dictionary<string, HashSet<string>?> keptClosures = [];
						HashSet<string>? ClosureOfKept(string full)
						{
							if (!keptClosures.TryGetValue(full, out HashSet<string>? closure))
							{
								IWYUIncludeEntry? entry = _info.Includes.Find(include => include.Full == full) ?? _info.IncludesSeenInFile.Find(seen => seen.Full == full)
									?? _info.UnspelledExternalIncludes?.Find(external => external.Full == full);
								keptClosures[full] = closure = entry == null ? null : GetKeptCarrierClosure(entry, _spelledLines.ContainsKey(full), _postEditClosureOf, AsWrittenClosureOf);
							}
							return closure;
						}
						List<string> keptPaths = [.. _cleanedupIncludePaths.Values];
						foreach (IWYUIncludeEntry need in _info.Includes)
						{
							if (keptPaths.Contains(need.Full) && IsPrerequisiteCarriedByKeptIncludes(need, _spelledLines, keptPaths, ClosureOfKept,
								carrier => !_unplacedIncludes.Contains(carrier) && (RequiredBeforeLineOf(need, IsRetainedEntry(carrier, need), carrier) is int requiredLine && (requiredLine == 0 || _spelledLines[carrier] < requiredLine))))
							{
								string quoted = _cleanedupIncludePaths.First(kept => kept.Value == need.Full).Key;
								_cleanedupIncludes.Remove(quoted);
								_cleanedupIncludePaths.Remove(quoted);
								_requiredBeforeLines?.Remove(quoted);
								_keptIncludePaths.Remove(need.Full);
								keptPaths.Remove(need.Full);
								_explain?.AppendLine($"  prerequisite-carried {need.Full}");
								_explainDroppedBy?.TryAdd(need.Full, "prerequisite-carried");
							}
						}
					}
				}

				// Plans the forward declarations the file adds
				void PlanForwardDeclarations()
				{
					// A cpp keeps the seen include that supplies a needed declaration, and gets the forward declaration only when none does
					_keptConditionalAdds = null;
					if (_conditionalPlacements != null && _info.ForwardDeclarations.Count != 0)
					{
						foreach ((string full, ConditionalIncludePlacement placement) in _conditionalPlacements)
						{
							if (!_keptIncludePaths.Contains(full))
							{
								continue;
							}
							if (placement.Anchor == AfterIncludeBlockAnchor && _addGroupBlockEnd == -1)
							{
								GetLastConfigurationLineInFirstIncludeBlock(_directiveLines, out _addGroupBlockEnd);
							}
							(_keptConditionalAdds ??= [])[full] = (placement.Chain, (placement.Anchor == AfterIncludeBlockAnchor ? _addGroupBlockEnd - 1 : placement.Anchor) + 1);
						}
					}
					bool unsatisfiableForwardFile = false;
					foreach (IWYUForwardEntry forwardDeclaration in _info.ForwardDeclarations)
					{
						bool add = forwardDeclaration.Present == false;
						IReadOnlySet<string> unplacedForForward = add ? GetUnplacedForForwardUse(_info, forwardDeclaration,
							GetUnplacedForForward(_directiveLines, _conditionalBlocks, _blockParents, _spelledLines, _unplacedIncludes, forwardDeclaration.ConditionChains, _keptConditionalAdds),
							KeptWrittenLineOf) : _unplacedIncludes;
						if (add && (!_mode.NoTransitiveIncludes || _isCpp))
						{
							add = !IsSuppliedByKeptInclude(_info, forwardDeclaration.Printable, true, unplacedForForward, _postEditClosureOf, _keptIncludePaths, _forwardAfterEdits)
								&& !IsProvidedByKeptInclude(_info, forwardDeclaration, unplacedForForward, _postEditClosureOf, _keptIncludePaths, GetKeptSeenForForwards(_info, _cleanedupIncludePaths));
						}
						// A source file never gets a forward declaration, and no file gets a namespace declaration without a member
						bool includeInstead = _isCpp || IsMemberlessNamespaceDeclaration(forwardDeclaration.Printable);
						// A header keeps a forwarding header it includes that declares the entity rather than writing the declaration
						if (add && !includeInstead && KeepSeenForwardingHeader(_info, forwardDeclaration, _cleanedupIncludes, _cleanedupIncludePaths, unplacedForForward))
						{
							add = false;
							_explain?.AppendLine($"  forward-forwarding-header {forwardDeclaration.Printable}");
						}
						if (add && includeInstead)
						{
							add = !KeepSeenCarrier(_info, forwardDeclaration.Printable, true, _cleanedupIncludes, _cleanedupIncludePaths, unplacedForForward, _postEditClosureOf, _forwardAfterEdits) &&
								!KeepSeenProvider(_info, forwardDeclaration, _cleanedupIncludes, _cleanedupIncludePaths, unplacedForForward, _postEditClosureOf);
						}
						if (add && includeInstead)
						{
							add = false;
							bool finalPass = _plans == null && _movedBeforeLines == null;
							if (!AddForwardProviderInclude(_info, forwardDeclaration, provider => _files._infos.TryGetValue(provider, out IWYUInfo? providerInfo) && !providerInfo.IsCpp ? GetModuleIncludeSpelling(providerInfo) : null,
								_cleanedupIncludes, _cleanedupIncludePaths, _keptIncludePaths, finalPass ? _files._logger : null, _explain) && finalPass)
							{
								Interlocked.Increment(ref _files._statUnsatisfiableForwardUses);
								if (!unsatisfiableForwardFile)
								{
									unsatisfiableForwardFile = true;
									Interlocked.Increment(ref _files._statUnsatisfiableForwardFiles);
								}
							}
						}
						if (add)
						{
							_forwardDeclarationsToAdd.Add(forwardDeclaration.Printable);
							_forwardUseChains[forwardDeclaration.Printable] = _forwardUseChains.TryGetValue(forwardDeclaration.Printable, out int[][]? earlierChains)
								? [.. earlierChains,.. forwardDeclaration.ConditionChains ?? [[]]]
								: forwardDeclaration.ConditionChains ?? [[]];
						}
						ExplainStage($"forward-declaration {forwardDeclaration.Printable}");
					}
				}

				int RequiredAddWrittenAboveLine(string full, int requiredLine) => requiredLine > 0 && _conditionalPlacements?.ContainsKey(full) != true
						&& (_info.Includes.Find(include => include.Full == full) ?? _info.UnspelledExternalIncludes?.Find(external => external.Full == full)) is IWYUIncludeEntry entry
						? GetRequiredAddWrittenAboveLine(_directiveLines, requiredLine, AddFloorLineOf(entry)) : requiredLine;

				int KeptWrittenLineOf(string full) => GetKeptIncludeWrittenLine(full, _spelledLines, _keptConditionalAdds,
					requiredFull => _cleanedupIncludePaths.FirstOrDefault(kept => kept.Value == requiredFull).Key is string quoted && _requiredBeforeLines?.TryGetValue(quoted, out int requiredLine) == true
						? RequiredAddWrittenAboveLine(requiredFull, requiredLine) : 0);

				// Starts the scan of the existing lines
				void StartLineScan()
				{
					// An include that has to precede an add or a moved include goes above the line that one is written at, as the next run requires once it is spelled
					_entryStateFloors = GetEntryStateFloors(_info, _directiveLines);
					_predecessorsByInclude = GetKeptPredecessors(_info.Includes, _cleanedupIncludePaths,
						include => _spelledLines.ContainsKey(include.Full) ? null : _postEditClosureOf != null ? _postEditClosureOf(include) : SeenClosureOf(include, false), _entryStateFloors, _addedEntryStateDefiners);
					if (_predecessorsByInclude != null && _requiredBeforeLines != null)
					{
						PropagateRequiredBeforeLines(_requiredBeforeLines, _predecessorsByInclude, quoted => _cleanedupIncludePaths.TryGetValue(quoted, out string? full) ? _spelledLines.GetValueOrDefault(full) : 0);
					}
					_linesToRemove = [];
					_includesToAdd = [.. _cleanedupIncludes];
					_hasIncludes = false;
					_firstForwardDeclareLine = null;
					_seenIncludes = [];
					_seenIncludePaths = [];
					foreach (IWYUIncludeEntry seenInclude in _info.IncludesSeenInFile)
					{
						if (seenInclude.Printable.EndsWith(".ipp", StringComparison.Ordinal)) // Abuse this to make sure we never remove .ipp includes
						{
							_includesToAdd.Remove($"\"{seenInclude.Printable}\"");
							continue;
						}
						string quotedSeen = seenInclude.System ? $"<{seenInclude.Printable}>" : $"\"{seenInclude.Printable}\"";
						_seenIncludes.Add(quotedSeen);
						_seenIncludePaths.TryAdd(quotedSeen, seenInclude.Full);
					}
					// Seen includes sit on their stated lines only; the same spelling elsewhere is in a branch the build did not take
					_seenLines = _info.HasNeeds ? [.. _info.IncludesSeenInFile.Where(seen => seen.Line > 0).Select(seen => seen.Line)] : null;
					// Removal is per line: the same text on another line is judged on its own, so a duplicate kept below code never goes with a moved one
					_removedLineIndexes = [];
					_movedIncludes = null;
					_forceKeepScope = false;
					_errorOnMoreIncludes = false;
					_lineIndex = -1;
					// This makes sure that we have at least HAL/Platform.h included if the file contains XXX_API
					_containsApi = false;
					_lookForApi = false;
					if (_info.Includes.Count == 0)
					{
						foreach (IWYUMissingInclude missing in _info.MissingIncludes)
						{
							_lookForApi = _lookForApi || missing.Full.Contains("Definitions.h", StringComparison.Ordinal);
						}
					}
					_includeCounter = 0;
					_matchingHeaderLineIndex = -1;
					_untakenBranchIncludes = null;
				}

				bool IsRemovedLine(int index) => _removedLineIndexes.Contains(index);

				// Decides each existing include line; false when the file cannot be updated
				bool ScanIncludeLines()
				{
					// Traverse all lines in file and figure out which includes that should be added or removed
					foreach (string line in _existingLines)
					{
						++_lineIndex;
						ReadOnlySpan<char> lineSpan = _directiveLines[_lineIndex].AsSpan().Trim();
						bool startsWithHash = lineSpan.Length > 0 && lineSpan[0] == '#';
						if (startsWithHash)
						{
							lineSpan = lineSpan.Slice(1).TrimStart();
						}
						if (!startsWithHash || !lineSpan.StartsWith("include"))
						{
							// Might be forward declaration.. the same text in a branch the uses do not take declares nothing for them
							if (_forwardUseChains.TryGetValue(_directiveLines[_lineIndex], out int[][]? forwardChains)
								&& IsInEveryUseBranch(_directiveLines, _conditionalBlocks, _blockParents, _conditionalBlocks[_lineIndex], forwardChains)
								&& _forwardDeclarationsToAdd.Remove(_directiveLines[_lineIndex]))
							{
								if (_conditionalBlocks[_lineIndex] == 0)
								{
									_firstForwardDeclareLine ??= line;
								}
							}
							if (line.Contains("IWYU pragma: ", StringComparison.Ordinal))
							{
								if (line.Contains(": begin_keep", StringComparison.Ordinal))
								{
									_forceKeepScope = true;
								}
								else if (line.Contains(": end_keep", StringComparison.Ordinal))
								{
									_forceKeepScope = false;
								}
							}
							if (_lookForApi && !_containsApi && line.Contains("_API", StringComparison.Ordinal))
							{
								_containsApi = true;
							}
							continue;
						}
						if (_errorOnMoreIncludes)
						{
							Interlocked.Exchange(ref _files._processSuccess, 0);
							_files._logger.LogError("{IWYUFilePath} - Found special include using macro and did not expect more includes in this file", _info.File);
							return false;
						}
						++_includeCounter;
						_hasIncludes = true;
						bool forceKeep = false;
						ReadOnlySpan<char> includeSpan = lineSpan.Slice("include".Length).TrimStart();
						char leadingIncludeChar = includeSpan[0];
						if (leadingIncludeChar != '"' && leadingIncludeChar != '<')
						{
							if (includeSpan.IndexOf("UE_INLINE_GENERATED_CPP_BY_NAME") != -1)
							{
								int open = includeSpan.IndexOf('(') + 1;
								int close = includeSpan.IndexOf(')');
								string actualInclude = $"\"{includeSpan.Slice(open, close - open)}.gen.cpp\"";
								_includesToAdd.Remove(actualInclude);
							}
							else if (includeSpan.IndexOf("COMPILED_PLATFORM_HEADER") != -1)
							{
								foreach (string candidate in GetCompiledPlatformHeaderCandidates(includeSpan, _files._platformHeaderName))
								{
									_includesToAdd.Remove($"\"{candidate}\"");
								}
							}
							else
							{
								RemoveAddsSeenOnLine(_includesToAdd, _cleanedupIncludePaths, _info.IncludesSeenInFile, _lineIndex + 1);
							}
							continue;
						}
						else
						{
							int index = includeSpan.Slice(1).IndexOf(leadingIncludeChar == '"' ? '"' : '>');
							if (index != -1)
							{
								includeSpan = includeSpan.Slice(0, index + 2);
							}
							if (line.Contains("IWYU pragma: ", StringComparison.Ordinal))
							{
								forceKeep = true;
							}
						}
						string include = includeSpan.ToString();
						if (_isCpp && _matchingHeaderLineIndex == -1 && IsMatchingHeader(include, _matchingH))
						{
							_matchingHeaderLineIndex = _lineIndex;
						}
						// If Include is not seen it means that it is probably inside a #if/#endif with condition false
						if (!_seenIncludes.Contains(include) || (_seenLines != null && !_seenLines.Contains(_lineIndex + 1)))
						{
							if (_conditionalBlocks[_lineIndex] != 0 && !forceKeep && !_forceKeepScope)
							{
								(_untakenBranchIncludes ??= []).Add((_lineIndex, include));
							}
							continue;
						}
						bool keptForDependents = _info.KeptForDependents != null && _seenIncludePaths.TryGetValue(include, out string? seenPath) && _info.KeptForDependents.Contains(seenPath);
						if (_explainSpelledKeeps != null && !_cleanedupIncludes.Contains(include))
						{
							_explainSpelledKeeps.TryAdd(include, forceKeep || _forceKeepScope ? "pragma-keep" : keptForDependents ? "kept-for-dependents" : _lineIndex == _matchingHeaderLineIndex ? "matching-header-line" : "unneeded");
						}
						// UBT requires the cpp's matching header first even when the cpp uses nothing from it
						if (!forceKeep && !_forceKeepScope && !keptForDependents && !_cleanedupIncludes.Contains(include) && _lineIndex != _matchingHeaderLineIndex)
						{
							_linesToRemove.TryAdd(line, include);
							_removedLineIndexes.Add(_lineIndex);
						}
						else if (_requiredBeforeLines != null && _requiredBeforeLines.TryGetValue(include, out int requiredBeforeLine) && _lineIndex > requiredBeforeLine - 1 && requiredBeforeLine - 1 > _matchingHeaderLineIndex && _lineIndex + 1 < _firstCodeLine && _includesToAdd.Contains(include)
							&& !(_cleanedupIncludePaths.TryGetValue(include, out string? spelledFull) && IsDeliveredByKeptSpelling(_info.IncludesSeenInFile, spelledFull, requiredBeforeLine, IsRemovedLine, _postEditClosureOf)))
						{
							// Spelled below its first use, it moves above it; spelled after code, it completes that code and stays; a use at or above the matching header leaves it
							if (!forceKeep && !_forceKeepScope)
							{
								_linesToRemove.TryAdd(line, include);
								_removedLineIndexes.Add(_lineIndex);
								(_movedIncludes ??= []).Add(include);
							}
						}
						else if (_requiredBeforeLines != null && _requiredBeforeLines.TryGetValue(include, out int afterCodeRequiredLine) && _lineIndex > afterCodeRequiredLine - 1 && afterCodeRequiredLine - 1 > _matchingHeaderLineIndex
							&& _lineIndex + 1 >= _firstCodeLine && _movedIncludes?.Contains(include) != true && _includesToAdd.Contains(include) && _cleanedupIncludePaths.TryGetValue(include, out string? afterCodeFull)
							&& IsDeliveredByKeptSpelling(_info.IncludesSeenInFile, afterCodeFull, afterCodeRequiredLine, _ => false, AsWrittenClosureOf)
							&& !IsDeliveredByKeptSpelling(_info.IncludesSeenInFile, afterCodeFull, afterCodeRequiredLine, IsRemovedLine, _postEditClosureOf))
						{
							// Spelled after code, it completes only that code: the use above was served by spellings this pass edits away, so the add is written above it too
							if (!forceKeep && !_forceKeepScope && (_conditionalPlacements == null || !_conditionalPlacements.ContainsKey(afterCodeFull)))
							{
								_linesToRemove.TryAdd(line, include);
								_removedLineIndexes.Add(_lineIndex);
								(_movedIncludes ??= []).Add(include);
							}
						}
						else
						{
							// A later spelling of an include that moves keeps its own line; the moved one is still written at its new place
							if (_movedIncludes?.Contains(include) != true && !_includesToAdd.Remove(include))
							{
								// Include can be relative path of cpp file
								if (_info.IsCpp && _includeCounter == 1) // First include can have a different path
								{
								}
							}
						}
					}
					return true;
				}

				// Keeps the platform header a file using an API macro needs
				void KeepPlatformHeaderForApi()
				{
					if (_containsApi && _lookForApi)
					{
						// IncludesToAdd.Add(new IWYUIncludeEntry() { Full = PlatformInfo!.File, Printable = "HAL/Platform.h", Resolved = PlatformInfo })
						List<string> removedPlatformLines = [.. _linesToRemove.Where(pair => pair.Value.Length > 2 && pair.Value[1..^1] == "HAL/Platform.h").Select(pair => pair.Key)];
						if (removedPlatformLines.Count != 0)
						{
							foreach (string removedPlatformLine in removedPlatformLines)
							{
								_linesToRemove.Remove(removedPlatformLine);
							}
							_removedLineIndexes.RemoveWhere(index => removedPlatformLines.Contains(_existingLines[index]));
						}
						else if (!_seenIncludes.Contains("\"HAL/Platform.h\"") && !_seenIncludes.Contains("<HAL/Platform.h>"))
						{
							_includesToAdd.Add("\"HAL/Platform.h\"");
						}
					}
				}

				void KeepRemovedLine(int keptLine, string reason)
				{
					if (_linesToRemove.TryGetValue(_existingLines[keptLine], out string? keptInclude) && _movedIncludes?.Contains(keptInclude) != true)
					{
						_removedLineIndexes.Remove(keptLine);
						if (!_removedLineIndexes.Any(index => _existingLines[index] == _existingLines[keptLine]))
						{
							_linesToRemove.Remove(_existingLines[keptLine]);
						}
						if (_explainSpelledKeeps != null)
						{
							_explainSpelledKeeps[keptInclude] = reason;
						}
					}
				}

				IWYUIncludeEntry? SpelledAtLineIndex(int lineIndex)
				{
					foreach ((string full, int line) in _spelledLines)
					{
						if (line == lineIndex + 1 && _info.IncludesSeenInFile.Find(seen => seen.Full == full) is IWYUIncludeEntry spelled)
						{
							return spelled;
						}
					}
					return null;
				}

				// Keeps the platform types opener and closer lines together
				void KeepPlatformTypesPairs()
				{
					// A spelled platform types pair goes or stays whole
					_platformTypesPairLines = GetPlatformTypesPairLines(_directiveLines, _conditionalBlocks, (open, close) => SpelledAtLineIndex(open) is IWYUIncludeEntry opener
						&& SpelledAtLineIndex(close) is IWYUIncludeEntry closer && IsPlatformTypesCloserAsWritten(opener, closer, AsWrittenClosureOf));
					foreach (int keptHalf in GetHalfRemovedPlatformTypesLines(_platformTypesPairLines, IsRemovedLine))
					{
						KeepRemovedLine(keptHalf, "platform-types-pair");
					}
					// A removed spelled wrapper pair whose opener enters an add where it is required stays whole instead of that add, and supplies the forward declarations planned for what it enters
					if (_requiredBeforeLines != null)
					{
						List<(string Add, string Full, int RequiredLineIndex)> requiredAdds = [];
						foreach (string includeToAdd in _includesToAdd)
						{
							if (includeToAdd.Length > 2 && _requiredBeforeLines.TryGetValue(includeToAdd, out int addRequiredLine) && _cleanedupIncludePaths.TryGetValue(includeToAdd, out string? addFull))
							{
								requiredAdds.Add((includeToAdd[1..^1], addFull, addRequiredLine - 1));
							}
						}
						if (requiredAdds.Count != 0 && GetWrapperRegionsKeptForAdds(GetWrapperIncludeRegions(_directiveLines, _conditionalBlocks), IsRemovedLine, requiredAdds,
							openLine => SpelledAtLineIndex(openLine) is IWYUIncludeEntry opener ? AsWrittenClosureOf(opener) : null, EntererLineOf) is { } keptRegions)
						{
							List<IWYUIncludeEntry> keptOpeners = [];
							foreach ((string add, (int open, int close)) in keptRegions)
							{
								_includesToAdd.RemoveWhere(includeToAdd => includeToAdd.Length > 2 && includeToAdd[1..^1] == add);
								KeepRemovedLine(open, "wrapper-pair-enters-add");
								KeepRemovedLine(close, "wrapper-pair-enters-add");
								if (SpelledAtLineIndex(open) is IWYUIncludeEntry opener)
								{
									keptOpeners.Add(opener);
								}
							}
							foreach (string printable in _forwardDeclarationsToAdd.Where(printable => _info.ForwardDeclarations.Where(forwardDeclaration => forwardDeclaration.Printable == printable && forwardDeclaration.Present == false)
								.All(forwardDeclaration => IsProvidedByKeptSpelledInclude(_info, forwardDeclaration, keptOpeners, full => _spelledLines.GetValueOrDefault(full), AsWrittenClosureOf))).ToList())
							{
								_forwardDeclarationsToAdd.Remove(printable);
								_forwardUseChains.Remove(printable);
							}
						}
					}
				}

				// Removes the copies of an include in a branch the file does not take
				void RemoveUntakenBranchCopies()
				{
					// A copy in a branch the build did not take goes once an unconditional add delivers the include there as well
					foreach ((int untakenLine, string untakenInclude) in _untakenBranchIncludes ?? [])
					{
						if (_includesToAdd.Contains(untakenInclude) && _cleanedupIncludePaths.TryGetValue(untakenInclude, out string? untakenFull)
							&& (_conditionalPlacements == null || !_conditionalPlacements.ContainsKey(untakenFull)))
						{
							int untakenRequiredLine = _requiredBeforeLines != null ? _requiredBeforeLines.GetValueOrDefault(untakenInclude) : 0;
							int addBound = untakenRequiredLine > 0 ? GetRequiredIncludeAnchor(_directiveLines, untakenRequiredLine) + 1 : _includeBlockCodeLine - 1;
							if (IsBranchCopyOfUnconditionalAdd(_directiveLines, _conditionalBlocks, _blockParents, untakenLine, GetAddedIncludeBlock(_directiveLines, _conditionalBlocks, _blockParents, untakenRequiredLine, _addedBlock), addBound))
							{
								_linesToRemove.TryAdd(_existingLines[untakenLine], untakenInclude);
								_removedLineIndexes.Add(untakenLine);
							}
						}
					}
				}

				void FlushExplain(string outcome)
				{
					if (_explain == null)
					{
						return;
					}
					HashSet<string> removedValues = [.. _linesToRemove.Values];
					string FinalState(string quoted) => _includesToAdd.Contains(quoted) ? (removedValues.Contains(quoted) ? "moved" : "added")
						: removedValues.Contains(quoted) ? "removed" : _seenIncludes.Contains(quoted) ? "spelled" : "absent";
					foreach ((string full, string quoted, string decision, List<string> details) in _explainNeeds!)
					{
						_explain.AppendLine(ExplainNeedLine(full, decision, FinalState(quoted), _explainDroppedBy!.GetValueOrDefault(full)));
						foreach (string detail in details)
						{
							_explain.AppendLine($"    {detail}");
						}
					}
					foreach (string quoted in _cleanedupIncludes)
					{
						string required = _requiredBeforeLines != null && _requiredBeforeLines.TryGetValue(quoted, out int keptRequiredLine) ? $" required={keptRequiredLine}" : "";
						_explain.AppendLine($"  kept {quoted} {FinalState(quoted)} ({_explainKeptBy!.GetValueOrDefault(quoted, "?")}){required}");
					}
					foreach ((string quoted, string reason) in _explainSpelledKeeps!)
					{
						if (!removedValues.Contains(quoted))
						{
							_explain.AppendLine($"  kept {quoted} spelled ({reason})");
						}
					}
					foreach (string quoted in _includesToAdd)
					{
						_explain.AppendLine($"  {(removedValues.Contains(quoted) ? "moved" : "added")} {quoted}");
					}
					foreach (string quoted in removedValues)
					{
						if (!_includesToAdd.Contains(quoted))
						{
							_explain.AppendLine($"  removed {quoted}");
						}
					}
					foreach (string forwardDeclaration in _forwardDeclarationsToAdd)
					{
						_explain.AppendLine($"  fwd+ {forwardDeclaration}");
					}
					_files._logger.LogInformation("{Explain}", _explain.Append($"  outcome {outcome}").ToString());
				}

				// Drops the edits that only move an include
				void ClearMoveOnlyEdits()
				{
					// An unchanged include set is never reordered: when the only edits are moves, the file keeps its order
					if (IsMoveOnly(_linesToRemove.Values, _includesToAdd, _movedIncludes) && _forwardDeclarationsToAdd.Count == 0)
					{
						_linesToRemove.Clear();
						_includesToAdd.Clear();
						_removedLineIndexes.Clear();
					}
				}

				// False when no edit remains for the file
				bool EditsRemain()
				{
					// A need written before a moved include is judged again against the line that include moves to, as the next run judges it once written
					if (_movedIncludes != null && _linesToRemove.Count != 0 && _requiredBeforeLines != null
						&& GetMovedBeforeLines(_info.Includes, _movedIncludes, _requiredBeforeLines, _cleanedupIncludePaths, _movedBeforeLines) is Dictionary<string, int> replanMovedBeforeLines)
					{
						_files.UpdateFile(_info, _plans, replanMovedBeforeLines);
						return false;
					}
					// Nothing has changed! early out of this file
					if (_includesToAdd.Count == 0 && _linesToRemove.Count == 0 && _forwardDeclarationsToAdd.Count == 0)
					{
						FlushExplain("unchanged");
						return false;
					}
					// If code file last write time is newer than .wio file this means that it is not up to date and needs to compile before we can apply anything
					if (!_mode.IgnoreUpToDateCheck)
					{
						FileInfo iwyuFileInfo = new(_info.Source!.Name!);
						FileInfo codeFileInfo = new(_info.File!);
						if (codeFileInfo.LastWriteTimeUtc > iwyuFileInfo.LastWriteTimeUtc)
						{
							if (_plans == null)
							{
								Interlocked.Increment(ref _files._outOfDateCount);
							}
							FlushExplain("out-of-date");
							return false;
						}
					}
					return true;
				}

				// Records the planned edits of the file
				void StorePlan()
				{
					PlannedIncludeEdits plan = new();
					foreach (string removedInclude in _linesToRemove.Values)
					{
						if (!_includesToAdd.Contains(removedInclude) && _seenIncludePaths.TryGetValue(removedInclude, out string? removedPath))
						{
							plan.Removed.Add(removedPath);
						}
					}
					foreach (string addedInclude in _includesToAdd)
					{
						if (_cleanedupIncludePaths.TryGetValue(addedInclude, out string? addedPath))
						{
							plan.Added.Add(addedPath);
						}
					}
					plan.ForwardsAdded.UnionWith(_forwardDeclarationsToAdd);
					plan.ExcusedByAdds = GetNeedsExcusedByAdds(_excusingAdds, plan.Added);
					_plans![_info] = plan;
				}

				// Builds the added include lines and the platform types closers
				void PrepareAddedLines()
				{
					_linesToAdd = [];
					foreach (string includeToAdd in _includesToAdd)
					{
						_linesToAdd.Add("#include " + includeToAdd);
					}
					// An added platform types opener gets its closer, after the includes it wraps
					List<(string Opener, int RequiredLineIndex, int LastBeforeLineIndex)>? addedOpeners = null;
					Dictionary<string, List<string>>? wrappedAddsByOpener = null;
					Dictionary<string, string>? unconditionalAddLines = null;
					foreach (string includeToAdd in _includesToAdd)
					{
						if (_cleanedupIncludePaths.TryGetValue(includeToAdd, out string? addFull) && (_conditionalPlacements == null || !_conditionalPlacements.ContainsKey(addFull)))
						{
							(unconditionalAddLines ??= [])[addFull] = "#include " + includeToAdd;
						}
					}
					foreach (string includeToAdd in _includesToAdd)
					{
						if (includeToAdd.Length < 2 || includeToAdd[0] != '"' || GetPlatformTypesCloser(includeToAdd[1..^1]) == null || _linesToRemove.ContainsValue(includeToAdd))
						{
							continue;
						}
						string? openerFull = _cleanedupIncludePaths.GetValueOrDefault(includeToAdd);
						if (openerFull != null && _conditionalPlacements != null && _conditionalPlacements.ContainsKey(openerFull))
						{
							continue;
						}
						int lastBeforeLineIndex = -1;
						int openerRequiredLine = _requiredBeforeLines != null && _requiredBeforeLines.TryGetValue(includeToAdd, out int openerRequired) ? openerRequired : 0;
						if (openerFull != null && _info.Includes.Find(need => need.Full == openerFull) is IWYUIncludeEntry openerNeed)
						{
							(lastBeforeLineIndex, List<string>? wrappedAdds) = GetPlatformTypesWrappedIncludes(openerNeed, _spelledLines, IsRemovedLine, unconditionalAddLines, EntersInclude);
							lastBeforeLineIndex = GetLineInEnclosingBlock(lastBeforeLineIndex, _conditionalBlocks, _blockParents, GetAddedIncludeBlock(_directiveLines, _conditionalBlocks, _blockParents, openerRequiredLine, _addedBlock));
							if (wrappedAdds != null)
							{
								(wrappedAddsByOpener ??= [])[includeToAdd[1..^1]] = wrappedAdds;
							}
						}
						(addedOpeners ??= []).Add((includeToAdd[1..^1], openerRequiredLine - 1, lastBeforeLineIndex));
					}
					_replacedPlatformTypesLines = null;
					_platformTypesClosersAfter = null;
					_pendingPlatformTypesClosers = null;
					if (addedOpeners != null)
					{
						(_replacedPlatformTypesLines, _platformTypesClosersAfter, List<string> unclosed) = GetPlatformTypesCloserLines(_platformTypesPairLines, IsRemovedLine, addedOpeners,
							opener => wrappedAddsByOpener?.ContainsKey(opener) == true);
						foreach (string opener in unclosed)
						{
							_includesToAdd.Remove($"\"{opener}\"");
							_files._logger.LogWarning("{IWYUFilePath} - Leaves out \"{Opener}\", with no line to write its closer after", _info.File, opener);
						}
						_pendingPlatformTypesClosers = PendingPlatformTypesClosers.Create(addedOpeners, wrappedAddsByOpener, _replacedPlatformTypesLines);
					}
					_platformTypesCloserLines = [.. (_replacedPlatformTypesLines?.Values ?? Enumerable.Empty<string>()).Concat(_platformTypesClosersAfter?.Values ?? Enumerable.Empty<string>()).Where(path => GetPlatformTypesCloser(path) == null).Select(path => $"#include \"{path}\"")
						.Concat(_pendingPlatformTypesClosers?.Lines ?? Enumerable.Empty<string>())];
				}

				bool EntersInclude(string full, string entered)
				{
					IWYUIncludeEntry? entry = _info.IncludesSeenInFile.Find(seen => seen.Full == full) ?? _info.Includes.Find(need => need.Full == full);
					return entry != null && ((_postEditClosureOf != null ? _postEditClosureOf(entry) : null) ?? AsWrittenClosureOf(entry))?.Contains(entered) == true;
				}

				// Builds the predecessors and floors of the added lines
				void PrepareLineFloors()
				{
					_linePredecessors = null;
					if (_predecessorsByInclude != null)
					{
						_linePredecessors = [];
						foreach ((string successor, List<string> predecessors) in _predecessorsByInclude)
						{
							_linePredecessors["#include " + successor] = [.. predecessors.Select(predecessor => "#include " + predecessor)];
						}
					}
					_lineFloors = null;
					if (_entryStateFloors != null && GetUndefinitionFloors(_info.Includes, _cleanedupIncludePaths,
						include => _spelledLines.ContainsKey(include.Full) ? null : _postEditClosureOf != null ? _postEditClosureOf(include) : SeenClosureOf(include, false), _entryStateFloors) is { } floors)
					{
						_lineFloors = floors.ToDictionary(floor => "#include " + floor.Key, floor => floor.Value - 1);
					}
					// A need whose text read this file's own text in the original compile goes below the last line it read, and so does an add entering it
					_afterLineFloors = null;
					if (GetAfterLineFloors(_info.Includes, _cleanedupIncludePaths,
						include => _spelledLines.ContainsKey(include.Full) ? null : _postEditClosureOf != null ? _postEditClosureOf(include) : SeenClosureOf(include, false)) is { } afterFloors)
					{
						_afterLineFloors = afterFloors.ToDictionary(floor => "#include " + floor.Key, floor => floor.Value - 1);
						Interlocked.Add(ref _files._statAfterLineFloored, _afterLineFloors.Count);
						Interlocked.Increment(ref _files._statAfterLineFiles);
						_lineFloors ??= [];
						foreach ((string line, int floor) in _afterLineFloors)
						{
							_lineFloors[line] = Math.Max(_lineFloors.GetValueOrDefault(line, -1), floor);
						}
					}
					if (_keptAsWrittenExcuses != null && _needsByFull != null)
					{
						foreach ((string quoted, string full) in _cleanedupIncludePaths)
						{
							if (!_spelledLines.ContainsKey(full) && _needsByFull.TryGetValue(full, out IWYUIncludeEntry? addEntry))
							{
								HoldAddsBelowKeptAsWrittenExcusers(_keptAsWrittenExcuses, _spelledLines, _conditionalBlocks, full,
									_postEditClosureOf != null ? _postEditClosureOf(addEntry) : SeenClosureOf(addEntry, false), _requiredBeforeLines?.GetValueOrDefault(quoted) ?? 0, BlockOf(addEntry), _excuserFloors ??= []);
							}
						}
					}
					if (_excuserFloors != null)
					{
						foreach ((string quoted, string full) in _cleanedupIncludePaths)
						{
							if (!_spelledLines.ContainsKey(full) && _excuserFloors.TryGetValue(full, out int floor))
							{
								_lineFloors ??= [];
								_lineFloors["#include " + quoted] = Math.Max(_lineFloors.GetValueOrDefault("#include " + quoted, -1), floor);
							}
						}
					}
				}

				IEnumerable<string> PredecessorLinesOf(string line) => _linePredecessors != null && _linePredecessors.TryGetValue(line, out List<string>? predecessors) ? predecessors : [];

				// The old line index of the line ending the last of this file's declarations an add's text read, -1 when none
				int AfterFloorOf(string line) => _afterLineFloors != null && _afterLineFloors.TryGetValue(line, out int floor) ? floor : -1;

				int RequiredBeforeOfAdd(string line) => _requiredBeforeLines != null && _requiredBeforeLines.TryGetValue(line.Substring("#include ".Length), out int requiredBeforeLine) ? requiredBeforeLine : 0;

				// Logs an add that no slot below its after line and above the line its use needs it before takes
				void LogUnslottedAfterLine(string line, int requiredBeforeLine)
				{
					Interlocked.Increment(ref _files._statAfterLineUnslotted);
					_files._logger.LogWarning("{IWYUFilePath} - No slot for {Include} below line {AfterLine}{BeforeBound}; written where it goes without the after-line bound", _info.File, line.Substring("#include ".Length),
						AfterFloorOf(line) + 1, requiredBeforeLine > 0 ? $" and above line {requiredBeforeLine}" : "");
				}

				void LogSlottedAfterLine(string line, int anchor)
				{
					Interlocked.Increment(ref _files._statAfterLineSlotted);
					_files._logger.LogDebug("{IWYUFilePath} - {Include} written after line {Anchor}, below line {AfterLine} its text read", _info.File, line.Substring("#include ".Length), anchor + 1, AfterFloorOf(line) + 1);
				}

				// The old line index of the file's own #undef or of the line ending the last declaration its text read an add is written below, -1 when none
				int FloorOf(string line) => _lineFloors != null && _lineFloors.TryGetValue(line, out int floor) ? floor : -1;

				// An add waits for the includes it has to follow: the adds not written yet and the kept lines at or after oldLineIndex, and its #undef
				bool FollowsUnwrittenLine(string line, int oldLineIndex)
				{
					if (FloorOf(line) >= oldLineIndex)
					{
						return true;
					}
					foreach (string predecessor in PredecessorLinesOf(line))
					{
						if (_linesToAdd.Contains(predecessor))
						{
							return true;
						}
						if (_cleanedupIncludePaths.TryGetValue(predecessor.Substring("#include ".Length), out string? full) && _spelledLines.TryGetValue(full, out int spelledLine)
							&& spelledLine - 1 >= oldLineIndex && !IsRemovedLine(spelledLine - 1))
						{
							return true;
						}
					}
					return false;
				}

				// Counts the edits and logs them when not writing
				void CountAndLogEdits()
				{
					Interlocked.Increment(ref _isCpp ? ref _files._statCppsUpdated : ref _files._statHeadersUpdated);
					Interlocked.Add(ref _files._statIncludesAdded, _linesToAdd.Count + _platformTypesCloserLines.Count);
					Interlocked.Add(ref _files._statIncludesRemoved, _linesToRemove.Count);
					Interlocked.Add(ref _files._statIncludesRemovedTransitive, _linesToRemove.Count(pair => _transitivelyIncluded.ContainsKey(pair.Value)));
					Interlocked.Add(ref _files._statForwardDeclarationsAdded, _forwardDeclarationsToAdd.Count);
					if (_files._sortedLog != null)
					{
						List<string> logLines = [];
						{
							foreach (string i in _linesToAdd.Concat(_platformTypesCloserLines))
							{
								logLines.Add("  +" + i);
							}
							foreach (KeyValuePair<string, string> pair in _linesToRemove)
							{
								string line = "  -" + pair.Key;
								string? reason;
								if (_transitivelyIncluded.TryGetValue(pair.Value, out reason))
								{
									line += "  (Transitively included from " + reason + ")";
								}
								logLines.Add(line);
							}
							foreach (string i in _forwardDeclarationsToAdd)
							{
								logLines.Add("  +" + i);
							}
						}
						lock (_files._sortedLog)
						{
							_files._sortedLog.Add(_info.File, logLines);
						}
					}
				}

				// Collects the conditional add lines
				void CollectConditionalLines()
				{
					_conditionalLines = null;
					if (_conditionalPlacements != null)
					{
						foreach (string includeToAdd in _includesToAdd)
						{
							if (_cleanedupIncludePaths.TryGetValue(includeToAdd, out string? addedPath) && _conditionalPlacements.TryGetValue(addedPath, out ConditionalIncludePlacement? placement)
								&& _linesToAdd.Remove("#include " + includeToAdd))
							{
								(_conditionalLines ??= []).Add(("#include " + includeToAdd, placement));
								foreach ((string _, ConditionalIncludePlacement extra) in _extraConditionalPlacements?.Where(extra => extra.Full == addedPath) ?? [])
								{
									_conditionalLines.Add(("#include " + includeToAdd, extra));
								}
							}
						}
					}
					foreach (string replacing in _replacedPlatformTypesLines?.Values ?? Enumerable.Empty<string>())
					{
						_linesToAdd.Remove($"#include \"{replacing}\"");
					}
				}

				// Adds the lines to a file that has no includes
				void EditFileWithoutIncludes()
				{
					List<string> addLines = [.. OrderAfterPredecessors(_linesToAdd, PredecessorLinesOf)];
					foreach (string flooredLine in _afterLineFloors != null ? addLines.Where(_afterLineFloors.ContainsKey) : [])
					{
						LogUnslottedAfterLine(flooredLine, RequiredBeforeOfAdd(flooredLine));
					}
					_pendingPlatformTypesClosers?.Insert(addLines, 0);
					_pendingPlatformTypesClosers?.Flush(addLines);
					if (_conditionalLines != null)
					{
						List<string> groups = GetConditionalIncludeLines(_conditionalLines.Select(add => (add.Line, add.Placement with { Anchor = AfterIncludeBlockAnchor, Opened = add.Placement.Chain })), PredecessorLinesOf)[AfterIncludeBlockAnchor];
						addLines.AddRange(_linesToAdd.Count == 0 ? groups.Skip(1) : groups);
					}
					_newLines = AddToFileWithoutIncludes(_existingLines, _directiveLines, addLines, _firstForwardDeclareLine, _forwardDeclarationsToAdd);
				}

				// Writes the new lines of a file with includes
				[SuppressMessage("Maintainability", "CA1505:Avoid unmaintainable code", Justification = "@TODO Refactor into smaller methods")]
				void EditIncludeLines()
				{
					// This is a bit of a tricky problem to solve in a generic ways since there are lots of exceptions and hard to make assumptions
					int contiguousNonIncludeLineCount = 0;
					bool isInFirstIncludeBlock = true;
					int lastSeenIncludeBeforeCode = -1;
					int firstForwardDeclareLineIndex = -1;
					int lastConfigurationLineIndex = GetLastConfigurationLineInFirstIncludeBlock(_directiveLines, out int firstIncludeBlockEnd);
					int configuredIncludeLineIndex = GetConfiguredIncludeAfterFirstIncludeBlock(_directiveLines, firstIncludeBlockEnd, line => _linesToRemove.ContainsKey(line));
					int configuredIncludeNewIndex = -1;
					// An add slots into the group the include order gives it, never above a cpp's first include, the matching header, a configuration line or a line it has to follow
					int lowestSlotAnchor = GetLowestSlotAnchor(_directiveLines, _isCpp, _matchingHeaderLineIndex, lastConfigurationLineIndex);
					HashSet<string> addedLines = [.. _includesToAdd.Select(include => "#include " + include)];
					Dictionary<string, int> slotAnchors = [];
					int SlotLowest(string line, int lowest)
					{
						lowest = Math.Max(lowest, FloorOf(line));
						foreach (string predecessor in PredecessorLinesOf(line))
						{
							if (slotAnchors.TryGetValue(predecessor, out int predecessorAnchor))
							{
								lowest = Math.Max(lowest, predecessorAnchor);
							}
							else if (addedLines.Contains(predecessor))
							{
								return Int32.MaxValue;
							}
							else if (_cleanedupIncludePaths.TryGetValue(predecessor.Substring("#include ".Length), out string? full) && _spelledLines.TryGetValue(full, out int spelledLine) && !IsRemovedLine(spelledLine - 1))
							{
								lowest = Math.Max(lowest, spelledLine - 1);
							}
						}
						return lowest;
					}
					// Lines starting a group of their own get a blank line on each side
					HashSet<int>? newGroupAnchors = null;
					// An include whose use comes before a later #include goes where nothing between it and that use can hide it
					Dictionary<int, SortedSet<string>>? requiredLinesByAnchor = null;
					if (_requiredBeforeLines != null)
					{
						Dictionary<string, int> requiredAnchors = [];
						foreach ((string requiredInclude, int requiredBeforeLine) in _requiredBeforeLines)
						{
							string requiredLine = "#include " + requiredInclude;
							if (_linesToAdd.Remove(requiredLine))
							{
								requiredAnchors[requiredLine] = GetRequiredAddAnchor(_directiveLines, requiredBeforeLine, _matchingHeaderLineIndex);
							}
						}
						foreach (string requiredLine in OrderAfterPredecessors(requiredAnchors.Keys.Order(IncludeLineComparer), PredecessorLinesOf))
						{
							int anchor = requiredAnchors[requiredLine];
							int lowest = SlotLowest(requiredLine, lowestSlotAnchor);
							if (anchor >= 0 && anchor > lowest)
							{
								// Nothing goes below the inlined generated source that sits in the same or an enclosing block
								int end = anchor;
								int block = _conditionalBlocks[anchor];
								int inlineGenerated = GetInlineGeneratedIncludeLine(_directiveLines, lowest, anchor);
								if (inlineGenerated != -1 && IsSameOrNestedBlock(block, _conditionalBlocks[inlineGenerated], _blockParents))
								{
									end = inlineGenerated - 1;
									block = _conditionalBlocks[inlineGenerated];
								}
								anchor = GetIncludeSlotAnchor(_directiveLines, _conditionalBlocks, _blockParents, requiredLine, end, block, lowest, IsRemovedLine, out bool inGroup);
								if (!inGroup && end != requiredAnchors[requiredLine])
								{
									anchor = GetRequiredIncludeGroupSlot(_directiveLines, _conditionalBlocks, _blockParents, requiredLine, anchor, end, block, lowest, _codeBlock, firstIncludeBlockEnd, _includeBlockCodeLine, IsRemovedLine, out inGroup);
									if (!inGroup)
									{
										(newGroupAnchors ??= []).Add(anchor);
									}
								}
							}
							int afterFloor = AfterFloorOf(requiredLine);
							if (afterFloor > anchor)
							{
								// Its text read this file's text down to afterFloor: the first place below that and above its use takes it, as a group of its own
								int afterUseIndex = _requiredBeforeLines[requiredLine.Substring("#include ".Length)] - 1;
								int flooredAnchor = afterUseIndex < _directiveLines.Length ? GetAfterLineSlotAnchor(_directiveLines, _conditionalBlocks, lowest != Int32.MaxValue ? Math.Max(afterFloor, lowest) : afterFloor, afterUseIndex - 1,
									slotBlock => IsSameOrNestedBlock(_conditionalBlocks[afterUseIndex], slotBlock, _blockParents)) : -1;
								if (flooredAnchor != -1)
								{
									anchor = flooredAnchor;
									(newGroupAnchors ??= []).Add(anchor);
									LogSlottedAfterLine(requiredLine, anchor);
								}
								else
								{
									LogUnslottedAfterLine(requiredLine, afterUseIndex + 1);
								}
							}
							slotAnchors[requiredLine] = anchor;
							requiredLinesByAnchor ??= [];
							if (!requiredLinesByAnchor.TryGetValue(anchor, out SortedSet<string>? anchored))
							{
								requiredLinesByAnchor[anchor] = anchored = new(IncludeLineComparer);
							}
							anchored.Add(requiredLine);
						}
					}
					// The other adds go into the normal group, after every required add, or start one after the matching header when there is none
					Dictionary<int, SortedSet<string>>? slottedLinesByAnchor = null;
					if (_linesToAdd.Count != 0 && configuredIncludeLineIndex == -1)
					{
						int requiredLowest = requiredLinesByAnchor != null ? Math.Max(lowestSlotAnchor, requiredLinesByAnchor.Keys.Max()) : lowestSlotAnchor;
						int groupEnd = GetNormalIncludeGroupEnd(_directiveLines, _conditionalBlocks, _blockParents, _codeBlock, requiredLowest, firstIncludeBlockEnd, _includeBlockCodeLine, IsRemovedLine);
						foreach (string line in OrderAfterPredecessors(_linesToAdd, PredecessorLinesOf))
						{
							int lowest = SlotLowest(line, requiredLowest);
							int anchor;
							if (groupEnd > lowest)
							{
								anchor = GetIncludeSlotAnchor(_directiveLines, _conditionalBlocks, _blockParents, line, groupEnd, _conditionalBlocks[groupEnd], lowest, IsRemovedLine, out _);
							}
							else if (groupEnd == -1 && lowest >= 0 && (lowest == _matchingHeaderLineIndex || (newGroupAnchors != null && newGroupAnchors.Contains(lowest))))
							{
								anchor = lowest;
								(newGroupAnchors ??= []).Add(anchor);
							}
							else if (lowest >= 0 && lowest == AfterFloorOf(line))
							{
								// Below the normal group, the first place under the last line its text read starts a group of its own
								anchor = GetAfterLineSlotAnchor(_directiveLines, _conditionalBlocks, lowest, _directiveLines.Length - 1, slotBlock => slotBlock == _codeBlock);
								if (anchor == -1)
								{
									continue;
								}
								(newGroupAnchors ??= []).Add(anchor);
								LogSlottedAfterLine(line, anchor);
							}
							else if (lowest >= 0 && lowest == FloorOf(line) && _conditionalBlocks[lowest] == _codeBlock)
							{
								// Below the normal group, the file's own #undef starts a group of its own
								anchor = lowest;
								(newGroupAnchors ??= []).Add(anchor);
							}
							else
							{
								continue;
							}
							slotAnchors[line] = anchor;
							slottedLinesByAnchor ??= [];
							if (!slottedLinesByAnchor.TryGetValue(anchor, out SortedSet<string>? anchored))
							{
								slottedLinesByAnchor[anchor] = anchored = new(IncludeLineComparer);
							}
							anchored.Add(line);
						}
						_linesToAdd.RemoveWhere(slotAnchors.ContainsKey);
					}
					// A conditional add follows the same rule: nothing goes above the matching header; one into an existing branch slots into it
					Dictionary<int, List<string>>? conditionalLinesByAnchor = null;
					List<string>? conditionalGroupLines = null;
					if (_conditionalLines != null)
					{
						conditionalLinesByAnchor = GetConditionalIncludeLines(JoinTrailingConditionalGroups(_directiveLines, firstIncludeBlockEnd, [.. _conditionalLines.Select(add =>
						{
							ConditionalIncludePlacement placement = add.Placement.Anchor == AfterIncludeBlockAnchor || add.Placement.Anchor >= _matchingHeaderLineIndex ? add.Placement
								: GetAnchoredConditionalIncludePlacement(_conditionalBlocks, _blockParents, add.Placement.Chain, add.Placement.Key, _matchingHeaderLineIndex);
							if (placement.Opened.Length == 0 && placement.Anchor >= 0 && placement.Anchor > _matchingHeaderLineIndex)
							{
								placement = placement with { Anchor = GetIncludeSlotAnchor(_directiveLines, _conditionalBlocks, _blockParents, add.Line, placement.Anchor, placement.Block, _matchingHeaderLineIndex, IsRemovedLine, out _) };
							}
							if (placement.Anchor != AfterIncludeBlockAnchor && AfterFloorOf(add.Line) > placement.Anchor)
							{
								LogUnslottedAfterLine(add.Line, RequiredBeforeOfAdd(add.Line));
							}
							return (add.Line, placement);
						})]), PredecessorLinesOf);
						conditionalLinesByAnchor.Remove(AfterIncludeBlockAnchor, out conditionalGroupLines);
					}
					// Writes the adds anchored after old line index anchor; the new index of the last line of an unconditional add's group, else -1
					int AddRequiredLines(int anchor)
					{
						List<string>? anchoredLines = null;
						if (requiredLinesByAnchor != null && requiredLinesByAnchor.Remove(anchor, out SortedSet<string>? required))
						{
							anchoredLines = [.. OrderAfterPredecessors(required, PredecessorLinesOf)];
						}
						if (slottedLinesByAnchor != null && slottedLinesByAnchor.Remove(anchor, out SortedSet<string>? slotted))
						{
							(anchoredLines ??= []).AddRange(OrderAfterPredecessors(slotted, PredecessorLinesOf));
						}
						if (anchoredLines != null)
						{
							_pendingPlatformTypesClosers?.Insert(anchoredLines, 0);
						}
						bool newGroup =anchoredLines != null && newGroupAnchors != null && newGroupAnchors.Contains(anchor);
						if (newGroup && _newLines.Count != 0 && !String.IsNullOrWhiteSpace(_newLines[^1]))
						{
							_newLines.Add("");
						}
						_newLines.AddRange(anchoredLines ?? []);
						if (conditionalLinesByAnchor != null && conditionalLinesByAnchor.Remove(anchor, out List<string>? conditional))
						{
							_newLines.AddRange(conditional);
						}
						int written = anchoredLines != null ? _newLines.Count - 1 : -1;
						if (newGroup && anchor + 1 < _existingLines.Length && !String.IsNullOrWhiteSpace(_existingLines[anchor + 1]))
						{
							_newLines.Add("");
						}
						return written;
					}
					int writtenBeforeFirstLine = AddRequiredLines(-1);
					if (writtenBeforeFirstLine != -1)
					{
						lastSeenIncludeBeforeCode = writtenBeforeFirstLine;
					}
					bool[] removedLines = new bool[_existingLines.Length];
					for (int index = 0; index < _existingLines.Length; ++index)
					{
						ReadOnlySpan<char> directive = _directiveLines[index].AsSpan().TrimStart();
						removedLines[index] = directive.Length > 0 && directive[0] == '#' && directive.Slice(1).TrimStart().StartsWith("include") && IsRemovedLine(index)
							&& _replacedPlatformTypesLines?.ContainsKey(index) != true;
					}
					ICollection<int>? addAnchors = requiredLinesByAnchor?.Keys;
					if (slottedLinesByAnchor != null)
					{
						HashSet<int> anchors = [.. slottedLinesByAnchor.Keys];
						anchors.UnionWith(addAnchors ?? []);
						addAnchors = anchors;
					}
					if (conditionalLinesByAnchor != null && conditionalLinesByAnchor.Count != 0)
					{
						HashSet<int> anchors = [.. conditionalLinesByAnchor.Keys];
						anchors.UnionWith(addAnchors ?? []);
						addAnchors = anchors;
					}
					bool[] emptiedLines = GetEmptiedConditionalLines(_existingLines, _directiveLines, removedLines, addAnchors);
					int[] braceDepths = GetBraceDepths(_directiveLines);
					int forwardDeclarationAnchor = GetForwardDeclarationAnchor(_directiveLines, _conditionalBlocks, braceDepths, _firstCodeLine, _codeBlock);
					int forwardDeclarationAnchorNewIndex = -1;
					// The new index each old line is written at, or the line after it goes, so a trailing add can tell whether it lands below its after line
					int[]? oldLineNewIndexes = _afterLineFloors != null ? new int[_existingLines.Length] : null;
					for (int oldLineIndex = 0; oldLineIndex < _existingLines.Length; ++oldLineIndex)
					{
						if (oldLineNewIndexes != null)
						{
							oldLineNewIndexes[oldLineIndex] = _newLines.Count;
						}
						string oldLine = _existingLines[oldLineIndex];
						ReadOnlySpan<char> oldLineSpan = _directiveLines[oldLineIndex].AsSpan().TrimStart();
						bool startsWithHash = oldLineSpan.Length > 0 && oldLineSpan[0] == '#';
						if (startsWithHash)
						{
							oldLineSpan = oldLineSpan.Slice(1).TrimStart();
						}
						bool isInclude = startsWithHash && oldLineSpan.StartsWith("include");
						string oldLineTrimmedStart = _directiveLines[oldLineIndex].TrimStart();
						if (!isInclude)
						{
							if (isInFirstIncludeBlock)
							{
								if (!String.IsNullOrEmpty(oldLineTrimmedStart))
								{
									++contiguousNonIncludeLineCount;
								}
								if (lastSeenIncludeBeforeCode != -1 && contiguousNonIncludeLineCount > 10)
								{
									isInFirstIncludeBlock = false;
								}
								if (oldLineTrimmedStart.StartsWith("#if", StringComparison.Ordinal))
								{
									// This logic is a bit shaky but handle the situations where file starts with #if and ends with #endif
									if (lastSeenIncludeBeforeCode != -1)
									{
										isInFirstIncludeBlock = false;
									}
								}
								// This need to be inside "IsInFirstIncludeBlock" check because some files have forward declares far down in the file
								if (_firstForwardDeclareLine == oldLine)
								{
									firstForwardDeclareLineIndex = _newLines.Count;
								}
							}
							if (!emptiedLines[oldLineIndex] && !IsBlankLineDoubledByRemoval(_existingLines, oldLineIndex, _newLines))
							{
								_newLines.Add(oldLine);
							}
							if (_platformTypesClosersAfter != null && _platformTypesClosersAfter.TryGetValue(oldLineIndex, out string? closerAfterBlock))
							{
								_newLines.Add($"#include \"{closerAfterBlock}\"");
							}
							_pendingPlatformTypesClosers?.KeptLineWritten(oldLineIndex, _newLines);
							int written = AddRequiredLines(oldLineIndex);
							if (written != -1 && isInFirstIncludeBlock)
							{
								lastSeenIncludeBeforeCode = written;
							}
							if (oldLineIndex == forwardDeclarationAnchor)
							{
								forwardDeclarationAnchorNewIndex = _newLines.Count - 1;
							}
							continue;
						}
						contiguousNonIncludeLineCount = 0;
						if (braceDepths[oldLineIndex] > 0)
						{
							isInFirstIncludeBlock = false;
						}
						if (!IsRemovedLine(oldLineIndex))
						{
							// If we find #include SOME_DEFINE we assume that should be last and "end" the include block with that
							if (!oldLineTrimmedStart.Contains('\"', StringComparison.Ordinal) && !oldLineTrimmedStart.Contains('<', StringComparison.Ordinal))
							{
								isInFirstIncludeBlock = false;
							}
							// An add can carry the use a pending required include has to precede, so adds wait until every required include is placed
							else if (_linesToAdd.Count != 0 && isInFirstIncludeBlock && configuredIncludeLineIndex == -1 && oldLineIndex > lastConfigurationLineIndex && (!_isCpp || lastSeenIncludeBeforeCode != -1)
								&& (requiredLinesByAnchor == null || requiredLinesByAnchor.Count == 0))
							{
								int slottedStart = _newLines.Count;
								SlotInBefore(_linesToAdd, oldLine, _newLines, _linePredecessors != null || _lineFloors != null ? line => FollowsUnwrittenLine(line, oldLineIndex) : null);
								_pendingPlatformTypesClosers?.Insert(_newLines, slottedStart);
							}
							if (oldLineNewIndexes != null)
							{
								oldLineNewIndexes[oldLineIndex] = _newLines.Count;
							}
							_newLines.Add(oldLine);
							if (oldLineIndex == configuredIncludeLineIndex)
							{
								configuredIncludeNewIndex = _newLines.Count - 1;
							}
						}
						else
						{
							firstForwardDeclareLineIndex = -1; // This should never happen, but just in case, reset since lines have changed
							if (!_includesToAdd.Contains(_linesToRemove[oldLine]) && !_linesRemoved.Contains(oldLine))
							{
								_linesRemoved.Add(oldLine);
							}
							if (_replacedPlatformTypesLines != null && _replacedPlatformTypesLines.TryGetValue(oldLineIndex, out string? replacing))
							{
								_newLines.Add($"#include \"{replacing}\"");
							}
						}
						if (_platformTypesClosersAfter != null && _platformTypesClosersAfter.TryGetValue(oldLineIndex, out string? closer))
						{
							_newLines.Add($"#include \"{closer}\"");
						}
						_pendingPlatformTypesClosers?.KeptLineWritten(oldLineIndex, _newLines);
						int lastWritten = AddRequiredLines(oldLineIndex);
						if (oldLineIndex == forwardDeclarationAnchor)
						{
							forwardDeclarationAnchorNewIndex = _newLines.Count - 1;
						}
						if (isInFirstIncludeBlock)
						{
							lastSeenIncludeBeforeCode = lastWritten != -1 ? lastWritten : _newLines.Count - 1;
						}
					}
					List<string> trailingLines = [.. OrderAfterPredecessors(_linesToAdd, PredecessorLinesOf)];
					_pendingPlatformTypesClosers?.Insert(trailingLines, 0);
					_pendingPlatformTypesClosers?.Flush(trailingLines);
					trailingLines.AddRange(conditionalGroupLines ?? []);
					// A trailing add written at insertPos has to land below the old line its after line bound names
					void LogTrailingAboveAfterLines(int insertPos)
					{
						foreach (string trailingLine in oldLineNewIndexes != null ? trailingLines : [])
						{
							int afterFloor = AfterFloorOf(trailingLine);
							if (afterFloor >= 0 && (afterFloor >= oldLineNewIndexes!.Length || oldLineNewIndexes[afterFloor] >= insertPos))
							{
								LogUnslottedAfterLine(trailingLine, RequiredBeforeOfAdd(trailingLine));
							}
						}
					}
					if (trailingLines.Count > 0 && configuredIncludeNewIndex != -1)
					{
						// The .generated.h has to stay the last include, as in the branch below
						int insertPos = configuredIncludeNewIndex + 1;
						if (_newLines[configuredIncludeNewIndex].Contains(".generated.h", StringComparison.Ordinal) || _newLines[configuredIncludeNewIndex].Contains(".gen.h", StringComparison.Ordinal))
						{
							--insertPos;
						}
						LogTrailingAboveAfterLines(insertPos);
						_newLines.InsertRange(insertPos, trailingLines);
						if (forwardDeclarationAnchorNewIndex != -1 && forwardDeclarationAnchorNewIndex >= insertPos - 1)
						{
							forwardDeclarationAnchorNewIndex += trailingLines.Count;
						}
						if (lastSeenIncludeBeforeCode >= insertPos)
						{
							lastSeenIncludeBeforeCode += trailingLines.Count;
						}
						// Forward declarations go after the new includes, which end at the configured include's new index (it moved past them if it is the .generated.h), and not in an existing forward declaration block that comes before them
						lastSeenIncludeBeforeCode = Math.Max(lastSeenIncludeBeforeCode, configuredIncludeNewIndex + trailingLines.Count);
						if (firstForwardDeclareLineIndex >= insertPos)
						{
							firstForwardDeclareLineIndex += trailingLines.Count;
						}
						else
						{
							firstForwardDeclareLineIndex = -1;
						}
					}
					else if (trailingLines.Count > 0)
					{
						if (lastSeenIncludeBeforeCode == -1)
						{
							throw new IWYUUnsupportedFormattingException($"Code structure to complicated for IWYU to update {_info.File}. Definitions before includes?");
						}
						int insertPos = lastSeenIncludeBeforeCode + 1;
						if (_newLines[lastSeenIncludeBeforeCode].Contains(".generated.h", StringComparison.Ordinal) || _newLines[lastSeenIncludeBeforeCode].Contains(".gen.h", StringComparison.Ordinal))
						{
							--insertPos;
						}
						LogTrailingAboveAfterLines(insertPos);
						_newLines.InsertRange(insertPos, trailingLines);
						lastSeenIncludeBeforeCode += trailingLines.Count;
						if (forwardDeclarationAnchorNewIndex != -1 && forwardDeclarationAnchorNewIndex >= insertPos - 1)
						{
							forwardDeclarationAnchorNewIndex += trailingLines.Count;
						}
						if (firstForwardDeclareLineIndex != -1 && firstForwardDeclareLineIndex > lastSeenIncludeBeforeCode)
						{
							firstForwardDeclareLineIndex += trailingLines.Count;
						}
					}
					if (_forwardDeclarationsToAdd.Count > 0)
					{
						// TODO: Need to make sure we are not in #if/#endif
						InsertForwardDeclarations(_newLines, Math.Max(lastSeenIncludeBeforeCode, forwardDeclarationAnchorNewIndex), firstForwardDeclareLineIndex, _forwardDeclarationsToAdd);
					}
				}

				// Moves the removed includes of a public engine header into the deprecated include scope
				void AddDeprecationScope()
				{
					// If file is public, in engine and we have a deprecation tag set we will add a deprecated include scope at the end of the file (unless scope already exists, then we'll add it inside that)
					string engineDir = Unreal.EngineDirectory.FullName.Replace('\\', '/');
					if (!(_info.IsPrivate || _isInternal) && _info.File.StartsWith(engineDir, StringComparison.Ordinal) && !String.IsNullOrEmpty(_mode.HeaderDeprecationTag))
					{
						Dictionary<string, string> printableToFull = [];
						foreach (IWYUIncludeEntry seen in _info.IncludesSeenInFile)
						{
							printableToFull.TryAdd(seen.Printable, seen.Full);
						}
						_linesRemoved.RemoveAll(line =>
						{
							ReadOnlySpan<char> includeSpan = line.AsSpan(8).TrimStart();
							char leadingIncludeChar = includeSpan[0];
							if (leadingIncludeChar != '"' && leadingIncludeChar != '<')
							{
								return false;
							}
							int index = includeSpan.Slice(1).IndexOf(leadingIncludeChar == '"' ? '"' : '>');
							if (index == -1)
							{
								return false;
							}
							includeSpan = includeSpan.Slice(1, index);
							string? full;
							if (!printableToFull.TryGetValue(includeSpan.ToString(), out full))
							{
								return false;
							}
							return _info.TransitiveIncludes.Contains(full);
						});
						MoveIntoDeprecatedIncludeScope(_newLines, _linesRemoved, "#if " + _mode.HeaderDeprecationTag);
					}
				}
			}
		}

		// What the needs supply through their own closures; holds a need only when another need reaches it
		internal static HashSet<string> GetDeliveredByNeeds(IWYUInfo info)
		{
			HashSet<string> delivered = new(info.TransitiveIncludes.Count);
			foreach (IWYUIncludeEntry include in info.Includes)
			{
				if (include.Resolved != null && include.Resolved != info)
				{
					CalculateTransitive(info, include.Resolved, delivered, null, false, false);
				}
			}
			return delivered;
		}

		// True if a seen include stays as a redundant one: the needs deliver it, and it stands where the file spelled it
		internal static bool IsKeptRedundantSeen(IWYUInfo info, IWYUIncludeEntry seen, HashSet<string> deliveredByNeeds) =>
			deliveredByNeeds.Contains(seen.Full) && (!info.HasNeeds || seen.Resolved?.HasNeeds == true);

		// Need chain from one of the file's needs to target through the needs' own needs, null when none reaches it
		internal static List<string>? FindDeliveringNeedPath(IWYUInfo info, string target)
		{
			// The target itself only counts once another need reaches it, so it is the one need not marked reached up front
			Dictionary<string, string?> parents = [];
			Queue<IWYUIncludeEntry> queue = [];
			foreach (IWYUIncludeEntry include in info.Includes)
			{
				if (include.Resolved != null && include.Resolved != info && include.Full != target && parents.TryAdd(include.Full, null))
				{
					queue.Enqueue(include);
				}
			}
			while (queue.Count > 0)
			{
				IWYUIncludeEntry current = queue.Dequeue();
				foreach (IWYUIncludeEntry next in current.Resolved!.Includes)
				{
					if (next.Resolved == info || !parents.TryAdd(next.Full, current.Full))
					{
						continue;
					}
					if (next.Full == target)
					{
						List<string> path = [];
						for (string? at = target; at != null; at = parents[at])
						{
							path.Insert(0, at);
						}
						return path;
					}
					if (next.Resolved != null)
					{
						queue.Enqueue(next);
					}
				}
			}
			return null;
		}

		// The headers a generated source reaches through its spelled includes other than the owning file, as the files will read after this pass
		internal static HashSet<string> GeneratedSourceReach(IWYUInfo generatedSource, IWYUInfo owner, IReadOnlyDictionary<string, List<IWYUIncludeEntry>> unrecordedIncludes)
		{
			HashSet<string> reached = new(StringComparer.Ordinal);
			Stack<IWYUIncludeEntry> pending = new();
			for (int index = generatedSource.IncludesSeenInFile.Count - 1; index >= 0; --index)
			{
				pending.Push(generatedSource.IncludesSeenInFile[index]);
			}
			while (pending.Count != 0)
			{
				IWYUIncludeEntry include = pending.Pop();
				if (include.Resolved == owner || include.Resolved == generatedSource || include.Full == owner.File || !reached.Add(include.Full))
				{
					continue;
				}
				IEnumerable<IWYUIncludeEntry> next = include.Resolved != null
					? (include.Resolved.Projected ? include.Resolved.Includes : include.Resolved.IncludesSeenInFile)
					: (include.UnrecordedIncludes ?? unrecordedIncludes.GetValueOrDefault(include.Full) ?? []);
				foreach (IWYUIncludeEntry nextInclude in next)
				{
					pending.Push(nextInclude);
				}
			}
			return reached;
		}

		// Calculate all indirect transitive includes for a file
		internal static void CalculateTransitive(IWYUInfo root, IWYUInfo info, HashSet<string> transitiveIncludes, HashSet<string>? transitiveForwardDeclarations, bool useSeenIncludes, bool skipPendingRemovals)
		{
			List<IWYUIncludeEntry> includes = useSeenIncludes ? info.IncludesSeenInFile : info.Includes;
			// A projected file also supplies what its rewrite adds: every recommended include is spelled there or reached through one that is
			IEnumerable<IWYUIncludeEntry> walked = useSeenIncludes && skipPendingRemovals && info.Projected ? includes.Concat(info.Includes) : includes;
			foreach (IWYUIncludeEntry include in walked)
			{
				string key = include.Full;
				// Skip includes this pass will delete, so one file is never promised a header another file is losing
				if (skipPendingRemovals && info.IsPendingRemoval(key) || include.Resolved == root || !transitiveIncludes.Add(key))
				{
					continue;
				}
				if (include.Resolved != null)
				{
					CalculateTransitive(root, include.Resolved, transitiveIncludes, transitiveForwardDeclarations, useSeenIncludes, skipPendingRemovals);
				}
				else if (useSeenIncludes && include.UnrecordedIncludes != null)
				{
					CalculateTransitiveUnrecorded(root, include.UnrecordedIncludes, transitiveIncludes, transitiveForwardDeclarations, skipPendingRemovals);
				}
			}
			if (transitiveForwardDeclarations == null)
			{
				return;
			}
			foreach (IWYUForwardEntry forwardDeclaration in info.ForwardDeclarations)
			{
				// A projected file also supplies the declarations it needs
				if (forwardDeclaration.Present || (useSeenIncludes && skipPendingRemovals && info.Projected))
				{
					transitiveForwardDeclarations.Add(forwardDeclaration.Printable);
				}
			}
		}

		// For -ExplainFile: the first include path, breadth first, from a kept include to the target over the edges of SeenClosureOf
		internal static List<string>? FindSeenClosurePath(IWYUInfo file, IWYUIncludeEntry from, string target)
		{
			IWYUInfo root = from.Resolved ?? file;
			Dictionary<string, IWYUIncludeEntry?> parents = new(StringComparer.Ordinal) { [from.Full] = null };
			Queue<IWYUIncludeEntry> queue = new();
			queue.Enqueue(from);
			while (queue.Count != 0)
			{
				IWYUIncludeEntry current = queue.Dequeue();
				IEnumerable<IWYUIncludeEntry> next;
				if (current.Resolved != null)
				{
					IWYUInfo node = current.Resolved;
					next = node.Projected ? node.IncludesSeenInFile.Concat(node.Includes).Where(entry => !node.IsPendingRemoval(entry.Full)) : node.IncludesSeenInFile;
				}
				else
				{
					next = current.UnrecordedIncludes ?? [];
				}
				foreach (IWYUIncludeEntry entry in next)
				{
					if (entry.Resolved == root || parents.ContainsKey(entry.Full))
					{
						continue;
					}
					parents[entry.Full] = current;
					if (entry.Full == target)
					{
						List<string> path = [];
						for (IWYUIncludeEntry? step = entry; step != null; step = parents[step.Full])
						{
							path.Add(step.Full);
						}
						path.Reverse();
						return path;
					}
					queue.Enqueue(entry);
				}
			}
			return null;
		}

		// Gives each kept include without a record, and each unspelled external need it may add, the seen closure of what the graphs show it including
		internal static void CalculateUnrecordedSeenClosures(IWYUInfo info, bool keepsRedundantSeen)
		{
			foreach (IWYUIncludeEntry include in info.UnspelledExternalIncludes == null ? GetExcusingIncludes(info, keepsRedundantSeen) : GetExcusingIncludes(info, keepsRedundantSeen).Concat(info.UnspelledExternalIncludes))
			{
				if (include.Resolved == null && include.UnrecordedIncludes != null)
				{
					(HashSet<string> Includes, HashSet<string> ForwardDeclarations) closure = (new(StringComparer.Ordinal), new(StringComparer.Ordinal));
					CalculateTransitiveUnrecorded(info, include.UnrecordedIncludes, closure.Includes, closure.ForwardDeclarations, true);
					include.UnrecordedSeenClosure = closure;
				}
			}
		}

		// Records the seen includes outside its needs that a rewritten file's plan still writes, and the needs it does not
		internal static bool RecordPlannedKeeps(IWYUInfo info, HashSet<string>? planRemoved)
		{
			HashSet<string>? keeps = null;
			HashSet<string>? removals = null;
			foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
			{
				bool written = planRemoved == null || !planRemoved.Contains(seen.Full) || info.KeptForDependents?.Contains(seen.Full) == true;
				if (!info.RecommendedIncludePaths.Contains(seen.Full))
				{
					if (written)
					{
						(keeps ??= new(StringComparer.Ordinal)).Add(seen.Full);
					}
				}
				else if (!written)
				{
					(removals ??= new(StringComparer.Ordinal)).Add(seen.Full);
				}
			}
			bool changed = keeps == null ? info.PlannedKeeps != null : info.PlannedKeeps == null || !keeps.SetEquals(info.PlannedKeeps);
			changed |= removals == null ? info.PlannedRemovals != null : info.PlannedRemovals == null || !removals.SetEquals(info.PlannedRemovals);
			info.PlannedKeeps = keeps;
			info.PlannedRemovals = removals;
			return changed;
		}

		// True when one of a rewritten file's includes supplies one of its needs, or the entity of a forward declaration it does not declare, in the planned closures but not once this pass is written, or the other way round
		internal static bool PlannedSupplyDiverges(IWYUInfo info, Func<IWYUIncludeEntry, HashSet<string>?> postEditClosureOf, Func<IWYUIncludeEntry, string, bool> forwardAfterEdits)
		{
			static bool Reaches(IWYUIncludeEntry include, HashSet<string>? closure, string file) => file == include.Full || closure?.Contains(file) == true;
			static bool ReachesProvider(IWYUIncludeEntry include, HashSet<string>? closure, string[]? providers) => providers != null && Array.Exists(providers, provider => Reaches(include, closure, provider));
			List<IWYUIncludeEntry> needs = info.Includes;
			for (int index = 0, count = needs.Count + info.IncludesSeenInFile.Count; index < count; ++index)
			{
				IWYUIncludeEntry include = index < needs.Count ? needs[index] : info.IncludesSeenInFile[index - needs.Count];
				HashSet<string>? planned = SeenClosureOf(include, false);
				HashSet<string>? postEdit = postEditClosureOf(include);
				if (!ReferenceEquals(planned, postEdit))
				{
					foreach (IWYUIncludeEntry need in needs)
					{
						if ((Reaches(include, planned, need.Full) || ReachesNeed(include, need, planned)) != (Reaches(include, postEdit, need.Full) || ReachesNeed(include, need, postEdit, planned)))
						{
							return true;
						}
					}
				}
				HashSet<string>? plannedForwards = null;
				foreach (IWYUForwardEntry forward in info.ForwardDeclarations)
				{
					if (forward.Present)
					{
						continue;
					}
					bool plannedSupply = (plannedForwards ??= SeenClosureOf(include, true) ?? []).Contains(forward.Printable) || ReachesProvider(include, planned, forward.Providers);
					if (plannedSupply != (forwardAfterEdits(include, forward.Printable) || ReachesProvider(include, postEdit, forward.Providers)))
					{
						return true;
					}
				}
			}
			return false;
		}

		// Confirms plans round by round until a round changes none, then releases the keeps for dependents no written plan needs
		internal static List<IWYUInfo> ConfirmPlans(List<IWYUInfo> toConfirm, int maxRounds, Func<List<IWYUInfo>, List<IWYUInfo>?> confirmRound, Func<List<IWYUInfo>> releaseKeeps)
		{
			bool releaseDue = true;
			for (int round = 0; ; )
			{
				if (toConfirm.Count == 0)
				{
					if (!releaseDue)
					{
						return [];
					}
					releaseDue = false;
					toConfirm = releaseKeeps();
					if (toConfirm.Count == 0)
					{
						return [];
					}
					continue;
				}
				if (round >= maxRounds)
				{
					return toConfirm;
				}
				List<IWYUInfo>? next = confirmRound(toConfirm);
				round++;
				if (next == null)
				{
					toConfirm = [];
					continue;
				}
				releaseDue = true;
				toConfirm = next;
			}
		}

		// Decides the includes kept for dependents again from none, against the plans as the write does them
		internal static List<IWYUInfo> ReleaseUnneededKeeps(Dictionary<string, IWYUInfo> infos, ConcurrentDictionary<IWYUInfo, PlannedIncludeEdits> plans, ILogger logger, string[]? explainFiles = null, IReadOnlyList<OpaqueDependent>? opaqueDependents = null, Dictionary<IWYUInfo, HashSet<string>>? releasedBefore = null)
		{
			Dictionary<IWYUInfo, HashSet<string>> previousKeeps = [];
			foreach (IWYUInfo info in infos.Values)
			{
				HashSet<string>? keptAgain = null;
				if (info.KeptForDependents is { Count: > 0 } keeps)
				{
					previousKeeps.Add(info, keeps);
					if (releasedBefore != null && releasedBefore.TryGetValue(info, out HashSet<string>? released) && keeps.Any(released.Contains))
					{
						keptAgain = new(keeps.Where(released.Contains), StringComparer.Ordinal);
					}
				}
				info.KeptForDependents = keptAgain;
			}
			if (previousKeeps.Count == 0)
			{
				return [];
			}
			// A plan's removals leave out what it kept for dependents; without the keeps they are removed too, except the keeps made again after a release
			ConcurrentDictionary<IWYUInfo, PlannedIncludeEdits> unkeptPlans = new(plans);
			foreach (KeyValuePair<IWYUInfo, HashSet<string>> pair in previousKeeps)
			{
				PlannedIncludeEdits unkept = plans.TryGetValue(pair.Key, out PlannedIncludeEdits? plan)
					? new() { Removed = [.. plan.Removed], Added = plan.Added, ForwardsAdded = plan.ForwardsAdded, ExcusedByAdds = plan.ExcusedByAdds }
					: new();
				unkept.Removed.UnionWith(pair.Value.Where(kept => !pair.Key.RecommendedIncludePaths.Contains(kept)));
				unkeptPlans[pair.Key] = unkept;
			}
			KeepIncludesForDependents(infos, unkeptPlans, logger, explainFiles, opaqueDependents);
			List<IWYUInfo> changed = [];
			foreach (IWYUInfo info in infos.Values)
			{
				HashSet<string>? previous = previousKeeps.GetValueOrDefault(info);
				if (previous != null && explainFiles is { Length: > 0 } && explainFiles.Any(e => info.File.Contains(e, StringComparison.OrdinalIgnoreCase)))
				{
					foreach (string released in previous.Where(kept => info.KeptForDependents?.Contains(kept) != true).Order(StringComparer.Ordinal))
					{
						logger.LogInformation("{Explain}", $"explain {info.File}: released {released}, no dependent needs it kept");
					}
					if (releasedBefore != null && releasedBefore.TryGetValue(info, out HashSet<string>? releasedEarlier))
					{
						foreach (string keptAgain in previous.Where(kept => releasedEarlier.Contains(kept) && info.KeptForDependents?.Contains(kept) == true).Order(StringComparer.Ordinal))
						{
							logger.LogInformation("{Explain}", $"explain {info.File}: keeps {keptAgain}, confirming the plans kept it again after an earlier release");
						}
					}
				}
				if (previous != null && releasedBefore != null)
				{
					foreach (string released in previous.Where(kept => info.KeptForDependents?.Contains(kept) != true))
					{
						if (!releasedBefore.TryGetValue(info, out HashSet<string>? releasedKeeps))
						{
							releasedBefore.Add(info, releasedKeeps = new(StringComparer.Ordinal));
						}
						releasedKeeps.Add(released);
					}
				}
				if (previous == null ? info.KeptForDependents is { Count: > 0 } : info.KeptForDependents == null || !info.KeptForDependents.SetEquals(previous))
				{
					changed.Add(info);
				}
			}
			changed.Sort((a, b) => String.CompareOrdinal(a.File, b.File));
			return changed;
		}

		// Builds again the seen closures that walk a file whose planned keeps changed, and returns the rewritten files one of them may excuse for, which are planned again
		internal static List<IWYUInfo> RecalculateSeenClosures(ICollection<IWYUInfo> infos, IReadOnlyCollection<IWYUInfo> changed, bool keepsRedundantSeen)
		{
			HashSet<string> changedFiles = changed.Select(info => info.File).ToHashSet(StringComparer.Ordinal);
			bool ReachesChanged(HashSet<string> closure) => closure.Count < changedFiles.Count ? closure.Any(changedFiles.Contains) : changedFiles.Any(closure.Contains);
			ConcurrentDictionary<IWYUInfo, byte> recalculated = new();
			Parallel2.ForEach(infos, info =>
			{
				if (info.NeedsSeenClosure && (changedFiles.Contains(info.File) || ReachesChanged(info.SeenTransitiveIncludes)))
				{
					info.SeenTransitiveIncludes.Clear();
					info.SeenTransitiveForwardDeclarations.Clear();
					CalculateTransitive(info, info, info.SeenTransitiveIncludes, info.SeenTransitiveForwardDeclarations, true, true);
					recalculated.TryAdd(info, 0);
				}
			});
			ConcurrentBag<IWYUInfo> replanned = [];
			Parallel2.ForEach(infos, info =>
			{
				if (!info.Projected)
				{
					return;
				}
				List<IWYUIncludeEntry> excusing = GetExcusingIncludes(info, keepsRedundantSeen);
				bool unrecordedReach = excusing.Any(include => include.Resolved == null && include.UnrecordedSeenClosure != null && ReachesChanged(include.UnrecordedSeenClosure.Value.Includes));
				if (unrecordedReach)
				{
					CalculateUnrecordedSeenClosures(info, keepsRedundantSeen);
				}
				if (unrecordedReach || excusing.Concat(info.IncludesSeenInFile).Any(include => include.Resolved != null && recalculated.ContainsKey(include.Resolved)))
				{
					replanned.Add(info);
				}
			});
			return [.. replanned.OrderBy(info => info.File, StringComparer.Ordinal)];
		}

		private static void CalculateTransitiveUnrecorded(IWYUInfo root, List<IWYUIncludeEntry> includes,HashSet<string> transitiveIncludes, HashSet<string>? transitiveForwardDeclarations, bool skipPendingRemovals)
		{
			foreach (IWYUIncludeEntry include in includes)
			{
				if (include.Resolved == root || !transitiveIncludes.Add(include.Full))
				{
					continue;
				}
				if (include.Resolved != null)
				{
					CalculateTransitive(root, include.Resolved, transitiveIncludes, transitiveForwardDeclarations, true, skipPendingRemovals);
				}
				else if (include.UnrecordedIncludes != null)
				{
					CalculateTransitiveUnrecorded(root, include.UnrecordedIncludes, transitiveIncludes, transitiveForwardDeclarations, skipPendingRemovals);
				}
			}
		}

		// The conditional block of the first include block, where added includes go
		internal static int GetAddedIncludeBlock(IReadOnlyDictionary<string, int> spelledLines, int[] conditionalBlocks, int firstCodeLine)
		{
			int firstSpelledLine = spelledLines.Count != 0 ? spelledLines.Values.Min() : 0;
			return firstSpelledLine != 0 && firstSpelledLine < firstCodeLine ? conditionalBlocks[firstSpelledLine - 1] : 0;
		}

		// The conditional block an add required before requiredBeforeLine lands in, after its required-include anchor; addedBlock without one
		internal static int GetAddedIncludeBlock(IReadOnlyList<string> directiveLines, int[] conditionalBlocks, IReadOnlyList<int> parents, int requiredBeforeLine, int addedBlock)
		{
			if (requiredBeforeLine <= 0)
			{
				return addedBlock;
			}
			int anchor = GetRequiredIncludeAnchor(directiveLines, requiredBeforeLine);
			if (anchor < 0 || anchor >= conditionalBlocks.Length)
			{
				return 0;
			}
			int inlineGenerated = GetInlineGeneratedIncludeLine(directiveLines, -1, anchor);
			return inlineGenerated != -1 && IsSameOrNestedBlock(conditionalBlocks[anchor], conditionalBlocks[inlineGenerated], parents) ? conditionalBlocks[inlineGenerated] : conditionalBlocks[anchor];
		}

		// The first code line below the first include block, where added includes are written
		internal static int GetIncludeBlockCodeLine(string[] lines, string[] directiveLines, int firstCodeLine)
		{
			int lastInclude = GetFirstIncludeBlockLastInclude(directiveLines);
			if (lastInclude == -1 || lastInclude + 1 < firstCodeLine)
			{
				return firstCodeLine;
			}
			int codeLine = GetFirstCodeLine(new ArraySegment<string>(lines, lastInclude + 1, lines.Length - lastInclude - 1));
			return codeLine == Int32.MaxValue ? codeLine : lastInclude + 1 + codeLine;
		}

		// Index of the last include of the first include block as UpdateFile walks it, or -1 when there is none
		internal static int GetFirstIncludeBlockLastInclude(string[] directiveLines)
		{
			int[] braceDepths = GetBraceDepths(directiveLines);
			int contiguousNonIncludeLineCount = 0;
			int lastInclude = -1;
			for (int index = 0; index < directiveLines.Length; ++index)
			{
				string trimmed = directiveLines[index].TrimStart();
				ReadOnlySpan<char> directive = trimmed.AsSpan();
				bool isInclude = directive.Length > 0 && directive[0] == '#' && directive.Slice(1).TrimStart().StartsWith("include");
				if (!isInclude)
				{
					if (trimmed.Length != 0)
					{
						++contiguousNonIncludeLineCount;
					}
					if (lastInclude != -1 && (contiguousNonIncludeLineCount > 10 || trimmed.StartsWith("#if", StringComparison.Ordinal)))
					{
						break;
					}
					continue;
				}
				contiguousNonIncludeLineCount = 0;
				if (braceDepths[index] > 0 || (!trimmed.Contains('\"', StringComparison.Ordinal) && !trimmed.Contains('<', StringComparison.Ordinal)))
				{
					break;
				}
				lastInclude = index;
			}
			return lastInclude;
		}

		// Per line, the id of the innermost #if/#elif/#else branch it sits in, or 0 outside any; an #ifndef/#define include guard is no branch
		internal static int[] GetConditionalBlocks(IReadOnlyList<string> lines) => GetConditionalBlocks(lines, out _);

		// GetConditionalBlocks, with the id of the block each block sits in: parents[id], 0 for a block outside any
		internal static int[] GetConditionalBlocks(IReadOnlyList<string> lines, out List<int> parents)
		{
			int[] result = new int[lines.Count];
			Stack<int> open = new();
			int nextId = 0;
			parents = [0];
			List<int> parentOf = parents;
			int Open()
			{
				parentOf.Add(open.Count > 0 ? open.Peek() : 0);
				return ++nextId;
			}
			string? guard = null;
			bool firstDirective = true;
			for (int index = 0; index < lines.Count; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().Trim();
				if (span.Length != 0 && span[0] == '#')
				{
					span = span.Slice(1).TrimStart();
					if (firstDirective)
					{
						firstDirective = false;
						if (span.StartsWith("ifndef", StringComparison.Ordinal))
						{
							guard = span.Slice("ifndef".Length).Trim().ToString();
							continue;
						}
					}
					else if (guard != null)
					{
						bool isGuard = span.StartsWith("define", StringComparison.Ordinal) && span.Slice("define".Length).Trim().ToString() == guard;
						open.Push(isGuard ? 0 : Open());
						guard = null;
						if (isGuard)
						{
							continue;
						}
					}
					if (span.StartsWith("if", StringComparison.Ordinal))
					{
						open.Push(Open());
					}
					else if (span.StartsWith("el", StringComparison.Ordinal) && open.Count > 0)
					{
						open.Pop();
						open.Push(Open());
					}
					else if (span.StartsWith("endif", StringComparison.Ordinal) && open.Count > 0)
					{
						open.Pop();
						result[index] = open.Count > 0 ? open.Peek() : 0;
						continue;
					}
				}
				result[index] = open.Count > 0 ? open.Peek() : 0;
			}
			return result;
		}

		// True when every line of the branch, nested branches included, is blank, a comment, an #include or a conditional directive
		internal static bool IsIncludeOnlyBranch(IReadOnlyList<string> directiveLines, int[] conditionalBlocks, IReadOnlyList<int> parents, int block)
		{
			for (int index = 0; index < directiveLines.Count; ++index)
			{
				if (!IsSameOrNestedBlock(conditionalBlocks[index], block, parents))
				{
					continue;
				}
				ReadOnlySpan<char> span = directiveLines[index].AsSpan().Trim();
				if (span.IsEmpty || span.StartsWith("//", StringComparison.Ordinal))
				{
					continue;
				}
				if (span[0] != '#')
				{
					return false;
				}
				span = span.Slice(1).TrimStart();
				if (!span.StartsWith("include", StringComparison.Ordinal) && !span.StartsWith("if", StringComparison.Ordinal) && !span.StartsWith("el", StringComparison.Ordinal)
					&& !span.StartsWith("endif", StringComparison.Ordinal))
				{
					return false;
				}
			}
			return true;
		}

		// True when the include on lineIndex, in an include-only branch nested in the block an unconditional add of it lands in, is made redundant by that add
		internal static bool IsBranchCopyOfUnconditionalAdd(IReadOnlyList<string> directiveLines, int[] conditionalBlocks, IReadOnlyList<int> parents, int lineIndex, int addBlock, int addBoundIndex)
		{
			int block = conditionalBlocks[lineIndex];
			if (block == addBlock || !IsSameOrNestedBlock(block, addBlock, parents) || !IsIncludeOnlyBranch(directiveLines, conditionalBlocks, parents, block))
			{
				return false;
			}
			for (int index = lineIndex + 1; index < Math.Min(addBoundIndex, directiveLines.Count); ++index)
			{
				ReadOnlySpan<char> span = directiveLines[index].AsSpan().Trim();
				if (!span.IsEmpty && span[0] != '#' && !span.StartsWith("//", StringComparison.Ordinal))
				{
					return false;
				}
			}
			return true;
		}

		// Per line, whether it belongs to an #if ... #endif block that removals left with only blank lines, nested ones included, to trailing #elif or #else branches removals left so, or is a blank line after such a block that would double the one before it
		internal static bool[] GetEmptiedConditionalLines(IReadOnlyList<string> lines, IReadOnlyList<string> directiveLines, IReadOnlyList<bool> removed, ICollection<int>? anchors)
		{
			bool[] result = new bool[lines.Count];
			Stack<EmptiedConditionalBlock> open = new();
			for (int index = 0; index < lines.Count; ++index)
			{
				ReadOnlySpan<char> span = directiveLines[index].AsSpan().Trim();
				bool isDirective = span.Length != 0 && span[0] == '#';
				if (isDirective)
				{
					span = span.Slice(1).TrimStart();
				}
				if (isDirective && span.StartsWith("if", StringComparison.Ordinal))
				{
					open.Push(new EmptiedConditionalBlock(index));
				}
				else if (isDirective && span.StartsWith("endif", StringComparison.Ordinal) && open.Count > 0)
				{
					EmptiedConditionalBlock block = open.Pop();
					block.StartBranch(index);
					bool emptied = !block.HasContent && block.HasRemoved;
					if (emptied)
					{
						Array.Fill(result, true, block.Start, index - block.Start + 1);
					}
					else
					{
						for (int branch = block.Branches.Count - 1; branch > 0 && block.Branches[branch].Emptied; --branch)
						{
							Array.Fill(result, true, block.Branches[branch].Start, block.Branches[branch].End - block.Branches[branch].Start);
						}
					}
					if (open.Count > 0)
					{
						open.Peek().Mark(!emptied, emptied);
					}
				}
				else if (isDirective && span.StartsWith("el", StringComparison.Ordinal))
				{
					if (open.Count > 0)
					{
						open.Peek().StartBranch(index);
					}
				}
				else if (open.Count > 0)
				{
					open.Peek().Mark(!removed[index] && !String.IsNullOrWhiteSpace(lines[index]), removed[index]);
				}
				if (anchors != null && open.Count > 0 && anchors.Contains(index))
				{
					open.Peek().Mark(true, false);
				}
			}
			int lastKept = -1;
			bool afterEmptied = false;
			for (int index = 0; index < lines.Count; ++index)
			{
				if (result[index])
				{
					afterEmptied = true;
				}
				else if (!removed[index])
				{
					if (afterEmptied && lastKept != -1 && String.IsNullOrWhiteSpace(lines[index]) && String.IsNullOrWhiteSpace(lines[lastKept]))
					{
						result[index] = true;
					}
					else
					{
						lastKept = index;
					}
					afterEmptied = false;
				}
			}
			return result;
		}

		// An open #if block's content and removals, whole and per branch, each branch from its directive to the next one
		sealed class EmptiedConditionalBlock(int start)
		{
			public int Start { get; } = start;
			public bool HasContent { get; private set; }
			public bool HasRemoved { get; private set; }
			public List<(int Start, int End, bool Emptied)> Branches { get; } = [];
			int _branchStart = start;
			bool _branchHasContent;
			bool _branchHasRemoved;

			public void Mark(bool content, bool removed)
			{
				HasContent |= content;
				HasRemoved |= removed;
				_branchHasContent |= content;
				_branchHasRemoved |= removed;
			}

			public void StartBranch(int index)
			{
				Branches.Add((_branchStart, index, !_branchHasContent && _branchHasRemoved));
				_branchStart = index;
				_branchHasContent = false;
				_branchHasRemoved = false;
			}
		}

		// The innermost conditional block holding every code line, or 0 when some code is outside any block; lone forward declarations do not count
		internal static int GetCodeEnclosingBlock(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents)
		{
			int common = -1;
			bool inBlockComment = false;
			for (int i = 0; i < lines.Count; ++i)
			{
				if (!HasCode(lines[i].AsSpan().Trim(), ref inBlockComment))
				{
					continue;
				}
				int block = conditionalBlocks[i];
				if (common == -1)
				{
					common = block;
				}
				while (common != block)
				{
					if (common > block)
					{
						common = parents[common];
					}
					else
					{
						block = parents[block];
					}
				}
				if (common == 0)
				{
					return 0;
				}
			}
			return Math.Max(common, 0);
		}

		// True if block inner is block outer or sits in it, directly or through nested blocks; every block sits in block 0
		internal static bool IsSameOrNestedBlock(int inner, int outer, IReadOnlyList<int> parents)
		{
			for (; inner > outer; inner = parents[inner])
			{
			}
			return inner == outer;
		}

		// True if an include in excuserBlock supplies one in excusedBlock: the excuser is outside any block, in the same one, or in the block holding all code (codeBlock)
		internal static bool ExcusesFromBlock(int excuserBlock, int excusedBlock, bool excusedIsSpelled, int codeBlock, IReadOnlyList<int> parents) =>
			excuserBlock == excusedBlock || (!(excusedIsSpelled && IsSameOrNestedBlock(excuserBlock, excusedBlock, parents)) && IsSameOrNestedBlock(codeBlock, excuserBlock, parents));

		// True if another include's closure may stand in for the need: that only spares adding a need the file does not spell
		internal static bool IsClosureExcusable(IWYUIncludeEntry need, IReadOnlyDictionary<string, int> spelledLines, bool removeRedundantIncludes) =>
			removeRedundantIncludes || !spelledLines.ContainsKey(need.Full);

		// The first of excusingIncludes that mayExcuse accepts and whose seen closure reaches the need, if the need is closure excusable
		internal static IWYUIncludeEntry? FindClosureExcuser(IWYUIncludeEntry need, IEnumerable<IWYUIncludeEntry> excusingIncludes, IReadOnlyDictionary<string, int> spelledLines,
			bool removeRedundantIncludes, Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf, Func<IWYUIncludeEntry, bool> mayExcuse,
			Action<IWYUIncludeEntry>? mayExcuseEffectsOf = null)
		{
			if (!IsClosureExcusable(need, spelledLines, removeRedundantIncludes))
			{
				return null;
			}
			foreach (IWYUIncludeEntry excuser in excusingIncludes)
			{
				// With mayExcuseEffectsOf, an excuser whose closure misses the need only gets mayExcuse's side effects, which that gives without its cost
				if (mayExcuseEffectsOf != null && excuser.Full != need.Full && !ReachesNeed(excuser, need, SeenClosureOf(excuser, false)))
				{
					mayExcuseEffectsOf(excuser);
					continue;
				}
				if (excuser.Full != need.Full && mayExcuse(excuser) && SeenClosureOf(excuser, false) is HashSet<string> seenClosure && ReachesNeed(excuser, need, seenClosure)
					&& (postEditClosureOf == null || ReachesNeed(excuser, need, postEditClosureOf(excuser), seenClosure)))
				{
					return excuser;
				}
			}
			return null;
		}

		// True if the closure reaches the need, or the record supplies the need through the excuser and the closure holds each provider the excuser covers that its seen closure (default: this closure) holds, one at least
		internal static bool ReachesNeed(IWYUIncludeEntry excuser, IWYUIncludeEntry need, HashSet<string>? closure, HashSet<string>? seenClosure = null)
		{
			if (closure == null)
			{
				return false;
			}
			if (closure.Contains(need.Full))
			{
				return true;
			}
			seenClosure ??= closure;
			foreach ((string carrier, string[] providers) in need.SuppliedThrough)
			{
				if (carrier == excuser.Full)
				{
					bool reached = false;
					foreach (string provider in providers)
					{
						if (seenClosure.Contains(provider))
						{
							if (!closure.Contains(provider))
							{
								return false;
							}
							reached = true;
						}
					}
					return reached;
				}
			}
			return false;
		}

		// Writes the file in its original encoding, line terminator and final-newline presence, retrying while another process holds it open
		internal static void WriteAllLinesRetrying(string path, List<string> lines, ILogger logger)
		{
			const int MaxAttempts = 20;
			for (int attempt = 1; ; ++attempt)
			{
				try
				{
					(bool byteOrderMark, string newLine, bool endsWithNewLine) = ReadTextLayout(path);
					File.WriteAllText(path, String.Join(newLine, lines) + (endsWithNewLine ? newLine : ""), new UTF8Encoding(byteOrderMark));
					return;
				}
				catch (IOException e) when (attempt < MaxAttempts)
				{
					logger.LogDebug("Retrying write of {IWYUFilePath} ({Attempt}/{MaxAttempts}): {Message}", path, attempt, MaxAttempts, e.Message);
					Thread.Sleep(250 * attempt);
				}
			}
		}

		internal static bool HasUtf8ByteOrderMark(string path)
		{
			Span<byte> head = stackalloc byte[3];
			using FileStream stream = new(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
			return stream.ReadAtLeast(head, 3, throwOnEndOfStream: false) == 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF;
		}

		// The file's UTF-8 byte order mark, the terminator of its first line (the platform's for a file without one) and whether its last line is terminated
		internal static (bool ByteOrderMark, string NewLine, bool EndsWithNewLine) ReadTextLayout(string path)
		{
			byte[] bytes;
			using (FileStream stream = new(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
			{
				bytes = new byte[stream.Length];
				stream.ReadExactly(bytes);
			}
			bool byteOrderMark = bytes.Length >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF;
			int firstLineFeed = Array.IndexOf(bytes, (byte)'\n');
			string newLine = firstLineFeed < 0 ? Environment.NewLine : firstLineFeed > 0 && bytes[firstLineFeed - 1] == '\r' ? "\r\n" : "\n";
			bool endsWithNewLine = bytes.Length > (byteOrderMark ? 3 : 0) && bytes[^1] is (byte)'\n' or (byte)'\r';
			return (byteOrderMark, newLine, endsWithNewLine);
		}

		// Index of the last #include or #endif above the first code line in the block holding all code, else of that block's opening directive, or -1
		internal static int GetForwardDeclarationAnchor(IReadOnlyList<string> directiveLines, int[] conditionalBlocks, int[] braceDepths, int firstCodeLine, int codeBlock)
		{
			for (int index = Math.Min(firstCodeLine - 1, directiveLines.Count) - 1; index >= 0; --index)
			{
				ReadOnlySpan<char> span = directiveLines[index].AsSpan().TrimStart();
				if (conditionalBlocks[index] != codeBlock || braceDepths[index] > 0 || span.Length == 0 || span[0] != '#')
				{
					continue;
				}
				span = span.Slice(1).TrimStart();
				if (span.StartsWith("include", StringComparison.Ordinal) || span.StartsWith("endif", StringComparison.Ordinal)
					|| (codeBlock != 0 && (span.StartsWith("if", StringComparison.Ordinal) || span.StartsWith("el", StringComparison.Ordinal))))
				{
					return index;
				}
			}
			return -1;
		}

		// A need transferred from a generated source, spelled the way the file already includes that header
		internal static IWYUIncludeEntry WithSpellingSeenInFile(IWYUIncludeEntry need, IWYUInfo owner)
		{
			IWYUIncludeEntry? spelled = null;
			foreach (IWYUIncludeEntry seen in owner.IncludesSeenInFile)
			{
				if (seen.Full == need.Full && (spelled == null || (seen.Line > 0 && (spelled.Line == 0 || seen.Line < spelled.Line))))
				{
					spelled = seen;
				}
			}
			if (spelled == null || (spelled.Printable == need.Printable && spelled.System == need.System))
			{
				return need;
			}
			return new IWYUIncludeEntry
			{
				Full = need.Full, Printable = spelled.Printable, System = spelled.System, Reasons = need.Reasons, Resolved = need.Resolved, InsideDecl = need.InsideDecl,
				RequiredBeforeLine = need.RequiredBeforeLine, AfterLine = need.AfterLine, ConditionLines = need.ConditionLines, ConditionChains = need.ConditionChains, Facades = need.Facades, Before = need.Before,
			};
		}

		// The quoted include a need is kept as
		internal static string GetQuotedSpellingInFile(IWYUIncludeEntry need, IWYUInfo owner)
		{
			IWYUIncludeEntry spelled = WithSpellingSeenInFile(need, owner);
			return spelled.System ? $"<{spelled.Printable}>" : $"\"{spelled.Printable}\"";
		}

		// 1-based lines of the #include directives whose operand is not a "..." or <...> header name, such as COMPILED_PLATFORM_HEADER(X.h)
		internal static HashSet<int> GetComputedIncludeLines(IReadOnlyList<string> lines)
		{
			HashSet<int> result = [];
			for (int index = 0; index < lines.Count; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().Trim();
				if (span.Length == 0 || span[0] != '#')
				{
					continue;
				}
				span = span.Slice(1).TrimStart();
				if (!span.StartsWith("include", StringComparison.Ordinal))
				{
					continue;
				}
				span = span.Slice("include".Length);
				if (span.StartsWith("_next", StringComparison.Ordinal))
				{
					span = span.Slice("_next".Length);
				}
				if (span.Length == 0 || (!Char.IsWhiteSpace(span[0]) && span[0] != '"' && span[0] != '<'))
				{
					continue;
				}
				span = span.TrimStart();
				if (span.Length != 0 && span[0] != '"' && span[0] != '<')
				{
					result.Add(index + 1);
				}
			}
			return result;
		}

		// 1-based lines of the #include directives the writer keeps for an IWYU pragma, on the line itself or inside a begin_keep/end_keep scope
		internal static HashSet<int> GetPragmaKeptIncludeLines(IReadOnlyList<string> lines)
		{
			HashSet<int> result = [];
			bool keepScope = false;
			for (int index = 0; index < lines.Count; ++index)
			{
				string line = lines[index];
				ReadOnlySpan<char> span = line.AsSpan().TrimStart();
				bool isInclude = span.Length != 0 && span[0] == '#' && span.Slice(1).TrimStart().StartsWith("include", StringComparison.Ordinal);
				bool pragma = line.Contains("IWYU pragma: ", StringComparison.Ordinal);
				if (isInclude)
				{
					if (pragma || keepScope)
					{
						result.Add(index + 1);
					}
				}
				else if (pragma)
				{
					if (line.Contains(": begin_keep", StringComparison.Ordinal))
					{
						keepScope = true;
					}
					else if (line.Contains(": end_keep", StringComparison.Ordinal))
					{
						keepScope = false;
					}
				}
			}
			return result;
		}

		// 1-based line of the first #include spelling each seen include, keyed by full path; a line the .wio states wins
		internal static Dictionary<string, int> GetSpelledIncludeLines(IReadOnlyList<string> lines, IEnumerable<IWYUIncludeEntry> seenInFile)
		{
			Dictionary<string, int> result = [];
			Dictionary<string, string> seenPaths = [];
			foreach (IWYUIncludeEntry seen in seenInFile)
			{
				if (seen.Line > 0 && seen.Line <= lines.Count)
				{
					result[seen.Full] = result.TryGetValue(seen.Full, out int other) ? Math.Min(other, seen.Line) : seen.Line;
				}
				else
				{
					seenPaths.TryAdd(seen.System ? $"<{seen.Printable}>" : $"\"{seen.Printable}\"", seen.Full);
				}
			}
			if (seenPaths.Count == 0)
			{
				return result;
			}
			for (int index = 0; index < lines.Count; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().Trim();
				if (span.Length == 0 || span[0] != '#')
				{
					continue;
				}
				span = span.Slice(1).TrimStart();
				if (!span.StartsWith("include", StringComparison.Ordinal))
				{
					continue;
				}
				span = span.Slice("include".Length).TrimStart();
				if (span.Length == 0 || (span[0] != '"' && span[0] != '<'))
				{
					continue;
				}
				int close = span.Slice(1).IndexOf(span[0] == '"' ? '"' : '>');
				if (close != -1 && seenPaths.TryGetValue(span.Slice(0, close + 2).ToString(), out string? full))
				{
					result.TryAdd(full, index + 1);
				}
			}
			return result;
		}

		// Leaves out of the adds every file the record sees included at a line spelled through a define, which delivers it there as written
		internal static void RemoveAddsSeenOnLine(SortedSet<string> includesToAdd, IReadOnlyDictionary<string, string> addPaths, IEnumerable<IWYUIncludeEntry> seenInFile, int line)
		{
			foreach (IWYUIncludeEntry seen in seenInFile)
			{
				if (seen.Line == line)
				{
					includesToAdd.RemoveWhere(add => addPaths.GetValueOrDefault(add) == seen.Full);
				}
			}
		}

		// need as its first as-written enterer supplies it
		internal static IWYUIncludeEntry GetNeedAsFirstEntered(IWYUIncludeEntry need, IReadOnlyDictionary<string, int> spelledLines, IReadOnlyDictionary<string, int>? movedLines) =>
			new() { Full = need.Full, Printable = need.Printable, Resolved = need.Resolved, System = need.System,
				Before = [.. need.Before.Where(before => !spelledLines.ContainsKey(before) || movedLines?.ContainsKey(before) == true)] };

		// Full paths of the seen includes spelled on or after the 1-based line; null when the line is 0
		internal static HashSet<string>? GetIncludesSpelledOnOrAfter(IReadOnlyDictionary<string, int> spelledLines, int line, string? firstEnterer = null, int firstEntererRequiredLine = 0)
		{
			if (line == 0)
			{
				return null;
			}
			HashSet<string> spelledAfter = [.. spelledLines.Where(spelled => spelled.Value >= line).Select(spelled => spelled.Key)];
			if (firstEnterer != null && (firstEntererRequiredLine == 0 || spelledLines.GetValueOrDefault(firstEnterer) <= firstEntererRequiredLine))
			{
				spelledAfter.Remove(firstEnterer);
			}
			return spelledAfter;
		}

		// The includes of the file read after a use required above the 1-based line
		internal static HashSet<string>? GetIncludesReadAfterUse(IWYUInfo info, IReadOnlyDictionary<string, int> spelledLines, int line, IReadOnlySet<string> keptIncludePaths,
			Func<IWYUIncludeEntry, bool> isWrittenAbove, string? firstEnterer = null, int firstEntererRequiredLine = 0)
		{
			HashSet<string>? readAfter = GetIncludesSpelledOnOrAfter(spelledLines, line, firstEnterer, firstEntererRequiredLine);
			if (readAfter != null)
			{
				foreach (IWYUIncludeEntry add in info.Includes)
				{
					if (!spelledLines.ContainsKey(add.Full) && keptIncludePaths.Contains(add.Full) && !isWrittenAbove(add))
					{
						readAfter.Add(add.Full);
					}
				}
			}
			return readAfter;
		}

		// True if the excusing include is written above every line the excused one is required before
		internal static bool IsPlacedAboveRequiredLine(IWYUIncludeEntry excuser, int excuserSpelledLine, IWYUIncludeEntry excused, int firstCodeLine) =>
			IsPlacedAboveRequiredLine(excuser.RequiredBeforeLine, excuserSpelledLine, excused.RequiredBeforeLine, firstCodeLine);

		internal static bool IsPlacedAboveRequiredLine(int excuserRequiredBeforeLine, int excuserSpelledLine, int excusedRequiredBeforeLine, int firstCodeLine, int matchingHeaderLine = 0) =>
			(excusedRequiredBeforeLine == 0 && excuserSpelledLine < firstCodeLine)
				||(excuserSpelledLine != 0 && excuserSpelledLine < excusedRequiredBeforeLine)
				|| (excuserRequiredBeforeLine != 0 && excuserRequiredBeforeLine <= excusedRequiredBeforeLine
					&& (excuserSpelledLine == 0 ? matchingHeaderLine < excusedRequiredBeforeLine : excuserSpelledLine < firstCodeLine));

		// True if the excusing include is spelled on the very line the excused one is required before
		internal static bool IsSuppliedAtRequiredLine(IWYUIncludeEntry excuser, int excuserSpelledLine, IWYUIncludeEntry excused, int excusedRequiredBeforeLine, IReadOnlySet<int>? computedIncludeLines = null) =>
			excuserSpelledLine != 0 && excuserSpelledLine == excusedRequiredBeforeLine && Array.IndexOf(excused.Before, excuser.Full) < 0
				&& computedIncludeLines?.Contains(excuserSpelledLine) != true;

		// Required line of an include once it excuses another: the earlier of its own and the excused one's, 0 meaning anywhere
		internal static int GetExcuserRequiredBeforeLine(int excuserRequiredBeforeLine, int excusedRequiredBeforeLine) =>
			excusedRequiredBeforeLine != 0 && (excuserRequiredBeforeLine == 0 || excusedRequiredBeforeLine < excuserRequiredBeforeLine) ? excusedRequiredBeforeLine : excuserRequiredBeforeLine;

		// True if excusing would remove a need the file spells in favor of an include the file does not spell, swapping a kept include for an add
		internal static bool IsSpelledNeedSwappedForAdd(IReadOnlyDictionary<string, int> spelledLines, IWYUIncludeEntry excuser, IWYUIncludeEntry excused, IReadOnlySet<string>? keptIncludes = null) =>
			spelledLines.ContainsKey(excused.Full) && !spelledLines.ContainsKey(excuser.Full) && keptIncludes?.Contains(excuser.Full) != true;

		// True if an unconditional add is written above the excused one's required line once it takes that line
		internal static bool IsAddWrittenAboveRequiredLine(int excuserSpelledLine, bool excuserConditionalAdd, int excusedRequiredBeforeLine, int matchingHeaderLine) =>
			excuserSpelledLine == 0 && !excuserConditionalAdd && excusedRequiredBeforeLine > 0 && matchingHeaderLine < excusedRequiredBeforeLine;

		// True if a conditional add placed after anchor is written above the excused one's required line; it never takes that line
		internal static bool IsConditionalAddWrittenAboveRequiredLine(int anchor, int firstIncludeBlockEnd, int excusedRequiredBeforeLine, int matchingHeaderLine)
		{
			int writtenAfter = anchor == AfterIncludeBlockAnchor ? firstIncludeBlockEnd - 1 : Math.Max(anchor, matchingHeaderLine - 1);
			return excusedRequiredBeforeLine > 0 && writtenAfter + 1 < excusedRequiredBeforeLine;
		}

		// True if the excused one's required line is bounded by an unconditional add written after the same anchor as a conditional add placed there (boundingAdds: each add bounding it and the line it is written right above)
		internal static bool IsBoundedAtConditionalAddAnchor(int anchor, int excusedRequiredBeforeLine, IReadOnlyList<(string Add, int WrittenLine)> boundingAdds, Func<string, bool> isConditionalAdd) =>
			anchor >= 0 && anchor + 2 == excusedRequiredBeforeLine
				&& boundingAdds.Any(bounding => bounding.WrittenLine == excusedRequiredBeforeLine && !isConditionalAdd(bounding.Add));

		// 1-based line of the first spelled include naming the cpp's matching header, 0 when there is none
		internal static int GetMatchingHeaderLine(IReadOnlyDictionary<string, int> spelledLines, string matchingH)
		{
			int result = 0;
			foreach ((string full, int line) in spelledLines)
			{
				if ((result == 0 || line < result) && IsMatchingHeader($"\"{full}\"", matchingH))
				{
					result = line;
				}
			}
			return result;
		}

		// 1-based line of the #include of a generated source inlined into the file, spelled as a path or through UE_INLINE_GENERATED_CPP_BY_NAME; 0 when there is none
		internal static int GetGeneratedSourceIncludeLine(IReadOnlyList<string> lines, IReadOnlyDictionary<string, int> spelledLines, string generatedSource)
		{
			if (spelledLines.TryGetValue(generatedSource, out int spelledLine))
			{
				return spelledLine;
			}
			if (!generatedSource.EndsWith(".gen.cpp", StringComparison.Ordinal))
			{
				return 0;
			}
			int nameStart = generatedSource.LastIndexOf('/') + 1;
			string name = generatedSource.Substring(nameStart, generatedSource.Length - nameStart - ".gen.cpp".Length);
			for (int index = 0; index < lines.Count; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().Trim();
				if (span.Length == 0 || span[0] != '#')
				{
					continue;
				}
				span = span.Slice(1).TrimStart();
				if (!span.StartsWith("include", StringComparison.Ordinal))
				{
					continue;
				}
				span = span.Slice("include".Length).TrimStart();
				if (!span.StartsWith("UE_INLINE_GENERATED_CPP_BY_NAME", StringComparison.Ordinal))
				{
					continue;
				}
				int open = span.IndexOf('(');
				int close = span.IndexOf(')');
				if (open != -1 && close > open && span.Slice(open + 1, close - open - 1).Trim().SequenceEqual(name))
				{
					return index + 1;
				}
			}
			return 0;
		}

		// The 1-based line an include must stay above: the first of its RequiredBeforeLine (ownRequiredBeforeLine when given), the #include of a generated source needing it, the file's own definition of a name it spells, and the lines of the needs it precedes and of includes defining such names, a moved one at the line it is written above, an unspelled need it precedes at unspelledBeforeLineOf (0 when none)
		internal static int GetRequiredBeforeLine(IWYUIncludeEntry entry, IReadOnlyDictionary<string, int>? generatedSourceRequiredLines, IReadOnlyDictionary<string, int> spelledLines, IReadOnlyDictionary<string, int>? movedLines = null,
			IReadOnlyDictionary<string, (int DefinitionLine, string[] Definers)>? entryStateBounds = null, Func<string, int>? unspelledBeforeLineOf = null, int? ownRequiredBeforeLine = null,
			string? supplier = null, Func<string, string?>? entererOf = null)
		{
			int requiredBeforeLine = ownRequiredBeforeLine ?? entry.RequiredBeforeLine;
			if (generatedSourceRequiredLines != null && generatedSourceRequiredLines.TryGetValue(entry.Full, out int generatedLine) && (requiredBeforeLine == 0 || generatedLine < requiredBeforeLine))
			{
				requiredBeforeLine = generatedLine;
			}
			string[] definers = [];
			if (entryStateBounds != null && entryStateBounds.TryGetValue(entry.Full, out (int DefinitionLine, string[] Definers) bounds))
			{
				if (bounds.DefinitionLine > 0 && (requiredBeforeLine == 0 || bounds.DefinitionLine < requiredBeforeLine))
				{
					requiredBeforeLine = bounds.DefinitionLine;
				}
				definers = bounds.Definers;
			}
			string[] entryBefore = entry.Before;
			bool suppliedFirst = supplier != null && entererOf != null && !spelledLines.ContainsKey(entry.Full) && entererOf(entry.Full) == supplier;
			for (int index = 0, count = entryBefore.Length + definers.Length; index < count; ++index)
			{
				string before = index < entryBefore.Length ? entryBefore[index] : definers[index - entryBefore.Length];
				if (before == entry.Full || (suppliedFirst && before == supplier && index < entryBefore.Length && !definers.Contains(before)))
				{
					continue;
				}
				if (!(movedLines != null && movedLines.TryGetValue(before, out int beforeLine)) && !spelledLines.TryGetValue(before, out beforeLine))
				{
					// A need it precedes that the file does not spell is entered by a spelled include, which it precedes in turn
					beforeLine = unspelledBeforeLineOf != null && !definers.Contains(before) ? unspelledBeforeLineOf(before) : 0;
				}
				if (beforeLine > 0 && (requiredBeforeLine == 0 || beforeLine < requiredBeforeLine))
				{
					requiredBeforeLine = beforeLine;
				}
			}
			return requiredBeforeLine;
		}

		// For each need with EntryUndefinedSpellings, what its entry state bounds
		internal static Dictionary<string, (int DefinitionLine, string[] Definers)>? GetEntryStateBounds(IWYUInfo info, IReadOnlyList<string> lines, Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf = null,
			Func<IWYUIncludeEntry, HashSet<string>?>? asWrittenClosureOf = null)
		{
			return GetEntryStateLines(info, lines, false, postEditClosureOf, asWrittenClosureOf);
		}

		// For each need the file doesn't spell, its definers GetEntryStateBounds would take once spelled that are needs the file doesn't spell yet
		internal static Dictionary<string, string[]>? GetAddedEntryStateDefiners(IWYUInfo info, Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf = null,
			Func<IWYUIncludeEntry, HashSet<string>?>? asWrittenClosureOf = null)
		{
			Dictionary<string, string[]>? result = null;
			Dictionary<string, IWYUIncludeEntry>? unspelledNeeds = null;
			foreach (IWYUIncludeEntry need in info.Includes)
			{
				if (need.EntryUndefinedSpellings.Length == 0 || info.IncludesSeenInFile.Any(seen => seen.Full == need.Full))
				{
					continue;
				}
				List<string>? definers = null;
				foreach ((string name, string definer, bool undefiner) in need.EntryUndefinedSpellings)
				{
					if (undefiner || definer == info.File || definer == need.Full || definers?.Contains(definer) == true || SeenClosureOf(need, false)?.Contains(definer) == true
						|| !EntryUndefinedRowBinds(need, (name, definer, undefiner), postEditClosureOf, asWrittenClosureOf))
					{
						continue;
					}
					unspelledNeeds ??= info.Includes.Where(include => !info.IncludesSeenInFile.Any(seen => seen.Full == include.Full)).GroupBy(include => include.Full).ToDictionary(group => group.Key, group => group.First());
					if (unspelledNeeds.TryGetValue(definer, out IWYUIncludeEntry? add)
						&& (SeenClosureOf(add, false)?.Contains(need.Full) != true || (postEditClosureOf != null && postEditClosureOf(add)?.Contains(need.Full) != true)))
					{
						(definers ??= []).Add(definer);
					}
				}
				if (definers != null)
				{
					(result ??= [])[need.Full] = [.. definers];
				}
			}
			return result;
		}

		// The spelled include, the need itself included, through which the file as written first enters need; null when none does
		internal static string? GetFirstAsWrittenEnterer(IWYUInfo info, IReadOnlyDictionary<string, int> spelledLines, string need, Func<IWYUIncludeEntry, HashSet<string>?>? asWrittenClosureOf = null)
		{
			string? firstEnterer = null;
			int firstLine = Int32.MaxValue;
			foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
			{
				if (spelledLines.TryGetValue(seen.Full, out int seenLine) && seenLine < firstLine
					&& (seen.Full == need || ((seen.Resolved != null ? asWrittenClosureOf?.Invoke(seen) : null) ?? SeenClosureOf(seen, false)
						?? (info.Includes.Find(include => include.Full == seen.Full) is IWYUIncludeEntry seenNeed ? SeenClosureOf(seenNeed, false) : null)
						?? asWrittenClosureOf?.Invoke(seen))?.Contains(need) == true))
				{
					firstLine = seenLine;
					firstEnterer = seen.Full;
				}
			}
			return firstEnterer;
		}

		// The first enterers the decide loop reads, each memoized: EntererOf, GetFirstAsWrittenEnterer through asWrittenClosureOf
		internal static (Func<string, string?> EntererOf, Func<string, int> EntererLineOf, Func<string, int> BoundingLineOf) GetFirstEnterers(IWYUInfo info,
			IReadOnlyDictionary<string, int> spelledLines, int matchingHeaderLine, Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf, Func<IWYUIncludeEntry, HashSet<string>?> asWrittenClosureOf)
		{
			Dictionary<string, string?> enterers = [];
			Dictionary<string, int> entererLines = [];
			Dictionary<string, int>? boundingLines = postEditClosureOf != null ? [] : null;
			int LineOf(string? enterer) => enterer != null && spelledLines[enterer] > matchingHeaderLine ? spelledLines[enterer] : 0;
			string? EntererOf(string need)
			{
				if (!enterers.TryGetValue(need, out string? enterer))
				{
					enterers[need] = enterer = GetFirstAsWrittenEnterer(info, spelledLines, need, asWrittenClosureOf);
				}
				return enterer;
			}
			int EntererLineOf(string need)
			{
				if (!entererLines.TryGetValue(need, out int line))
				{
					entererLines[need] = line = LineOf(EntererOf(need));
				}
				return line;
			}
			int BoundingLineOf(string need)
			{
				if (boundingLines == null)
				{
					return EntererLineOf(need);
				}
				if (!boundingLines.TryGetValue(need, out int line))
				{
					boundingLines[need] = line = LineOf(GetFirstAsWrittenEnterer(info, spelledLines, need, postEditClosureOf));
				}
				return line;
			}
			return (EntererOf, EntererLineOf, BoundingLineOf);
		}

		// True when supplier, an add (a need the file does not spell), enters the unspelled entry through its own closure (supplierClosure, once written)
		internal static bool IsEnteredBySupplierAdd(string entry, string supplier, IReadOnlyDictionary<string, int> spelledLines, HashSet<string>? supplierClosure) =>
			supplier != entry && !spelledLines.ContainsKey(entry) && !spelledLines.ContainsKey(supplier) && supplierClosure?.Contains(entry) == true;

		// The line an unspelled before of need bounds it at: the line of before's first as-written enterer
		internal static int GetUnspelledBeforeLine(string need, string before, string? supplier, Func<string, string?> entererOf, Func<string, int> entererLineOf,
			Func<string, string, string, bool>? suppliesFirstOnceWritten = null)
		{
			int beforeLine = entererLineOf(before);
			return entererLineOf(need) > beforeLine
				|| (supplier != null && ((entererOf(before) == supplier && entererOf(need) == supplier) || suppliesFirstOnceWritten?.Invoke(supplier, need, before) == true)) ? 0 : beforeLine;
		}

		// The 1-based line an add bounding another need is required before, as the writer takes it
		internal static int GetBoundingAddRequiredBeforeLine(IWYUIncludeEntry add, IReadOnlyDictionary<string, int>? generatedSourceRequiredLines, IReadOnlyDictionary<string, int> spelledLines,
			IReadOnlyDictionary<string, int>? movedLines, IReadOnlyDictionary<string, (int DefinitionLine, string[] Definers)>? entryStateBounds, Func<string, string?> entererOf, Func<string, int> entererLineOf,
			int excusedRequiredLine)
		{
			return GetExcuserRequiredBeforeLine(GetRequiredBeforeLine(add, generatedSourceRequiredLines, spelledLines, movedLines, entryStateBounds,
				before => GetUnspelledBeforeLine(add.Full, before, null, entererOf, entererLineOf)), excusedRequiredLine);
		}

		// True when supplier, a spelled include, enters both need and before once every planned rewrite is written, and no other include spelled at or above its line enters before then
		// The spelled include the plan writes, the need itself included, through which the file once written first enters need; null when none does
		internal static string? GetFirstWrittenEnterer(IWYUInfo info, IReadOnlyDictionary<string, int> spelledLines, string need, Func<IWYUIncludeEntry, HashSet<string>?> closureOf,
			Func<IWYUIncludeEntry, bool> isWritten)
		{
			string? firstEnterer = null;
			int firstLine = Int32.MaxValue;
			foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
			{
				if (spelledLines.TryGetValue(seen.Full, out int seenLine) && seenLine < firstLine && isWritten(seen) && (seen.Full == need || closureOf(seen)?.Contains(need) == true))
				{
					firstLine = seenLine;
					firstEnterer = seen.Full;
				}
			}
			return firstEnterer;
		}

		// Takes out of readAfterUse each spelled include whose closure enters need above the line need is bound at with it as the supplier (supplierBoundOf, 0 meaning anywhere), noting each in readInTime
		internal static void RemoveSuppliersReadInTime(IWYUInfo info, IReadOnlyDictionary<string, int> spelledLines, string need, HashSet<string>? readAfterUse,
			Func<IWYUIncludeEntry, HashSet<string>?> closureOf, Func<string, int> supplierBoundOf, List<(string Supplier, int Bound)>? readInTime = null)
		{
			if (readAfterUse == null)
			{
				return;
			}
			foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
			{
				if (!readAfterUse.Contains(seen.Full) || !spelledLines.TryGetValue(seen.Full, out int seenLine) || closureOf(seen)?.Contains(need) != true)
				{
					continue;
				}
				int bound = supplierBoundOf(seen.Full);
				if (bound == 0 || seenLine < bound)
				{
					readAfterUse.Remove(seen.Full);
					readInTime?.Add((seen.Full, bound));
				}
			}
		}

		// isWritten, when given, tells the spelled includes the plan writes: one it removes enters nothing once written
		internal static bool SuppliesFirstOnceWritten(IWYUInfo info, IReadOnlyDictionary<string, int> spelledLines, string supplier, string need, string before,
			Func<IWYUIncludeEntry, HashSet<string>?> postEditClosureOf, Func<IWYUIncludeEntry, bool>? isWritten = null)
		{
			if (!spelledLines.TryGetValue(supplier, out int supplierLine))
			{
				return false;
			}
			bool suppliesBoth = false;
			foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
			{
				if (!spelledLines.TryGetValue(seen.Full, out int seenLine) || seenLine > supplierLine || (seen.Full != supplier && isWritten?.Invoke(seen) == false))
				{
					continue;
				}
				HashSet<string>? closure = postEditClosureOf(seen);
				if (seen.Full == supplier)
				{
					suppliesBoth = closure != null && closure.Contains(need) && closure.Contains(before);
				}
				else if (seen.Full == before || closure?.Contains(before) != false)
				{
					return false;
				}
			}
			return suppliesBoth;
		}

		internal static int GetSuppliedRequiredBeforeLine(IWYUIncludeEntry need, string supplier, IReadOnlyDictionary<string, int> spelledLines, Func<string, string?> entererOf,
			IReadOnlySet<int>? computedIncludeLines = null)
		{
			return need.RequiredBeforeLine > 0 && !spelledLines.ContainsKey(need.Full) && spelledLines.TryGetValue(supplier, out int supplierLine)
				&& supplierLine == need.RequiredBeforeLine && computedIncludeLines?.Contains(supplierLine) != true && entererOf(need.Full) == supplier ? 0 : need.RequiredBeforeLine;
		}

		// For each need with EntryUndefinedSpellings whose definer #undefs such a name, what its entry state floors
		internal static Dictionary<string, (int UndefinitionLine, string[] Undefiners)>? GetEntryStateFloors(IWYUInfo info, IReadOnlyList<string> lines) => GetEntryStateLines(info, lines, true);

		// GetEntryStateBounds, or with undefiners GetEntryStateFloors
		static Dictionary<string, (int Line, string[] Definers)>? GetEntryStateLines(IWYUInfo info, IReadOnlyList<string> lines, bool undefiners, Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf = null,
			Func<IWYUIncludeEntry, HashSet<string>?>? asWrittenClosureOf = null)
		{
			Dictionary<string, (int Line, string[] Definers)>? result = null;
			foreach (IWYUIncludeEntry need in info.Includes)
			{
				int definitionLine = 0;
				List<string>? definers = null;
				bool spelledNeed = info.IncludesSeenInFile.Any(seen => seen.Full == need.Full);
				foreach ((string name, string definer, bool undefiner) in need.EntryUndefinedSpellings)
				{
					if (undefiner != undefiners || !EntryUndefinedRowBinds(need, (name, definer, undefiner), postEditClosureOf, asWrittenClosureOf))
					{
						continue;
					}
					if (definer == info.File)
					{
						int line = GetFirstMacroDirectiveLine(lines, undefiner ? "undef" : "define", name);
						if (line > 0 && (definitionLine == 0 || (undefiner ? line > definitionLine : line < definitionLine)))
						{
							definitionLine = line;
						}
					}
					else if ((undefiner || !spelledNeed) && definer != need.Full && SeenClosureOf(need, false)?.Contains(definer) != true && info.IncludesSeenInFile.FirstOrDefault(seen => seen.Full == definer) is IWYUIncludeEntry seenDefiner
						&& (undefiner || SeenClosureOf(seenDefiner, false)?.Contains(need.Full) != true || (postEditClosureOf != null && postEditClosureOf(seenDefiner)?.Contains(need.Full) != true)))
					{
						(definers ??= []).Add(definer);
					}
				}
				if (definitionLine == 0 && definers == null)
				{
					continue;
				}
				result ??= [];
				if (result.TryGetValue(need.Full, out (int Line, string[] Definers) other))
				{
					definitionLine = other.Line == 0 || (definitionLine != 0 && (undefiners ? definitionLine > other.Line : definitionLine < other.Line)) ? definitionLine : other.Line;
					(definers ??= []).AddRange(other.Definers);
				}
				result[need.Full] = (definitionLine, [.. (definers ?? []).Distinct().Order(StringComparer.Ordinal)]);
			}
			return result;
		}

		// 1-based line of the first #define of name, 0 when the file defines it nowhere
		internal static int GetFirstMacroDefinitionLine(IReadOnlyList<string> lines, string name) => GetFirstMacroDirectiveLine(lines, "define", name);

		// 1-based line of the first #define or #undef (directive) of name, 0 when there is none
		static int GetFirstMacroDirectiveLine(IReadOnlyList<string> lines, string directive, string name)
		{
			for (int index = 0; index < lines.Count; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().TrimStart();
				if (span.Length == 0 || span[0] != '#')
				{
					continue;
				}
				span = span[1..].TrimStart();
				if (!span.StartsWith(directive, StringComparison.Ordinal))
				{
					continue;
				}
				span = span[directive.Length..];
				ReadOnlySpan<char> defined = span.TrimStart();
				if (defined.Length == span.Length || !defined.StartsWith(name, StringComparison.Ordinal))
				{
					continue;
				}
				if (defined.Length == name.Length || !(Char.IsLetterOrDigit(defined[name.Length]) || defined[name.Length] == '_'))
				{
					return index + 1;
				}
			}
			return 0;
		}

		// For each need of an inlined generated source, the kept include that must stay above that source's #include
		internal static Dictionary<string, int>? GetGeneratedSourceRequiredLines(IWYUInfo info, IReadOnlyList<string> lines, IReadOnlyDictionary<string, int> spelledLines)
		{
			if (info.GeneratedSourceNeeds == null)
			{
				return null;
			}
			Dictionary<string, int>? result = null;
			foreach ((string needed, string generatedSource) in info.GeneratedSourceNeeds.OrderBy(pair => pair.Key, StringComparer.Ordinal))
			{
				int generatedLine = GetGeneratedSourceIncludeLine(lines, spelledLines, generatedSource);
				if (generatedLine == 0)
				{
					continue;
				}
				IWYUIncludeEntry? carrier = null;
				foreach (IWYUIncludeEntry include in info.Includes)
				{
					if (include.Full == info.File || include.Full == generatedSource || (include.Full != needed && SeenClosureOf(include, false)?.Contains(needed) != true))
					{
						continue;
					}
					int spelledLine = spelledLines.GetValueOrDefault(include.Full);
					if (spelledLine != 0 && spelledLine < generatedLine)
					{
						carrier = include;
						break;
					}
					if (carrier == null || (include.Full == needed && carrier.Full != needed))
					{
						carrier = include;
					}
				}
				if (carrier != null)
				{
					result ??= new(StringComparer.Ordinal);
					result[carrier.Full] = result.TryGetValue(carrier.Full, out int other) ? Math.Min(other, generatedLine) : generatedLine;
				}
			}
			return result;
		}

		// 1-based first line that is not blank, a comment, a directive (with its \ continuation lines) or a lone forward declaration; int.MaxValue when none
		internal static int GetFirstCodeLine(IReadOnlyList<string> lines)
		{
			bool inBlockComment = false;
			bool inDirective = false;
			for (int i = 0; i < lines.Count; ++i)
			{
				ReadOnlySpan<char> line = lines[i].AsSpan().Trim();
				if (inDirective || (!inBlockComment && !line.IsEmpty && line[0] == '#'))
				{
					inDirective = line.EndsWith("\\", StringComparison.Ordinal);
					continue;
				}
				if (HasCode(line, ref inBlockComment))
				{
					return i + 1;
				}
			}
			return Int32.MaxValue;
		}

		// True if a trimmed line has code outside comments, a directive or a lone forward declaration; tracks block comments across lines
		private static bool HasCode(ReadOnlySpan<char> line, ref bool inBlockComment)
		{
			while (!line.IsEmpty)
			{
				if (inBlockComment)
				{
					int end = line.IndexOf("*/", StringComparison.Ordinal);
					if (end == -1)
					{
						return false;
					}
					inBlockComment = false;
					line = line.Slice(end + 2).TrimStart();
				}
				else if (line.StartsWith("/*", StringComparison.Ordinal))
				{
					inBlockComment = true;
					line = line.Slice(2);
				}
				else
				{
					return !line.StartsWith("//", StringComparison.Ordinal) && line[0] != '#' && !IsLoneForwardDeclaration(line);
				}
			}
			return false;
		}

		// True for a trimmed "class Name;", "struct Name;", "union Name;" or opaque enum declaration, optionally in one-line namespaces and with a trailing line comment
		internal static bool IsLoneForwardDeclaration(ReadOnlySpan<char> line)
		{
			int comment = line.IndexOf("//", StringComparison.Ordinal);
			if (comment != -1)
			{
				line = line.Slice(0, comment).TrimEnd();
			}
			while (line.StartsWith("namespace ", StringComparison.Ordinal))
			{
				int open = line.IndexOf('{');
				if (open == -1 || line[^1] != '}')
				{
					return false;
				}
				line = line.Slice(open + 1, line.Length - open - 2).Trim();
			}
			if (line.StartsWith("enum ", StringComparison.Ordinal))
			{
				return IsOpaqueEnumDeclaration(line.Slice("enum ".Length).TrimStart());
			}
			if (line.StartsWith("class ", StringComparison.Ordinal))
			{
				line = line.Slice("class ".Length).TrimStart();
			}
			else if (line.StartsWith("struct ", StringComparison.Ordinal))
			{
				line = line.Slice("struct ".Length).TrimStart();
			}
			else if (line.StartsWith("union ", StringComparison.Ordinal))
			{
				line = line.Slice("union ".Length).TrimStart();
			}
			else
			{
				return false;
			}
			if (line.Length < 2 || line[^1] != ';')
			{
				return false;
			}
			foreach (char c in line.Slice(0, line.Length - 1).TrimEnd())
			{
				if (!Char.IsAsciiLetterOrDigit(c) && c != '_')
				{
					return false;
				}
			}
			return true;
		}

		// True for what follows "enum " in an opaque enum declaration needing no header: "[class|struct] Name : FundamentalType;", or "class Name;" / "struct Name;"
		static bool IsOpaqueEnumDeclaration(ReadOnlySpan<char> line)
		{
			bool scoped = false;
			if (line.StartsWith("class ", StringComparison.Ordinal) || line.StartsWith("struct ", StringComparison.Ordinal))
			{
				scoped = true;
				line = line.Slice(line.IndexOf(' ') + 1).TrimStart();
			}
			if (line.Length < 2 || line[^1] != ';')
			{
				return false;
			}
			line = line.Slice(0, line.Length - 1).TrimEnd();
			int colon = line.IndexOf(':');
			ReadOnlySpan<char> name = (colon == -1 ? line : line.Slice(0, colon)).TrimEnd();
			if (name.IsEmpty || (colon == -1 && !scoped))
			{
				return false;
			}
			foreach (char c in name)
			{
				if (!Char.IsAsciiLetterOrDigit(c) && c != '_')
				{
					return false;
				}
			}
			if (colon == -1)
			{
				return true;
			}
			ReadOnlySpan<char> type = line.Slice(colon + 1).Trim();
			if (type.IsEmpty)
			{
				return false;
			}
			foreach (Range word in type.Split(' '))
			{
				ReadOnlySpan<char> keyword = type[word];
				if (!keyword.IsEmpty && !s_fundamentalTypeKeywords.Contains(keyword.ToString()))
				{
					return false;
				}
			}
			return true;
		}

		// Keywords that spell an enum's underlying type without naming anything a header declares
		static readonly HashSet<string> s_fundamentalTypeKeywords = new(StringComparer.Ordinal) { "bool", "char", "wchar_t", "char8_t", "char16_t", "char32_t", "short", "int", "long", "signed", "unsigned" };

		// The lines with each one starting inside a /* */ comment turned into a // comment, so a commented #include is no directive
		internal static string[] MaskBlockCommentLines(IReadOnlyList<string> lines)
		{
			string[] result = new string[lines.Count];
			bool inBlockComment = false;
			for (int index = 0; index < lines.Count; ++index)
			{
				string line = lines[index];
				result[index] = inBlockComment && !String.IsNullOrWhiteSpace(line) ? "//" + line : line;
				for (int i = 0; i < line.Length; ++i)
				{
					bool slashNext = i + 1 < line.Length && line[i + 1] == '/';
					if (inBlockComment)
					{
						if (line[i] == '*' && slashNext)
						{
							inBlockComment = false;
							++i;
						}
					}
					else if (line[i] == '/' && slashNext)
					{
						break;
					}
					else if (line[i] == '/' && i + 1 < line.Length && line[i + 1] == '*')
					{
						inBlockComment = true;
						++i;
					}
					else if (line[i] == '"' || (line[i] == '\'' && (i == 0 || !Char.IsLetterOrDigit(line[i - 1]))))
					{
						char quote = line[i];
						for (++i; i < line.Length && line[i] != quote; ++i)
						{
							if (line[i] == '\\')
							{
								++i;
							}
						}
					}
				}
			}
			return result;
		}

		// True if the quoted or angled include names the cpp's matching header, which UBT requires as the cpp's first include
		internal static bool IsMatchingHeader(string include, string matchingH)
		{
			if (matchingH.Length == 0 || include.Length < 2)
			{
				return false;
			}
			ReadOnlySpan<char> name = include.AsSpan(1, include.Length - 2);
			return name.Slice(name.LastIndexOf('/') + 1).Equals(matchingH, StringComparison.OrdinalIgnoreCase);
		}

		// True if the need is the cpp's matching header as the file spells it, which is never removed
		internal static bool IsKeptMatchingHeader(bool isCpp, string matchingH, string nameWithoutPath, string full, IReadOnlyDictionary<string, int> spelledLines) =>
			isCpp && matchingH == nameWithoutPath && spelledLines.ContainsKey(full);

		// The first seen include of a cpp naming its matching header, always kept; null for a header or when a recommended include names it
		internal static IWYUIncludeEntry? FindSeenMatchingHeader(IWYUInfo info)
		{
			if (!info.IsCpp)
			{
				return null;
			}
			int lastSlash = info.File.LastIndexOf('/') + 1;
			string matchingH = String.Concat(info.File.AsSpan(lastSlash, info.File.Length - lastSlash - 4), ".h");
			bool Names(IWYUIncludeEntry entry) => entry.Full != info.File && IsMatchingHeader(entry.System ? $"<{entry.Printable}>" : $"\"{entry.Printable}\"", matchingH);
			return info.Includes.Exists(Names) ? null : info.IncludesSeenInFile.Find(Names);
		}

		// Includes of the rewritten file that may excuse another: its needs and seen matching header, then the seen includes kept as redundant or as carriers
		internal static List<IWYUIncludeEntry> GetExcusingIncludes(IWYUInfo info, bool keepsRedundantSeen, IReadOnlySet<string>? carriers = null)
		{
			List<IWYUIncludeEntry> excusing = info.SeenMatchingHeader == null ? info.Includes : [.. info.Includes, info.SeenMatchingHeader];
			if (!keepsRedundantSeen && carriers == null)
			{
				return excusing;
			}
			HashSet<string>? listed = null;
			List<IWYUIncludeEntry>? remaining = null;
			foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
			{
				if (seen.Full != info.File && ((keepsRedundantSeen && info.TransitiveIncludes.Contains(seen.Full)) || carriers?.Contains(seen.Full) == true))
				{
					listed ??= excusing.Select(entry => entry.Full).ToHashSet(StringComparer.Ordinal);
					if (listed.Add(seen.Full))
					{
						(remaining ??= []).Add(seen);
					}
				}
			}
			return remaining == null ? excusing : [.. excusing, .. remaining];
		}

		// The spelled carriers whose closure reaches a kept need it may excuse, spelled above that need's required line; the needs are decided again with them as excusers
		internal static List<IWYUIncludeEntry> GetCarriersReachingKeptNeeds(IEnumerable<IWYUIncludeEntry> carriers, IReadOnlyList<IWYUIncludeEntry> keptNeeds, IReadOnlyDictionary<string, int> spelledLines,
			bool removeRedundantIncludes, Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf, Func<IWYUIncludeEntry, int> requiredBeforeLineOf, int firstCodeLine)
		{
			List<IWYUIncludeEntry> reaching = [];
			foreach (IWYUIncludeEntry carrier in carriers)
			{
				if (!spelledLines.TryGetValue(carrier.Full, out int carrierLine) || SeenClosureOf(carrier, false) is not HashSet<string> closure)
				{
					continue;
				}
				HashSet<string>? postEditClosure = postEditClosureOf?.Invoke(carrier);
				foreach (IWYUIncludeEntry need in keptNeeds)
				{
					if (need.Full != carrier.Full && IsClosureExcusable(need, spelledLines, removeRedundantIncludes) && closure.Contains(need.Full)
						&& (postEditClosureOf == null || postEditClosure?.Contains(need.Full) == true) && IsPlacedAboveRequiredLine(0, carrierLine, requiredBeforeLineOf(need), firstCodeLine))
					{
						reaching.Add(carrier);
						break;
					}
				}
			}
			return reaching;
		}

		// Brace depth at the start of each line, skipping directives, line comments and literals; an #include inside braces is in no include block
		internal static int[] GetBraceDepths(IReadOnlyList<string> lines) => s_braceDepths.GetValue(lines, CalculateBraceDepths);

		static readonly System.Runtime.CompilerServices.ConditionalWeakTable<IReadOnlyList<string>, int[]> s_braceDepths = [];

		static int[] CalculateBraceDepths(IReadOnlyList<string> lines)
		{
			int[] depths = new int[lines.Count];
			int depth = 0;
			bool inDirective = false;
			for (int index = 0; index < lines.Count; ++index)
			{
				depths[index] = depth;
				string line = lines[index];
				if (inDirective || line.AsSpan().TrimStart().StartsWith("#"))
				{
					inDirective = line.AsSpan().TrimEnd().EndsWith("\\");
					continue;
				}
				char quote = '\0';
				for (int i = 0; i < line.Length; ++i)
				{
					char c = line[i];
					if (quote != '\0')
					{
						if (c == '\\')
						{
							++i;
						}
						else if (c == quote)
						{
							quote = '\0';
						}
					}
					else if (c == '"' || (c == '\'' && (i == 0 || !Char.IsAsciiHexDigit(line[i - 1]))))
					{
						quote = c;
					}
					else if (c == '/' && i + 1 < line.Length && line[i + 1] == '/')
					{
						break;
					}
					else if (c == '{')
					{
						++depth;
					}
					else if (c == '}' && depth > 0)
					{
						--depth;
					}
				}
			}
			return depths;
		}

		// Index of the line an include required before requiredBeforeLine is written after
		internal static int GetRequiredIncludeAnchor(IReadOnlyList<string> lines, int requiredBeforeLine)
		{
			RequiredIncludeAnchorScan scan = s_requiredIncludeAnchorScans.GetValue(lines, CalculateRequiredIncludeAnchorScan);
			return scan.Anchors.GetOrAdd(requiredBeforeLine, line => CalculateRequiredIncludeAnchor(lines, scan, line));
		}

		// Index of the line an add required before requiredBeforeLine is written after: GetRequiredIncludeAnchor, kept below the matching header at matchingHeaderLineIndex when the use is below it too or the matching header is the first #include
		internal static int GetRequiredAddAnchor(IReadOnlyList<string> lines, int requiredBeforeLine, int matchingHeaderLineIndex)
		{
			int anchor = GetRequiredIncludeAnchor(lines, requiredBeforeLine);
			if (requiredBeforeLine - 1 > matchingHeaderLineIndex)
			{
				return Math.Max(anchor, matchingHeaderLineIndex);
			}
			for (int index = 0; index < matchingHeaderLineIndex; ++index)
			{
				ReadOnlySpan<char> directive = lines[index].AsSpan().TrimStart();
				if (directive.StartsWith("#", StringComparison.Ordinal) && directive.Slice(1).TrimStart().StartsWith("include", StringComparison.Ordinal))
				{
					return anchor;
				}
			}
			return matchingHeaderLineIndex >= 0 ? Math.Max(anchor, matchingHeaderLineIndex) : anchor;
		}

		static int CalculateRequiredIncludeAnchor(IReadOnlyList<string> lines, RequiredIncludeAnchorScan scan, int requiredBeforeLine)
		{
			int useIndex = Math.Min(requiredBeforeLine, lines.Count + 1) - 1;
			List<int> blocks = [];
			int nextBlock = 0;
			List<(int Index, int[] Blocks)> includes = [];
			int lastPragmaOnce = -1;
			int generatedInclude = -1;
			int[] braceDepths = GetBraceDepths(lines);
			int includeScopeDepth = scan.IncludeScopeDepth;
			int lastScopeDirective = -1;
			for (int index = 0; index < useIndex; ++index)
			{
				ReadOnlySpan<char> directive = lines[index].AsSpan().TrimStart();
				if (directive.Length == 0 || directive[0] != '#')
				{
					continue;
				}
				if (braceDepths[index] <= includeScopeDepth)
				{
					lastScopeDirective = index;
				}
				directive = directive.Slice(1).TrimStart();
				if (directive.StartsWith("include"))
				{
					if (generatedInclude == -1 && (directive.Contains(".generated.h", StringComparison.Ordinal) || directive.Contains(".gen.h", StringComparison.Ordinal)))
					{
						generatedInclude = index;
					}
					if (generatedInclude == -1 && braceDepths[index] == includeScopeDepth)
					{
						includes.Add((index, [.. blocks]));
					}
				}
				else if (directive.StartsWith("endif"))
				{
					if (blocks.Count > 0)
					{
						blocks.RemoveAt(blocks.Count - 1);
					}
				}
				else if (directive.StartsWith("if"))
				{
					blocks.Add(nextBlock++);
				}
				else if (directive.StartsWith("el"))
				{
					if (blocks.Count > 0)
					{
						blocks[^1] = nextBlock++;
					}
				}
				else if (blocks.Count == 0 && directive.StartsWith("pragma") && directive.Slice("pragma".Length).TrimStart().StartsWith("once"))
				{
					lastPragmaOnce = index;
				}
			}
			List<(int Open, int Close)>? closedRegions = null;
			for (int include = includes.Count - 1; include >= 0; --include)
			{
				int[] includeBlocks = includes[include].Blocks;
				if (includeBlocks.Length <= blocks.Count && includeBlocks.SequenceEqual(blocks.Take(includeBlocks.Length)))
				{
					closedRegions ??= scan.WrapperRegions.FindAll(region => region.Close < useIndex);
					int index = includes[include].Index;
					if (!closedRegions.Exists(region => region.Open <= index && index < region.Close))
					{
						return index;
					}
				}
			}
			// A use inside a declaration or body deeper than the include scope never gets the add above it inside that body
			int anchor = lastPragmaOnce != -1 ? lastPragmaOnce
				: useIndex >= 0 && useIndex < braceDepths.Length && braceDepths[useIndex] > includeScopeDepth ? lastScopeDirective
				: useIndex - 1;
			return generatedInclude != -1 ? Math.Min(anchor, generatedInclude - 1) : anchor;
		}

		// What GetRequiredIncludeAnchor reads from the whole file
		sealed record RequiredIncludeAnchorScan(int IncludeScopeDepth, List<(int Open, int Close)> WrapperRegions)
		{
			public ConcurrentDictionary<int, int> Anchors { get; } = new();
		}

		static readonly System.Runtime.CompilerServices.ConditionalWeakTable<IReadOnlyList<string>, RequiredIncludeAnchorScan> s_requiredIncludeAnchorScans = [];

		static RequiredIncludeAnchorScan CalculateRequiredIncludeAnchorScan(IReadOnlyList<string> lines)
		{
			int[] conditionalBlocks = GetConditionalBlocks(lines);
			return new(GetIncludeScopeDepth(lines, GetBraceDepths(lines)), [.. GetWrapperIncludeRegions(lines, conditionalBlocks).Concat(GetWrapperMacroRegions(lines, conditionalBlocks))]);
		}

		// Brace depth of a file's first #include, the scope its includes sit in (an extern "C" block around a C header's whole text); 0 when it has none
		internal static int GetIncludeScopeDepth(IReadOnlyList<string> lines, int[] braceDepths)
		{
			for (int index = 0; index < lines.Count; ++index)
			{
				ReadOnlySpan<char> directive = lines[index].AsSpan().TrimStart();
				if (directive.Length != 0 && directive[0] == '#' && directive.Slice(1).TrimStart().StartsWith("include", StringComparison.Ordinal))
				{
					return braceDepths[index];
				}
			}
			return 0;
		}

		// A conditional branch: the block it opens and its normalized #if, preceding #elif and own #elif/#else directives
		internal sealed record ConditionElement(int Block, string[] Directives);

		// Where a conditional add is written: after line index Anchor, into Block when Opened is empty, else as a new group opening Opened
		internal sealed record ConditionalIncludePlacement(int Anchor, int Block, string Key, ConditionElement[] Chain, ConditionElement[] Opened);

		// A branch holding #include lines, or nothing, above code: its block and the index of its last #include there, else of its opening directive
		internal readonly record struct ConditionalIncludeBranch(int Block, int LastInclude);

		// Anchor of a conditional add written as a new group where unconditional adds go, after the first include block
		internal const int AfterIncludeBlockAnchor = Int32.MinValue;

		// The directive at index with continuations joined, comments stripped and whitespace collapsed, or null for no directive
		internal static string? NormalizeDirective(IReadOnlyList<string> lines, int index)
		{
			StringBuilder joined = new();
			for (int line = index; line < lines.Count; ++line)
			{
				string text = lines[line].TrimEnd();
				bool continued = text.EndsWith('\\');
				joined.Append(continued ? text.AsSpan(0, text.Length - 1) : text).Append(' ');
				if (!continued)
				{
					break;
				}
			}
			StringBuilder result = new();
			bool space = false;
			for (int i = 0; i < joined.Length; ++i)
			{
				char c = joined[i];
				if (c == '/' && i + 1 < joined.Length && joined[i + 1] == '/')
				{
					break;
				}
				if (c == '/' && i + 1 < joined.Length && joined[i + 1] == '*')
				{
					int end = joined.ToString(i + 2, joined.Length - i - 2).IndexOf("*/", StringComparison.Ordinal);
					if (end == -1)
					{
						break;
					}
					i += end + 3;
					space = true;
					continue;
				}
				if (Char.IsWhiteSpace(c))
				{
					space = true;
					continue;
				}
				if (space && result.Length != 0 && !(result.Length == 1 && result[0] == '#'))
				{
					result.Append(' ');
				}
				space = false;
				result.Append(c);
			}
			return result.Length != 0 && result[0] == '#' ? result.ToString() : null;
		}

		// The normalized directives selecting the branch the directive at index opens, or null when it opens none
		internal static string[]? GetBranchDirectives(IReadOnlyList<string> lines, int index)
		{
			string? own = NormalizeDirective(lines, index);
			if (own == null)
			{
				return null;
			}
			if (own.StartsWith("#if", StringComparison.Ordinal))
			{
				return [own];
			}
			if (!own.StartsWith("#el", StringComparison.Ordinal))
			{
				return null;
			}
			List<string> directives = [own];
			int depth = 0;
			for (int line = index - 1; line >= 0; --line)
			{
				ReadOnlySpan<char> span = lines[line].AsSpan().Trim();
				if (span.Length == 0 || span[0] != '#')
				{
					continue;
				}
				span = span.Slice(1).TrimStart();
				if (span.StartsWith("endif", StringComparison.Ordinal))
				{
					++depth;
				}
				else if (span.StartsWith("if", StringComparison.Ordinal))
				{
					if (depth == 0)
					{
						directives.Add(NormalizeDirective(lines, line)!);
						directives.Reverse();
						return [.. directives];
					}
					--depth;
				}
				else if (depth == 0 && span.StartsWith("elif", StringComparison.Ordinal))
				{
					directives.Add(NormalizeDirective(lines, line)!);
				}
			}
			return null;
		}

		// True when the directive at index (0-based) opens a branch of a conditional group with another branch
		internal static bool HasSiblingBranch(IReadOnlyList<string> lines, int index)
		{
			static ReadOnlySpan<char> DirectiveOf(string line)
			{
				ReadOnlySpan<char> span = line.AsSpan().Trim();
				return span.Length != 0 && span[0] == '#' ? span.Slice(1).TrimStart() : [];
			}
			if (index < 0 || index >= lines.Count)
			{
				return false;
			}
			ReadOnlySpan<char> own = DirectiveOf(lines[index]);
			if (own.StartsWith("elif", StringComparison.Ordinal) || own.StartsWith("else", StringComparison.Ordinal))
			{
				return true;
			}
			if (!own.StartsWith("if", StringComparison.Ordinal))
			{
				return false;
			}
			int depth = 0;
			for (int line = index + 1; line < lines.Count; ++line)
			{
				ReadOnlySpan<char> span = DirectiveOf(lines[line]);
				if (span.StartsWith("if", StringComparison.Ordinal))
				{
					++depth;
				}
				else if (span.StartsWith("endif", StringComparison.Ordinal))
				{
					if (depth == 0)
					{
						return false;
					}
					--depth;
				}
				else if (depth == 0 && (span.StartsWith("elif", StringComparison.Ordinal) || span.StartsWith("else", StringComparison.Ordinal)))
				{
					return true;
				}
			}
			return false;
		}

		// The leading conditionLines (1-based, outermost first) above the first that opens a branch with a sibling branch
		internal static int[] GetConditionLinesAboveSiblingBranches(IReadOnlyList<string> lines, int[] conditionLines)
		{
			for (int index = 0; index < conditionLines.Length; ++index)
			{
				if (HasSiblingBranch(lines, conditionLines[index] - 1))
				{
					return conditionLines[..index];
				}
			}
			return conditionLines;
		}

		// Cuts each need's condition lines and chains at the first branch with a sibling branch (GetConditionLinesAboveSiblingBranches)
		internal static void CutConditionsAtSiblingBranches(IReadOnlyList<string> lines, List<IWYUIncludeEntry> needs)
		{
			foreach (IWYUIncludeEntry need in needs)
			{
				if (need.ConditionLines.Length == 0 && need.ConditionChains.Length <= 1)
				{
					continue;
				}
				int[] conditionLines = GetConditionLinesAboveSiblingBranches(lines, need.ConditionLines);
				if (need.ConditionChains.Length <= 1)
				{
					need.ConditionLines = conditionLines;
					if (need.ConditionChains.Length == 1)
					{
						int[] chain = GetConditionLinesAboveSiblingBranches(lines, need.ConditionChains[0]);
						need.ConditionChains = chain.Length != 0 ? [chain] : [];
					}
					continue;
				}
				int[][] cutChains = [.. need.ConditionChains.Select(chainLines => GetConditionLinesAboveSiblingBranches(lines, chainLines))];
				bool cut = false;
				bool unconditional = false;
				for (int index = 0; index < cutChains.Length; ++index)
				{
					cut |= cutChains[index].Length != need.ConditionChains[index].Length;
					unconditional |= need.ConditionChains[index].Length != 0 && cutChains[index].Length == 0;
				}
				if (!cut)
				{
					continue;
				}
				List<int[]> chains = [];
				foreach (int[] chain in cutChains)
				{
					if (!chains.Exists(other => chain.AsSpan().StartsWith(other)))
					{
						chains.RemoveAll(other => other.AsSpan().StartsWith(chain));
						chains.Add(chain);
					}
				}
				if (unconditional)
				{
					need.ConditionLines = [];
					need.ConditionChains = [];
				}
				else
				{
					need.ConditionLines = chains.Count == 1 ? chains[0] : conditionLines;
					need.ConditionChains = chains.Count > 1 ? [.. chains] : [];
				}
			}
		}

		// The condition chain of conditionLines (1-based, outermost first) without the leading elements enclosing all code
		internal static ConditionElement[]? GetConditionChain(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, int codeBlock, IReadOnlyList<int> conditionLines)
		{
			List<ConditionElement> chain = [];
			int outer = 0;
			foreach (int conditionLine in conditionLines)
			{
				if (conditionLine < 1 || conditionLine > lines.Count)
				{
					return null;
				}
				string[]? directives = GetBranchDirectives(lines, conditionLine - 1);
				int block = conditionalBlocks[conditionLine - 1];
				if (directives == null || (block == outer && block != 0) || !IsSameOrNestedBlock(block, outer, parents))
				{
					return null;
				}
				outer = block;
				if (chain.Count != 0 || !IsSameOrNestedBlock(codeBlock, block, parents))
				{
					chain.Add(new ConditionElement(block, GetSelectingDirectives(directives)));
				}
			}
			return [.. chain];
		}

		// The condition chain an add for uses under each of conditionChains goes into when one chain holds them all (see GetAddConditionChains), else null
		internal static ConditionElement[]? GetAddConditionChain(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, int codeBlock, int[] conditionLines, int[][] conditionChains, out int lastConditionLine)
		{
			List<(ConditionElement[] Chain, int LastConditionLine)>? chains = GetAddConditionChains(lines, conditionalBlocks, parents, codeBlock, conditionLines, conditionChains);
			if (chains is { Count: 1 })
			{
				lastConditionLine = chains[0].LastConditionLine;
				return chains[0].Chain;
			}
			lastConditionLine = 0;
			return null;
		}

		// The condition chains adds for uses under each of conditionChains go into, one add per chain
		internal static List<(ConditionElement[] Chain, int LastConditionLine)>? GetAddConditionChains(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, int codeBlock, int[] conditionLines, int[][] conditionChains)
		{
			List<(ConditionElement[] Chain, int[] Lines)> chains = [];
			foreach (int[] chainLines in conditionChains.Length > 1 ? conditionChains : [conditionLines])
			{
				ConditionElement[]? chain = chainLines.Length != 0 ? GetConditionChain(lines, conditionalBlocks, parents, codeBlock, chainLines) : [];
				if (chain == null)
				{
					return null;
				}
				if (chain.Length == 0)
				{
					return [];
				}
				chains.Add((chain, chainLines[(chainLines.Length - chain.Length)..]));
			}
			static string KeyOf(ConditionElement element) => String.Join('\n', element.Directives);
			static string? NegationOf(ConditionElement element) => element.Directives.Length == 1 && GetSelectingDirectives([element.Directives[0], "#else"]) is [string negated] ? negated : null;
			for (bool merged = true; merged;)
			{
				merged = false;
				for (int first = 0; first < chains.Count && !merged; ++first)
				{
					for (int second = first + 1; second < chains.Count && !merged; ++second)
					{
						(ConditionElement[] a, int[] firstLines) = chains[first];
						(ConditionElement[] b, int[] secondLines) = chains[second];
						if (a.Length == b.Length && GetConditionChainKey(a[..^1]) == GetConditionChainKey(b[..^1]) && NegationOf(a[^1]) is string negated && b[^1].Directives is [string other] && negated == other)
						{
							if (a.Length == 1)
							{
								return [];
							}
							chains[first] = (a[..^1], [.. firstLines[..^1].Zip(secondLines[..^1], Math.Max)]);
							chains.RemoveAt(second);
							merged = true;
						}
					}
				}
			}
			List<(ConditionElement[] Chain, int LastConditionLine)> result = [];
			for (int index = 0; index < chains.Count; ++index)
			{
				(ConditionElement[] chain, int[] chainLines) = chains[index];
				HashSet<string> keys = [.. chain.Select(KeyOf)];
				bool covered = false;
				int lastConditionLine = chainLines[^1];
				for (int other = 0; other < chains.Count; ++other)
				{
					if (other == index)
					{
						continue;
					}
					(ConditionElement[] otherChain, int[] otherLines) = chains[other];
					HashSet<string> otherKeys = [.. otherChain.Select(KeyOf)];
					if (otherKeys.IsSubsetOf(keys) && (otherKeys.Count != keys.Count || other < index))
					{
						covered = true;
						break;
					}
					if (keys.IsSubsetOf(otherKeys))
					{
						for (int element = 0; element < otherChain.Length; ++element)
						{
							if (keys.Contains(KeyOf(otherChain[element])))
							{
								lastConditionLine = Math.Max(lastConditionLine, otherLines[element]);
							}
						}
					}
				}
				if (!covered)
				{
					result.Add((chain, lastConditionLine));
				}
			}
			return result;
		}

		// An #else of an #if group without #elif as the negated #if ("#else" of "#if !WITH_EDITOR" is "#if WITH_EDITOR"); other branches as they are
		internal static string[] GetSelectingDirectives(string[] directives)
		{
			if (directives.Length != 2 || directives[1] != "#else")
			{
				return directives;
			}
			string head = directives[0];
			if (head.StartsWith("#ifdef ", StringComparison.Ordinal))
			{
				return [$"#ifndef {head[7..]}"];
			}
			if (head.StartsWith("#ifndef ", StringComparison.Ordinal))
			{
				return [$"#ifdef {head[8..]}"];
			}
			if (!head.StartsWith("#if ", StringComparison.Ordinal))
			{
				return directives;
			}
			string condition = head[4..];
			if (condition.StartsWith('!') && IsSimpleCondition(condition[1..].TrimStart()))
			{
				return [$"#if {condition[1..].TrimStart()}"];
			}
			return [IsSimpleCondition(condition) ? $"#if !{condition}" : $"#if !({condition})"];
		}

		// Whether a normalized #if condition is one name or one defined(name), which a leading ! negates as a whole
		static bool IsSimpleCondition(string condition)
		{
			string name = condition.StartsWith("defined(", StringComparison.Ordinal) && condition.EndsWith(')') ? condition[8..^1].Trim() : condition;
			return name.Length != 0 && (Char.IsLetter(name[0]) || name[0] == '_') && name.All(c => Char.IsLetterOrDigit(c) || c == '_');
		}

		// The text two condition chains share exactly when they select the same branches
		internal static string GetConditionChainKey(IEnumerable<ConditionElement> chain) => String.Join('\n', chain.SelectMany(element => element.Directives));

		// Whether a condition chain written after line index anchor reads the same macro state as at its last condition line
		internal static bool IsConditionChainStableFrom(IReadOnlyList<string> lines, ConditionElement[] chain, int anchor, int lastConditionLine, bool includesKeepMacros = false)
		{
			HashSet<string> names = [];
			foreach (string directive in chain.SelectMany(element => element.Directives))
			{
				for (int start = 0; start < directive.Length; ++start)
				{
					if (Char.IsLetter(directive[start]) || directive[start] == '_')
					{
						int end = start + 1;
						while (end < directive.Length && (Char.IsLetterOrDigit(directive[end]) || directive[end] == '_'))
						{
							++end;
						}
						names.Add(directive[start..end]);
						start = end;
					}
				}
			}
			for (int index = Math.Max(anchor + 1, 0); index < lastConditionLine - 1 && index < lines.Count; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().TrimStart();
				if (span.Length == 0 || span[0] != '#')
				{
					continue;
				}
				span = span[1..].TrimStart();
				if (span.StartsWith("include", StringComparison.Ordinal))
				{
					if (includesKeepMacros || GetInlineGeneratedIncludeLine(lines, index - 1, index) == index)
					{
						continue;
					}
					return false;
				}
				int keyword = span.StartsWith("define", StringComparison.Ordinal) ? "define".Length : span.StartsWith("undef", StringComparison.Ordinal) ? "undef".Length : 0;
				if (keyword != 0)
				{
					ReadOnlySpan<char> name = span[keyword..].TrimStart();
					int length = 0;
					while (length < name.Length && (Char.IsLetterOrDigit(name[length]) || name[length] == '_'))
					{
						++length;
					}
					if (names.Contains(name[..length].ToString()))
					{
						return false;
					}
				}
			}
			return true;
		}

		// The whole condition chain of a block the file opens, with its 1-based opening line; null for the top level or a block only an add opens
		internal static ConditionElement[]? GetBlockConditionChain(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, int block, out int openingLine)
		{
			openingLine = 0;
			if (block <= 0 || block >= parents.Count)
			{
				return null;
			}
			List<int> chainLines = [];
			for (int outer = block; outer != 0; outer = parents[outer])
			{
				int opening = Array.IndexOf(conditionalBlocks, outer) + 1;
				if (opening == 0)
				{
					return null;
				}
				chainLines.Insert(0, opening);
			}
			openingLine = chainLines[^1];
			return GetConditionChain(lines, conditionalBlocks, parents, 0, chainLines);
		}

		// The spelled ones of entries with their 1-based lines, in line order; the first entry of a path wins
		internal static List<(int Line, IWYUIncludeEntry Include)> GetSpelledIncludesByLine(IReadOnlyDictionary<string, int> spelledLines, IEnumerable<IWYUIncludeEntry> entries)
		{
			List<(int Line, IWYUIncludeEntry Include)> spelled = [];
			HashSet<string> seen = [];
			foreach (IWYUIncludeEntry entry in entries)
			{
				if (seen.Add(entry.Full) && spelledLines.TryGetValue(entry.Full, out int line))
				{
					spelled.Add((line, entry));
				}
			}
			spelled.Sort((a, b) => a.Line.CompareTo(b.Line));
			return spelled;
		}

		// The opening lines, outermost first, of the branch holding the spelled include that first delivers add as written, when that include is still live and its branch does not enclose the code
		internal static int[]? GetDeliveringBranchConditionLines(IWYUIncludeEntry add, IReadOnlyList<(int Line, IWYUIncludeEntry Include)> spelledByLine, int[] conditionalBlocks,
			IReadOnlyList<int> parents, int codeBlock, IReadOnlySet<string> liveIncludePaths, Func<IWYUIncludeEntry, HashSet<string>?> asWrittenClosureOf, out int supplierLine)
		{
			supplierLine = 0;
			foreach ((int line, IWYUIncludeEntry spelled) in spelledByLine)
			{
				if (add.RequiredBeforeLine > 0 && line >= add.RequiredBeforeLine)
				{
					return null;
				}
				if (spelled.Full == add.Full || asWrittenClosureOf(spelled)?.Contains(add.Full) != true)
				{
					continue;
				}
				int block = conditionalBlocks[line - 1];
				if (!liveIncludePaths.Contains(spelled.Full) || IsSameOrNestedBlock(codeBlock, block, parents))
				{
					return null;
				}
				List<int> conditionLines = [];
				for (int outer = block; outer != 0; outer = parents[outer])
				{
					int opening = Array.IndexOf(conditionalBlocks, outer) + 1;
					if (opening == 0)
					{
						return null;
					}
					conditionLines.Insert(0, opening);
				}
				supplierLine = line;
				return [.. conditionLines];
			}
			return null;
		}

		// The condition chain of the branch GetDeliveringBranchConditionLines finds for add, whatever the conditions of add's own uses
		internal static ConditionElement[]? GetSupplierBranchChain(IReadOnlyList<string> lines, IWYUIncludeEntry add, IReadOnlyList<(int Line, IWYUIncludeEntry Include)>? spelledByLine,
			int[] conditionalBlocks, IReadOnlyList<int> parents, int codeBlock, IReadOnlySet<string> liveIncludePaths, Func<IWYUIncludeEntry, HashSet<string>?> asWrittenClosureOf, out int supplierLine)
		{
			supplierLine = 0;
			if (spelledByLine == null || GetDeliveringBranchConditionLines(add, spelledByLine, conditionalBlocks, parents, codeBlock, liveIncludePaths, asWrittenClosureOf, out supplierLine) is not int[] conditionLines)
			{
				return null;
			}
			return GetConditionChain(lines, conditionalBlocks, parents, codeBlock, conditionLines);
		}

		// Whether an include in chain, opened at openingLine, is active wherever a use under useChain needs it: every conjunct of chain is one of useChain's, with no #define or #undef of its names in between
		internal static bool IsConditionImpliedByUse(IReadOnlyList<string> lines, ConditionElement[] chain, int openingLine, ConditionElement[] useChain, int lastConditionLine) =>
			chain.Length != 0 && useChain.Length != 0 && openingLine > 0 && openingLine <= lastConditionLine
				&& GetConditionConjuncts(chain).IsSubsetOf(GetConditionConjuncts(useChain))
				&& IsConditionChainStableFrom(lines, chain, openingLine - 1, lastConditionLine, includesKeepMacros: true);

		// IsConditionImpliedByUse for each of the separate use chains conditionChains; an unconditional use's empty chain is never implied
		internal static bool IsConditionImpliedByEveryUse(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, ConditionElement[] chain, int openingLine, int[][] conditionChains) =>
			conditionChains.Length > 1 && conditionChains.All(chainLines => chainLines.Length != 0
				&& GetConditionChain(lines, conditionalBlocks, parents, 0, chainLines) is { } useChain
				&& IsConditionImpliedByUse(lines, chain, openingLine, useChain, chainLines.Max()));

		internal static HashSet<string> GetConditionConjuncts(IEnumerable<ConditionElement> chain)
		{
			HashSet<string> result = [];
			foreach (ConditionElement element in chain)
			{
				string? directive = element.Directives.Length == 1 ? element.Directives[0] : null;
				if (directive != null && directive.StartsWith("#if ", StringComparison.Ordinal))
				{
					string condition = directive[4..];
					List<int> ands = [];
					bool hasOr = false;
					int depth = 0;
					for (int index = 0; index + 1 < condition.Length; ++index)
					{
						char c = condition[index];
						depth += c == '(' ? 1 : c == ')' ? -1 : 0;
						if (depth == 0 && (c == '&' || c == '|') && condition[index + 1] == c)
						{
							hasOr |= c == '|';
							ands.Add(index);
							++index;
						}
					}
					int start = 0;
					foreach (int and in hasOr ? [] : ands)
					{
						result.Add(GetConditionConjunct(condition[start..and]));
						start = and + 2;
					}
					result.Add(GetConditionConjunct(condition[start..]));
				}
				else if (directive != null && directive.StartsWith("#ifdef ", StringComparison.Ordinal))
				{
					result.Add($"defined({directive[7..].Trim()})");
				}
				else if (directive != null && directive.StartsWith("#ifndef ", StringComparison.Ordinal))
				{
					result.Add($"!defined({directive[8..].Trim()})");
				}
				else
				{
					result.Add(String.Join('\n', element.Directives));
				}
			}
			return result;
		}

		static string GetConditionConjunct(string term)
		{
			string conjunct = String.Concat(term.Where(c => !Char.IsWhiteSpace(c)));
			while (conjunct.Length > 1 && conjunct[0] == '(' && conjunct[^1] == ')')
			{
				int depth = 0;
				int index = 0;
				for (; index < conjunct.Length - 1; ++index)
				{
					depth += conjunct[index] == '(' ? 1 : conjunct[index] == ')' ? -1 : 0;
					if (depth == 0)
					{
						break;
					}
				}
				if (index != conjunct.Length - 1)
				{
					break;
				}
				conjunct = conjunct[1..^1];
			}
			return conjunct;
		}

		// Per condition chain key, the first branch with #include lines outside braces above includeBlockCodeLine, with its last one, else the first branch opening there that holds only blank lines and comments, with its opening directive
		internal static Dictionary<string, ConditionalIncludeBranch> GetConditionalIncludeBranches(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, int codeBlock, int includeBlockCodeLine)
		{
			Dictionary<string, ConditionalIncludeBranch> branches = [];
			int[] openingLines = new int[parents.Count];
			for (int index = conditionalBlocks.Length - 1; index >= 0; --index)
			{
				openingLines[conditionalBlocks[index]] = index + 1;
			}
			Dictionary<int, string?> keys = [];
			string? KeyOf(int block)
			{
				if (!keys.TryGetValue(block, out string? key))
				{
					List<int> chainLines = [];
					for (int outer = block; outer != 0; outer = parents[outer])
					{
						chainLines.Insert(0, openingLines[outer]);
					}
					ConditionElement[]? chain = GetConditionChain(lines, conditionalBlocks, parents, codeBlock, chainLines);
					keys[block] = key = chain is { Length: > 0 } ? GetConditionChainKey(chain) : null;
				}
				return key;
			}
			int[] braceDepths = GetBraceDepths(lines);
			for (int index = 0; index < lines.Count && index + 1 < includeBlockCodeLine; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().Trim();
				if (span.Length == 0 || span[0] != '#' || braceDepths[index] > 0)
				{
					continue;
				}
				span = span.Slice(1).TrimStart();
				if (!span.StartsWith("include", StringComparison.Ordinal))
				{
					continue;
				}
				span = span.Slice("include".Length).TrimStart();
				int block = conditionalBlocks[index];
				if (span.Length == 0 || (span[0] != '"' && span[0] != '<') || span.Contains(".generated.h", StringComparison.Ordinal) || span.Contains(".gen.h", StringComparison.Ordinal)
					|| IsSameOrNestedBlock(codeBlock, block, parents))
				{
					continue;
				}
				string? key = KeyOf(block);
				if (key != null && (!branches.TryGetValue(key, out ConditionalIncludeBranch branch) || branch.Block == block))
				{
					branches[key] = new ConditionalIncludeBranch(block, index);
				}
			}
			bool[] holdsLines = new bool[parents.Count];
			for (int index = 0; index < lines.Count; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().Trim();
				int block = conditionalBlocks[index];
				bool opening = block != 0 && openingLines[block] == index + 1;
				if (opening || (span.Length != 0 && !span.StartsWith("//", StringComparison.Ordinal)))
				{
					for (int outer = opening ? parents[block] : block; outer != 0 && !holdsLines[outer]; outer = parents[outer])
					{
						holdsLines[outer] = true;
					}
				}
			}
			for (int index = 0; index < lines.Count && index + 1 < includeBlockCodeLine; ++index)
			{
				int block = conditionalBlocks[index];
				if (block != 0 && openingLines[block] == index + 1 && !holdsLines[block] && braceDepths[index] == 0 && KeyOf(block) is string key)
				{
					branches.TryAdd(key, new ConditionalIncludeBranch(block, index));
				}
			}
			return branches;
		}

		// Where a conditional add goes: after the last #include of the branch with the same chain, else as a new group after the first include block
		internal static ConditionalIncludePlacement GetConditionalIncludePlacement(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, ConditionElement[] chain, IReadOnlyDictionary<string, ConditionalIncludeBranch> branches, int requiredBeforeLine, int addedBlock)
		{
			string key = GetConditionChainKey(chain);
			if (branches.TryGetValue(key, out ConditionalIncludeBranch branch) && (requiredBeforeLine <= 0 || branch.LastInclude + 1 < requiredBeforeLine))
			{
				return new ConditionalIncludePlacement(branch.LastInclude, branch.Block, key, chain, []);
			}
			if (requiredBeforeLine <= 0)
			{
				return new ConditionalIncludePlacement(AfterIncludeBlockAnchor, addedBlock, key, chain, chain);
			}
			int anchor = GetRequiredIncludeAnchor(lines, requiredBeforeLine);
			ConditionalIncludePlacement anchored = GetAnchoredConditionalIncludePlacement(conditionalBlocks, parents, chain, key, anchor);
			int inlineGenerated = anchored.Opened.Length != 0 && anchor >= 0 && anchor < conditionalBlocks.Length ? GetInlineGeneratedIncludeLine(lines, -1, anchor) : -1;
			if (inlineGenerated != -1 && IsSameOrNestedBlock(conditionalBlocks[anchor], conditionalBlocks[inlineGenerated], parents))
			{
				return new ConditionalIncludePlacement(AfterIncludeBlockAnchor, addedBlock, key, chain, chain);
			}
			return anchored;
		}

		// The placement of a conditional add, or null when a new group there would not see its chain as the use does, so it is not written under that chain
		internal static ConditionalIncludePlacement? GetStableConditionalIncludePlacement(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, ConditionElement[] chain, IReadOnlyDictionary<string, ConditionalIncludeBranch> branches, int requiredBeforeLine, int lastConditionLine, int addedBlock, int firstIncludeBlockEnd)
		{
			ConditionalIncludePlacement placement = GetConditionalIncludePlacement(lines, conditionalBlocks, parents, chain, branches, requiredBeforeLine, addedBlock);
			if (placement.Opened.Length != 0 && !IsConditionChainStableFrom(lines, chain, placement.Anchor == AfterIncludeBlockAnchor ? firstIncludeBlockEnd - 1 : placement.Anchor, lastConditionLine))
			{
				return null;
			}
			return JoinFollowingConditionalBlocks(lines, conditionalBlocks, placement, firstIncludeBlockEnd, requiredBeforeLine);
		}

		// A new group written right before the #if of a block it opens goes after that #if instead, into the block, so one condition never gets two adjacent blocks
		internal static ConditionalIncludePlacement JoinFollowingConditionalBlocks(IReadOnlyList<string> lines, int[] conditionalBlocks, ConditionalIncludePlacement placement, int firstIncludeBlockEnd, int requiredBeforeLine)
		{
			static bool IsBlankOrComment(string line)
			{
				ReadOnlySpan<char> span = line.AsSpan().Trim();
				return span.IsEmpty || span.StartsWith("//", StringComparison.Ordinal);
			}
			static bool IsDirective(string line, string name)
			{
				ReadOnlySpan<char> span = line.AsSpan().TrimStart();
				return span.Length > 0 && span[0] == '#' && span.Slice(1).TrimStart().StartsWith(name, StringComparison.Ordinal);
			}
			int anchor = placement.Anchor;
			if (anchor == AfterIncludeBlockAnchor && placement.Opened.Length != 0)
			{
				anchor = Math.Min(firstIncludeBlockEnd, lines.Count) - 1;
				while (anchor >= 0 && IsBlankOrComment(lines[anchor]))
				{
					--anchor;
				}
				if (anchor < 0 || !IsDirective(lines[anchor], "include"))
				{
					return placement;
				}
			}
			while (placement.Opened.Length != 0 && anchor >= 0)
			{
				int next = anchor + 1;
				while (next < lines.Count && IsBlankOrComment(lines[next]))
				{
					++next;
				}
				if (next >= lines.Count || next >= conditionalBlocks.Length || !IsDirective(lines[next], "if") || conditionalBlocks[next] != placement.Opened[0].Block
					|| (requiredBeforeLine > 0 && requiredBeforeLine <= next + 1))
				{
					break;
				}
				anchor = next;
				placement = placement with { Anchor = next, Block = conditionalBlocks[next], Opened = placement.Opened[1..] };
			}
			return placement;
		}

		// The placement of an add under chain, never under a shorter one
		internal static ConditionalIncludePlacement? GetStableOuterConditionalIncludePlacement(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, ConditionElement[] chain, IReadOnlyDictionary<string, ConditionalIncludeBranch> branches, int requiredBeforeLine, int lastConditionLine, int addedBlock, int firstIncludeBlockEnd, bool intoRequiredBranch = false)
		{
			string key = GetConditionChainKey(chain);
			int innerBlock = chain[^1].Block;
			if (intoRequiredBranch && requiredBeforeLine > 1 && requiredBeforeLine - 2 < conditionalBlocks.Length)
			{
				int requiredBlock = conditionalBlocks[requiredBeforeLine - 2];
				if (requiredBlock != innerBlock && IsSameOrNestedBlock(requiredBlock, innerBlock, parents)
					&& GetInnerConditionalIncludePlacement(lines, conditionalBlocks, chain, key, requiredBlock, requiredBeforeLine) is ConditionalIncludePlacement required)
				{
					return required;
				}
			}
			if (GetStableConditionalIncludePlacement(lines, conditionalBlocks, parents, chain, branches, requiredBeforeLine, lastConditionLine, addedBlock, firstIncludeBlockEnd) is ConditionalIncludePlacement placement)
			{
				return placement;
			}
			return Array.IndexOf(conditionalBlocks, innerBlock) + 1 == lastConditionLine ? GetInnerConditionalIncludePlacement(lines, conditionalBlocks, chain, key, innerBlock, requiredBeforeLine) : null;
		}

		// One placement per chain of an add, the chain the required line sits under first
		internal static List<ConditionalIncludePlacement>? GetConditionalAddPlacements(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, List<(ConditionElement[] Chain, int LastConditionLine)> chains, IReadOnlyDictionary<string, ConditionalIncludeBranch> branches, int requiredBeforeLine, int addedBlock, int firstIncludeBlockEnd, bool intoRequiredBranch,
			List<ConditionElement[]>? unplacedChains = null)
		{
			int requiredBlock = requiredBeforeLine > 1 && requiredBeforeLine - 2 < conditionalBlocks.Length ? conditionalBlocks[requiredBeforeLine - 2] : -1;
			bool IsUnderRequiredLine(ConditionElement[] chain) => requiredBlock != -1 && IsSameOrNestedBlock(requiredBlock, chain[^1].Block, parents);
			bool requiredUnderOne = chains.Count > 1 && chains.Exists(chain => IsUnderRequiredLine(chain.Chain));
			List<ConditionalIncludePlacement> placements = [];
			foreach ((ConditionElement[] chain, int lastConditionLine) in chains.OrderBy(chain => IsUnderRequiredLine(chain.Chain) ? 0 : 1))
			{
				int chainRequiredLine = requiredUnderOne && !IsUnderRequiredLine(chain) ? 0 : requiredBeforeLine;
				if (GetStableOuterConditionalIncludePlacement(lines, conditionalBlocks, parents, chain, branches, chainRequiredLine, lastConditionLine, addedBlock, firstIncludeBlockEnd, intoRequiredBranch) is not ConditionalIncludePlacement placement)
				{
					if (unplacedChains == null)
					{
						return null;
					}
					unplacedChains.Add(chain);
					continue;
				}
				placements.Add(placement);
			}
			return placements.Count != 0 ? placements : null;
		}

		// An add into existing branch block, which the chain's branches enclose
		internal static ConditionalIncludePlacement? GetInnerConditionalIncludePlacement(IReadOnlyList<string> lines, int[] conditionalBlocks, ConditionElement[] chain, string key, int block, int requiredBeforeLine)
		{
			int anchor = Array.IndexOf(conditionalBlocks, block);
			if (requiredBeforeLine > 0)
			{
				int requiredAnchor = GetRequiredIncludeAnchor(lines, requiredBeforeLine);
				if (requiredAnchor > anchor && requiredAnchor < conditionalBlocks.Length && conditionalBlocks[requiredAnchor] == block)
				{
					anchor = requiredAnchor;
				}
			}
			if (anchor < 0 || (requiredBeforeLine > 0 && anchor + 1 >= requiredBeforeLine) || GetBraceDepths(lines)[anchor] > 0)
			{
				return null;
			}
			for (int index = 0; index < anchor; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().TrimStart();
				if (span.Length > 1 && span[0] == '#' && span[1..].TrimStart().StartsWith("include", StringComparison.Ordinal)
					&& (span.Contains(".generated.h", StringComparison.Ordinal) || span.Contains(".gen.h", StringComparison.Ordinal)))
				{
					return null;
				}
			}
			return new ConditionalIncludePlacement(anchor, block, key, chain, []);
		}

		// The innermost block enclosing both the code and addedBlock
		internal static int GetAddChainBlock(int codeBlock, int addedBlock, IReadOnlyList<int> parents)
		{
			int block = codeBlock;
			while (block != 0 && !IsSameOrNestedBlock(addedBlock, block, parents))
			{
				block = parents[block];
			}
			return block;
		}

		// A conditional add written after old line index anchor, opening the elements of its chain that do not already enclose the anchor
		internal static ConditionalIncludePlacement GetAnchoredConditionalIncludePlacement(int[] conditionalBlocks, IReadOnlyList<int> parents, ConditionElement[] chain, string key, int anchor)
		{
			int anchorBlock = anchor >= 0 && anchor < conditionalBlocks.Length ? conditionalBlocks[anchor] : 0;
			int opened = 0;
			while (opened < chain.Length && IsSameOrNestedBlock(anchorBlock, chain[opened].Block, parents))
			{
				++opened;
			}
			return new ConditionalIncludePlacement(anchor, anchorBlock, key, chain, chain[opened..]);
		}

		// The lines conditional adds write after each anchor: the adds into existing branches, then per chain one group of directives, includes and #endifs
		internal static Dictionary<int, List<string>> GetConditionalIncludeLines(IEnumerable<(string Line, ConditionalIncludePlacement Placement)> adds, Func<string, IEnumerable<string>>? predecessorsOf = null)
		{
			Dictionary<int, List<string>> result = [];
			foreach (IGrouping<int, (string Line, ConditionalIncludePlacement Placement)> anchored in adds.GroupBy(add => add.Placement.Anchor))
			{
				List<string> lines = [];
				foreach (IGrouping<string, (string Line, ConditionalIncludePlacement Placement)> group in anchored.GroupBy(add => add.Placement.Opened.Length == 0 ? "" : add.Placement.Key).OrderBy(group => group.Key, StringComparer.Ordinal))
				{
					ConditionElement[] opened = group.First().Placement.Opened;
					if (opened.Length != 0)
					{
						lines.Add("");
						lines.AddRange(opened.SelectMany(element => element.Directives));
					}
					IEnumerable<string> sorted = group.Select(add => add.Line).Distinct().Order(StringComparer.Ordinal);
					lines.AddRange(predecessorsOf != null ? OrderAfterPredecessors(sorted, predecessorsOf) : sorted);
					lines.AddRange(Enumerable.Repeat("#endif", opened.Length));
				}
				result[anchored.Key] = lines;
			}
			return result;
		}

		// The adds with a new group going after the first include block joining the new group of the same chain anchored at that block's last include, which is written right before it, so one condition never gets two adjacent groups
		internal static List<(string Line, ConditionalIncludePlacement Placement)> JoinTrailingConditionalGroups(IReadOnlyList<string> lines, int firstIncludeBlockEnd, List<(string Line, ConditionalIncludePlacement Placement)> adds)
		{
			int lastInclude = Math.Min(firstIncludeBlockEnd, lines.Count) - 1;
			while (lastInclude >= 0)
			{
				ReadOnlySpan<char> directive = lines[lastInclude].AsSpan().TrimStart();
				if (directive.Length > 0 && directive[0] == '#' && directive.Slice(1).TrimStart().StartsWith("include", StringComparison.Ordinal))
				{
					break;
				}
				--lastInclude;
			}
			if (lastInclude < 0)
			{
				return adds;
			}
			for (int index = 0; index < adds.Count; ++index)
			{
				ConditionalIncludePlacement placement = adds[index].Placement;
				if (placement.Anchor != AfterIncludeBlockAnchor || placement.Opened.Length == 0)
				{
					continue;
				}
				foreach ((string _, ConditionalIncludePlacement anchored) in adds)
				{
					if (anchored.Anchor == lastInclude && anchored.Opened.Length == placement.Opened.Length && anchored.Key == placement.Key)
					{
						adds[index] = (adds[index].Line, anchored);
						break;
					}
				}
			}
			return adds;
		}

		internal static List<string> AddToFileWithoutIncludes(string[] existingLines, string[] directiveLines, List<string> addLines, string? firstForwardDeclareLine, IReadOnlyCollection<string> forwardDeclarationsToAdd)
		{
			int anchor = Array.FindIndex(directiveLines, line => line.TrimStart().StartsWith("#pragma", StringComparison.Ordinal));
			if (anchor == -1)
			{
				int firstCode = Array.FindIndex(directiveLines, line =>
				{
					ReadOnlySpan<char> trimmed = line.AsSpan().Trim();
					return !trimmed.IsEmpty && !trimmed.StartsWith("//", StringComparison.Ordinal);
				});
				anchor = (firstCode == -1 ? existingLines.Length : firstCode) - 1;
				while (anchor >= 0 && String.IsNullOrWhiteSpace(existingLines[anchor]))
				{
					--anchor;
				}
			}
			List<string> newLines = new(existingLines.Length + addLines.Count + forwardDeclarationsToAdd.Count + 3);
			newLines.AddRange(existingLines.Take(anchor + 1));
			int lastAdded = anchor;
			if (addLines.Count > 0)
			{
				if (anchor >= 0)
				{
					newLines.Add("");
				}
				newLines.AddRange(addLines);
				lastAdded = newLines.Count - 1;
				if (anchor + 1 < existingLines.Length && !String.IsNullOrWhiteSpace(existingLines[anchor + 1]))
				{
					newLines.Add("");
				}
			}
			newLines.AddRange(existingLines.Skip(anchor + 1));
			if (forwardDeclarationsToAdd.Count > 0)
			{
				InsertForwardDeclarations(newLines, lastAdded, firstForwardDeclareLine != null ? newLines.IndexOf(firstForwardDeclareLine) : -1, forwardDeclarationsToAdd);
			}
			return newLines;
		}

		// Turns each forward declaration the header would have to write into a need of the forwarding header that declares it
		internal static void ReplaceForwardDeclarationsWithForwardingHeaders(IWYUInfo info, IReadOnlyDictionary<string, IWYUIncludeEntry?> forwardingHeaders)
		{
			info.ForwardDeclarations.RemoveAll(entry =>
			{
				if (entry.Present)
				{
					return false;
				}
				// WhyInclude keeps the declaration as spelled, eg. "class\tUObject;"
				int lastSpace = entry.Printable.LastIndexOfAny([' ', '\t']);
				if (lastSpace == -1)
				{
					return false;
				}
				string typeName = entry.Printable.Substring(lastSpace + 1, entry.Printable.Length - lastSpace - 2);
				if (!forwardingHeaders.TryGetValue(typeName, out IWYUIncludeEntry? includeEntry) || includeEntry == null)
				{
					return false;
				}
				info.Includes.Add(includeEntry);
				return true;
			});
		}

		// Inserts the forward declarations into the file's run of forward declarations
		internal static void InsertForwardDeclarations(List<string> newLines, int lastSeenIncludeBeforeCode, int firstForwardDeclareLineIndex, IEnumerable<string> forwardDeclarationsToAdd)
		{
			int[] blocks = GetConditionalBlocks(newLines);
			foreach ((int open, int close) in GetWrapperIncludeRegions(newLines, blocks).Concat(GetWrapperMacroRegions(newLines, blocks)).OrderBy(region => region.Open))
			{
				if (open <= lastSeenIncludeBeforeCode && lastSeenIncludeBeforeCode < close && newLines.Skip(lastSeenIncludeBeforeCode + 1).Take(close - lastSeenIncludeBeforeCode - 1).All(IsDirectiveOrMacroLine))
				{
					lastSeenIncludeBeforeCode = close;
				}
			}
			// The anchor can be an #endif below the last include, so the run is looked for from that include
			int runAnchor = lastSeenIncludeBeforeCode;
			for (int index = Math.Min(lastSeenIncludeBeforeCode, newLines.Count - 1); index >= 0; --index)
			{
				ReadOnlySpan<char> directive = newLines[index].AsSpan().TrimStart();
				if (directive.Length != 0 && directive[0] == '#' && directive.Slice(1).TrimStart().StartsWith("include", StringComparison.Ordinal))
				{
					runAnchor = index;
					break;
				}
			}
			List<string> ordered = OrderForwardDeclarationsByUse(forwardDeclarationsToAdd.Order(Comparer<string>.Create(CompareForwardDeclarationLines)));
			List<string> unplaced = [];
			foreach (string add in ordered)
			{
				int insertAt;
				if (SplitNamespacedForwardDeclaration(add) is (string path, string inner) && GetForwardDeclarationRun(newLines, blocks, runAnchor, -1, inner, path) is (int namespaceRunStart, int namespaceRunEnd))
				{
					insertAt = InsertIntoForwardDeclarationRun(newLines, namespaceRunStart, namespaceRunEnd, inner, add, line => $"namespace {path} {{ {line} }}");
				}
				else if (GetForwardDeclarationRun(newLines, blocks, runAnchor, firstForwardDeclareLineIndex, add) is (int runStart, int runEnd))
				{
					insertAt = InsertIntoForwardDeclarationRun(newLines, runStart, runEnd, add, add, line => line);
				}
				else
				{
					unplaced.Add(add);
					continue;
				}
				if (firstForwardDeclareLineIndex >= insertAt)
				{
					++firstForwardDeclareLineIndex;
				}
				if (lastSeenIncludeBeforeCode >= insertAt)
				{
					++lastSeenIncludeBeforeCode;
				}
				blocks = GetConditionalBlocks(newLines);
			}
			if (unplaced.Count == 0)
			{
				return;
			}
			// A blank line already standing above or below the block is its blank line there, so the block never makes two blank lines adjacent
			int insertPos = lastSeenIncludeBeforeCode + 1;
			if (insertPos >= newLines.Count || !String.IsNullOrWhiteSpace(newLines[insertPos]))
			{
				newLines.Insert(insertPos, "");
			}
			newLines.InsertRange(insertPos + 1, unplaced);
			int belowBlock = insertPos + 1 + unplaced.Count;
			if (belowBlock >= newLines.Count || !String.IsNullOrWhiteSpace(newLines[belowBlock]))
			{
				newLines.Insert(belowBlock, "");
			}
		}

		// Leaves one blank line of each run of blank lines the rewrite made
		internal static void RemoveCreatedBlankLinePairs(IReadOnlyList<string> existingLines, List<string> newLines)
		{
			static IEnumerable<(int Start, int End, string Above, string Below)> BlankRuns(IReadOnlyList<string> lines)
			{
				for (int start = 0; start < lines.Count; ++start)
				{
					if (!String.IsNullOrWhiteSpace(lines[start]))
					{
						continue;
					}
					int end = start;
					while (end + 1 < lines.Count && String.IsNullOrWhiteSpace(lines[end + 1]))
					{
						++end;
					}
					if (end > start)
					{
						yield return (start, end, start == 0 ? "\0start" : lines[start - 1].Trim(), end + 1 == lines.Count ? "\0end" : lines[end + 1].Trim());
					}
					start = end;
				}
			}
			HashSet<(string Above, string Below)> oldRuns = [];
			foreach ((_, _, string above, string below) in BlankRuns(existingLines))
			{
				oldRuns.Add((above, below));
			}
			foreach ((int start, int end, string above, string below) in BlankRuns(newLines).Reverse().ToList())
			{
				if (!oldRuns.Contains((above, below)))
				{
					newLines.RemoveRange(start + 1, end - start);
				}
			}
		}

		// Appends an empty deprecated include scope, "#if tag" and "#endif", to the end of the file, a blank line above it unless the file already ends in one
		internal static int AppendDeprecatedIncludeScope(List<string> newLines, string match)
		{
			if (newLines.Count != 0 && !String.IsNullOrWhiteSpace(newLines[^1]))
			{
				newLines.Add("");
			}
			newLines.Add(match);
			int indexOfDeprecateScope = newLines.Count;
			newLines.Add("#endif");
			return indexOfDeprecateScope;
		}

		// Writes the removed include lines into the deprecated include scope, the file's last one or one appended at its end, in the order the file had them
		internal static void MoveIntoDeprecatedIncludeScope(List<string> newLines, List<string> linesRemoved, string match)
		{
			if (linesRemoved.Count == 0)
			{
				return;
			}
			int indexOfDeprecateScope = -1;
			for (int i = newLines.Count - 1; i > 0; --i)
			{
				if (newLines[i] == match)
				{
					indexOfDeprecateScope = i + 1;
					break;
				}
			}
			if (indexOfDeprecateScope == -1)
			{
				indexOfDeprecateScope = AppendDeprecatedIncludeScope(newLines, match);
			}
			else
			{
				for (int endIndex = indexOfDeprecateScope; endIndex < newLines.Count && newLines[endIndex] != "#endif"; ++endIndex)
				{
					linesRemoved.Remove(newLines[endIndex]);
				}
			}
			newLines.InsertRange(indexOfDeprecateScope, linesRemoved);
		}

		// True when blank old line oldLineIndex would be written right below a blank line though the line above it in the file is not blank
		internal static bool IsBlankLineDoubledByRemoval(IReadOnlyList<string> existingLines, int oldLineIndex, IReadOnlyList<string> newLines) =>
			String.IsNullOrWhiteSpace(existingLines[oldLineIndex]) && oldLineIndex > 0 && !String.IsNullOrWhiteSpace(existingLines[oldLineIndex - 1])
				&& newLines.Count != 0 && String.IsNullOrWhiteSpace(newLines[^1]);

		// Inserts line into the run of lines start..end with the run's indent: below the last entry declaring a name add names, in front of the first entry after that whose first line sorts after line, else at the run's end
		static int InsertIntoForwardDeclarationRun(List<string> lines, int start, int end, string line, string add, Func<string, string> wrap)
		{
			string indent = lines[start].Substring(0, lines[start].Length - lines[start].TrimStart().Length);
			List<string[]> named = ParseForwardDeclaration(add).Named;
			List<(int Start, string First, string Whole)> entries = GetForwardDeclarationEntries(lines, start, end);
			int floor = 0;
			for (int entry = 0; entry < entries.Count; ++entry)
			{
				if (ParseForwardDeclaration(wrap(entries[entry].Whole)).Declared is string[] declared && named.Exists(name => IsQualifiedNameSuffix(name, declared)))
				{
					floor = entry + 1;
				}
			}
			int insertAt = end + 1;
			bool placed = false;
			for (int entry = floor; entry < entries.Count; ++entry)
			{
				if (CompareForwardDeclarationLines(entries[entry].First, line) > 0)
				{
					insertAt = entries[entry].Start;
					placed = true;
					break;
				}
			}
			if (!placed)
			{
				// The namespace declarations and blocks of forward declarations right below the run are its entries too: a line sorting after one goes below it
				foreach ((_, int siblingEnd, string first) in GetEntriesBelowForwardDeclarationRun(lines, end))
				{
					if (CompareForwardDeclarationLines(first, line) > 0)
					{
						break;
					}
					insertAt = siblingEnd + 1;
				}
			}
			lines.Insert(insertAt, indent + line);
			return insertAt;
		}

		// The one-line namespace declarations of forward declarations only right below line end, at its brace depth
		internal static List<(int Start, int End, string First)> GetEntriesBelowForwardDeclarationRun(IReadOnlyList<string> lines, int end)
		{
			List<(int Start, int End, string First)> namespaces = [];
			int index = end + 1;
			while (index < lines.Count)
			{
				string trimmed = lines[index].Trim();
				if (IsOneLineForwardDeclarationNamespace(trimmed) || IsForwardDeclarationRunLine(trimmed))
				{
					namespaces.Add((index, index, trimmed));
					++index;
					continue;
				}
				if (trimmed.StartsWith("template", StringComparison.Ordinal) && trimmed.EndsWith('>') && index + 1 < lines.Count
					&& IsForwardDeclarationRunLine(String.Concat(trimmed, " ", lines[index + 1].Trim())))
				{
					namespaces.Add((index, index + 1, trimmed));
					index += 2;
					continue;
				}
				if (GetNamespaceBlockOpening(trimmed, out bool braced) is null)
				{
					break;
				}
				int close = -1;
				int depth = braced ? 1 : 0;
				for (int inner = index + 1; inner < lines.Count; ++inner)
				{
					string innerLine = lines[inner].Trim();
					if (depth == 0)
					{
						// The line below an unbraced opening holds its brace
						if (!IsLoneBrace(innerLine, '{'))
						{
							break;
						}
						depth = 1;
					}
					else if (IsLoneBrace(innerLine, '}'))
					{
						if (--depth == 0)
						{
							close = inner;
							break;
						}
					}
					else if (GetNamespaceBlockOpening(innerLine, out bool innerBraced) is not null)
					{
						depth += innerBraced ? 1 : 0;
					}
					else if (IsLoneBrace(innerLine, '{'))
					{
						++depth;
					}
					else if (innerLine.Length != 0 && !innerLine.StartsWith("//", StringComparison.Ordinal) && !IsForwardDeclarationRunLine(innerLine)
						&& !IsOneLineForwardDeclarationNamespace(innerLine) && !(innerLine.StartsWith("template", StringComparison.Ordinal) && innerLine.EndsWith('>')))
					{
						break;
					}
				}
				if (close == -1)
				{
					break;
				}
				namespaces.Add((index, close, trimmed));
				index = close + 1;
			}
			return namespaces;
		}

		// True for a trimmed line that is named one-line namespaces holding nothing or only forward declarations, "namespace UE::Net { class FX
		internal static bool IsOneLineForwardDeclarationNamespace(string trimmed)
		{
			ReadOnlySpan<char> line = trimmed.AsSpan();
			int comment = line.IndexOf("//", StringComparison.Ordinal);
			if (comment != -1)
			{
				line = line.Slice(0, comment).TrimEnd();
			}
			if (!line.StartsWith("namespace", StringComparison.Ordinal) || line.Length <= "namespace".Length || !Char.IsWhiteSpace(line["namespace".Length]))
			{
				return false;
			}
			while (line.StartsWith("namespace", StringComparison.Ordinal) && line.Length > "namespace".Length && Char.IsWhiteSpace(line["namespace".Length]))
			{
				int open = line.IndexOf('{');
				if (open == -1 || line[^1] != '}' || GetNamespacePath(line.Slice("namespace".Length, open - "namespace".Length)) is null)
				{
					return false;
				}
				line = line.Slice(open + 1, line.Length - open - 2).Trim();
			}
			foreach (string declaration in line.ToString().Split(';', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries))
			{
				if (!IsForwardDeclarationRunLine(declaration + ";"))
				{
					return false;
				}
			}
			return true;
		}

		internal static List<(int Start, string First, string Whole)> GetForwardDeclarationEntries(IReadOnlyList<string> lines, int start, int end)
		{
			List<(int Start, string First, string Whole)> entries = [];
			for (int index = start; index <= end; ++index)
			{
				string first = lines[index].Trim();
				if (index < end && !IsForwardDeclarationOrNamespaceLine(first))
				{
					entries.Add((index, first, String.Concat(first, " ", lines[index + 1].Trim())));
					++index;
					continue;
				}
				entries.Add((index, first, first));
			}
			return entries;
		}

		// The namespace path and the declaration inside the one-line namespaces of a forward declaration line, UE::Net and "class FX;" for "namespace UE { namespace Net { class FX
		internal static (string Path, string Inner)? SplitNamespacedForwardDeclaration(string line)
		{
			List<string> path = [];
			ReadOnlySpan<char> rest = line.AsSpan().Trim();
			while (rest.StartsWith("namespace", StringComparison.Ordinal) && rest.Length > "namespace".Length && Char.IsWhiteSpace(rest["namespace".Length]))
			{
				int open = rest.IndexOf('{');
				if (open == -1 || rest[^1] != '}' || GetNamespacePath(rest.Slice("namespace".Length, open - "namespace".Length)) is not string[] names)
				{
					return null;
				}
				path.AddRange(names);
				rest = rest.Slice(open + 1, rest.Length - open - 2).Trim();
			}
			return path.Count != 0 && !rest.IsEmpty ? (String.Join("::", path), rest.ToString()) : null;
		}

		// The names of a namespace path as written after "namespace", "UE::Net" UE and Net; null for no name or anything but one
		static string[]? GetNamespacePath(ReadOnlySpan<char> text)
		{
			string[] names = text.Trim().ToString().Split("::", StringSplitOptions.TrimEntries);
			foreach (string name in names)
			{
				if (name.Length == 0 || Char.IsAsciiDigit(name[0]) || !name.All(c => Char.IsAsciiLetterOrDigit(c) || c == '_'))
				{
					return null;
				}
			}
			return names;
		}

		// The path a trimmed line opening a namespace block names, "namespace UE::Net" or "namespace UE::Net {" with an optional line comment, and whether the line holds the brace
		static string[]? GetNamespaceBlockOpening(string trimmed, out bool braced)
		{
			braced = false;
			ReadOnlySpan<char> line = trimmed.AsSpan();
			int comment = line.IndexOf("//", StringComparison.Ordinal);
			if (comment != -1)
			{
				line = line.Slice(0, comment).TrimEnd();
			}
			if (!line.StartsWith("namespace", StringComparison.Ordinal) || line.Length <= "namespace".Length || !Char.IsWhiteSpace(line["namespace".Length]))
			{
				return null;
			}
			line = line.Slice("namespace".Length);
			if (line[^1] == '{')
			{
				braced = true;
				line = line.Slice(0, line.Length - 1);
			}
			return GetNamespacePath(line);
		}

		// True for a trimmed line that is only the brace, "{" or "}" (or "};"), with an optional line comment
		static bool IsLoneBrace(string trimmed, char brace)
		{
			if (trimmed.Length == 0 || trimmed[0] != brace)
			{
				return false;
			}
			ReadOnlySpan<char> rest = trimmed.AsSpan(1).TrimStart();
			if (brace == '}' && rest.StartsWith(";"))
			{
				rest = rest.Slice(1).TrimStart();
			}
			return rest.IsEmpty || rest.StartsWith("//", StringComparison.Ordinal);
		}

		// The order of forward declaration lines: alphabetical on the whole trimmed line, keyword included, so class < enum < namespace < struct < template
		internal static int CompareForwardDeclarationLines(string? first, string? second)
		{
			int result = String.Compare(first?.Trim(), second?.Trim(), StringComparison.OrdinalIgnoreCase);
			return result != 0 ? result : String.CompareOrdinal(first?.Trim(), second?.Trim());
		}

		// First and last index of the run of forward declarations line joins: the largest run in the namespace blocks of namespacePath ("" for file scope) after anchor and above the first code line, in that code's conditional block or one holding it, or at file scope the run holding knownLine when that is larger
		internal static (int Start, int End)? GetForwardDeclarationRun(IReadOnlyList<string> lines, int[] blocks, int anchor, int knownLine, string line, string namespacePath = "")
		{
			List<(int Start, int End, string Path)> runs = GetForwardDeclarationRuns(lines, blocks, anchor, out int codeBlock);
			GetConditionalBlocks(lines, out List<int> parents);
			(int Start, int End)? best = null;
			bool bestSortsAfter = false;
			foreach ((int start, int end, string path) in runs)
			{
				if (path != namespacePath || (codeBlock != -1 && !IsSameOrNestedBlock(codeBlock, blocks[start], parents)))
				{
					continue;
				}
				bool sortsAfter = GetForwardDeclarationEntries(lines, start, end).Exists(entry => CompareForwardDeclarationLines(entry.First, line) > 0);
				if (best == null || end - start > best.Value.End - best.Value.Start || (end - start == best.Value.End - best.Value.Start && !bestSortsAfter))
				{
					best = (start, end);
					bestSortsAfter = sortsAfter;
				}
			}
			if (namespacePath.Length == 0 && knownLine >= 0 && knownLine < lines.Count && IsForwardDeclarationOrNamespaceLine(lines[knownLine].Trim()) && !runs.Exists(run => run.Start <= knownLine && knownLine <= run.End))
			{
				int start = knownLine;
				int end = knownLine;
				while (start > 0 && blocks[start - 1] == blocks[knownLine] && IsForwardDeclarationOrNamespaceLine(lines[start - 1].Trim()))
				{
					--start;
				}
				while (end + 1 < lines.Count && blocks[end + 1] == blocks[knownLine] && IsForwardDeclarationOrNamespaceLine(lines[end + 1].Trim()))
				{
					++end;
				}
				if (best == null || end - start > best.Value.End - best.Value.Start)
				{
					best = (start, end);
				}
			}
			return best;
		}

		// The runs of consecutive forward declaration entries after anchor and above the first code line, each with the path of the namespace blocks it sits in ("" at file scope), and the conditional block of that code line, -1 when none follows
		internal static List<(int Start, int End, string Path)> GetForwardDeclarationRuns(IReadOnlyList<string> lines, int[] blocks, int anchor, out int codeBlock)
		{
			List<(int Start, int End, string Path)> runs = [];
			List<string> path = [];
			List<int> opened = [];
			string[]? pendingNamespace = null;
			int runStart = -1;
			string runPath = "";
			codeBlock = -1;
			bool inBlockComment = false;
			bool inDirective = false;
			int index = Math.Max(anchor + 1, 0);
			for (; index < lines.Count; ++index)
			{
				string trimmed = lines[index].Trim();
				int entryLines = 0;
				if (inDirective)
				{
					inDirective = trimmed.EndsWith('\\');
				}
				else if (inBlockComment)
				{
					inBlockComment = !trimmed.Contains("*/", StringComparison.Ordinal);
				}
				else if (trimmed.StartsWith("/*", StringComparison.Ordinal))
				{
					inBlockComment = trimmed.IndexOf("*/", 2, StringComparison.Ordinal) == -1;
				}
				else if (trimmed.StartsWith('#'))
				{
					inDirective = trimmed.EndsWith('\\');
				}
				else if (trimmed.Length != 0 && !trimmed.StartsWith("//", StringComparison.Ordinal))
				{
					if (pendingNamespace != null)
					{
						if (!IsLoneBrace(trimmed, '{'))
						{
							codeBlock = blocks[index];
							break;
						}
						path.AddRange(pendingNamespace);
						opened.Add(pendingNamespace.Length);
						pendingNamespace = null;
					}
					else if (IsForwardDeclarationOrNamespaceLine(trimmed))
					{
						entryLines = 1;
					}
					else if (trimmed.StartsWith("template", StringComparison.Ordinal) && trimmed.EndsWith('>') && index + 1 < lines.Count
						&& IsForwardDeclarationRunLine(String.Concat(trimmed, " ", lines[index + 1].Trim())))
					{
						entryLines = 2;
					}
					else if (GetNamespaceBlockOpening(trimmed, out bool braced) is string[] names)
					{
						if (braced)
						{
							path.AddRange(names);
							opened.Add(names.Length);
						}
						else
						{
							pendingNamespace = names;
						}
					}
					else if (opened.Count != 0 && IsLoneBrace(trimmed, '}'))
					{
						path.RemoveRange(path.Count - opened[^1], opened[^1]);
						opened.RemoveAt(opened.Count - 1);
					}
					else
					{
						codeBlock = blocks[index];
						break;
					}
				}
				if (entryLines != 0)
				{
					if (runStart == -1)
					{
						runStart = index;
						runPath = String.Join("::", path);
					}
					index += entryLines - 1;
				}
				else if (runStart != -1)
				{
					runs.Add((runStart, index - 1, runPath));
					runStart = -1;
				}
			}
			if (runStart != -1)
			{
				runs.Add((runStart, Math.Min(index, lines.Count) - 1, runPath));
			}
			return runs;
		}

		// True for a trimmed lone forward declaration line (IsLoneForwardDeclaration), an opaque enum declaration of any underlying type, "enum class EName
		internal static bool IsForwardDeclarationRunLine(ReadOnlySpan<char> line)
		{
			if (IsLoneForwardDeclaration(line))
			{
				return true;
			}
			int comment = line.IndexOf("//", StringComparison.Ordinal);
			if (comment != -1)
			{
				line = line.Slice(0, comment).TrimEnd();
			}
			while (line.StartsWith("namespace ", StringComparison.Ordinal))
			{
				int open = line.IndexOf('{');
				if (open == -1 || line[^1] != '}')
				{
					return false;
				}
				line = line.Slice(open + 1, line.Length - open - 2).Trim();
			}
			if (line.StartsWith("enum ", StringComparison.Ordinal))
			{
				int colon = line.IndexOf(':');
				if (colon == -1 || line[^1] != ';' || !IsLoneForwardDeclaration(String.Concat(line.Slice(0, colon).TrimEnd(), " : int;")))
				{
					return false;
				}
				ReadOnlySpan<char> type = line.Slice(colon + 1, line.Length - colon - 2).Trim();
				foreach (char c in type)
				{
					if (!Char.IsAsciiLetterOrDigit(c) && c is not ('_' or ':' or ' '))
					{
						return false;
					}
				}
				return !type.IsEmpty;
			}
			if (!line.StartsWith("template", StringComparison.Ordinal))
			{
				return false;
			}
			line = line.Slice("template".Length).TrimStart();
			if (line.IsEmpty || line[0] != '<')
			{
				return false;
			}
			int depth = 0;
			for (int index = 0; index < line.Length; ++index)
			{
				char c = line[index];
				if (c is '{' or '}' or ';' or '(' or ')')
				{
					return false;
				}
				if (c == '<')
				{
					++depth;
				}
				else if (c == '>' && --depth == 0)
				{
					ReadOnlySpan<char> declaration = line.Slice(index + 1).Trim();
					return (declaration.StartsWith("class ", StringComparison.Ordinal) || declaration.StartsWith("struct ", StringComparison.Ordinal)) && IsLoneForwardDeclaration(declaration);
				}
			}
			return false;
		}

		static bool IsForwardDeclarationOrNamespaceLine(string trimmed) => IsForwardDeclarationRunLine(trimmed) || IsOneLineForwardDeclarationNamespace(trimmed);

		// True for a blank, line comment or directive line, or a lone macro invocation such as PRAGMA_ENABLE_DEPRECATION_WARNINGS or UE_POP_MACRO("check")
		static bool IsDirectiveOrMacroLine(string line)
		{
			ReadOnlySpan<char> span = line.AsSpan().Trim();
			if (span.IsEmpty || span[0] == '#' || span.StartsWith("//", StringComparison.Ordinal))
			{
				return true;
			}
			int paren = span.IndexOf('(');
			ReadOnlySpan<char> name = paren == -1 ? span : span.Slice(0, paren).TrimEnd();
			if (name.IsEmpty || Char.IsDigit(name[0]) || span.Contains(';') || (paren != -1 && span[^1] != ')'))
			{
				return false;
			}
			foreach (char c in name)
			{
				if (!Char.IsAsciiLetterOrDigit(c) && c != '_')
				{
					return false;
				}
			}
			return true;
		}

		// The forward declarations in their given order, except that one naming a type another of them declares comes after that one
		internal static List<string> OrderForwardDeclarationsByUse(IEnumerable<string> forwardDeclarations)
		{
			List<string> declarations = [.. forwardDeclarations];
			List<(string[]? Declared, List<string[]> Named)> parsed = declarations.ConvertAll(declaration => ParseForwardDeclaration(declaration));
			List<int>[] uses = new List<int>[declarations.Count];
			bool anyUse = false;
			for (int index = 0; index < declarations.Count; ++index)
			{
				uses[index] = [];
				foreach (string[] named in parsed[index].Named)
				{
					for (int other = 0; other < declarations.Count; ++other)
					{
						string[]? declared = parsed[other].Declared;
						if (other != index && declared != null && IsQualifiedNameSuffix(named, declared) && !uses[index].Contains(other))
						{
							uses[index].Add(other);
							anyUse = true;
						}
					}
				}
			}
			if (!anyUse)
			{
				return declarations;
			}
			List<string> ordered = new(declarations.Count);
			bool[] written = new bool[declarations.Count];
			while (ordered.Count < declarations.Count)
			{
				int next = -1;
				for (int index = 0; index < declarations.Count && next == -1; ++index)
				{
					if (!written[index] && uses[index].TrueForAll(used => written[used]))
					{
						next = index;
					}
				}
				if (next == -1)
				{
					// Declarations naming each other: the first one left keeps its place
					next = Array.IndexOf(written, false);
				}
				written[next] = true;
				ordered.Add(declarations[next]);
			}
			return ordered;
		}

		// True if the components of name are the last components of declared, eg "tdm::rot_seq" or "rot_seq" of "tdm::rot_seq"
		static bool IsQualifiedNameSuffix(string[] name, string[] declared)
		{
			if (name.Length == 0 || name.Length > declared.Length)
			{
				return false;
			}
			for (int index = 1; index <= name.Length; ++index)
			{
				if (!String.Equals(name[^index], declared[^index], StringComparison.Ordinal))
				{
					return false;
				}
			}
			return true;
		}

		// The qualified name a forward declaration line declares, as components with its enclosing namespaces, and the other names its text uses (template parameter types, defaults, an enum's underlying type)
		internal static (string[]? Declared, List<string[]> Named) ParseForwardDeclaration(string line)
		{
			List<string[]> named = [];
			List<string> namespaces = [];
			int position = 0;
			while (true)
			{
				int start = position;
				while (start < line.Length && Char.IsWhiteSpace(line[start]))
				{
					++start;
				}
				if (!line.AsSpan(start).StartsWith("namespace", StringComparison.Ordinal) || ReadQualifiedName(line, start) != start + "namespace".Length)
				{
					break;
				}
				int nameStart = start + "namespace".Length;
				while (nameStart < line.Length && Char.IsWhiteSpace(line[nameStart]))
				{
					++nameStart;
				}
				int nameEnd = ReadQualifiedName(line, nameStart);
				int brace = nameEnd;
				while (brace < line.Length && Char.IsWhiteSpace(line[brace]))
				{
					++brace;
				}
				if (brace >= line.Length || line[brace] != '{')
				{
					return (null, named);
				}
				if (nameEnd > nameStart)
				{
					namespaces.AddRange(line.Substring(nameStart, nameEnd - nameStart).Split("::"));
				}
				position = brace + 1;
			}
			int semicolon = line.LastIndexOf(';');
			if (semicolon < position)
			{
				return (null, named);
			}
			string body = line.Substring(position, semicolon - position);
			// The declared name is the last name outside template brackets before an enum's underlying type
			List<(int Start, int End, int AngleDepth)> tokens = [];
			int angleDepth = 0;
			int nameRegionEnd = body.Length;
			for (int index = 0; index < body.Length;)
			{
				char c = body[index];
				if (Char.IsLetter(c) || c == '_')
				{
					int end = ReadQualifiedName(body, index);
					tokens.Add((index, end, angleDepth));
					index = end;
					continue;
				}
				if (Char.IsDigit(c))
				{
					while (index < body.Length && (Char.IsLetterOrDigit(body[index]) || body[index] == '_'))
					{
						++index;
					}
					continue;
				}
				if (c == '<')
				{
					++angleDepth;
				}
				else if (c == '>')
				{
					angleDepth = Math.Max(0, angleDepth - 1);
				}
				else if (c == ':' && index + 1 < body.Length && body[index + 1] == ':')
				{
					index += 2;
					continue;
				}
				else if ((c == ':' || c == '{' || c == '=') && angleDepth == 0 && nameRegionEnd == body.Length)
				{
					nameRegionEnd = index;
				}
				++index;
			}
			int declaredToken = -1;
			for (int token = 0; token < tokens.Count; ++token)
			{
				if (tokens[token].AngleDepth == 0 && tokens[token].End <= nameRegionEnd)
				{
					declaredToken = token;
				}
			}
			if (declaredToken == -1)
			{
				return (null, named);
			}
			// A template parameter's name is the last name of its parameter, right before ',', '>' or '=', and names no type outside the line
			HashSet<int> parameterTokens = [];
			HashSet<string> parameterNames = new(StringComparer.Ordinal);
			for (int token = 0; token < tokens.Count; ++token)
			{
				if (tokens[token].AngleDepth != 1)
				{
					continue;
				}
				int after = tokens[token].End;
				while (after < body.Length && Char.IsWhiteSpace(body[after]))
				{
					++after;
				}
				int before = tokens[token].Start - 1;
				while (before >= 0 && Char.IsWhiteSpace(body[before]))
				{
					--before;
				}
				if (after < body.Length && body[after] is ',' or '>' or '=' && before >= 0 && body[before] is not ('<' or ',' or '='))
				{
					parameterTokens.Add(token);
					parameterNames.Add(body.Substring(tokens[token].Start, tokens[token].End - tokens[token].Start));
				}
			}
			for (int token = 0; token < tokens.Count; ++token)
			{
				string name = body.Substring(tokens[token].Start, tokens[token].End - tokens[token].Start);
				if (token != declaredToken && !parameterTokens.Contains(token) && !parameterNames.Contains(name))
				{
					named.Add(name.Split("::"));
				}
			}
			namespaces.AddRange(body.Substring(tokens[declaredToken].Start, tokens[declaredToken].End - tokens[declaredToken].Start).Split("::"));
			return (namespaces.ToArray(), named);
		}

		// The end of the identifier, or the identifiers joined by "::", starting at index; index when none starts there
		static int ReadQualifiedName(string text, int index)
		{
			int end = index;
			while (end < text.Length && (Char.IsLetter(text[end]) || text[end] == '_'))
			{
				while (end < text.Length && (Char.IsLetterOrDigit(text[end]) || text[end] == '_'))
				{
					++end;
				}
				if (end + 2 < text.Length && text[end] == ':' && text[end + 1] == ':' && (Char.IsLetter(text[end + 2]) || text[end + 2] == '_'))
				{
					end += 2;
				}
				else
				{
					break;
				}
			}
			return end;
		}

		// True if the seen closure of a kept include reaches the include target or supplies the forward declaration target
		internal static bool IsSuppliedByKeptInclude(IWYUInfo info, string target, bool forwardDeclaration, IReadOnlySet<string>? unplaced = null,
			Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf = null, IReadOnlySet<string>? keptIncludePaths = null, Func<IWYUIncludeEntry, string, bool>? forwardAfterEdits = null)
		{
			// Only needs the file writes (keptIncludePaths, when given) supply, in planning as at the write: an excused need is supplied by its excuser, not written
			bool postEdit = postEditClosureOf != null && (!forwardDeclaration || forwardAfterEdits != null);
			foreach (IWYUIncludeEntry include in info.Includes)
			{
				if (unplaced != null && unplaced.Contains(include.Full) || keptIncludePaths != null && !keptIncludePaths.Contains(include.Full))
				{
					continue;
				}
				if (!postEdit ? SeenClosureOf(include, forwardDeclaration)?.Contains(target) == true
					: forwardDeclaration ? forwardAfterEdits!(include, target) : postEditClosureOf!(include)?.Contains(target) == true)
				{
					return true;
				}
			}
			return false;
		}

		// The seen includes a file keeps beyond its needs that supply a forward declaration's entity like a kept need
		internal static ICollection<string> GetKeptSeenForForwards(IWYUInfo info, Dictionary<string, string> cleanedupIncludePaths) =>
			info.KeptForDependents is not { Count: > 0 } keptForDependents ? cleanedupIncludePaths.Values : [.. cleanedupIncludePaths.Values, .. keptForDependents];

		// The files each forward declaration is spelled in once this pass is written: where it is present, and where a rewritten file's plan adds it
		internal static Dictionary<string, List<string>> GetWrittenForwardDeclarers(IEnumerable<IWYUInfo> infos, IReadOnlyDictionary<IWYUInfo, PlannedIncludeEdits> plans)
		{
			Dictionary<string, List<string>> declarers = new(StringComparer.Ordinal);
			void Add(string printable, string file)
			{
				if (!declarers.TryGetValue(printable, out List<string>? files))
				{
					declarers.Add(printable, files = []);
				}
				if (files.Count == 0 || files[^1] != file)
				{
					files.Add(file);
				}
			}
			foreach (IWYUInfo info in infos)
			{
				foreach (IWYUForwardEntry forwardDeclaration in info.ForwardDeclarations)
				{
					if (forwardDeclaration.Present)
					{
						Add(forwardDeclaration.Printable, info.File);
					}
				}
				if (info.RewrittenThisPass && plans.TryGetValue(info, out PlannedIncludeEdits? plan))
				{
					foreach (string printable in plan.ForwardsAdded)
					{
						Add(printable, info.File);
					}
				}
			}
			return declarers;
		}

		private static readonly ConditionalWeakTable<List<string>, HashSet<string>> s_declarerFileSets = [];

		// True if the include, or a file it still reaches once this pass is written, spells the forward declaration then
		internal static bool SuppliesForwardAfterEdits(IWYUIncludeEntry include, string printable, IReadOnlyDictionary<string, List<string>> declarers, Func<IWYUIncludeEntry, HashSet<string>?> postEditClosureOf)
		{
			if (!declarers.TryGetValue(printable, out List<string>? files))
			{
				return false;
			}
			if (files.Count > 16)
			{
				// A widely declared forward checks the smaller side of the two sets
				HashSet<string> fileSet = s_declarerFileSets.GetValue(files, list => new HashSet<string>(list, StringComparer.Ordinal));
				if (fileSet.Contains(include.Full))
				{
					return true;
				}
				HashSet<string> reached = postEditClosureOf(include) ?? [];
				if (reached.Count < fileSet.Count && (ReferenceEquals(reached.Comparer, EqualityComparer<string>.Default) || ReferenceEquals(reached.Comparer, StringComparer.Ordinal)))
				{
					return reached.Any(file => fileSet.Contains(file));
				}
				return files.Any(file => reached.Contains(file));
			}
			HashSet<string>? closure = null;
			return files.Any(file => file == include.Full || (closure ??= postEditClosureOf(include) ?? []).Contains(file));
		}

		// A spelled include whose required line is already served by a kept spelling above that line stays where it is
		internal static bool IsDeliveredByKeptSpelling(IEnumerable<IWYUIncludeEntry> seenInFile, string full, int requiredBeforeLine, Func<int, bool> isRemovedLineIndex,
			Func<IWYUIncludeEntry, HashSet<string>?>? closureOf = null)
		{
			foreach (IWYUIncludeEntry seen in seenInFile)
			{
				if (seen.Line <= 0 || seen.Line >= requiredBeforeLine || isRemovedLineIndex(seen.Line - 1))
				{
					continue;
				}
				if (seen.Full == full || (closureOf != null ? closureOf(seen) : SeenClosureOf(seen, false))?.Contains(full) == true)
				{
					return true;
				}
			}
			return false;
		}

		// Every edit planned for a file only moves a spelled include, so its include set stays the same
		internal static bool IsMoveOnly(IEnumerable<string> removedIncludes, IEnumerable<string> addedIncludes, HashSet<string>? movedIncludes) =>
			movedIncludes != null && removedIncludes.All(movedIncludes.Contains) && addedIncludes.All(movedIncludes.Contains);

		// Writes every add that sorts before an existing include line ahead of it; existing lines keep their order, sorted or not
		internal static void SlotInBefore(SortedSet<string> linesToAdd, string oldLine, List<string> newLines, Func<string, bool>? isHeld = null)
		{
			for (;;)
			{
				string? lineToAdd = null;
				foreach (string candidate in linesToAdd)
				{
					if (String.Compare(candidate, oldLine, StringComparison.Ordinal) >= 0)
					{
						break;
					}
					if (isHeld == null || !isHeld(candidate))
					{
						lineToAdd = candidate;
						break;
					}
				}
				if (lineToAdd == null)
				{
					return;
				}
				newLines.Add(lineToAdd);
				linesToAdd.Remove(lineToAdd);
			}
		}

		// Include lines in the order an include group is sorted in: case-insensitive, then ordinal, so quoted includes come before system ones
		internal static Comparer<string> IncludeLineComparer { get; } = Comparer<string>.Create((a, b) =>
		{
			int result = String.Compare(a, b, StringComparison.OrdinalIgnoreCase);
			return result != 0 ? result : String.CompareOrdinal(a, b);
		});

		// The path of a quoted #include line, else null
		internal static string? GetQuotedIncludePath(string line) => GetIncludePath(line, false);

		// The path of a quoted #include line, or with angleToo of an angle bracket one, else null
		internal static string? GetIncludePath(string line, bool angleToo)
		{
			ReadOnlySpan<char> span = line.AsSpan().TrimStart();
			if (span.IsEmpty || span[0] != '#')
			{
				return null;
			}
			span = span.Slice(1).TrimStart();
			if (!span.StartsWith("include", StringComparison.Ordinal))
			{
				return null;
			}
			span = span.Slice("include".Length).TrimStart();
			char close = !span.IsEmpty && span[0] == '"' ? '"' : !span.IsEmpty && span[0] == '<' && angleToo ? '>' : '\0';
			if (close == '\0')
			{
				return null;
			}
			int end = span.Slice(1).IndexOf(close);
			return end < 0 ? null : span.Slice(1, end).ToString();
		}

		static bool IsGeneratedIncludePath(string path) => path.Contains(".generated.h", StringComparison.Ordinal) || path.Contains(".gen.h", StringComparison.Ordinal);

		// The wrapper include regions GetIncludeSlotAnchor reads, cached per lines instance and conditionalBlocks, since it is asked once per add
		static List<(int Open, int Close)> GetSlotWrapperIncludeRegions(IReadOnlyList<string> lines, int[] conditionalBlocks)
		{
			if (s_slotWrapperIncludeRegions.TryGetValue(lines, out SlotWrapperIncludeRegions? cached) && cached.ConditionalBlocks == conditionalBlocks)
			{
				return cached.Regions;
			}
			List<(int Open, int Close)> regions = GetWrapperIncludeRegions(lines, conditionalBlocks);
			s_slotWrapperIncludeRegions.AddOrUpdate(lines, new(conditionalBlocks, regions));
			return regions;
		}

		sealed record SlotWrapperIncludeRegions(int[] ConditionalBlocks, List<(int Open, int Close)> Regions);

		static readonly System.Runtime.CompilerServices.ConditionalWeakTable<IReadOnlyList<string>, SlotWrapperIncludeRegions> s_slotWrapperIncludeRegions = [];

		// The line index an add is written after to slot it into the group of quoted includes in block that ends at line end: its sorted place when the group is sorted, else the latest place leaving the fewest includes out of order
		internal static int GetIncludeSlotAnchor(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, string addLine, int end, int block, int lowest, Func<int, bool> isRemoved, out bool inGroup)
		{
			inGroup = false;
			List<(int Open, int Close)> regions = GetSlotWrapperIncludeRegions(lines, conditionalBlocks);
			for (int regionIndex = regions.Count - 1; regionIndex >= 0; --regionIndex)
			{
				(int open, int close) = regions[regionIndex];
				if (open <= end && end < close && open > lowest)
				{
					end = open - 1;
				}
			}
			bool IsInRegion(int anchorLine) => regions.Exists(region => region.Open <= anchorLine && anchorLine < region.Close);
			string? addPath = GetQuotedIncludePath(addLine);
			if (addPath == null)
			{
				return end;
			}
			List<(int Line, string Path)> group = [];
			for (int index = end; index > lowest && index >= 0; --index)
			{
				if (!IsSameOrNestedBlock(conditionalBlocks[index], block, parents))
				{
					break;
				}
				ReadOnlySpan<char> span = lines[index].AsSpan().TrimStart();
				if (span.IsEmpty || span.StartsWith("//", StringComparison.Ordinal))
				{
					continue;
				}
				if (span[0] != '#')
				{
					break;
				}
				span = span.Slice(1).TrimStart();
				if (span.StartsWith("include", StringComparison.Ordinal))
				{
					ReadOnlySpan<char> include = span.Slice("include".Length).TrimStart();
					if (include.IsEmpty || (include[0] != '"' && include[0] != '<'))
					{
						break;
					}
					if (include[0] == '<' || isRemoved(index))
					{
						continue;
					}
					string? path = GetQuotedIncludePath(lines[index]);
					if (path == null || IsGeneratedIncludePath(path))
					{
						break;
					}
					if (conditionalBlocks[index] == block)
					{
						group.Add((index, path));
					}
					continue;
				}
				bool opensBlock = span.StartsWith("if", StringComparison.Ordinal) || span.StartsWith("el", StringComparison.Ordinal);
				if (!span.StartsWith("endif", StringComparison.Ordinal) && (!opensBlock || conditionalBlocks[index] == block))
				{
					break;
				}
			}
			if (group.Count == 0)
			{
				return end;
			}
			inGroup = true;
			group.Reverse();
			int CompareToAdd(string path)
			{
				int result = String.Compare(path, addPath, StringComparison.OrdinalIgnoreCase);
				return result != 0 ? result : String.CompareOrdinal(path, addPath);
			}
			int SlotAnchor(int slot)
			{
				if (slot == group.Count)
				{
					return group[^1].Line;
				}
				int anchor = group[slot].Line - 1;
				while (anchor > lowest && lines[anchor].AsSpan().TrimStart().StartsWith("//", StringComparison.Ordinal))
				{
					--anchor;
				}
				return anchor;
			}
			int inversions = group.Count(entry => CompareToAdd(entry.Path) < 0);
			int best = -1;
			int bestInversions = Int32.MaxValue;
			for (int slot = 0; ; ++slot)
			{
				if (inversions <= bestInversions && (regions.Count == 0 || !IsInRegion(SlotAnchor(slot))))
				{
					best = slot;
					bestInversions = inversions;
				}
				if (slot == group.Count)
				{
					break;
				}
				inversions += Math.Sign(CompareToAdd(group[slot].Path));
			}
			if (best == -1)
			{
				inGroup = false;
				return end;
			}
			return SlotAnchor(best);
		}

		// Opening and closing words of include pairs that wrap other includes
		static readonly (string Open, string Close)[] s_wrapperIncludeWords = [("Start", "End"), ("Begin", "End"), ("Allow", "Hide"), ("Pre", "Post"), ("Push", "Pop"), ("Disable", "Enable")];

		static readonly string[] s_wrapperMacroOpenWords = [.. s_wrapperIncludeWords.Select(words => words.Open.ToUpperInvariant())];

		// True if closePath is openPath with one opening word of s_wrapperIncludeWords replaced by its closing word, both in upper case with upperCase
		internal static bool IsWrapperIncludePair(string openPath, string closePath, bool upperCase = false)
		{
			foreach ((string wordOpen, string wordClose) in s_wrapperIncludeWords)
			{
				string open = upperCase ? wordOpen.ToUpperInvariant() : wordOpen;
				string close = upperCase ? wordClose.ToUpperInvariant() : wordClose;
				if (closePath.Length != openPath.Length - open.Length + close.Length)
				{
					continue;
				}
				for (int index = openPath.IndexOf(open, StringComparison.Ordinal); index != -1; index = openPath.IndexOf(open, index + 1, StringComparison.Ordinal))
				{
					if (String.Equals(closePath, String.Concat(openPath.AsSpan(0, index), close, openPath.AsSpan(index + open.Length)), StringComparison.Ordinal))
					{
						return true;
					}
				}
			}
			return false;
		}

		// The wrapper include regions of a file, by line index, ordered by opening line
		internal static List<(int Open, int Close)> GetWrapperIncludeRegions(IReadOnlyList<string> lines, int[] conditionalBlocks)
		{
			List<(int Line, string Path)> includes = [];
			for (int index = 0; index < lines.Count && index < conditionalBlocks.Length; ++index)
			{
				string? path = GetIncludePath(lines[index], true);
				if (path != null)
				{
					includes.Add((index, path));
				}
			}
			List<(int Open, int Close)> regions = [];
			for (int open = 0; open < includes.Count; ++open)
			{
				string openPath = includes[open].Path;
				if (!s_wrapperIncludeWords.Any(words => openPath.Contains(words.Open, StringComparison.Ordinal)))
				{
					continue;
				}
				for (int close = open + 1; close < includes.Count; ++close)
				{
					if (conditionalBlocks[includes[close].Line] == conditionalBlocks[includes[open].Line] && IsWrapperIncludePair(includes[open].Path, includes[close].Path))
					{
						regions.Add((includes[open].Line, includes[close].Line));
						break;
					}
				}
			}
			return regions;
		}

		// The wrapper macro regions of a file, by line index, ordered by opening line: a line that is only a macro name
		internal static List<(int Open, int Close)> GetWrapperMacroRegions(IReadOnlyList<string> lines, int[] conditionalBlocks)
		{
			static string? MacroNameOf(string line)
			{
				ReadOnlySpan<char> name = line.AsSpan().Trim();
				if (name.Length == 0 || Char.IsDigit(name[0]))
				{
					return null;
				}
				foreach (char c in name)
				{
					if (!Char.IsAsciiLetterOrDigit(c) && c != '_')
					{
						return null;
					}
				}
				return name.Length == line.Length ? line : name.ToString();
			}
			List<(int Line, string Name)> macros = [];
			for (int index = 0; index < lines.Count && index < conditionalBlocks.Length; ++index)
			{
				if (MacroNameOf(lines[index]) is string name)
				{
					macros.Add((index, name));
				}
			}
			List<(int Open, int Close)> regions = [];
			for (int open = 0; open < macros.Count; ++open)
			{
				string openName = macros[open].Name;
				if (!s_wrapperMacroOpenWords.Any(word => openName.Contains(word, StringComparison.Ordinal)))
				{
					continue;
				}
				for (int close = open + 1; close < macros.Count; ++close)
				{
					if (conditionalBlocks[macros[close].Line] == conditionalBlocks[macros[open].Line] && IsWrapperIncludePair(macros[open].Name, macros[close].Name, true))
					{
						regions.Add((macros[open].Line, macros[close].Line));
						break;
					}
				}
			}
			return regions;
		}

		// The include pairs that make the Windows platform types visible and hide them again
		static readonly (string Opener, string Closer)[] s_platformTypesPairs = [("Windows/AllowWindowsPlatformTypes.h", "Windows/HideWindowsPlatformTypes.h"), ("Microsoft/AllowMicrosoftPlatformTypes.h", "Microsoft/HideMicrosoftPlatformTypes.h")];

		// The closer of a platform types opener path (s_platformTypesPairs), else null
		internal static string? GetPlatformTypesCloser(string openerPath)
		{
			foreach ((string opener, string closer) in s_platformTypesPairs)
			{
				if (openerPath == opener)
				{
					return closer;
				}
			}
			return null;
		}

		// The spelled platform types pairs of a file, by line index, ordered by opening line
		internal static List<(int Opener, int Closer)> GetPlatformTypesPairLines(IReadOnlyList<string> lines, int[] conditionalBlocks, Func<int, int, bool>? closesAsWritten = null)
		{
			List<(int Opener, int Closer)> pairs = [];
			for (int open = 0; open < lines.Count && open < conditionalBlocks.Length; ++open)
			{
				string? closer = GetQuotedIncludePath(lines[open]) is string path ? GetPlatformTypesCloser(path) : null;
				if (closer == null)
				{
					continue;
				}
				for (int close = open + 1; close < lines.Count && close < conditionalBlocks.Length; ++close)
				{
					if (conditionalBlocks[close] == conditionalBlocks[open] && GetQuotedIncludePath(lines[close]) is string closePath
						&& (closePath == closer || (closesAsWritten != null && s_platformTypesPairs.Any(pair => pair.Closer == closePath) && closesAsWritten(open, close))))
					{
						pairs.Add((open, close));
						break;
					}
				}
			}
			return pairs;
		}

		// True if a spelled platform types closer closes a spelled opener of another pair as written
		internal static bool IsPlatformTypesCloserAsWritten(IWYUIncludeEntry opener, IWYUIncludeEntry closer, Func<IWYUIncludeEntry, HashSet<string>?> asWrittenClosureOf)
		{
			static string? ResolvedBeside(IWYUIncludeEntry spelled, string path) => spelled.Full.EndsWith("/" + spelled.Printable, StringComparison.Ordinal) ? spelled.Full[..^spelled.Printable.Length] + path : null;
			return (GetPlatformTypesCloser(opener.Printable) is string openersCloser && ResolvedBeside(opener, openersCloser) is string openersCloserFull && asWrittenClosureOf(closer)?.Contains(openersCloserFull) == true)
				|| (s_platformTypesPairs.FirstOrDefault(pair => pair.Closer == closer.Printable).Opener is string closersOpener && ResolvedBeside(closer, closersOpener) is string closersOpenerFull
					&& asWrittenClosureOf(opener)?.Contains(closersOpenerFull) == true);
		}

		// The removed lines of spelled platform types pairs that lose only one half; they stay, as the other half does
		internal static List<int> GetHalfRemovedPlatformTypesLines(List<(int Opener, int Closer)> pairs, Func<int, bool> isRemoved)
		{
			List<int> kept = [];
			foreach ((int opener, int closer) in pairs)
			{
				if (isRemoved(opener) != isRemoved(closer))
				{
					kept.Add(isRemoved(opener) ? opener : closer);
				}
			}
			return kept;
		}

		// Where the closers of added platform types openers go
		internal static (Dictionary<int, string> Replaced, Dictionary<int, string> ClosersAfter, List<string> Unclosed) GetPlatformTypesCloserLines(List<(int Opener, int Closer)> pairs, Func<int, bool> isRemoved,
			IEnumerable<(string Opener, int RequiredLineIndex, int LastBeforeLineIndex)> addedOpeners, Func<string, bool>? wrapsAdds = null)
		{
			Dictionary<int, string> replaced = [];
			Dictionary<int, string> closersAfter = [];
			List<string> unclosed = [];
			foreach ((string opener, int requiredLineIndex, int lastBeforeLineIndex) in addedOpeners)
			{
				string? closer = GetPlatformTypesCloser(opener);
				if (closer == null)
				{
					continue;
				}
				(int Opener, int Closer)? around = null;
				foreach ((int pairOpener, int pairCloser) in pairs)
				{
					if (pairOpener < requiredLineIndex && requiredLineIndex <= pairCloser && isRemoved(pairOpener) && isRemoved(pairCloser) && !replaced.ContainsKey(pairOpener)
						&& (around == null || pairOpener > around.Value.Opener))
					{
						around = (pairOpener, pairCloser);
					}
				}
				if (around != null)
				{
					replaced[around.Value.Opener] = opener;
					replaced[around.Value.Closer] = closer;
				}
				else if (wrapsAdds != null && wrapsAdds(opener))
				{
				}
				else if (requiredLineIndex >= 0 && lastBeforeLineIndex >= requiredLineIndex && !closersAfter.ContainsKey(lastBeforeLineIndex))
				{
					closersAfter[lastBeforeLineIndex] = closer;
				}
				else
				{
					unclosed.Add(opener);
				}
			}
			return (replaced, closersAfter, unclosed);
		}

		internal static (int LastKeptLineIndex, List<string>? WrappedAdds) GetPlatformTypesWrappedIncludes(IWYUIncludeEntry openerNeed, IReadOnlyDictionary<string, int> spelledLines,
			Func<int, bool> isRemoved, IReadOnlyDictionary<string, string>? addLines, Func<string, string, bool> entersInclude)
		{
			int lastKeptLineIndex = -1;
			List<string>? wrappedAdds = null;
			foreach (string before in openerNeed.Before)
			{
				if (before == openerNeed.Full || entersInclude(before, openerNeed.Full))
				{
					continue;
				}
				if (spelledLines.TryGetValue(before, out int beforeLine) && !isRemoved(beforeLine - 1))
				{
					lastKeptLineIndex = Math.Max(lastKeptLineIndex, beforeLine - 1);
				}
				else if (addLines != null && addLines.TryGetValue(before, out string? addLine))
				{
					(wrappedAdds ??= []).Add(addLine);
				}
			}
			return (lastKeptLineIndex, wrappedAdds);
		}

		// The old line index at or below lineIndex that sits in block or a block around it
		internal static int GetLineInEnclosingBlock(int lineIndex, int[] conditionalBlocks, IReadOnlyList<int> parents, int block)
		{
			if (lineIndex < 0)
			{
				return -1;
			}
			for (; lineIndex < conditionalBlocks.Length; ++lineIndex)
			{
				if (IsSameOrNestedBlock(block, conditionalBlocks[lineIndex], parents))
				{
					return lineIndex;
				}
			}
			return -1;
		}

		// The closers of added platform types openers that wrap adds, each written right after the last of the includes it wraps
		internal sealed class PendingPlatformTypesClosers
		{
			sealed class Pending(string line, int keptLineIndex, HashSet<string> waits)
			{
				public readonly string Line = line;
				public int KeptLineIndex = keptLineIndex;
				public readonly HashSet<string> Waits = waits;
			}

			readonly List<Pending> _pending;

			// Every closer line, written or not
			public IReadOnlyList<string> Lines { get; }

			PendingPlatformTypesClosers(List<Pending> pending)
			{
				_pending = pending;
				Lines = [.. pending.Select(entry => entry.Line)];
			}

			// The pending closers of the added openers with wrapped adds (wrappedAddsByOpener) that did not take a removed pair's place (replaced); null when there are none
			public static PendingPlatformTypesClosers? Create(IEnumerable<(string Opener, int RequiredLineIndex, int LastBeforeLineIndex)> addedOpeners,
				Dictionary<string, List<string>>? wrappedAddsByOpener, Dictionary<int, string>? replaced)
			{
				List<Pending> pending = [];
				foreach ((string opener, int requiredLineIndex, int lastBeforeLineIndex) in addedOpeners)
				{
					if (wrappedAddsByOpener != null && wrappedAddsByOpener.TryGetValue(opener, out List<string>? wrappedAdds) && (replaced == null || !replaced.ContainsValue(opener))
						&& GetPlatformTypesCloser(opener) is string closer)
					{
						pending.Add(new Pending($"#include \"{closer}\"", requiredLineIndex >= 0 && lastBeforeLineIndex >= requiredLineIndex ? lastBeforeLineIndex : -1, [.. wrappedAdds]));
					}
				}
				return pending.Count != 0 ? new PendingPlatformTypesClosers(pending) : null;
			}

			// Kept old line oldLineIndex was just written to newLines; writes the closers it was the last wait of
			public void KeptLineWritten(int oldLineIndex, List<string> newLines)
			{
				for (int index = 0; index < _pending.Count; ++index)
				{
					if (_pending[index].KeptLineIndex == oldLineIndex)
					{
						_pending[index].KeptLineIndex = -1;
						if (_pending[index].Waits.Count == 0)
						{
							newLines.Add(_pending[index].Line);
							_pending.RemoveAt(index--);
						}
					}
				}
			}

			// Inserts into lines, from start on, each closer right after the line that was the last of its waits
			public void Insert(List<string> lines, int start)
			{
				for (int lineIndex = start; lineIndex < lines.Count && _pending.Count != 0; ++lineIndex)
				{
					int insertAt = lineIndex + 1;
					for (int index = 0; index < _pending.Count; ++index)
					{
						Pending entry = _pending[index];
						if (entry.Waits.Remove(lines[lineIndex]) && entry.Waits.Count == 0 && entry.KeptLineIndex == -1)
						{
							lines.Insert(insertAt++, entry.Line);
							_pending.RemoveAt(index--);
						}
					}
				}
			}

			// Appends to lines every closer still waiting, so no written opener is left open
			public void Flush(List<string> lines)
			{
				lines.AddRange(_pending.Select(entry => entry.Line));
				_pending.Clear();
			}
		}

		// The removed spelled wrapper regions (GetWrapperIncludeRegions) that stay whole instead of an add
		internal static Dictionary<string, (int Open, int Close)>? GetWrapperRegionsKeptForAdds(List<(int Open, int Close)> regions, Func<int, bool> isRemoved,
			IEnumerable<(string Add, string Full, int RequiredLineIndex)> adds, Func<int, HashSet<string>?> openerClosureOf, Func<string, int>? entererLineOf = null)
		{
			Dictionary<string, (int Open, int Close)>? kept = null;
			foreach ((string add, string full, int requiredLineIndex) in adds)
			{
				(int Open, int Close)? around = null;
				foreach ((int open, int close) in regions)
				{
					if ((open < requiredLineIndex || (open == requiredLineIndex && entererLineOf?.Invoke(full) == open + 1)) && requiredLineIndex <= close
						&& isRemoved(open) && isRemoved(close) && (around == null || open > around.Value.Open) && openerClosureOf(open)?.Contains(full) == true)
					{
						around = (open, close);
					}
				}
				if (around != null)
				{
					(kept ??= [])[add] = around.Value;
				}
			}
			return kept;
		}

		// The last kept quoted #include of the normal group adds without a required line slot into, or -1
		internal static int GetNormalIncludeGroupEnd(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, int codeBlock, int lowest, int firstIncludeBlockEnd, int includeBlockCodeLine, Func<int, bool> isRemoved)
		{
			bool IsGroupInclude(int index)
			{
				string? path = GetQuotedIncludePath(lines[index]);
				return path != null && !IsGeneratedIncludePath(path) && !isRemoved(index) && IsSameOrNestedBlock(codeBlock, conditionalBlocks[index], parents);
			}
			int last = -1;
			int blockEnd = Math.Min(firstIncludeBlockEnd, lines.Count);
			for (int index = Math.Max(lowest + 1, 0); index < blockEnd; ++index)
			{
				if (IsGroupInclude(index))
				{
					last = index;
				}
			}
			if (last != -1 || blockEnd <= lowest || blockEnd >= lines.Count || !lines[blockEnd].AsSpan().TrimStart().StartsWith("#if", StringComparison.Ordinal))
			{
				return last;
			}
			int block = conditionalBlocks[blockEnd];
			if (block == 0 || !IsSameOrNestedBlock(codeBlock, block, parents))
			{
				return -1;
			}
			for (int index = blockEnd + 1; index < Math.Min(includeBlockCodeLine, lines.Count); ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().TrimStart();
				if (span.StartsWith("#", StringComparison.Ordinal) && span.Slice(1).TrimStart().StartsWith("include", StringComparison.Ordinal) && GetQuotedIncludePath(lines[index]) == null
					&& !span.Contains('<'))
				{
					break;
				}
				if (conditionalBlocks[index] == block && IsGroupInclude(index))
				{
					last = index;
				}
			}
			return last;
		}

		// The line index no add slots above
		internal static int GetLowestSlotAnchor(IReadOnlyList<string> lines, bool isCpp, int matchingHeaderLineIndex, int lastConfigurationLineIndex)
		{
			int firstIncludeLineIndex = -1;
			for (int index = 0; isCpp && index < lines.Count; ++index)
			{
				ReadOnlySpan<char> directive = lines[index].AsSpan().TrimStart();
				if (directive.StartsWith("#", StringComparison.Ordinal) && directive.Slice(1).TrimStart().StartsWith("include", StringComparison.Ordinal))
				{
					firstIncludeLineIndex = index;
					break;
				}
			}
			return Math.Max(Math.Max(matchingHeaderLineIndex, firstIncludeLineIndex), lastConfigurationLineIndex);
		}

		// The 1-based line an add without a required line is written right above once UpdateFile slots it into the normal group, or a new one after the matching header at matchingHeaderLineIndex
		internal static int GetNormalGroupAddLine(string[] lines, int[] conditionalBlocks, IReadOnlyList<int> parents, int codeBlock, bool isCpp, int matchingHeaderLineIndex, int includeBlockCodeLine, string addLine, int predecessorLineIndex = -1)
		{
			int groupLowest = GetLowestSlotAnchor(lines, isCpp, matchingHeaderLineIndex, GetLastConfigurationLineInFirstIncludeBlock(lines, out int firstIncludeBlockEnd));
			int groupEnd = GetNormalIncludeGroupEnd(lines, conditionalBlocks, parents, codeBlock, groupLowest, firstIncludeBlockEnd, includeBlockCodeLine, _ => false);
			int lowest = Math.Max(groupLowest, predecessorLineIndex);
			if (groupEnd > lowest)
			{
				return GetIncludeSlotAnchor(lines, conditionalBlocks, parents, addLine, groupEnd, conditionalBlocks[groupEnd], lowest, _ => false, out _) + 2;
			}
			return groupEnd == -1 && lowest >= 0 && lowest == matchingHeaderLineIndex ? lowest + 2 : 0;
		}

		// The 1-based line an unconditional add required before requiredBeforeLine is written right above
		internal static int GetAddWrittenLine(string[] lines, int[] conditionalBlocks, IReadOnlyList<int> parents, int requiredBeforeLine, int normalGroupLine, int matchingHeaderLineIndex = -1,
			string? addLine = null, bool isCpp = false, int predecessorFloor = -1)
		{
			if (requiredBeforeLine <= 0)
			{
				return normalGroupLine;
			}
			int anchor = GetRequiredAddAnchor(lines, requiredBeforeLine, matchingHeaderLineIndex);
			if (anchor < 0 || anchor >= conditionalBlocks.Length)
			{
				return requiredBeforeLine;
			}
			int inlineGenerated = GetInlineGeneratedIncludeLine(lines, -1, anchor);
			if (inlineGenerated == -1 || !IsSameOrNestedBlock(conditionalBlocks[anchor], conditionalBlocks[inlineGenerated], parents))
			{
				if (addLine != null)
				{
					int lowest = Math.Max(GetLowestSlotAnchor(lines, isCpp, matchingHeaderLineIndex, GetLastConfigurationLineInFirstIncludeBlock(lines, out _)), predecessorFloor);
					if (anchor > lowest)
					{
						anchor = GetIncludeSlotAnchor(lines, conditionalBlocks, parents, addLine, anchor, conditionalBlocks[anchor], lowest, _ => false, out _);
					}
				}
				return Math.Min(requiredBeforeLine, anchor + 2);
			}
			return normalGroupLine > 0 && normalGroupLine <= inlineGenerated + 1 ? normalGroupLine : inlineGenerated + 1;
		}

		// The old line index UpdateFile slots an add no higher than for the includes that have to precede it (predecessors, from GetKeptPredecessors) when the need decided is not written
		internal static int GetPredecessorSlotFloor(IEnumerable<string>? predecessors, IReadOnlyDictionary<string, int> spelledLines, string decided, IReadOnlySet<string> kept,
			IReadOnlySet<string> undecided, IReadOnlySet<string>? notKept, ref HashSet<string>? assumedKept)
		{
			int floor = -1;
			foreach (string predecessor in predecessors ?? [])
			{
				if (predecessor == decided)
				{
					continue;
				}
				if (spelledLines.TryGetValue(predecessor, out int spelledLine))
				{
					if (kept.Contains(predecessor) || undecided.Contains(predecessor))
					{
						floor = Math.Max(floor, spelledLine - 1);
					}
				}
				else if (kept.Contains(predecessor))
				{
					floor = Int32.MaxValue;
				}
				else if (undecided.Contains(predecessor) && notKept?.Contains(predecessor) != true)
				{
					(assumedKept ??= []).Add(predecessor);
					floor = Int32.MaxValue;
				}
			}
			return floor;
		}

		// The needs a plan leaves unwritten because an add it writes excuses them
		internal static HashSet<string> GetNeedsExcusedByAdds(IReadOnlyDictionary<string, string>? excusingAdds, IReadOnlyCollection<string> added)
		{
			HashSet<string> excused = new(StringComparer.Ordinal);
			if (excusingAdds != null)
			{
				foreach ((string need, string add) in excusingAdds)
				{
					if (added.Contains(add) && !added.Contains(need))
					{
						excused.Add(need);
					}
				}
			}
			return excused;
		}

		// The explain line of a need: its decision and the state the written file ends with
		internal static string ExplainNeedLine(string full, string decision, string state, string? droppedBy)
		{
			string line = decision == "needed" ? $"  need {full} -> {state}" : $"  need {full} -> {decision} [final {state}]";
			return state == "absent" && droppedBy != null ? $"{line} (dropped: {droppedBy})" : line;
		}

		// The adds bounding the required line of a need a spelled include at excuserLine excuses were taken to be written at their written lines, below the excuser, but the writer slots an add by the include order, which can take it above
		internal static bool HoldAddsBelowExcuser(int excuserLine, int excuserBlock, IEnumerable<(string Add, int WrittenLine)> boundingAdds, Func<int, int> addedBlockAt, Dictionary<string, int>? floors)
		{
			bool held = true;
			foreach ((string add, int writtenLine) in boundingAdds)
			{
				if (writtenLine <= excuserLine)
				{
					continue;
				}
				if (addedBlockAt(writtenLine) != excuserBlock)
				{
					held = false;
				}
				else if (floors != null)
				{
					floors[add] = Math.Max(floors.GetValueOrDefault(add, -1), excuserLine - 1);
				}
			}
			return held;
		}

		// The records keep a spelled include as written where it is the file's route to the needs it excuses, so an add entering one of those, slotted above it by the include order, takes that route and the next run's records no longer keep it
		internal static void HoldAddsBelowKeptAsWrittenExcusers(IReadOnlyDictionary<string, List<string>> keptAsWrittenExcuses, IReadOnlyDictionary<string, int> spelledLines, int[] conditionalBlocks,
			string add, HashSet<string>? addClosure, int requiredBeforeLine, int addBlock, Dictionary<string, int> floors)
		{
			if (addClosure == null)
			{
				return;
			}
			foreach ((string excuser, List<string> excused) in keptAsWrittenExcuses)
			{
				int line = spelledLines[excuser];
				if ((requiredBeforeLine == 0 || requiredBeforeLine > line) && conditionalBlocks[line - 1] == addBlock && excused.Exists(addClosure.Contains))
				{
					floors[add] = Math.Max(floors.GetValueOrDefault(add, -1), line - 1);
				}
			}
		}

		// Adds to beforesNotKept the adds a need was placed above while they were undecided that were then not kept
		internal static bool AddBeforesNotKept(IReadOnlySet<string>? beforesAssumedKept, IReadOnlySet<string> keptIncludePaths, ref HashSet<string>? beforesNotKept)
		{
			bool added = false;
			foreach (string before in beforesAssumedKept ?? Enumerable.Empty<string>())
			{
				if (!keptIncludePaths.Contains(before))
				{
					added |= (beforesNotKept ??= []).Add(before);
				}
			}
			return added;
		}

		// Where a required add held above an inlined generated source by code goes when no group is above it
		internal static int GetRequiredIncludeGroupSlot(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, string addLine, int anchor, int end, int block, int lowest, int codeBlock, int firstIncludeBlockEnd, int includeBlockCodeLine, Func<int, bool> isRemoved, out bool inGroup)
		{
			int groupEnd = GetNormalIncludeGroupEnd(lines, conditionalBlocks, parents, codeBlock, lowest, firstIncludeBlockEnd, includeBlockCodeLine, isRemoved);
			if (groupEnd > lowest && groupEnd <= end && IsSameOrNestedBlock(conditionalBlocks[groupEnd], block, parents))
			{
				return GetIncludeSlotAnchor(lines, conditionalBlocks, parents, addLine, groupEnd, conditionalBlocks[groupEnd], lowest, isRemoved, out inGroup);
			}
			inGroup = false;
			return anchor;
		}

		// Index of the first #include UE_INLINE_GENERATED_CPP_BY_NAME after line from and up to line to, else -1; the includes it ends come above it
		internal static int GetInlineGeneratedIncludeLine(IReadOnlyList<string> lines, int from, int to)
		{
			for (int index = Math.Max(from + 1, 0); index <= to && index < lines.Count; ++index)
			{
				ReadOnlySpan<char> span = lines[index].AsSpan().TrimStart();
				if (span.StartsWith("#", StringComparison.Ordinal))
				{
					span = span.Slice(1).TrimStart();
					if (span.StartsWith("include", StringComparison.Ordinal) && span.Slice("include".Length).TrimStart().StartsWith("UE_INLINE_GENERATED_CPP_BY_NAME", StringComparison.Ordinal))
					{
						return index;
					}
				}
			}
			return -1;
		}

		// For each kept include another kept include has to precede, those predecessors by quoted include; null when none
		internal static Dictionary<string, List<string>>? GetKeptPredecessors(IReadOnlyList<IWYUIncludeEntry> needs, IReadOnlyDictionary<string, string> keptPaths, Func<IWYUIncludeEntry, HashSet<string>?>? closureOf = null,
			IReadOnlyDictionary<string, (int UndefinitionLine, string[] Undefiners)>? entryStateFloors = null, IReadOnlyDictionary<string, string[]>? addedBefores = null)
		{
			IEnumerable<string> BeforesOf(IWYUIncludeEntry need) => addedBefores?.GetValueOrDefault(need.Full) is string[] added ? need.Before.Concat(added) : need.Before;
			Dictionary<string, string> quotedByFull = [];
			foreach ((string quoted, string full) in keptPaths)
			{
				quotedByFull.TryAdd(full, quoted);
			}
			Dictionary<string, List<string>>? predecessorsByInclude = null;
			void AddPredecessor(string successor, string predecessor)
			{
				predecessorsByInclude ??= [];
				if (!predecessorsByInclude.TryGetValue(successor, out List<string>? predecessors))
				{
					predecessorsByInclude[successor] = predecessors = [];
				}
				if (!predecessors.Contains(predecessor))
				{
					predecessors.Add(predecessor);
				}
			}
			foreach (IWYUIncludeEntry need in needs)
			{
				if ((need.Before.Length == 0 && addedBefores?.ContainsKey(need.Full) != true) || !quotedByFull.TryGetValue(need.Full, out string? predecessor))
				{
					continue;
				}
				foreach (string before in BeforesOf(need))
				{
					if (before != need.Full && quotedByFull.TryGetValue(before, out string? successor))
					{
						AddPredecessor(successor, predecessor);
					}
				}
				if (closureOf == null)
				{
					continue;
				}
				foreach (IWYUIncludeEntry carrier in needs)
				{
					if (carrier.Full != need.Full && quotedByFull.TryGetValue(carrier.Full, out string? successor) && closureOf(carrier) is { } closure
						&& BeforesOf(need).Any(before => before != need.Full && closure.Contains(before)))
					{
						AddPredecessor(successor, predecessor);
					}
				}
			}
			if (entryStateFloors != null)
			{
				foreach (IWYUIncludeEntry need in needs)
				{
					if (!entryStateFloors.TryGetValue(need.Full, out (int UndefinitionLine, string[] Undefiners) floors) || !quotedByFull.TryGetValue(need.Full, out string? successor))
					{
						continue;
					}
					foreach (string undefiner in floors.Undefiners)
					{
						if (undefiner == need.Full || !quotedByFull.TryGetValue(undefiner, out string? predecessor))
						{
							continue;
						}
						AddPredecessor(successor, predecessor);
						foreach (IWYUIncludeEntry carrier in closureOf != null ? needs : [])
						{
							if (carrier.Full != need.Full && carrier.Full != undefiner && quotedByFull.TryGetValue(carrier.Full, out string? carrierQuoted) && closureOf!(carrier) is { } closure && closure.Contains(need.Full))
							{
								AddPredecessor(carrierQuoted, predecessor);
							}
						}
					}
				}
			}
			return predecessorsByInclude;
		}

		// For each kept need of entryStateFloors the file's own #undef floors, the 1-based line of that #undef by quoted include, and for the kept needs whose closure enters it as well
		internal static Dictionary<string, int>? GetUndefinitionFloors(IReadOnlyList<IWYUIncludeEntry> needs, IReadOnlyDictionary<string, string> keptPaths, Func<IWYUIncludeEntry, HashSet<string>?>? closureOf,
			IReadOnlyDictionary<string, (int UndefinitionLine, string[] Undefiners)> entryStateFloors)
		{
			Dictionary<string, int>? floors = null;
			foreach ((string quoted, string full) in keptPaths)
			{
				int floor = entryStateFloors.TryGetValue(full, out (int UndefinitionLine, string[] Undefiners) own) ? own.UndefinitionLine : 0;
				IWYUIncludeEntry? carrier = closureOf != null ? needs.FirstOrDefault(need => need.Full == full) : null;
				if (carrier != null && closureOf!(carrier) is { } closure)
				{
					foreach (KeyValuePair<string, (int UndefinitionLine, string[] Undefiners)> floored in entryStateFloors)
					{
						if (floored.Key != full && floored.Value.UndefinitionLine > floor && closure.Contains(floored.Key))
						{
							floor = floored.Value.UndefinitionLine;
						}
					}
				}
				if (floor > 0)
				{
					(floors ??= [])[quoted] = floor;
				}
			}
			return floors;
		}

		// For each kept include the 1-based after line of its need, the last line of the file's own text its text read in the original compile, raised to the after line of every need its closure enters
		internal static Dictionary<string, int>? GetAfterLineFloors(IReadOnlyList<IWYUIncludeEntry> needs, IReadOnlyDictionary<string, string> keptPaths, Func<IWYUIncludeEntry, HashSet<string>?>? closureOf)
		{
			Dictionary<string, (int AfterLine, string[] Readers)>? afterLines = null;
			foreach (IWYUIncludeEntry need in needs)
			{
				if (need.AfterLine > 0 && (afterLines == null || !afterLines.TryGetValue(need.Full, out (int AfterLine, string[] Readers) other) || other.AfterLine < need.AfterLine))
				{
					(afterLines ??= [])[need.Full] = (need.AfterLine, []);
				}
			}
			return afterLines != null ? GetUndefinitionFloors(needs, keptPaths, closureOf, afterLines) : null;
		}

		// The 1-based line of the file an add is written below, as UpdateFile floors it: the after lines of it and of the needs its closure enters, the file's own #undef bounding their entry state, and the spelled lines of their undefiners and of the spelled needs that have to precede one of them
		internal static int GetAddFloorLine(IWYUIncludeEntry add, IReadOnlyList<IWYUIncludeEntry> needs, HashSet<string>? closure,
			IReadOnlyDictionary<string, (int UndefinitionLine, string[] Undefiners)>? entryStateFloors, IReadOnlyDictionary<string, int> spelledLines)
		{
			bool Enters(string full) => full == add.Full || closure?.Contains(full) == true;
			int floor = 0;
			foreach (IWYUIncludeEntry need in needs)
			{
				if (Enters(need.Full))
				{
					floor = Math.Max(floor, need.AfterLine);
				}
				else if (spelledLines.TryGetValue(need.Full, out int spelledLine) && need.Before.Any(before => before != need.Full && Enters(before)))
				{
					floor = Math.Max(floor, spelledLine);
				}
			}
			foreach ((string full, (int UndefinitionLine, string[] Undefiners) floored) in entryStateFloors ?? Enumerable.Empty<KeyValuePair<string, (int UndefinitionLine, string[] Undefiners)>>())
			{
				if (!Enters(full))
				{
					continue;
				}
				floor = Math.Max(floor, floored.UndefinitionLine);
				foreach (string undefiner in floored.Undefiners)
				{
					if (undefiner != full && !Enters(undefiner) && spelledLines.TryGetValue(undefiner, out int undefinerLine))
					{
						floor = Math.Max(floor, undefinerLine);
					}
				}
			}
			return floor;
		}

		// The first old line index from floor through last an add can be written after to sit below line floor: in a conditional block blockFits takes, at the include scope depth, after no line continuation, generated #include or opening of a wrapper include region it would land inside
		internal static int GetAfterLineSlotAnchor(IReadOnlyList<string> lines, int[] conditionalBlocks, int floor, int last, Func<int, bool> blockFits)
		{
			int[] braceDepths = GetBraceDepths(lines);
			int includeScopeDepth = GetIncludeScopeDepth(lines, braceDepths);
			List<(int Open, int Close)> regions = GetSlotWrapperIncludeRegions(lines, conditionalBlocks);
			last = Math.Min(last, lines.Count - 1);
			for (int index = 0; index <= last; ++index)
			{
				ReadOnlySpan<char> directive = lines[index].AsSpan().TrimStart();
				if (directive.StartsWith("#", StringComparison.Ordinal) && directive.Slice(1).TrimStart().StartsWith("include", StringComparison.Ordinal)
					&& (directive.Contains(".generated.h", StringComparison.Ordinal) || directive.Contains(".gen.h", StringComparison.Ordinal)))
				{
					last = Math.Min(last, index - 1);
					break;
				}
			}
			for (int anchor = Math.Max(floor, 0); anchor <= last; ++anchor)
			{
				int nextDepth = anchor + 1 < braceDepths.Length ? braceDepths[anchor + 1] : includeScopeDepth;
				if (nextDepth == includeScopeDepth && blockFits(conditionalBlocks[anchor]) && !lines[anchor].AsSpan().TrimEnd().EndsWith("\\", StringComparison.Ordinal)
					&& !regions.Exists(region => region.Open <= anchor && anchor < region.Close))
				{
					return anchor;
				}
			}
			return -1;
		}

		// Lowers the required line of every include that has to precede one written anew (not staying at its spelled line) to that one's required line, transitively
		internal static void PropagateRequiredBeforeLines(Dictionary<string, int> requiredBeforeLines, IReadOnlyDictionary<string, List<string>> predecessorsByInclude, Func<string, int> spelledLineOf)
		{
			for (bool changed = true; changed;)
			{
				changed = false;
				foreach ((string successor, List<string> predecessors) in predecessorsByInclude)
				{
					if (!requiredBeforeLines.TryGetValue(successor, out int requiredBeforeLine))
					{
						continue;
					}
					int spelledLine = spelledLineOf(successor);
					if (spelledLine != 0 && spelledLine <= requiredBeforeLine)
					{
						continue;
					}
					foreach (string predecessor in predecessors)
					{
						if (predecessor != successor && (!requiredBeforeLines.TryGetValue(predecessor, out int predecessorLine) || predecessorLine > requiredBeforeLine))
						{
							requiredBeforeLines[predecessor] = requiredBeforeLine;
							changed = true;
						}
					}
				}
			}
		}

		// The required lines of the moved includes some need has to precede, merged into earlierMovedLines keeping the earlier line
		internal static Dictionary<string, int>? GetMovedBeforeLines(IEnumerable<IWYUIncludeEntry> needs, IReadOnlySet<string> movedIncludes, IReadOnlyDictionary<string, int> requiredBeforeLines, IReadOnlyDictionary<string, string> includePaths, IReadOnlyDictionary<string, int>? earlierMovedLines)
		{
			Dictionary<string, int>? movedLines = null;
			foreach (string moved in movedIncludes)
			{
				if (!includePaths.TryGetValue(moved, out string? full) || !requiredBeforeLines.TryGetValue(moved, out int requiredBeforeLine)
					|| (earlierMovedLines != null && earlierMovedLines.TryGetValue(full, out int earlierLine) && earlierLine <= requiredBeforeLine)
					|| !needs.Any(need => need.Full != full && need.Before.Contains(full)))
				{
					continue;
				}
				movedLines ??= earlierMovedLines != null ? new(earlierMovedLines) : [];
				movedLines[full] = requiredBeforeLine;
			}
			return movedLines;
		}

		// The lines in their given order, except that a line comes after the given lines it has to follow; a cycle is broken at the first line left
		internal static List<string> OrderAfterPredecessors(IEnumerable<string> lines, Func<string, IEnumerable<string>> predecessorsOf)
		{
			List<string> remaining = [.. lines];
			List<string> ordered = new(remaining.Count);
			while (remaining.Count != 0)
			{
				int next = remaining.FindIndex(line => !predecessorsOf(line).Any(predecessor => predecessor != line && remaining.Contains(predecessor)));
				if (next < 0)
				{
					next = 0;
				}
				ordered.Add(remaining[next]);
				remaining.RemoveAt(next);
			}
			return ordered;
		}

		// Marks the records whose seen closure planning this projected file reads: its excusing includes, and with unspelled externals every seen include,
		// as any may be kept as a carrier. Otherwise a carrier's closure is built only when another file in scope recommends it
		internal static void MarkSeenClosuresRead(IWYUInfo info, bool keepsRedundantSeen)
		{
			foreach (IWYUIncludeEntry recommended in GetExcusingIncludes(info, keepsRedundantSeen))
			{
				recommended.Resolved?.NeedsSeenClosure = true;
			}
			if (info.UnspelledExternalIncludes != null)
			{
				foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
				{
					if (seen.Resolved != info)
					{
						seen.Resolved?.NeedsSeenClosure = true;
					}
				}
			}
		}

		// The seen includes or forward declarations a kept include supplies: its record's seen closure, else its include graph closure
		internal static HashSet<string>? SeenClosureOf(IWYUIncludeEntry include, bool forwardDeclaration)
		{
			if (include.Resolved != null)
			{
				return forwardDeclaration ? include.Resolved.SeenTransitiveForwardDeclarations : include.Resolved.SeenTransitiveIncludes;
			}
			return forwardDeclaration ? include.UnrecordedSeenClosure?.ForwardDeclarations : include.UnrecordedSeenClosure?.Includes;
		}

		// A need ordered before an add only because the add covers a provider the need precedes does not precede an add whose closure delivers the need itself
		internal static void DropCoveringBeforesDelivered(IWYUInfo info)
		{
			foreach (IWYUIncludeEntry need in info.UnspelledExternalIncludes != null ? info.Includes.Concat(info.UnspelledExternalIncludes) : info.Includes)
			{
				if (need.CoveringBefore.Length == 0)
				{
					continue;
				}
				string[] delivering = [.. need.CoveringBefore.Where(covering => (info.Includes.Find(include => include.Full == covering)
					?? info.UnspelledExternalIncludes?.Find(include => include.Full == covering)) is IWYUIncludeEntry add && SeenClosureOf(add, false)?.Contains(need.Full) == true)];
				if (delivering.Length > 0)
				{
					need.Before = [.. need.Before.Where(before => Array.IndexOf(delivering, before) < 0)];
					need.CoveringBefore = [.. need.CoveringBefore.Where(covering => Array.IndexOf(delivering, covering) < 0)];
				}
			}
		}

		// Whether an EntryUndefinedSpellings row of need still binds once the pass is written
		internal static bool EntryUndefinedRowBinds(IWYUIncludeEntry need, (string Name, string Definer, bool Undefiner) row, Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf,
			Func<IWYUIncludeEntry, HashSet<string>?>? asWrittenClosureOf = null)
		{
			if (postEditClosureOf == null || need.EntryUndefinedSpelledBy == null || !need.EntryUndefinedSpelledBy.TryGetValue(row, out string[]? spelledBy)
				|| spelledBy.Length == 0 || spelledBy.Contains(need.Full, StringComparer.Ordinal))
			{
				return true;
			}
			HashSet<string>? writtenClosure = postEditClosureOf(need);
			HashSet<string>? asWrittenClosure = asWrittenClosureOf?.Invoke(need) ?? SeenClosureOf(need, false);
			return writtenClosure == null || asWrittenClosure == null || !writtenClosure.IsSubsetOf(asWrittenClosure) || spelledBy.Any(writtenClosure.Contains);
		}

		// True for the header UHT generates for a reflected header, Stem.generated.h
		internal static bool IsUhtGeneratedHeader(string full)
		{
			const string Suffix = ".generated.h";
			if (!full.EndsWith(Suffix, StringComparison.Ordinal))
			{
				return false;
			}
			int nameStart = full.LastIndexOf('/') + 1;
			int stemLength = full.Length - Suffix.Length - nameStart;
			return stemLength > 0 && full.AsSpan(nameStart, stemLength).IndexOf('.') == -1;
		}

		// The includes a file still reaches through one of its includes once this pass is written
		internal static HashSet<string>? ClosureAfterEditsOf(IWYUIncludeEntry include, IReadOnlyDictionary<IWYUInfo, PlannedIncludeEdits> plans, ConcurrentDictionary<IWYUInfo, HashSet<string>> memo)
		{
			if (include.Resolved != null)
			{
				return ClosureAfterEditsOf(include.Resolved, plans, memo);
			}
			if (include.UnrecordedIncludes == null)
			{
				return include.UnrecordedSeenClosure?.Includes;
			}
			HashSet<string> closure = [];
			WalkAfterEdits(include.UnrecordedIncludes, plans, memo, closure, [include.UnrecordedIncludes]);
			return closure;
		}

		// ClosureAfterEditsOf, with the closures of includes without a record kept in unrecordedMemo, for a caller the plans hold still for
		internal static HashSet<string>? ClosureAfterEditsOf(IWYUIncludeEntry include, IReadOnlyDictionary<IWYUInfo, PlannedIncludeEdits> plans, ConcurrentDictionary<IWYUInfo, HashSet<string>> memo,
			Dictionary<List<IWYUIncludeEntry>, HashSet<string>?> unrecordedMemo)
		{
			if (include.Resolved != null || include.UnrecordedIncludes == null)
			{
				return ClosureAfterEditsOf(include, plans, memo);
			}
			if (!unrecordedMemo.TryGetValue(include.UnrecordedIncludes, out HashSet<string>? closure))
			{
				unrecordedMemo[include.UnrecordedIncludes] = closure = ClosureAfterEditsOf(include, plans, memo);
			}
			return closure;
		}

		internal static HashSet<string> ClosureAfterEditsOf(IWYUInfo root, IReadOnlyDictionary<IWYUInfo, PlannedIncludeEdits> plans, ConcurrentDictionary<IWYUInfo, HashSet<string>> memo)
		{
			if (memo.TryGetValue(root, out HashSet<string>? memoized))
			{
				return memoized;
			}
			HashSet<string> closure = [];
			WalkAfterEdits(IncludesAfterEditsOf(root, plans), plans, memo, closure, [root]);
			return memo.GetOrAdd(root, closure);
		}

		// What a file includes once this pass is written: its plan's result if the pass rewrites it, else its seen includes as written
		internal static List<IWYUIncludeEntry> IncludesAfterEditsOf(IWYUInfo info, IReadOnlyDictionary<IWYUInfo, PlannedIncludeEdits> plans)
		{
			if (!info.RewrittenThisPass || !plans.TryGetValue(info, out PlannedIncludeEdits? plan))
			{
				return info.IncludesSeenInFile;
			}
			List<IWYUIncludeEntry> includes = info.IncludesSeenInFile.FindAll(seen => !plan.Removed.Contains(seen.Full) || info.KeptForDependents?.Contains(seen.Full) == true);
			foreach (string added in plan.Added)
			{
				includes.Add(info.Includes.Find(need => need.Full == added) ?? info.UnspelledExternalIncludes?.Find(external => external.Full == added)
					?? info.IncludesSeenInFile.Find(seen => seen.Full == added) ?? info.UnspelledExternalIncludes?.Find(external => external.WrittenThrough?.Full == added)?.WrittenThrough
					?? new IWYUIncludeEntry { Full = added });
			}
			return includes;
		}

		private static void WalkAfterEdits(List<IWYUIncludeEntry> start, IReadOnlyDictionary<IWYUInfo, PlannedIncludeEdits> plans, ConcurrentDictionary<IWYUInfo, HashSet<string>> memo, HashSet<string> closure, HashSet<object> visited)
		{
			Stack<IWYUIncludeEntry> pending = new(start);
			while (pending.Count != 0)
			{
				IWYUIncludeEntry include = pending.Pop();
				closure.Add(include.Full);
				if (include.Resolved != null)
				{
					if (!visited.Add(include.Resolved))
					{
						continue;
					}
					if (memo.TryGetValue(include.Resolved, out HashSet<string>? reached))
					{
						closure.UnionWith(reached);
						continue;
					}
					foreach (IWYUIncludeEntry next in IncludesAfterEditsOf(include.Resolved, plans))
					{
						pending.Push(next);
					}
				}
				else if (include.UnrecordedIncludes != null)
				{
					if (visited.Add(include.UnrecordedIncludes))
					{
						foreach (IWYUIncludeEntry next in include.UnrecordedIncludes)
						{
							pending.Push(next);
						}
					}
				}
				else if (include.UnrecordedSeenClosure is { } unrecorded)
				{
					closure.UnionWith(unrecorded.Includes);
				}
			}
		}

		// What a kept include delivers to the prerequisite-carried test: what it reaches once this pass is written when the write knows that, since a carrier this pass rewrites delivers only what it still includes
		internal static HashSet<string>? GetKeptCarrierClosure(IWYUIncludeEntry entry, bool spelled, Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf,
			Func<IWYUIncludeEntry, HashSet<string>?> asWrittenClosureOf)
		{
			return postEditClosureOf != null ? postEditClosureOf(entry) : spelled ? asWrittenClosureOf(entry) : SeenClosureOf(entry, false);
		}

		// The block an add required before line is written in for GetAddsDeliveredByWrittenIncludes: addedBlock for an unconditional one
		internal static int? GetDeliverableAddBlock(int line, ConditionalIncludePlacement? placement, bool hasOtherPlacements, int addedBlock)
		{
			if (placement == null)
			{
				return addedBlock;
			}
			return placement.Opened.Length == 0 && !hasOtherPlacements && placement.Anchor >= 0 && placement.Anchor + 1 < line ? placement.Block : null;
		}

		// The unconditional adds an include the file still writes delivers, each with that supplier
		internal static List<(string Delivered, string Supplier)> GetAddsDeliveredByWrittenIncludes(IReadOnlyList<(IWYUIncludeEntry Entry, int Line, int Block)> adds,
			IReadOnlyList<(IWYUIncludeEntry Entry, int Line, int Block)> keptSpelled, Func<string, HashSet<string>?> closureOf, Func<string, int> writtenLineOf, int matchingHeaderLine = 0)
		{
			List<(string Delivered, string Supplier)> delivered = [];
			HashSet<string> dropped = new(StringComparer.Ordinal);
			foreach ((IWYUIncludeEntry add, int line, int block) in adds)
			{
				bool Delivers(IWYUIncludeEntry supplier, int supplierLine, int supplierBlock) =>
					supplier.Full != add.Full && supplierBlock == block && !dropped.Contains(supplier.Full) && closureOf(supplier.Full)?.Contains(add.Full) == true
						&& !add.Before.Any(before => before != add.Full && before != supplier.Full && writtenLineOf(before) is int beforeLine && beforeLine > 0 && beforeLine < supplierLine
							&& closureOf(before)?.Contains(add.Full) != true);
				string? found = null;
				foreach ((IWYUIncludeEntry supplier, int supplierLine, int supplierBlock) in keptSpelled)
				{
					if (supplierLine < line && Delivers(supplier, supplierLine, supplierBlock))
					{
						found = supplier.Full;
						break;
					}
				}
				if (found == null)
				{
					foreach ((IWYUIncludeEntry supplier, int supplierLine, int supplierBlock) in adds)
					{
						if (supplierLine > line)
						{
							break;
						}
						// Another add delivers it only written above its required line, as it would have to be to excuse it, and as it has to be once spelled
						if (IsAddWrittenAboveRequiredLine(0, false, line, matchingHeaderLine) && Delivers(supplier, supplierLine, supplierBlock))
						{
							found = supplier.Full;
							break;
						}
					}
				}
				if (found != null)
				{
					dropped.Add(add.Full);
					delivered.Add((add.Full, found));
				}
			}
			return delivered;
		}

		// Whether an unspelled need kept only as a prerequisite (its Before rows) is delivered, in order, by the kept spelled includes that deliver what it precedes
		internal static bool IsPrerequisiteCarriedByKeptIncludes(IWYUIncludeEntry need, IReadOnlyDictionary<string, int> spelledLines, IReadOnlyCollection<string> keptPaths,
			Func<string, HashSet<string>?> closureOfKept, Func<string, bool> isPlacedCarrier)
		{
			if (spelledLines.ContainsKey(need.Full) || !need.Before.Any(before => before != need.Full))
			{
				return false;
			}
			bool carried = false;
			foreach (string kept in keptPaths)
			{
				if (kept == need.Full)
				{
					continue;
				}
				HashSet<string>? closure = closureOfKept(kept);
				bool entersNeed = closure?.Contains(need.Full) == true;
				if (!entersNeed && closure != null && need.Before.Any(before => before != need.Full && closure.Contains(before)))
				{
					return false;
				}
				carried |= entersNeed && spelledLines.ContainsKey(kept) && isPlacedCarrier(kept);
			}
			return carried && !need.Before.Any(before => before != need.Full && keptPaths.Contains(before));
		}

		// Whether a need the unit never entered must precede external needs that the file's own as-written spellings above its required line deliver
		internal static bool IsUnenteredNeedAheadOfKeptExternals(IWYUInfo info, IWYUIncludeEntry need, IReadOnlyDictionary<string, int> spelledLines, ref HashSet<string>? enteredAsWritten)
		{
			if (need.Before.Length == 0 || info.KeptAsWritten == null || spelledLines.ContainsKey(need.Full) || !info.KeptAsWritten.Any(kept => spelledLines.TryGetValue(kept, out int line) && (need.RequiredBeforeLine == 0 || line < need.RequiredBeforeLine)) || !need.Before.Any(before => info.KeptAsWritten.Contains(before) || info.UnspelledExternalIncludes?.Exists(external => external.Full == before) == true))
			{
				return false;
			}
			if (enteredAsWritten == null)
			{
				enteredAsWritten = new HashSet<string>(StringComparer.Ordinal);
				CalculateTransitive(info, info, enteredAsWritten, null, true, false);
			}
			return !enteredAsWritten.Contains(need.Full);
		}

		// The needs in decision order: a need whose closure supplies another comes first, so the result never depends on record order
		internal static List<IWYUIncludeEntry> ExcusersFirst(List<IWYUIncludeEntry> needs) => [.. needs.OrderByDescending(need => SeenClosureOf(need, false)?.Count ?? 0)];

		// The unplaced includes that cannot supply a forward declaration used under useChains
		internal static IReadOnlySet<string> GetUnplacedForForward(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, IReadOnlyDictionary<string, int> spelledLines, IReadOnlySet<string> unplaced, int[][]? useChains,
			IReadOnlyDictionary<string, (ConditionElement[] Chain, int OpeningLine)>? keptConditionalAdds = null)
		{
			bool conditionalUse = useChains is { Length: > 0 } && useChains.All(chainLines => chainLines.Length != 0);
			HashSet<string>? result = null;
			foreach (string full in unplaced)
			{
				if (spelledLines.TryGetValue(full, out int line)
					? IsInEveryUseBranch(lines, conditionalBlocks, parents, conditionalBlocks[line - 1], useChains)
					: conditionalUse && keptConditionalAdds != null && keptConditionalAdds.TryGetValue(full, out (ConditionElement[] Chain, int OpeningLine) add)
						&& useChains!.All(chainLines => GetConditionChain(lines, conditionalBlocks, parents, 0, chainLines) is { } useChain
							&& IsConditionImpliedByUse(lines, add.Chain, add.OpeningLine, useChain, chainLines.Max())))
				{
					(result ??= [.. unplaced]).Remove(full);
				}
			}
			return (IReadOnlySet<string>?)result ?? unplaced;
		}

		// Whether a line in block is active for every use: block is the top level, or its condition chain is implied by each of useChains
		internal static bool IsInEveryUseBranch(IReadOnlyList<string> lines, int[] conditionalBlocks, IReadOnlyList<int> parents, int block, int[][]? useChains)
		{
			if (block == 0)
			{
				return true;
			}
			return useChains is { Length: > 0 } && useChains.All(chainLines => chainLines.Length != 0)
				&& GetBlockConditionChain(lines, conditionalBlocks, parents, block, out int openingLine) is { } chain
				&& useChains.All(chainLines => GetConditionChain(lines, conditionalBlocks, parents, 0, chainLines) is { } useChain
					&& IsConditionImpliedByUse(lines, chain, openingLine, useChain, chainLines.Max()));
		}

		// Whether a kept include is written before the forward declaration's use. writtenLineOf gives the line a spelled include sits at, or the line an add is written above
		internal static bool IsBeforeForwardUse(IWYUInfo info, IWYUForwardEntry forwardDeclaration, string full, Func<string, int>? writtenLineOf)
		{
			bool spelled = info.IncludesSeenInFile.Exists(seen => seen.Full == full);
			if (forwardDeclaration.UseLine == 0 || writtenLineOf == null)
			{
				return spelled;
			}
			int line = writtenLineOf(full);
			return line == 0 ? spelled : line <= forwardDeclaration.UseLine;
		}

		// The 1-based line an unconditional add required before requiredBeforeLine is written above
		internal static int GetRequiredAddWrittenAboveLine(IReadOnlyList<string> lines, int requiredBeforeLine, int addFloorLine) =>
			Math.Max(GetRequiredIncludeAnchor(lines, requiredBeforeLine) + 2, addFloorLine + 1);

		// The line a kept include is written at, 0 when unknown
		internal static int GetKeptIncludeWrittenLine(string full, IReadOnlyDictionary<string, int> spelledLines,
			IReadOnlyDictionary<string, (ConditionElement[] Chain, int OpeningLine)>? keptConditionalAdds, Func<string, int> requiredAddWrittenLineOf)
		{
			return spelledLines.TryGetValue(full, out int spelledLine) ? spelledLine
				: keptConditionalAdds != null && keptConditionalAdds.TryGetValue(full, out (ConditionElement[] Chain, int OpeningLine) conditionalAdd) ? conditionalAdd.OpeningLine
				: requiredAddWrittenLineOf(full);
		}

		// unplaced with every include of the file not written before the forward declaration's use, which supplies it nothing
		internal static IReadOnlySet<string> GetUnplacedForForwardUse(IWYUInfo info, IWYUForwardEntry forwardDeclaration, IReadOnlySet<string> unplaced, Func<string, int>? writtenLineOf)
		{
			HashSet<string>? result = null;
			foreach (string full in info.Includes.Select(include => include.Full).Concat(info.IncludesSeenInFile.Select(seen => seen.Full)))
			{
				if (!unplaced.Contains(full) && !IsBeforeForwardUse(info, forwardDeclaration, full, writtenLineOf))
				{
					(result ??= [.. unplaced]).Add(full);
				}
			}
			return (IReadOnlySet<string>?)result ?? unplaced;
		}

		// True if a spelled include kept once the forward declarations were planned (a wrapper opener kept whole) is, or reaches in its as-written closure, a file that declares the forward declaration's entity, and is written before the use
		internal static bool IsProvidedByKeptSpelledInclude(IWYUInfo info, IWYUForwardEntry forwardDeclaration, IEnumerable<IWYUIncludeEntry> kept, Func<string, int> spelledLineOf,
			Func<IWYUIncludeEntry, HashSet<string>?> asWrittenClosureOf)
		{
			return forwardDeclaration.Providers != null && kept.Any(seen => IsBeforeForwardUse(info, forwardDeclaration, seen.Full, spelledLineOf)
				&& (forwardDeclaration.Providers.Contains(seen.Full) || asWrittenClosureOf(seen)?.Overlaps(forwardDeclaration.Providers) == true));
		}

		// True if a kept include of the file is, or reaches in its seen closure, a file that declares the forward declaration's entity before the use. keptSeen holds the seen includes the file keeps beyond its needs (a carrier, a pragma)
		internal static bool IsProvidedByKeptInclude(IWYUInfo info, IWYUForwardEntry forwardDeclaration, IReadOnlySet<string>? unplaced = null,
			Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf = null, IReadOnlySet<string>? keptIncludePaths = null, ICollection<string>? keptSeen = null)
		{
			if (forwardDeclaration.Providers == null)
			{
				return false;
			}
			if (keptSeen != null && info.IncludesSeenInFile.Exists(seen => keptSeen.Contains(seen.Full) && (unplaced == null || !unplaced.Contains(seen.Full))
				&& (forwardDeclaration.Providers.Contains(seen.Full) || (postEditClosureOf != null ? postEditClosureOf(seen) : SeenClosureOf(seen, false))?.Overlaps(forwardDeclaration.Providers) == true)))
			{
				return true;
			}
			foreach (string provider in forwardDeclaration.Providers)
			{
				if (info.Includes.Exists(include => include.Full == provider && (unplaced == null || !unplaced.Contains(include.Full)) && (postEditClosureOf == null || keptIncludePaths?.Contains(include.Full) != false))
					|| IsSuppliedByKeptInclude(info, provider, false, unplaced, postEditClosureOf, keptIncludePaths))
				{
					return true;
				}
			}
			return false;
		}

		// The spelling of file relative to the first of its module's include paths that holds it; null without a module or such a path
		static string? GetModuleIncludeSpelling(IWYUInfo file)
		{
			if (file.Module == null)
			{
				return null;
			}
			return GetIncludeSpelling(file.File, file.Module.PublicIncludePaths.Union(file.Module.InternalIncludePaths).Union(file.Module.PrivateIncludePaths).Union(file.Module.PublicSystemIncludePaths).Select(dir => dir.FullName));
		}

		// The spelling of file relative to the first of includePaths that holds it; null when none does
		internal static string? GetIncludeSpelling(string file, IEnumerable<string> includePaths)
		{
			foreach (string includePath in includePaths)
			{
				string dirPath = includePath.Replace('\\', '/');
				if (file.Length > dirPath.Length && file[dirPath.Length] == '/' && file.StartsWith(dirPath, StringComparison.Ordinal))
				{
					return file.Substring(dirPath.Length + 1);
				}
			}
			return null;
		}

		// The include a source file adds for a forward declaration none of its kept includes supplies, in place of the declaration: the first of the row's providers, in the row's order, other than the file that spellingOf gives a spelling (a header of a module)
		internal static (string Full, string Quoted)? GetForwardProviderInclude(IWYUInfo info, IWYUForwardEntry forwardDeclaration, Func<string, string?> spellingOf, out string? notAddedReason)
		{
			notAddedReason = null;
			if (forwardDeclaration.ConditionChains is { Length: > 0 } useChains && useChains.All(chain => chain.Length != 0))
			{
				notAddedReason = "every use is conditional";
				return null;
			}
			foreach (string provider in forwardDeclaration.Providers ?? [])
			{
				if (provider != info.File && spellingOf(provider) is string printable)
				{
					return (provider, $"\"{printable}\"");
				}
			}
			notAddedReason = "the .wio row has no includable provider";
			return null;
		}

		// True for a namespace declaration with no member
		internal static bool IsMemberlessNamespaceDeclaration(string printable)
		{
			ReadOnlySpan<char> rest = printable.AsSpan().Trim();
			int opened = 0;
			while (rest.StartsWith("namespace", StringComparison.Ordinal) && rest.Length > "namespace".Length && Char.IsWhiteSpace(rest["namespace".Length]))
			{
				rest = rest.Slice("namespace".Length).TrimStart();
				int brace = rest.IndexOf('{');
				if (brace <= 0 || rest.Slice(0, brace).Trim().IsEmpty)
				{
					return false;
				}
				foreach (char c in rest.Slice(0, brace).Trim())
				{
					if (!Char.IsLetterOrDigit(c) && c != '_' && c != ':')
					{
						return false;
					}
				}
				rest = rest.Slice(brace + 1).TrimStart();
				++opened;
			}
			if (opened == 0)
			{
				return false;
			}
			for (int closed = 0; closed < opened; ++closed)
			{
				if (!rest.StartsWith("}", StringComparison.Ordinal))
				{
					return false;
				}
				rest = rest.Slice(1).TrimStart();
			}
			return rest.IsEmpty;
		}

		// Supplies a forward use no kept include supplies, in a source file or of a namespace with no member (IsMemberlessNamespaceDeclaration), with the include of the row's provider (GetForwardProviderInclude)
		internal static bool AddForwardProviderInclude(IWYUInfo info, IWYUForwardEntry forwardDeclaration, Func<string, string?> spellingOf, SortedSet<string> cleanedupIncludes,
			Dictionary<string, string> cleanedupIncludePaths, HashSet<string> keptIncludePaths, ILogger? logger, StringBuilder? explain = null)
		{
			if (GetForwardProviderInclude(info, forwardDeclaration, spellingOf, out string? notAddedReason) is (string providerFull, string providerQuoted))
			{
				cleanedupIncludes.Add(providerQuoted);
				cleanedupIncludePaths.TryAdd(providerQuoted, providerFull);
				keptIncludePaths.Add(providerFull);
				explain?.AppendLine($"  forward-provider {forwardDeclaration.Printable} -> {providerQuoted}");
				return true;
			}
			logger?.LogWarning("{IWYUFilePath} - Unsatisfiable forward use at line {UseLine} ({Reason}): {ForwardDeclaration} is not supplied by a kept include and no include is added for it",
				info.File, forwardDeclaration.UseLine, notAddedReason, forwardDeclaration.Printable);
			explain?.AppendLine($"  forward-unsatisfiable {forwardDeclaration.Printable} ({notAddedReason})");
			return false;
		}

		// Keeps the first seen include that is or reaches, after this pass's removals, a file declaring the forward declaration's entity; false if none
		internal static bool KeepSeenProvider(IWYUInfo info, IWYUForwardEntry forwardDeclaration, SortedSet<string> cleanedupIncludes, Dictionary<string, string> cleanedupIncludePaths, IReadOnlySet<string>? unplaced = null,
			Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf = null)
		{
			if (forwardDeclaration.Providers == null)
			{
				return false;
			}
			foreach (string provider in forwardDeclaration.Providers)
			{
				IWYUIncludeEntry? seen = info.IncludesSeenInFile.Find(entry => entry.Full == provider && (unplaced == null || !unplaced.Contains(entry.Full)));
				if (seen != null)
				{
					string quotedPrintable = seen.System ? $"<{seen.Printable}>" : $"\"{seen.Printable}\"";
					cleanedupIncludes.Add(quotedPrintable);
					cleanedupIncludePaths.TryAdd(quotedPrintable, seen.Full);
					return true;
				}
				if (KeepSeenCarrier(info, provider, false, cleanedupIncludes, cleanedupIncludePaths, unplaced, postEditClosureOf))
				{
					return true;
				}
			}
			return false;
		}

		// True for a forwarding header, one whose file name without extension ends in "Fwd", eg. RHIFwd.h
		internal static bool IsForwardingHeaderName(string full) => Path.GetFileNameWithoutExtension(full).EndsWith("Fwd", StringComparison.Ordinal);

		// In a header, keeps the first seen include of a forwarding header (IsForwardingHeaderName) that the row's providers name as declaring the forward declaration's entity, so the header goes on including it instead of writing the declaration
		internal static bool KeepSeenForwardingHeader(IWYUInfo info, IWYUForwardEntry forwardDeclaration, SortedSet<string> cleanedupIncludes, Dictionary<string, string> cleanedupIncludePaths, IReadOnlySet<string>? unplaced = null)
		{
			if (info.IsCpp || forwardDeclaration.Providers == null)
			{
				return false;
			}
			IWYUIncludeEntry? seen = info.IncludesSeenInFile.Find(entry => IsForwardingHeaderName(entry.Full) && forwardDeclaration.Providers.Contains(entry.Full) && (unplaced == null || !unplaced.Contains(entry.Full)));
			if (seen == null)
			{
				return false;
			}
			string quotedPrintable = seen.System ? $"<{seen.Printable}>" : $"\"{seen.Printable}\"";
			cleanedupIncludes.Add(quotedPrintable);
			cleanedupIncludePaths.TryAdd(quotedPrintable, seen.Full);
			return true;
		}

		// Keeps the first seen include whose closure, after this pass's removals, reaches the include target or supplies the forward declaration; false if none
		internal static bool KeepSeenCarrier(IWYUInfo info, string target, bool forwardDeclaration, SortedSet<string> cleanedupIncludes, Dictionary<string, string> cleanedupIncludePaths, IReadOnlySet<string>? unplaced = null,
			Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf = null, Func<IWYUIncludeEntry, string, bool>? forwardAfterEdits = null)
		{
			HashSet<object> visited = [info];
			foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
			{
				if (unplaced != null && unplaced.Contains(seen.Full))
				{
					continue;
				}
				if (forwardDeclaration && forwardAfterEdits != null ? forwardAfterEdits(seen, target) :
					postEditClosureOf != null && !forwardDeclaration ? postEditClosureOf(seen)?.Contains(target) == true :
					(seen.Resolved != null && CarriesThroughSeen(seen.Resolved, target, forwardDeclaration, visited)) ||
					(seen.UnrecordedIncludes != null && CarriesThroughUnrecorded(seen.UnrecordedIncludes, target, forwardDeclaration, visited)))
				{
					string quotedPrintable = seen.System ? $"<{seen.Printable}>" : $"\"{seen.Printable}\"";
					cleanedupIncludes.Add(quotedPrintable);
					cleanedupIncludePaths.TryAdd(quotedPrintable, seen.Full);
					return true;
				}
			}
			return false;
		}

		// A kept ThirdParty/toolchain include the file does not spell keeps the seen include it arrives through
		internal static void KeepUnspelledExternalInclude(IWYUInfo info, IWYUIncludeEntry external, SortedSet<string> cleanedupIncludes, Dictionary<string, string> cleanedupIncludePaths,
			Func<IWYUIncludeEntry, HashSet<string>?>? postEditClosureOf = null, IReadOnlySet<string>? keptIncludePaths = null, Func<IWYUIncludeEntry, HashSet<string>?>? asWrittenClosureOf = null,
			IReadOnlySet<string>? readAfterUse = null)
		{
			if (IsSuppliedByKeptInclude(info, external.Full, false, readAfterUse, postEditClosureOf, keptIncludePaths)
				|| KeepSeenCarrier(info, external.Full, false, cleanedupIncludes, cleanedupIncludePaths, readAfterUse, postEditClosureOf))
			{
				return;
			}
			// The records show the path it arrived on and none is left
			if (asWrittenClosureOf == null || !info.IncludesSeenInFile.Exists(seen => asWrittenClosureOf(seen)?.Contains(external.Full) == true))
			{
				HashSet<string> before = [];
				CollectHeadersWithoutWio(info.IncludesSeenInFile, false, before, [info]);
				HashSet<string> after = [];
				HashSet<IWYUInfo> visited = [info];
				// The plan and the write count only the needs written; a need dropped reaches nothing, and one read after the use reaches nothing before it
				CollectHeadersWithoutWio(info.Includes.FindAll(include => (keptIncludePaths == null || keptIncludePaths.Contains(include.Full))
					&& readAfterUse?.Contains(include.Full) != true), true, after, visited);
				CollectHeadersWithoutWio(info.IncludesSeenInFile.FindAll(seen => cleanedupIncludePaths.ContainsValue(seen.Full) && readAfterUse?.Contains(seen.Full) != true), true, after, visited);
				if (before.IsSubsetOf(after))
				{
					return;
				}
			}
			IWYUIncludeEntry written = WrittenEntryOf(info, external);
			string quotedPrintable = written.System ? $"<{written.Printable}>" : $"\"{written.Printable}\"";
			cleanedupIncludes.Add(quotedPrintable);
			cleanedupIncludePaths.TryAdd(quotedPrintable, written.Full);
		}

		// What an unspelled external need is added as: the Unreal header it is written through, unless that header reaches the file itself
		internal static IWYUIncludeEntry WrittenEntryOf(IWYUInfo info, IWYUIncludeEntry external) =>
			external.WrittenThrough is IWYUIncludeEntry through && through.Full != info.File && SeenClosureOf(through, false)?.Contains(info.File) != true ? through : external;

		private static void CollectHeadersWithoutWio(List<IWYUIncludeEntry> includes, bool afterPass, HashSet<string> headers, HashSet<IWYUInfo> visited)
		{
			foreach (IWYUIncludeEntry include in includes)
			{
				if (include.Resolved == null)
				{
					headers.Add(include.Full);
				}
				else if (visited.Add(include.Resolved))
				{
					IWYUInfo included = include.Resolved;
					List<IWYUIncludeEntry> next = afterPass && included.Projected ? [.. included.IncludesSeenInFile.Where(entry => included.RecommendedIncludePaths.Contains(entry.Full)), .. included.Includes] : included.IncludesSeenInFile;
					CollectHeadersWithoutWio(next, afterPass, headers, visited);
				}
			}
		}

		private static bool CarriesThroughSeen(IWYUInfo info, string target, bool forwardDeclaration, HashSet<object> visited)
		{
			if (!visited.Add(info))
			{
				return false;
			}
			if (forwardDeclaration && info.ForwardDeclarations.Exists(entry => (entry.Present || info.Projected) && entry.Printable == target))
			{
				return true;
			}
			IEnumerable<IWYUIncludeEntry> walked = info.Projected ? info.IncludesSeenInFile.Concat(info.Includes) : info.IncludesSeenInFile;
			foreach (IWYUIncludeEntry include in walked)
			{
				// The planned closure: a seen include its plan keeps beyond the needs (a carrier, a pragma) still carries, as the write sees it
				if (info.IsPendingRemoval(include.Full))
				{
					continue;
				}
				if ((!forwardDeclaration && include.Full == target) || (include.Resolved != null && CarriesThroughSeen(include.Resolved, target, forwardDeclaration, visited)) ||
					(include.UnrecordedIncludes != null && CarriesThroughUnrecorded(include.UnrecordedIncludes, target, forwardDeclaration, visited)))
				{
					return true;
				}
			}
			return false;
		}

		private static bool CarriesThroughUnrecorded(List<IWYUIncludeEntry> includes, string target, bool forwardDeclaration, HashSet<object> visited)
		{
			if (!visited.Add(includes))
			{
				return false;
			}
			foreach (IWYUIncludeEntry include in includes)
			{
				if ((!forwardDeclaration && include.Full == target) || (include.Resolved != null && CarriesThroughSeen(include.Resolved, target, forwardDeclaration, visited)) ||
					(include.UnrecordedIncludes != null && CarriesThroughUnrecorded(include.UnrecordedIncludes, target, forwardDeclaration, visited)))
				{
					return true;
				}
			}
			return false;
		}

		private static int CompareFiles(Dictionary<string, IWYUInfo> infos, HashSet<string> validPaths, Dictionary<string, UEBuildModule> pathToModule, Dictionary<string, UEBuildModule> nameToModule, string platformHeaderName, ILogger logger)
		{
			logger.LogInformation($"Comparing code files...");
			Dictionary<string, IWYUInfo> skippedHeaders = [];
			logger.LogInformation($"Parsing seen headers not supporting being compiled...");
			Parallel2.ForEach(infos.Values, info =>
			{
				foreach (IWYUIncludeEntry include in info.IncludesSeenInFile)
				{
					if (include.Resolved == null && !infos.TryGetValue(include.Full, out include.Resolved))
					{
						lock (skippedHeaders)
						{
							if (!skippedHeaders.TryGetValue(include.Full, out include.Resolved))
							{
								skippedHeaders.Add(include.Full, include.Resolved = new() { File = include.Full });
							}
						}
					}
				}
			});
			ParseSkippedHeaders(skippedHeaders, infos, pathToModule, nameToModule, platformHeaderName);
			ConcurrentDictionary<string, long> allSeenIncludes = new();
			List<ValueTuple<IWYUInfo, HashSet<string>>> infosToCompare = [];
			logger.LogInformation($"Generating transitive seen include lists...");
			Parallel2.ForEach(infos.Values, info =>
			{
				if (!IsValidForUpdate(info, validPaths, false) || info.File.EndsWith(".h", StringComparison.Ordinal))
				{
					return;
				}
				HashSet<string> seenTransitiveIncludes = [];
				CalculateTransitive(info, info, seenTransitiveIncludes, null, true, false);
				lock (infosToCompare)
				{
					infosToCompare.Add(new(info, seenTransitiveIncludes));
				}
				foreach (string include in seenTransitiveIncludes.Union(info.TransitiveIncludes))
				{
					allSeenIncludes.TryAdd(include, 0);
				}
			});
			ConcurrentDictionary<string, long> fileToSize = new(allSeenIncludes);
			logger.LogInformation($"Reading file sizes...");
			Parallel2.ForEach(allSeenIncludes, info =>
			{
				fileToSize[info.Key] = (new FileInfo(info.Key)).Length;
			});
			logger.LogInformation($"Calculate total amount of bytes included per file...");
			List<ValueTuple<long, IWYUInfo>> byteSizeDiffList = [];
			Parallel2.ForEach(infosToCompare, kvp =>
			{
				long diff = kvp.Item2.Sum(include => fileToSize[include]) - kvp.Item1.TransitiveIncludes.Sum(include => fileToSize[include]);
				lock (byteSizeDiffList)
				{
					byteSizeDiffList.Add(new(diff, kvp.Item1));
				}
			});
			// List.Sort is unstable, so add a tiebreaker for determinism
			byteSizeDiffList.Sort((a, b) => a.Item1 == b.Item1 ? a.Item2.File.CompareTo(b.Item2.File, StringComparison.Ordinal) : b.Item1.CompareTo(a.Item1));
			int printCount = 20;
			logger.LogInformation("");
			logger.LogInformation("Top {PrintCount} most reduction in bytes parsed by compiler frontend", printCount);
			logger.LogInformation("----------------------------------------------------------");
			int end = Math.Min(20, byteSizeDiffList.Count);
			int longestName = byteSizeDiffList.Take(end).Select(item => Path.GetFileName(item.Item2.File).Length).DefaultIfEmpty(0).Max();
			for (int i = 0; i != end; ++i)
			{
				long saved = byteSizeDiffList[i].Item1;
				IWYUInfo file = byteSizeDiffList[i].Item2;
				long optimizedSize = file.TransitiveIncludes.Sum(include => fileToSize[include]);
				float percent = 100.0f - (((float)optimizedSize) / (optimizedSize + saved) * 100.0f);
				string name = Path.GetFileName(file.File);
				logger.LogInformation("{PaddedIWYUFilePath}   {OriginalSize} -> {OptimizedSize}  (Saved {SavedBytes} or {Percent:0.0}%)",
					name.PadRight(longestName),
					StringUtils.FormatBytesString(optimizedSize + saved).PadRight(8),
					StringUtils.FormatBytesString(optimizedSize).PadRight(8),
					StringUtils.FormatBytesString(saved).PadRight(7),
					percent);
			}
			logger.LogInformation("");
			DirectoryReference iwyuDir = DirectoryReference.Combine(Unreal.EngineDirectory, "Intermediate", "IWYU");
			Directory.CreateDirectory(iwyuDir.FullName);
			string resultFile = DirectoryReference.Combine(iwyuDir, "CompareToplist.txt").FullName;
			File.WriteAllLines(resultFile, byteSizeDiffList.Take(200).Select(item => item.Item2.File));
			logger.LogInformation("Sorted top list written to {ResultPath} (Can be used as input to -PathToUpdateFile=<file>)", resultFile);
			return 0;
		}

		static void ExportMetadata(string outputPath, Dictionary<string, IWYUInfo> infos, Dictionary<string, UEBuildModule> nameToModule, List<string> systemPaths, TargetDescriptor target, string deprecationTag)
		{
			using FileStream stream = new(outputPath, FileMode.Create);
			using Utf8JsonWriter writer = new(stream, new JsonWriterOptions { Indented = false });
			void WriteStrings(string name, IEnumerable<string> values)
			{
				writer.WriteStartArray(name);
				foreach (string value in values)
				{
					writer.WriteStringValue(value);
				}
				writer.WriteEndArray();
			}
			writer.WriteStartObject();
			// Header
			writer.WriteNumber("Version", 1);
			writer.WriteString("TargetName", target.Name);
			writer.WriteString("Platform", target.Platform.ToString());
			writer.WriteString("Configuration", target.Configuration.ToString());
			writer.WriteString("EngineDir", Unreal.EngineDirectory.FullName);
			writer.WriteString("DeprecationDefine", deprecationTag);
			writer.WriteStartObject("Modules");
			foreach (KeyValuePair<string, UEBuildModule> kvp in nameToModule.OrderBy(kvp => kvp.Key, StringComparer.Ordinal))
			{
				UEBuildModule module = kvp.Value;
				writer.WriteStartObject(kvp.Key);
				writer.WriteString(nameof(module.Name), module.Name);
				writer.WriteString("Directory", module.ModuleDirectory.FullName);
				writer.WriteString("IWYUSupport", module.Rules.IWYUSupport.ToString());
				WriteStrings("PublicDependencies", module.Rules.PublicDependencyModuleNames);
				WriteStrings("PrivateDependencies", module.Rules.PrivateDependencyModuleNames);
				writer.WriteEndObject();
			}
			writer.WriteEndObject();
			writer.WriteStartObject("Files");
			foreach (KeyValuePair<string, IWYUInfo> kvp in infos.OrderBy(kvp => kvp.Key, StringComparer.Ordinal))
			{
				IWYUInfo info = kvp.Value;
				writer.WriteStartObject(kvp.Key);
				writer.WriteString("File", info.File);
				writer.WriteString("Module", info.Module?.Name ?? "");
				writer.WriteBoolean("IsCpp", info.IsCpp);
				// Includes (IWYU recommended)
				writer.WriteStartArray("Includes");
				foreach (IWYUIncludeEntry include in info.Includes.OrderBy(include => include.Full, StringComparer.Ordinal))
				{
					writer.WriteStartObject();
					writer.WriteString("Full", include.Full);
					writer.WriteString("Printable", include.Printable);
					WriteStrings("Reasons", include.Reasons);
					writer.WriteBoolean("System", include.System);
					writer.WriteBoolean("InsideDecl", include.InsideDecl);
					writer.WriteString("ResolvedModule", include.Resolved?.Module?.Name ?? "");
					writer.WriteEndObject();
				}
				writer.WriteEndArray();
				writer.WriteStartArray("IncludesSeenInFile");
				foreach (IWYUIncludeEntry seen in info.IncludesSeenInFile)
				{
					writer.WriteStartObject();
					writer.WriteString("Full", seen.Full);
					writer.WriteString("Printable", seen.Printable);
					writer.WriteBoolean("System", seen.System);
					writer.WriteEndObject();
				}
				writer.WriteEndArray();
				writer.WriteStartArray("ForwardDeclarations");
				foreach (IWYUForwardEntry fwd in info.ForwardDeclarations)
				{
					writer.WriteStartObject();
					writer.WriteString("Printable", fwd.Printable);
					writer.WriteBoolean("Present", fwd.Present);
					writer.WriteEndObject();
				}
				writer.WriteEndArray();
				// Missing includes
				writer.WriteStartArray("MissingIncludes");
				foreach (IWYUMissingInclude missing in info.MissingIncludes)
				{
					writer.WriteStartObject();
					writer.WriteString("Full", missing.Full);
					writer.WriteEndObject();
				}
				writer.WriteEndArray();
				writer.WriteEndObject();
			}
			writer.WriteEndObject();
			// System paths
			WriteStrings("SystemPaths", systemPaths);
			writer.WriteEndObject();
		}
	}
}
