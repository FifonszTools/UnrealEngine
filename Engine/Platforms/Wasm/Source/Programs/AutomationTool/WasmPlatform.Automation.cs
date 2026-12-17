// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using AutomationTool;
using EpicGames.Core;
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using UnrealBuildBase;
using UnrealBuildTool;
using Microsoft.Extensions.Logging;

public class WasmPlatform : Platform
{
	const string SettingsSection = "/Script/WasmPlatformEditor.WasmTargetSettings";

	public WasmPlatform()
		: base(UnrealTargetPlatform.Wasm)
	{
	}

	/// <summary>The staged folder is the site as it is: PostStagingFileCopy wrote its lists, and -archive copies it</summary>
	public override void Package(ProjectParams Params, DeploymentContext SC, int WorkingCL)
	{
	}

	/// <summary>wasm-manifest.json and wasm-cache.json, from the files staging copied (uewasm stage lists)</summary>
	public override void PostStagingFileCopy(ProjectParams Params, DeploymentContext SC)
	{
		IProcessResult Result = RunUewasm($"stage lists --stage \"{SC.StageDirectory}\"", ERunOptions.Default);
		if (Result.ExitCode != 0)
		{
			throw new AutomationException("Wasm: uewasm stage lists failed on {0} (exit code {1})", SC.StageDirectory, Result.ExitCode);
		}
	}

	public override IProcessResult RunClient(ERunOptions ClientRunFlags, string ClientApp, string ClientCmdLine, ProjectParams Params)
	{
		throw new AutomationException("Wasm: -run serves the staged folder: BuildCookRun -platform=Wasm ... -stage -run");
	}

	/// <summary>
	/// Serves the staged folder with uewasm serve and opens the page with the run's arguments. The run ends with the game (its
	/// exit code) or 10 s after the page's tab closes; the page's console lines are the client output UAT reads.
	/// </summary>
	public override IProcessResult RunClient(ERunOptions ClientRunFlags, string ClientApp, string ClientCmdLine, ProjectParams Params, DeploymentContext SC)
	{
		// The page's cache belongs to its origin, so the same port every run keeps it; a busy port falls through to the next ones
		ConfigHierarchy Config = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, DirectoryReference.FromFile(Params.RawProjectPath), UnrealTargetPlatform.Wasm);
		int Port = Config.GetInt32(SettingsSection, "DeployServerPort", out int Configured) ? Configured : 0;

		// UAT's switches for a native client mean nothing in a browser
		string PageArgs = String.Join(" ", Regex.Matches(ClientCmdLine ?? "", "(?:[^\\s\"]+|\"[^\"]*\")+")
			.Select(x => x.Value)
			.Where(x => !x.StartsWith("-project=", StringComparison.OrdinalIgnoreCase) && !x.Equals("-Messaging", StringComparison.OrdinalIgnoreCase)
				&& !x.Equals("-CrashForUAT", StringComparison.OrdinalIgnoreCase)));
		string Page = "index.html?ue-session=1" + (String.IsNullOrWhiteSpace(PageArgs) ? "" : "&args=" + Uri.EscapeDataString(PageArgs));

