// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;
using Microsoft.Extensions.Logging;
using UnrealBuildBase;

namespace UnrealBuildTool
{
	/// <summary>
	/// Compiles with the emsdk's clang (the flags `em++ --cflags -pthread -m64` prints), archives with llvm-ar and links with em++.
	/// Module rules pass em++ settings and ports (-sFOO=1, --use-port=file.py) as PublicSystemLibraries entries starting with '-'.
	/// </summary>
	class WasmToolChain : ClangToolChain
	{
		readonly ReadOnlyTargetRules _target;

		static List<string>? s_cachedEmscriptenCFlags;
		static readonly System.Threading.Lock s_cFlagsLock = new();

		static string ExeSuffix => OperatingSystem.IsWindows() ? ".exe" : "";

		/// <summary>Most threads wasm-opt gets at link time unless BINARYEN_CORES is set (see SetEnvironmentVariables).</summary>
		const int MaxBinaryenCores = 32;

		/// <summary>The BINARYEN_CORES the toolchain sets when the environment has none.</summary>
		internal static string DefaultBinaryenCores => Math.Min(Environment.ProcessorCount, MaxBinaryenCores).ToString(System.Globalization.CultureInfo.InvariantCulture);

		static DirectoryReference LinkWorkingDirectory => Unreal.EngineSourceDirectory;

		static FileReference UnsignedHeapOffsetsPort => FileReference.Combine(Unreal.EngineDirectory, "Platforms", "Wasm", "Build", "Link", "unsigned_heap_offsets.port.py");

		static FileReference PthreadPoolLibrary => FileReference.Combine(Unreal.EngineDirectory, "Platforms", "Wasm", "Build", "Link", "wasm_pthread_pool.js");

		static FileReference CrashLibrary => FileReference.Combine(Unreal.EngineDirectory, "Platforms", "Wasm", "Build", "Link", "wasm_crash.js");

		static DirectoryReference ToolsDirectory => DirectoryReference.Combine(Unreal.EngineDirectory, "Platforms", "Wasm", "Build", "Tools");

		public WasmToolChain(ReadOnlyTargetRules target, ILogger logger)
			: base(GetToolChainOptions(target), logger)
		{
			_target = target;
		}

		static bool WritesPsym(ReadOnlyTargetRules target) => target.WasmPlatform.bWritePsym || target.WasmPlatform.bPsymLines;

		/// <summary>
		/// Line tables for the .psym, only where the link runs at -O1: Binaryen then keeps the code the DWARF describes.
		/// </summary>
		bool PsymLines
		{
			get
			{
				ReadOnlyWasmTargetRules rules = _target.WasmPlatform;
				bool shippingLink = _target.Configuration is UnrealTargetConfiguration.Shipping or UnrealTargetConfiguration.Test;
				string linkOpt = String.IsNullOrEmpty(rules.LinkOptimization) ? (shippingLink ? "-O3" : "-O1") : rules.LinkOptimization;
				return rules.bPsymLines && linkOpt == "-O1";
			}
		}

		static ClangToolChainOptions GetToolChainOptions(ReadOnlyTargetRules target)
		{
			string lto = target.WasmPlatform.LTO;
			if (String.Equals(lto, "thin", StringComparison.OrdinalIgnoreCase))
			{
				return ClangToolChainOptions.EnableLinkTimeOptimization | ClangToolChainOptions.EnableThinLTO;
			}
			if (String.Equals(lto, "full", StringComparison.OrdinalIgnoreCase))
			{
				return ClangToolChainOptions.EnableLinkTimeOptimization;
			}
			if (!String.IsNullOrEmpty(lto))
			{
				throw new BuildException($"Wasm LTO must be empty, thin or full (got '{lto}')");
			}
			return ClangToolChainOptions.None;
		}

		protected override ClangToolChainInfo GetToolChainInfo()
		{
			DirectoryReference bin = WasmPlatformSDK.GetLlvmBinDir();
			return new ClangToolChainInfo(null, FileReference.Combine(bin, "clang++" + ExeSuffix), FileReference.Combine(bin, "llvm-ar" + ExeSuffix), Logger);
		}

		public override void GetVersionInfo(List<string> lines)
		{
			base.GetVersionInfo(lines);
			lines.Add($"Using Emscripten {UEBuildPlatformSDK.GetSDKForPlatform(UnrealTargetPlatform.Wasm.ToString())?.GetInstalledVersion()} at {WasmPlatformSDK.GetEmsdkRoot()}");
		}