		string Arguments = $"serve --root \"{SC.StageDirectory}\" --port {Port} --port-tries 10 --open \"{Page}\" --exit-after-session 10 --game-run";
		return RunUewasm(Arguments, ClientRunFlags | ERunOptions.NoWaitForExit);
	}

	/// <summary>Runs Build/Tools/uewasm with UE_WASM_PYTHON, else the engine's Python, else python on PATH</summary>
	static IProcessResult RunUewasm(string Arguments, ERunOptions Options)
	{
		DirectoryReference Tools = DirectoryReference.Combine(Unreal.EngineDirectory, "Platforms", "Wasm", "Build", "Tools");
		string Python = Environment.GetEnvironmentVariable("UE_WASM_PYTHON");
		if (String.IsNullOrWhiteSpace(Python))
		{
			FileReference Engine = EnginePythonLocation.GetHostInterpreter();
			Python = Engine != null && FileReference.Exists(Engine) ? Engine.FullName : (OperatingSystem.IsWindows() ? "python" : "python3");
		}
		// -B: no bytecode caches in the engine tree
		return Run(Python, "-B -m uewasm " + Arguments, null, Options, WorkingDir: Tools.FullName);
	}

	public override List<FileReference> GetExecutableNames(DeploymentContext SC)
	{
		List<FileReference> ExecutableNames = new List<FileReference>();
		ExecutableNames.Add(FileReference.Combine(SC.ProjectRoot, "Binaries", "Wasm", SC.ShortProjectName));
		return ExecutableNames;
	}

	// --------------------------------------------------------------------------------
	// CookCommand.Automation.cs

	public override string GetCookPlatform(bool bDedicatedServer, bool bIsClientOnly)
	{
		return "Wasm";
	}

	// --------------------------------------------------------------------------------
	// CopyBuildToStagingDirectory.Automation.cs

	public override void GetFilesToDeployOrStage(ProjectParams Params, DeploymentContext SC)
	{
		StagePage(Params, SC);

		// Only the staged targets' receipts: <Project>/Binaries/Wasm can hold other configurations, and the page runs the first game script it lists.
		// A content-only project stages UnrealGame from the engine's binaries; the page loads them from <Project>/Binaries/Wasm (host-contract.json stage.binaries).
		StagedDirectoryReference Binaries = new StagedDirectoryReference($"{SC.ShortProjectName}/Binaries/Wasm");
		foreach (StageTarget Target in SC.StageTargets)
		{
			foreach (BuildProduct Product in Target.Receipt.BuildProducts)
			{
				string Extension = Product.Path.GetExtension();
				if (Extension == ".js" || Extension == ".wasm" || Extension == ".symbols")
				{
					SC.StageFile(StagedFileType.NonUFS, Product.Path, StagedFileReference.Combine(Binaries, Product.Path.GetFileName()));
				}
			}
		}
	}

	/// <summary>
	/// The page (Build/Web) at the stage root: tsc's output for the page and the service worker, page.css, and index.html with
	/// the project's names and page settings filled in.
	/// </summary>
	static void StagePage(ProjectParams Params, DeploymentContext SC)
	{
		DirectoryReference Platform = DirectoryReference.Combine(Unreal.EngineDirectory, "Platforms", "Wasm");
		DirectoryReference Web = DirectoryReference.Combine(Platform, "Build", "Web");
		DirectoryReference Emitted = DirectoryReference.Combine(SC.ProjectRoot, "Intermediate", "Wasm", "Web");
		DirectoryReference WorkerModules = DirectoryReference.Combine(SC.ProjectRoot, "Intermediate", "Wasm", "WorkerModules");
		EmitPageScripts(Platform, Web, Emitted, WorkerModules);
		foreach (FileReference Script in DirectoryReference.EnumerateFiles(Emitted, "*.js", SearchOption.AllDirectories))
		{
			SC.StageFile(StagedFileType.NonUFS, Script, new StagedFileReference(Script.MakeRelativeTo(Emitted).Replace('\\', '/')));
		}
		SC.StageFile(StagedFileType.NonUFS, FileReference.Combine(Web, "page.css"), new StagedFileReference("page.css"));

		// %UE_GAME% is the target whose script the page loads: UnrealGame for a content-only project
		string Game = SC.StageTargets.Select(x => x.Receipt.TargetName).FirstOrDefault(x => !String.IsNullOrEmpty(x)) ?? Params.ShortProjectName;
		string Page = File.ReadAllText(FileReference.Combine(Web, "index.html").FullName)
			.Replace("%UE_TITLE%", System.Net.WebUtility.HtmlEncode(Params.ShortProjectName))
			.Replace("%UE_PROJECT%", Params.ShortProjectName)
			.Replace("%UE_GAME%", Game);
		Page = FillPageSettings(Page, Params, SC);
		// A game linked with lowered Memory64 (WasmTargetRules.bLowerMemory64) runs in browsers without Memory64 (Safari)
		FileReference GameWasm = SC.StageTargets.SelectMany(x => x.Receipt.BuildProducts).Where(x => x.Path.HasExtension(".js"))
			.Select(x => x.Path.ChangeExtension(".wasm")).FirstOrDefault(FileReference.Exists);
		if (GameWasm != null && IsMemory32(GameWasm) == true)
		{
			Page = SetMeta(Page, "ue-memory64", "lowered");
		}
		FileReference Index = FileReference.Combine(SC.ProjectRoot, "Intermediate", "Wasm", "index.html");
		DirectoryReference.CreateDirectory(Index.Directory);
		File.WriteAllText(Index.FullName, Page, new UTF8Encoding(false));
		SC.StageFile(StagedFileType.NonUFS, Index, new StagedFileReference("index.html"));
	}

	/// <summary>Project Setting -> page meta (host-contract.json page.settings), with the conversion to the meta's values</summary>
	static readonly (string Key, string Meta, Func<string, string> Convert)[] MetaKeys =
	{
		("PageArgs", "ue-args", x => x),
		("FirefoxArgs", "ue-args-firefox", x => x),
		("MaxDevicePixelRatio", "ue-max-dpr", x => x),
		("MaxCanvasDevicePixelRatio", "ue-max-canvas-dpr", x => x),
		("Orientation", "ue-orientation", x => x.ToLowerInvariant()),
		("CanvasFit", "ue-canvas-fit", x => x.ToLowerInvariant()),
		("StartMode", "ue-start", x => x.ToLowerInvariant()),
		("KeyHint", "ue-hint", x => x),
		("EndLinkUrl", "ue-end-link", x => x),
		("EndLinkText", "ue-end-link-text", x => x),
		("IntroShellScript", "ue-shell", x => x),
		("CrashReportUrl", "ue-crash-url", x => x),
		("bCrashReportAsksFirst", "ue-crash-consent", x => new[] { "False", "No", "Off", "0" }.Contains(x.Trim(), StringComparer.OrdinalIgnoreCase) ? "always" : "ask"),
		// EWasmCrashReportFormat: its name (also qualified) or its index (1 = Json)
		("CrashReportFormat", "ue-crash-format", x => x.Trim().EndsWith("Json", StringComparison.OrdinalIgnoreCase) || x.Trim() == "1" ? "json" : "crc"),
		("bCrashReportEnsures", "ue-crash-ensures", BoolMeta),
		("bCrashReportOutOfMemory", "ue-crash-oom", BoolMeta),
		("bCrashReportIncludeLog", "ue-crash-log", BoolMeta),
		("MinLogicalCpus", "ue-min-cpus", x => x),
		("MinDeviceMemoryGB", "ue-min-memory-gb", x => x),
		("RequiredTextureFeatures", "ue-texture-formats", x => x),
		("MobileDevices", "ue-mobile", x => x.ToLowerInvariant()),
		("OtherBrowserAdvice", "ue-browser-advice", x => x),
		("NativeBuildUrl", "ue-native-build", x => x),
		("bGpuCheckPicksResolution", "ue-gpucheck", BoolMeta),
		("PersistentStorage", "ue-persist", x => x.ToLowerInvariant()),
		("bInjectIsolationHeaders", "ue-sw-isolation", BoolMeta),
		("IOSThreadingMode", "ue-threads-ios", ThreadingMeta),
		("AndroidThreadingMode", "ue-threads-android", ThreadingMeta),
		("DesktopThreadingMode", "ue-threads-desktop", ThreadingMeta),
		("bIOSEnableSound", "ue-sound-ios", BoolMeta),
		("bAndroidEnableSound", "ue-sound-android", BoolMeta),
		("bDesktopEnableSound", "ue-sound-desktop", BoolMeta),
		("bSingleThreadedAudioThread", "ue-audio-thread", BoolMeta),
		("bUseAudioThreadOnIOS26AndBelow", "ue-audio-thread-ios26", BoolMeta),
		("IOSPthreadPoolSize", "ue-pool-ios", PoolMeta),
		("AndroidPthreadPoolSize", "ue-pool-android", PoolMeta),
		("DesktopPthreadPoolSize", "ue-pool-desktop", PoolMeta),
		("bWasmCodeCache", "ue-wasm-code-cache", BoolMeta),
		("StageFetchChunkKB", "ue-stage-chunk-kb", ChunkMeta),
	};

	/// <summary>1 or 0, from the spellings the engine's config reader takes as true (FCString::ToBool)</summary>
	static string BoolMeta(string Value)
	{
		string Trimmed = Value.Trim();
		return new[] { "True", "Yes", "On" }.Contains(Trimmed, StringComparer.OrdinalIgnoreCase) || (int.TryParse(Trimmed, out int Number) && Number != 0) ? "1" : "0";
	}

	/// <summary>EWasmThreadingMode as single or threaded: its name (also qualified) or its index (0 = SingleThreaded)</summary>
	static string ThreadingMeta(string Value)
	{
		string Name = Value.Trim();
		Name = Name.Substring(Name.LastIndexOf(':') + 1);
		return Name.Equals("SingleThreaded", StringComparison.OrdinalIgnoreCase) || Name == "0" ? "single" : "threaded";
	}

	/// <summary>A pthread pool size: 0 (automatic) to 128</summary>
	static string PoolMeta(string Value)
	{
		return Int32.TryParse(Value, out int Size) ? Math.Clamp(Size, 0, 128).ToString() : "0";
	}

	/// <summary>A stage fetch chunk size in KiB: 0 (WasmFS's 16 MiB) to 1048576</summary>
	static string ChunkMeta(string Value)
	{
		string KiB = (Int32.TryParse(Value, out int Parsed) ? Math.Clamp(Parsed, 0, 1048576) : 0).ToString();
		if (KiB != Value.Trim())
		{
			Logger.LogWarning("Wasm: StageFetchChunkKB={Value} is not a whole number of KiB from 0 to 1048576 (1 GiB); using {KiB}", Value, KiB);
		}
		return KiB;
	}

	/// <summary>
	/// Each Project Setting the project sets replaces its meta's content in index.html; an unset one keeps the page's default.
	/// QueryArgs (?args= from links) defaults to all in Debug and Development, safe in Test and Shipping.
	/// </summary>
	static string FillPageSettings(string Page, ProjectParams Params, DeploymentContext SC)
	{
		ConfigHierarchy Config = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, DirectoryReference.FromFile(Params.RawProjectPath), SC.StageTargetPlatform.IniPlatformType, SC.CustomConfig ?? "");
		foreach ((string Key, string Meta, Func<string, string> Convert) in MetaKeys)
		{
			if (Config.GetString(SettingsSection, Key, out string Value))
			{
				Page = SetMeta(Page, Meta, Convert(Unquote(Value)));
			}
		}

		// Mobile LDR has no screen percentage, so a canvas denser than the scene would render the whole scene at its resolution
		if (Config.GetBool("/Script/Engine.RendererSettings", "r.MobileHDR", out bool bMobileHDR) && !bMobileHDR)
		{
			Page = SetMeta(Page, "ue-max-canvas-dpr", "0");
		}

		bool bRelease = Params.ClientConfigsToBuild.Contains(UnrealTargetConfiguration.Shipping) || Params.ClientConfigsToBuild.Contains(UnrealTargetConfiguration.Test);
		Config.GetString(SettingsSection, "QueryArgs", out string QueryArgs);
		QueryArgs = Unquote(QueryArgs).ToLowerInvariant();
		return SetMeta(Page, "ue-query-args", QueryArgs == "all" || QueryArgs == "safe" || QueryArgs == "off" ? QueryArgs : (bRelease ? "safe" : "all"));
	}

	/// <summary>Whether the module's memory (imported or defined) is 32-bit, from the import or memory section; null when
	/// the file does not say (no memory before the code section, or an unexpected import kind)</summary>
	static bool? IsMemory32(FileReference Wasm)
	{
		using FileStream Stream = FileReference.Open(Wasm, FileMode.Open, FileAccess.Read, FileShare.Read);
		using BinaryReader Reader = new BinaryReader(Stream);
		ulong Leb()
		{
			ulong Value = 0;
			for (int Shift = 0; ; Shift += 7)
			{
				byte Byte = Reader.ReadByte();
				Value |= (ulong)(Byte & 0x7f) << Shift;
				if (Byte < 0x80)
				{
					return Value;
				}
			}
		}
		void Skip(ulong Count) => Stream.Seek((long)Count, SeekOrigin.Current);
		// limits flag 0x04: 64-bit addresses
		bool Is32(byte Flags) => (Flags & 0x04) == 0;
		Skip(8); // magic and version
		while (Stream.Position < Stream.Length)
		{
			byte Id = Reader.ReadByte();
			ulong Size = Leb();
			if (Id == 2)
			{
				for (ulong Count = Leb(); Count > 0; Count--)
				{
					Skip(Leb()); // module name
					Skip(Leb()); // field name
					byte Kind = Reader.ReadByte();
					switch (Kind)
					{
						case 0: // function: type index
							Leb();
							break;
						case 1: // table: element type, then limits (flags, min, max when flag 0x01)
							Reader.ReadByte();
							byte TableFlags = Reader.ReadByte();
							Leb();
							if ((TableFlags & 1) != 0)
							{
								Leb();
							}
							break;
						case 2: // memory: the limits flags say 32 or 64 bit
							return Is32(Reader.ReadByte());
						case 3: // global: value type, mutability
							Skip(2);
							break;
						case 4: // tag: attribute, type index
							Reader.ReadByte();
							Leb();
							break;
						default:
							return null;
					}
				}
			}
			else if (Id == 5)
			{
				return Leb() > 0 ? Is32(Reader.ReadByte()) : (bool?)null;
			}
			else if (Id >= 10 && Id != 12)
			{
				return null; // code and data come after every memory declaration
			}
			else
			{
				Skip(Size);
			}
		}
		return null;
	}

	/// <summary>One enclosing pair of quotes only, so PageArgs = -ExecCmds="stat fps" keeps its closing quote</summary>
	static string Unquote(string Value)
	{
		Value = Value.Trim();
		return Value.Length >= 2 && Value[0] == '"' && Value[Value.Length - 1] == '"' ? Value.Substring(1, Value.Length - 2) : Value;
	}

	static string SetMeta(string Page, string Meta, string Value)
	{
		Regex Content = new Regex("(<meta name=\"" + Regex.Escape(Meta) + "\" content=\")[^\"]*\"");
		if (!Content.IsMatch(Page))
		{
			throw new AutomationException("Wasm: Build/Web/index.html has no <meta name=\"{0}\">, which host-contract.json lists", Meta);
		}
		Logger.LogInformation("Wasm: page meta {Meta} = {Value}", Meta, Value);
		return Content.Replace(Page, x => x.Groups[1].Value + System.Net.WebUtility.HtmlEncode(Value) + "\"", 1);
	}

	/// <summary>
	/// Runs tsc once per target: the page and the service worker type-check against different libraries (DOM, WebWorker).
	/// tsc is the platform's pinned package: UE_WASM_NODE_MODULES, else Engine/Platforms/Wasm/node_modules.
	/// The worker's modules are then joined into a classic sw.js: a module worker is fetched without cookies (uewasm classic-worker).
	/// </summary>
	static void EmitPageScripts(DirectoryReference Platform, DirectoryReference Web, DirectoryReference Emitted, DirectoryReference WorkerModules)
	{
		var NodeModules = Environment.GetEnvironmentVariable("UE_WASM_NODE_MODULES");
		DirectoryReference Modules = String.IsNullOrWhiteSpace(NodeModules) ? DirectoryReference.Combine(Platform, "node_modules") : new DirectoryReference(NodeModules);
		FileReference Tsc = FileReference.Combine(Modules, "typescript", "bin", "tsc");
		if (!FileReference.Exists(Tsc))
		{
			throw new AutomationException("Wasm: no TypeScript compiler at {0}: run npm ci in {1}, or set UE_WASM_NODE_MODULES", Tsc, Platform);
		}

		// A module removed from Build/Web must not stay in the stage
		foreach (DirectoryReference Folder in new[] { Emitted, WorkerModules })
		{
			if (DirectoryReference.Exists(Folder))
			{
				DirectoryReference.Delete(Folder, true);
			}
		}
		foreach ((string Target, DirectoryReference OutDir) in new[] { ("page", Emitted), ("service-worker", WorkerModules) })
		{
			FileReference Project = FileReference.Combine(Web, Target, "tsconfig.json");
			string Arguments = $"\"{Tsc}\" -p \"{Project}\" --noEmit false --rootDir \"{Web}\" --outDir \"{OutDir}\"";
			IProcessResult Result = Run(NodeExe(), Arguments, null, ERunOptions.Default);
			if (Result.ExitCode != 0)
			{
				throw new AutomationException("Wasm: tsc failed on Build/Web/{0} (exit code {1}); Build/Tests/gates.py shows the same errors", Target, Result.ExitCode);
			}
		}

		FileReference Worker = FileReference.Combine(Emitted, "sw.js");
		IProcessResult Linked = RunUewasm($"classic-worker --entry \"{FileReference.Combine(WorkerModules, "sw.js")}\" --out \"{Worker}\"", ERunOptions.Default);
		if (Linked.ExitCode != 0)
		{
			throw new AutomationException("Wasm: uewasm classic-worker failed on Build/Web/sw.ts (exit code {0})", Linked.ExitCode);
		}
	}

	/// <summary>The emsdk's own Node (WASM_EMSDK_ROOT, else EMSDK, as UBT finds the emsdk), else node on PATH</summary>
	static string NodeExe()
	{
		var Root = Environment.GetEnvironmentVariable("WASM_EMSDK_ROOT");
		if (String.IsNullOrWhiteSpace(Root))
		{
			Root = Environment.GetEnvironmentVariable("EMSDK");
		}
		if (!String.IsNullOrWhiteSpace(Root))
		{
			DirectoryReference NodeDir = DirectoryReference.Combine(new DirectoryReference(Root), "node");
			string Exe = OperatingSystem.IsWindows() ? "node.exe" : "node";
			foreach (DirectoryReference Version in DirectoryReference.Exists(NodeDir) ? DirectoryReference.EnumerateDirectories(NodeDir) : Enumerable.Empty<DirectoryReference>())
			{
				foreach (FileReference Candidate in new[] { FileReference.Combine(Version, "bin", Exe), FileReference.Combine(Version, Exe) })
				{
					if (FileReference.Exists(Candidate))
					{
						return Candidate.FullName;
					}
				}
			}
		}
		return "node";
	}

	// --------------------------------------------------------------------------------
	// AutomationUtils/Platform.cs

	public override bool IsSupported { get { return true; } }
}