		/// <summary>
		/// em++ and its Python need the emsdk environment; actions inherit UBT's environment, so set it on this process.
		/// </summary>
		public override void SetEnvironmentVariables()
		{
			base.SetEnvironmentVariables();
			DirectoryReference root = WasmPlatformSDK.GetEmsdkRoot();
			if (!FileReference.Exists(FileReference.Combine(root, ".emscripten")))
			{
				throw new BuildException(WasmPlatformSDK.GetInstallHint());
			}
			Environment.SetEnvironmentVariable("EMSDK", ToToolPath(root.FullName));
			Environment.SetEnvironmentVariable("EM_CONFIG", FileReference.Combine(root, ".emscripten").FullName);
			// A fresh emsdk's sanity-check banner would otherwise be read as compiler flags by GetEmscriptenCFlags
			Environment.SetEnvironmentVariable("EMCC_SKIP_SANITY_CHECK", "1");
			// em++ imports the module ports from the engine tree; no bytecode caches there
			Environment.SetEnvironmentVariable("PYTHONDONTWRITEBYTECODE", "1");
			// wasm-opt sizes its thread pool to the host, and on many-core hosts its parallel passes contend: a large link's
			// wasm-opt step ran 794 s with 128 threads and 653 s with 32 (same output). A BINARYEN_CORES already set still wins.
			if (String.IsNullOrEmpty(Environment.GetEnvironmentVariable("BINARYEN_CORES")))
			{
				Environment.SetEnvironmentVariable("BINARYEN_CORES", DefaultBinaryenCores);
			}
			List<string> pathAdds = [WasmPlatformSDK.GetEmscriptenDir().FullName, WasmPlatformSDK.GetLlvmBinDir().FullName];
			FileReference? nodeExe = WasmPlatformSDK.GetNodeExe();
			if (nodeExe != null)
			{
				Environment.SetEnvironmentVariable("EMSDK_NODE", nodeExe.FullName);
				pathAdds.Add(nodeExe.Directory.FullName);
			}
			FileReference? pythonExe = WasmPlatformSDK.GetPythonExe();
			if (pythonExe != null)
			{
				Environment.SetEnvironmentVariable("EMSDK_PYTHON", pythonExe.FullName);
				pathAdds.Add(pythonExe.Directory.FullName);
			}
			string currentPath = Environment.GetEnvironmentVariable("PATH") ?? "";
			Environment.SetEnvironmentVariable("PATH", String.Join(Path.PathSeparator, pathAdds) + Path.PathSeparator + currentPath);
		}

		/// <summary>
		/// The target, sysroot and defines em++ itself would pass to clang, read once per run.
		/// </summary>
		List<string> GetEmscriptenCFlags()
		{
			lock (s_cFlagsLock)
			{
				if (s_cachedEmscriptenCFlags != null)
				{
					return s_cachedEmscriptenCFlags;
				}
				SetEnvironmentVariables();
				string output = Utils.RunLocalProcessAndReturnStdOut(WasmPlatformSDK.GetEmxx().FullName, "--cflags -pthread -m64", Logger);
				string flagsLine = output.Split('\n').FirstOrDefault(x => x.Contains("-target", StringComparison.Ordinal)) ?? output;
				List<string> flags = [];
				foreach (string token in SplitShellWords(flagsLine))
				{
					string previous = flags.Count > 0 ? flags[^1] : "";
					bool isArgument = previous is "-target" or "-mllvm" or "-Xclang" or "-isystem" or "-include" or "-iwithsysroot" or "-iprefix" or "-idirafter";
					if (!token.StartsWith('-') && !isArgument)
					{
						throw new BuildException($"em++ --cflags gave a token that is not a flag ('{token}'): {output}");
					}
					flags.Add(token);
				}
				string? sysrootFlag = flags.FirstOrDefault(x => x.StartsWith("--sysroot=", StringComparison.Ordinal));
				if (sysrootFlag == null)
				{
					throw new BuildException($"em++ --cflags gave no sysroot: {output}");
				}
				EnsureSysrootBuilt(new DirectoryReference(sysrootFlag["--sysroot=".Length..]));
				s_cachedEmscriptenCFlags = flags;
				return flags;
			}
		}

		/// <summary>
		/// A fresh emsdk has no sysroot headers until embuilder builds them, and compiling with clang directly does not build them on demand.
		/// </summary>
		void EnsureSysrootBuilt(DirectoryReference sysroot)
		{
			FileReference probe = FileReference.Combine(sysroot, "include", "assert.h");
			if (FileReference.Exists(probe))
			{
				return;
			}
			FileReference embuilder = WasmPlatformSDK.GetEmbuilder();
			Logger.LogInformation("Building the Emscripten sysroot at {Sysroot} (once per emsdk)", sysroot);
			int exitCode = Utils.RunLocalProcessAndLogOutput(embuilder.FullName, "build sysroot", Logger);
			if (exitCode != 0 || !FileReference.Exists(probe))
			{
				throw new BuildException($"'{embuilder} build sysroot' failed (exit code {exitCode}); run it by hand to see why. {WasmPlatformSDK.GetInstallHint()}");
			}
		}

		/// <summary>
		/// Splits em++'s output (POSIX shell quoting) into words.
		/// </summary>
		static IEnumerable<string> SplitShellWords(string text)
		{
			System.Text.StringBuilder word = new();
			bool inSingle = false, inDouble = false, hasWord = false;
			foreach (char c in text)
			{
				if (inSingle)
				{
					if (c == '\'')
					{
						inSingle = false;
					}
					else
					{
						word.Append(c);
					}
				}
				else if (inDouble)
				{
					if (c == '"')
					{
						inDouble = false;
					}
					else
					{
						word.Append(c);
					}
				}
				else if (c == '\'')
				{
					inSingle = true;
					hasWord = true;
				}
				else if (c == '"')
				{
					inDouble = true;
					hasWord = true;
				}
				else if (Char.IsWhiteSpace(c))
				{
					if (hasWord)
					{
						yield return word.ToString();
						word.Clear();
						hasWord = false;
					}
				}
				else
				{
					word.Append(c);
					hasWord = true;
				}
			}
			if (hasWord)
			{
				yield return word.ToString();
			}
		}

		/// <summary>
		/// One argument as em++ (shlex, POSIX) and clang (GNU tokenizer) read it back from a response file.
		/// </summary>
		internal static string QuoteForResponseFile(string argument) => $"\"{argument.Replace("\\", "\\\\", StringComparison.Ordinal).Replace("\"", "\\\"", StringComparison.Ordinal)}\"";

		static bool NeedsQuoting(string text) => text.Any(c => Char.IsWhiteSpace(c) || c == '\'' || c == '"' || c == '\\');

		static string Quote(string argument) => (NeedsQuoting(argument) && !argument.StartsWith('"')) ? QuoteForResponseFile(argument) : argument;

		/// <summary>
		/// A module's em++ argument for the link's response file: its value after the first '=' is always quoted.
		/// </summary>
		internal static string QuotePassThrough(string argument)
		{
			int equalsIndex = argument.IndexOf('=', StringComparison.Ordinal);
			if (equalsIndex < 0 || NeedsQuoting(argument[..equalsIndex]))
			{
				return QuoteForResponseFile(argument);
			}
			return $"{argument[..(equalsIndex + 1)]}{QuoteForResponseFile(argument[(equalsIndex + 1)..])}";
		}

		/// <summary>
		/// The port file a --use-port argument names, or null for another argument or a built-in port.
		/// </summary>
		internal static string? GetPortFile(string argument)
		{
			const string Prefix = "--use-port=";
			if (!argument.StartsWith(Prefix, StringComparison.Ordinal))
			{
				return null;
			}
			string value = argument[Prefix.Length..];
			int pyIndex = value.IndexOf(".py", StringComparison.Ordinal);
			if (pyIndex < 0)
			{
				return null;
			}
			int end = pyIndex + 3;
			return (end == value.Length || value[end] == ':') ? value[..end] : null;
		}

		/// <summary>
		/// em++ reads a ':' after a --use-port value's second character as the start of the port's options, so a rooted port
		/// path is passed relative to the link's working directory.
		/// </summary>
		static string GetLoadablePortArgument(string argument)
		{
			string? portFile = GetPortFile(argument);
			if (portFile == null || !Path.IsPathRooted(portFile))
			{
				return argument;
			}
			string relative = Path.GetRelativePath(LinkWorkingDirectory.FullName, portFile).Replace(Path.DirectorySeparatorChar, '/');
			if (relative.Length > 2 && relative.IndexOf(':', 2) >= 0)
			{
				throw new BuildException($"em++ cannot load the port {portFile}: its path relative to {LinkWorkingDirectory} has a ':'.");
			}
			return $"--use-port={relative}{argument["--use-port=".Length..][portFile.Length..]}";
		}

		static string ToToolPath(string path) => Path.DirectorySeparatorChar == '\\' ? path.Replace('\\', '/') : path;

		public override void SetUpGlobalEnvironment(ReadOnlyTargetRules target, CppCompileEnvironment globalCompileEnvironment, LinkEnvironment globalLinkEnvironment)
		{
			base.SetUpGlobalEnvironment(target, globalCompileEnvironment, globalLinkEnvironment);
			// Actions outside UBA have no virtual file system, so they use real paths
			globalLinkEnvironment.RootPaths.UseVfs = false;
			if (CompilesOutsideUba)
			{
				globalCompileEnvironment.RootPaths.UseVfs = false;
			}
		}

		/// <summary>
		/// With UBA object compression on, objects written in UBA are compressed and the link, which runs outside UBA, cannot read them.
		/// </summary>
		bool CompilesOutsideUba => _target.bAllowUbaCompression;

		protected override FileItem GetCompileArguments_FileType(CppCompileEnvironment compileEnvironment, FileItem sourceFile, DirectoryReference outputDir, List<string> arguments, Action compileAction, CPPOutput compileResult)
		{
			if (CompilesOutsideUba)
			{
				compileAction.CanExecuteRemotely = false;
				compileAction.CanExecuteInUBA = false;
				// A cache hit would also write the objects through UBA, compressed
				compileAction.ArtifactMode = ArtifactMode.None;
			}
			return base.GetCompileArguments_FileType(compileEnvironment, sourceFile, outputDir, arguments, compileAction, compileResult);
		}

		protected override void GetCompileArguments_Global(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			arguments.Add("--driver-mode=g++");
			foreach (string flag in GetEmscriptenCFlags())
			{
				arguments.Add(Quote(ToToolPath(flag)));
			}
			arguments.Add("-pthread");
			arguments.Add("-mbulk-memory");
			arguments.Add("-mnontrapping-fptoint");
			arguments.Add("-msign-ext");
			ReadOnlyWasmTargetRules rules = _target.WasmPlatform;
			bool sseEmulation = rules.bSseEmulation && rules.bSimd128;
			if (rules.bSimd128)
			{
				arguments.Add("-msimd128");
			}
			if (sseEmulation)
			{
				// What em++ adds for -msse4.1; clang rejects -msse4.1 for a wasm target. Emscripten's xmmintrin.h..smmintrin.h map them to SIMD128
				foreach (string feature in new[] { "__SSE__", "__SSE2__", "__SSE3__", "__SSSE3__", "__SSE4_1__" })
				{
					arguments.Add($"-D{feature}=1");
				}
			}
			arguments.Add($"-DPLATFORM_ENABLE_VECTORINTRINSICS={(sseEmulation ? 1 : 0)}");
			arguments.Add("-m64");
			arguments.Add("-fno-math-errno");
			arguments.Add("-fvisibility=hidden");
			arguments.Add(GetRTTIFlag(compileEnvironment));
			if (!compileEnvironment.UseRTTI)
			{
				// What em++ adds with -fno-rtti, for embind
				arguments.Add("-DEMSCRIPTEN_HAS_UNBOUND_TYPE_NAMES=0");
			}
			if (PsymLines)
			{
				// Line tables only, as DWARF 4: Binaryen moves DWARF 4 line tables with the code and leaves DWARF 5 ones behind
				arguments.Add("-gline-tables-only");
				arguments.Add("-fdebug-default-version=4");
				arguments.Add("-gno-column-info");
			}
			if (!String.IsNullOrWhiteSpace(rules.ExtraCompileArgs))
			{
				arguments.Add(rules.ExtraCompileArgs);
			}

			base.GetCompileArguments_Global(compileEnvironment, arguments);
		}

		protected override void GetCompileArguments_WarningsAndErrors(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			base.GetCompileArguments_WarningsAndErrors(compileEnvironment, arguments);

			// The emsdk's clang is newer than the engine's other clang toolchains: new diagnostics stay warnings, each named
			arguments.Add("-Wno-unknown-warning-option");
			arguments.Add("-Wno-error=deprecated-declarations");
			arguments.Add("-Wno-error=nontrivial-memcall");
			arguments.Add("-Wno-error=character-conversion");
			arguments.Add("-Wno-error=ignored-attributes");
			arguments.Add("-Wno-error=constant-logical-operand");
			arguments.Add("-Wno-error=stringop-overread");
			arguments.Add("-Wno-error=comment");
			arguments.Add("-Wno-error=unreachable-code-loop-increment");
			arguments.Add("-Wno-error=range-loop-construct");
			arguments.Add("-Wno-error=ignored-pragmas");
		}

		protected override void GetCompileArguments_Optimizations(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			base.GetCompileArguments_Optimizations(compileEnvironment, arguments);

			ReadOnlyWasmTargetRules rules = _target.WasmPlatform;
			if (!compileEnvironment.OptimizeCode)
			{
				arguments.Add("-O0");
			}
			else if (rules.bHonorSizeOptimization && compileEnvironment.OptimizationLevel == OptimizationMode.Size)
			{
				arguments.Add("-Oz");
			}
			else if (rules.bHonorSizeOptimization && compileEnvironment.OptimizationLevel == OptimizationMode.SizeAndSpeed)
			{
				arguments.Add("-Os");
			}
			else if (compileEnvironment.Configuration == CppConfiguration.Shipping)
			{
				arguments.Add("-O3");
			}
			else
			{
				arguments.Add("-O2");
			}
		}

		protected override string EscapePreprocessorDefinition(string definition)
		{
			string[] splitData = definition.Split('=', 2);
			string key = splitData[0];
			string? value = splitData.Length > 1 ? splitData[1] : null;
			if (String.IsNullOrEmpty(key))
			{
				return "";
			}
			if (!String.IsNullOrEmpty(value))
			{
				if (!value.StartsWith('\"') && (value.Contains(' ', StringComparison.Ordinal) || value.Contains('$', StringComparison.Ordinal)))
				{
					value = "\"" + value.Trim('\"') + "\"";
				}
				value = value.Replace("\"", "\\\"", StringComparison.Ordinal);
			}
			return value == null ? key : $"{key}={value}";
		}

		/// <summary>
		/// The receipt lists the .wasm em++ writes beside the .js, and the symbol map.
		/// </summary>
		public override void ModifyBuildProducts(ReadOnlyTargetRules target, UEBuildBinary binary, IEnumerable<string> libraries, IEnumerable<UEBuildBundleResource> bundleResources, Dictionary<FileReference, BuildProductType> buildProducts)
		{
			base.ModifyBuildProducts(target, binary, libraries, bundleResources, buildProducts);
			if (binary.Type != UEBuildBinaryType.Executable)
			{
				return;
			}
			foreach (FileReference outputFile in buildProducts.Where(x => x.Value == BuildProductType.Executable && x.Key.HasExtension(".js")).Select(x => x.Key).ToList())
			{
				buildProducts[outputFile.ChangeExtension(".wasm")] = BuildProductType.RequiredResource;
				buildProducts[outputFile.ChangeExtension(".js.symbols")] = BuildProductType.SymbolFile;
				if (WritesPsym(target))
				{
					buildProducts[outputFile.ChangeExtension(".wasm.psym")] = BuildProductType.SymbolFile;
				}
			}
		}

		/// <summary>
		/// Writes &lt;Game&gt;.wasm.psym from the linked .wasm, its symbol map and, with line tables, the debug .wasm.
		/// </summary>
		public override ICollection<FileItem> PostBuild(ReadOnlyTargetRules target, FileItem executable, LinkEnvironment executableLinkEnvironment, IActionGraphBuilder graph)
		{
			List<FileItem> outputs = [.. base.PostBuild(target, executable, executableLinkEnvironment, graph)];
			if (!WritesPsym(target) || !executable.Location.HasExtension(".js"))
			{
				return outputs;
			}
			FileReference wasm = executable.Location.ChangeExtension(".wasm");
			FileReference symbols = executable.Location.ChangeExtension(".js.symbols");
			FileReference debugWasm = executable.Location.ChangeExtension(".wasm.debug.wasm");
			FileItem psym = FileItem.GetItemByFileReference(executable.Location.ChangeExtension(".wasm.psym"));

			Action psymAction = graph.CreateAction(ActionType.PostBuildStep);
			// -m resolves uewasm from the working directory; -E and -s keep the user's Python environment out
			psymAction.WorkingDirectory = ToolsDirectory;
			psymAction.CommandPath = GetToolsPython();
			psymAction.CommandArguments = $"-E -s -B -m uewasm symbols --wasm \"{wasm.FullName}\" --symbols \"{symbols.FullName}\""
				+ (PsymLines ? $" --debug-wasm \"{debugWasm.FullName}\"" : "") + $" -o \"{psym.AbsolutePath}\"";
			psymAction.CommandDescription = "Psym";
			psymAction.StatusDescription = psym.Location.GetFileName();
			psymAction.CanExecuteRemotely = false;
			psymAction.CanExecuteInUBA = false;
			psymAction.PrerequisiteItems.Add(executable);
			psymAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(wasm));
			psymAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(symbols));
			if (PsymLines)
			{
				psymAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(debugWasm));
			}
			psymAction.ProducedItems.Add(psym);
			// A failed run must not leave an older link's .psym looking up to date
			psymAction.DeleteItems.Add(psym);
			outputs.Add(psym);
			return outputs;
		}

		/// <summary>
		/// The emsdk's Python, else EMSDK_PYTHON (an emsdk without python/ names its own).
		/// </summary>
		static FileReference GetToolsPython()
		{
			FileReference? python = WasmPlatformSDK.GetPythonExe();
			string? fromEnvironment = Environment.GetEnvironmentVariable("EMSDK_PYTHON");
			if ((python == null || !FileReference.Exists(python)) && !String.IsNullOrWhiteSpace(fromEnvironment))
			{
				python = new FileReference(fromEnvironment);
			}
			if (python == null || !FileReference.Exists(python))
			{
				throw new BuildException("Writing the Wasm .psym needs Python 3.10 or later: install the emsdk's Python or set EMSDK_PYTHON, or build with -NoWasmPsym.");
			}
			return python;
		}

		public override FileItem LinkFiles(LinkEnvironment linkEnvironment, bool buildImportLibraryOnly, IActionGraphBuilder graph)
		{
			if (linkEnvironment.IsBuildingLibrary || buildImportLibraryOnly)
			{
				return CreateArchive(linkEnvironment, graph);
			}
			if (linkEnvironment.IsBuildingDLL)
			{
				throw new BuildException("Wasm links monolithic binaries only");
			}

			Action linkAction = graph.CreateAction(ActionType.Link);
			linkAction.RootPaths = linkEnvironment.RootPaths;
			linkAction.WorkingDirectory = LinkWorkingDirectory;
			linkAction.CommandPath = WasmPlatformSDK.GetEmxx();
			linkAction.CommandDescription = "Link";
			linkAction.CommandVersion = Info.ClangVersionString;
			// Local and outside UBA: em++ drives wasm-ld, Binaryen and node, which rewrite the .wasm in place, and under UBA a
			// later pass can read a truncated file
			linkAction.CanExecuteRemotely = false;
			linkAction.CanExecuteInUBA = false;

			FileItem outputFile = FileItem.GetItemByFileReference(linkEnvironment.OutputFilePath);
			linkAction.ProducedItems.Add(outputFile);
			linkAction.ProducedItems.Add(FileItem.GetItemByFileReference(linkEnvironment.OutputFilePath.ChangeExtension(".wasm")));
			// Outputs of an earlier link with other settings must not be staged beside this .wasm
			FileItem symbolMap = FileItem.GetItemByFileReference(linkEnvironment.OutputFilePath.ChangeExtension(".js.symbols"));
			linkAction.DeleteItems.Add(symbolMap);
			if (WritesPsym(_target))
			{
				linkAction.ProducedItems.Add(symbolMap);
			}
			else
			{
				linkAction.DeleteItems.Add(FileItem.GetItemByFileReference(linkEnvironment.OutputFilePath.ChangeExtension(".wasm.psym")));
			}
			FileItem debugWasm = FileItem.GetItemByFileReference(linkEnvironment.OutputFilePath.ChangeExtension(".wasm.debug.wasm"));
			if (_target.WasmPlatform.bSeparateDwarf || PsymLines)
			{
				linkAction.ProducedItems.Add(debugWasm);
			}
			else
			{
				linkAction.DeleteItems.Add(debugWasm);
			}
			linkAction.StatusDescription = outputFile.Location.GetFileName();
			linkAction.DeleteItems.UnionWith(linkAction.ProducedItems);

			List<string> responseLines = [.. GetEmscriptenLinkArguments(linkEnvironment)];
			responseLines.Add($"-o {QuoteForResponseFile(ToToolPath(outputFile.AbsolutePath))}");

			foreach (FileItem inputFile in linkEnvironment.InputFiles)
			{
				responseLines.Add(QuoteForResponseFile(ToToolPath(inputFile.AbsolutePath)));
				linkAction.PrerequisiteItems.Add(inputFile);
			}

			foreach (DirectoryReference libraryPath in linkEnvironment.SystemLibraryPaths)
			{
				responseLines.Add($"-L{QuoteForResponseFile(ToToolPath(libraryPath.FullName))}");
			}

			// Static libraries go in one group: module order is not dependency order
			responseLines.Add("-Wl,--start-group");
			List<string> javaScriptLibraries = [];
			foreach (FileReference library in linkEnvironment.Libraries)
			{
				if (library.HasExtension(".js"))
				{
					javaScriptLibraries.Add($"--js-library={QuoteForResponseFile(ToToolPath(library.FullName))}");
				}
				else
				{
					responseLines.Add(QuoteForResponseFile(ToToolPath(library.FullName)));
				}
				linkAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(library));
			}
			List<string> passThrough = [];
			foreach (string systemLibrary in linkEnvironment.SystemLibraries.Distinct())
			{
				if (systemLibrary.StartsWith('-'))
				{
					passThrough.Add(QuotePassThrough(GetLoadablePortArgument(systemLibrary)));
					if (GetPortFile(systemLibrary) is string portFile)
					{
						FileReference portFileReference = Path.IsPathRooted(portFile) ? new FileReference(portFile) : FileReference.Combine(LinkWorkingDirectory, portFile);
						if (!FileReference.Exists(portFileReference))
						{
							throw new BuildException($"The Wasm link of {outputFile.Location.GetFileName()} uses the port {portFileReference} ({systemLibrary}), which does not exist.");
						}
						linkAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(portFileReference));
					}
				}
				else if (Path.IsPathRooted(systemLibrary))
				{
					responseLines.Add(QuoteForResponseFile(ToToolPath(systemLibrary)));
				}
				else if (systemLibrary is not ("pthread" or "dl" or "rt" or "m"))
				{
					responseLines.Add($"-l{systemLibrary}");
				}
			}
			responseLines.Add("-Wl,--end-group");
			foreach (FileReference library in new[] { PthreadPoolLibrary, CrashLibrary })
			{
				responseLines.Add($"--js-library={QuoteForResponseFile(ToToolPath(library.FullName))}");
				linkAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(library));
			}
			responseLines.AddRange(javaScriptLibraries);
			responseLines.AddRange(passThrough.Distinct());

			if (!String.IsNullOrWhiteSpace(linkEnvironment.AdditionalArguments))
			{
				responseLines.Add(linkEnvironment.AdditionalArguments);
			}

			FileReference responseFileName = GetResponseFileName(linkEnvironment, outputFile);
			linkAction.ResponseFileContents = [.. responseLines];
			FileItem responseFileItem = graph.CreateIntermediateTextFile(responseFileName, linkAction.ResponseFileContents);
			linkAction.PrerequisiteItems.Add(responseFileItem);
			linkAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(UnsignedHeapOffsetsPort));
			linkAction.CommandArguments = $"@\"{ToToolPath(responseFileName.FullName)}\"";
			return outputFile;
		}

		/// <summary>
		/// em++ settings for the final link: the runtime the page and the engine's Wasm code expect (WasmFS, embind, the
		/// game thread proxied to a pthread, the exports the page calls).
		/// </summary>
		List<string> GetEmscriptenLinkArguments(LinkEnvironment linkEnvironment)
		{
			ReadOnlyWasmTargetRules rules = _target.WasmPlatform;
			bool shipping = linkEnvironment.Configuration == CppConfiguration.Shipping;
			List<string> arguments =
			[
				"-pthread",
				"-sPROXY_TO_PTHREAD",
				// The page picks the pool per device (uePthreadPoolSize, wasm_pthread_pool.js) unless the target fixes it
				rules.PthreadPoolSize > 0 ? $"-sPTHREAD_POOL_SIZE={rules.PthreadPoolSize}" : "-sPTHREAD_POOL_SIZE=uePthreadPoolSize()",
				"-sALLOW_MEMORY_GROWTH=1",
				$"-sINITIAL_MEMORY={rules.InitialMemoryMB}MB",
				$"-sMAXIMUM_MEMORY={rules.MaximumMemoryMB}MB",
				$"-sSTACK_SIZE={rules.StackSizeKB}KB",
				$"-sDEFAULT_PTHREAD_STACK_SIZE={rules.DefaultPthreadStackKB}KB",
				$"-sMALLOC={rules.Malloc}",
				"-sWASMFS=1",
				"-sFORCE_FILESYSTEM=1",
				"-lembind",
				"-sEXPORTED_FUNCTIONS=_main,_on_fatal",
				"-sEXPORTED_RUNTIME_METHODS=ccall,callMain,FS,UTF8ToString,stringToUTF8",
				"-sALLOW_BLOCKING_ON_MAIN_THREAD=1",
				"-sABORTING_MALLOC=0",
				"-sDEFAULT_LIBRARY_FUNCS_TO_INCLUDE=$stringToUTF8OnStack,$stringToNewUTF8,$uePthreadPoolSize,$ueCrashStackHook",
				"-sENVIRONMENT=web,worker",
				// The page runs the glue as a classic script and starts the engine through this factory (Build/Web/page/main.ts)
				"-sMODULARIZE=1",
				"-sEXPORT_NAME=createUEModule",
				// The Module fields the page hands the glue (EngineModule in Build/Web/page/module-loader.ts); the glue ignores or rejects any other
				"-sINCOMING_MODULE_JS_API=[arguments,canvas,instantiateWasm,locateFile,mainScriptUrlOrBlob,onAbort,onExit,onRuntimeInitialized,print,printErr]",
				"-Wl,--error-limit=0",
				// 2 GB heap addressing for a lowered link with a maximum heap over 2 GB, relative to the link's working directory
				$"--use-port={QuoteForResponseFile(ToToolPath(UnsignedHeapOffsetsPort.MakeRelativeTo(LinkWorkingDirectory)))}",
				"-m64",
			];
			if (rules.bTransferCanvasToPthread)
			{
				arguments.Add("-sOFFSCREENCANVAS_SUPPORT=1");
				arguments.Add("-sOFFSCREENCANVASES_TO_PTHREAD=#canvas");
			}
			// Selects embind built without RTTI, matching objects compiled with -fno-rtti (EMSCRIPTEN_HAS_UNBOUND_TYPE_NAMES=0)
			if (!_target.bForceEnableRTTI)
			{
				arguments.Add("-fno-rtti");
			}
			// Binaryen's memory64/table64 lowering; em++ applies -s settings after -m64, so this wins
			if (rules.bLowerMemory64)
			{
				arguments.Add("-sMEMORY64=2");
			}
			string linkOpt = rules.LinkOptimization;
			if (!String.IsNullOrEmpty(linkOpt) && linkOpt is not ("-O1" or "-O2" or "-O3" or "-Os" or "-Oz"))
			{
				throw new BuildException($"Wasm LinkOptimization must be -O1, -O2, -O3, -Os or -Oz (got '{linkOpt}')");
			}
			if (!String.IsNullOrEmpty(rules.LTO))
			{
				arguments.Add(String.Equals(rules.LTO, "thin", StringComparison.OrdinalIgnoreCase) ? "-flto=thin" : "-flto");
			}
			arguments.Add("--emit-symbol-map");
			if (shipping)
			{
				arguments.Add(String.IsNullOrEmpty(linkOpt) ? "-O3" : linkOpt);
			}
			else
			{
				arguments.Add(String.IsNullOrEmpty(linkOpt) ? "-O1" : linkOpt);
				arguments.Add("-sASSERTIONS=1");
				if (rules.bDuplicateFunctionElimination)
				{
					arguments.Add("-sBINARYEN_EXTRA_PASSES=--duplicate-function-elimination");
				}
			}
			// Writes <Game>.wasm.debug.wasm; the shipped .wasm keeps only that file's name
			if (rules.bSeparateDwarf || PsymLines)
			{
				arguments.Add("-gseparate-dwarf");
			}
			if (rules.bKeepNames)
			{
				arguments.Add("--profiling-funcs");
			}
			if (!String.IsNullOrWhiteSpace(rules.ExtraLinkArgs))
			{
				arguments.Add(rules.ExtraLinkArgs);
			}
			return arguments;
		}

		FileItem CreateArchive(LinkEnvironment linkEnvironment, IActionGraphBuilder graph)
		{
			Action archiveAction = graph.CreateAction(ActionType.Link);
			archiveAction.WorkingDirectory = Unreal.EngineSourceDirectory;
			archiveAction.CommandPath = Info.Archiver;
			archiveAction.ProducesImportLibrary = true;
			// Reads every object and does little else: remote gains nothing, and the link reads the archive outside UBA
			archiveAction.CanExecuteRemotely = false;
			archiveAction.CanExecuteInUBA = false;

			FileItem outputFile = FileItem.GetItemByFileReference(linkEnvironment.OutputFilePath);
			archiveAction.ProducedItems.Add(outputFile);
			archiveAction.CommandDescription = "Archive";
			archiveAction.StatusDescription = outputFile.Location.GetFileName();

			List<string> inputFileNames = [];
			foreach (FileItem inputFile in linkEnvironment.InputFiles)
			{
				inputFileNames.Add(QuoteForResponseFile(ToToolPath(inputFile.AbsolutePath)));
				archiveAction.PrerequisiteItems.Add(inputFile);
			}
			FileReference responsePath = GetResponseFileName(linkEnvironment, outputFile);
			archiveAction.ResponseFileContents = [.. inputFileNames];
			FileItem responseFileItem = graph.CreateIntermediateTextFile(responsePath, archiveAction.ResponseFileContents);
			archiveAction.PrerequisiteItems.Add(responseFileItem);
			// llvm-ar does not truncate an existing archive with "r": the stale one would keep removed objects
			archiveAction.DeleteItems.Add(outputFile);
			archiveAction.CommandArguments = $"rcs \"{ToToolPath(outputFile.AbsolutePath)}\" @\"{ToToolPath(responsePath.FullName)}\"";
			return outputFile;
		}
	}
}
