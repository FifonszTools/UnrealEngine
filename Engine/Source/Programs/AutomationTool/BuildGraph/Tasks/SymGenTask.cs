// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using AutomationTool;
using System;
using System.Buffers.Binary;
using System.IO;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using System.Xml;
using EpicGames.Core;
using UnrealBuildTool;
using UnrealBuildBase;
using Microsoft.Extensions.Logging;

namespace BuildGraph.Tasks
{
	/// <summary>
	/// Parameters for a task that generates debugging symbols from a set of files
	/// </summary>
	public class SymGenTaskParameters
	{
		/// <summary>
		/// List of file specifications separated by semicolons (eg. *.cpp;Engine/.../*.bat), or the name of a tag set
		/// </summary>
		[TaskParameter(ValidationType = TaskParameterValidationType.FileSpec)]
		public string Files { get; set; }

		/// <summary>
		/// Tag to be applied to build products of this task
		/// </summary>
		[TaskParameter(Optional = true, ValidationType = TaskParameterValidationType.TagList)]
		public string Tag { get; set; }

		/// <summary>
		/// If set, this will use the rad debugger pdb symbol dumper as well as the rad symbol_path_fixer.
		/// </summary>
		[TaskParameter(Optional = true)]
		public bool UseRadSym { get; set; } = false;

		/// <summary>
		/// Overrides the .psym filename and MODULE name. Requires exactly one symbol source.
		/// </summary>
		[TaskParameter(Optional = true)]
		public string ModuleName { get; set; }

		/// <summary>
		/// Directory to write the symbol files to. Defaults to the directory of each source file.
		/// </summary>
		[TaskParameter(Optional = true)]
		public DirectoryReference OutputDir { get; set; }
}

	/// <summary>
	/// Generates a portable symbol dump file from the specified binaries
	/// </summary>
	[TaskElement("SymGen", typeof(SymGenTaskParameters))]
	public class SymGenTask : BgTaskImpl
	{
		/// <summary>
		/// Parameters for this task
		/// </summary>
		readonly SymGenTaskParameters _parameters;

		/// <summary>
		/// Construct a spawn task
		/// </summary>
		/// <param name="parameters">Parameters for the task</param>
		public SymGenTask(SymGenTaskParameters parameters)
		{
			_parameters = parameters;
		}

		static UnrealArchitectures ArchitecturesInBinary(FileReference binary)
		{
			if (BuildHostPlatform.Current.Platform != UnrealTargetPlatform.Mac)
			{
				return null;
			}

			List<UnrealArch> arches = new();
			string output = Utils.RunLocalProcessAndReturnStdOut("sh", $"-c 'file \"{binary.FullName}\"'");
			if (output.Contains("arm64", StringComparison.InvariantCulture))
			{
				arches.Add(UnrealArch.Arm64);
			}
			if (output.Contains("x86_64", StringComparison.InvariantCulture))
			{
				arches.Add(UnrealArch.X64);
			}
			return new UnrealArchitectures(arches);
		}

		/// <summary>
		/// Big-endian magic number of a universal Mach-O file with 64-bit slice offsets, as written by dsymutil --fat64
		/// </summary>
		private const uint FatMagic64 = 0xCAFEBABF;

		/// <summary>
		/// Whether a file is a universal Mach-O file with 64-bit slice offsets. The Mac dump_syms binary in the tree can't read these, and the file
		/// command doesn't recognize them, so ArchitecturesInBinary finds no architectures in them.
		/// </summary>
		/// <param name="file">The file to check. A dSYM bundle is a directory, so it never matches.</param>
		/// <returns>True if the file starts with the FAT_MAGIC_64 header, false otherwise or if it doesn't exist.</returns>
		private static bool IsFat64MachO(FileReference file)
		{
			if (!FileReference.Exists(file))
			{
				return false;
			}

			Span<byte> magic = stackalloc byte[sizeof(uint)];
			using (FileStream stream = FileReference.Open(file, FileMode.Open, FileAccess.Read, FileShare.Read))
			{
				return stream.ReadAtLeast(magic, magic.Length, throwOnEndOfStream: false) >= magic.Length && BinaryPrimitives.ReadUInt32BigEndian(magic) == FatMagic64;
			}
		}

		/// <summary>
		/// A copy of the arm64 slice of a universal Mach-O file, in its own temporary directory, which is deleted on dispose
		/// </summary>
		private sealed class Arm64SliceCopy : IDisposable
		{
			/// <summary>
			/// Wraps a copy that's about to be made.
			/// </summary>
			/// <param name="thinFile">Path of the thin copy</param>
			private Arm64SliceCopy(FileReference thinFile)
			{
				ThinFile = thinFile;
			}

			/// <summary>
			/// The thin copy. It keeps the universal file's name, since dump_syms names the MODULE record after its input.
			/// </summary>
			public FileReference ThinFile { get; }

			/// <summary>
			/// Copies the arm64 slice of a universal Mach-O file with lipo
			/// </summary>
			/// <param name="universalFile">The universal file</param>
			/// <returns>The copy, which the caller must dispose.</returns>
			public static Arm64SliceCopy Create(FileReference universalFile)
			{
				DirectoryReference directory = DirectoryReference.Combine(CopiesDirectory, Path.GetRandomFileName());
				DirectoryReference.CreateDirectory(directory);

				Arm64SliceCopy copy = new(FileReference.Combine(directory, universalFile.GetFileName()));
				try
				{
					IProcessResult result = CommandUtils.Run("/usr/bin/lipo", $"-thin arm64 \"{universalFile.FullName}\" -output \"{copy.ThinFile.FullName}\"", null, CommandUtils.ERunOptions.AppMustExist);
					if (result.ExitCode != 0)
					{
						throw new AutomationException($"Symbol generation failed: Unable to copy the arm64 slice of {universalFile.FullName}: {result.Output?.Trim()}");
					}
				}
				catch
				{
					copy.Dispose();
					throw;
				}
				return copy;
			}

			/// <summary>
			/// Deletes copies left behind by runs that were killed before they could dispose them. It deletes the whole directory, so it
			/// must run before this task makes any copies, and assumes no other SymGen task is running in the same workspace.
			/// </summary>
			public static void DeleteLeftovers()
			{
				if (DirectoryReference.Exists(CopiesDirectory))
				{
					DeleteDirectory(CopiesDirectory);
				}
			}

			/// <inheritdoc/>
			public void Dispose() => DeleteDirectory(ThinFile.Directory);

			/// <summary>
			/// Directory holding the copies, one random subdirectory each. It's under Intermediate rather than next to the sources, so a copy
			/// left behind by a killed build is never found as a symbol source.
			/// </summary>
			private static DirectoryReference CopiesDirectory => DirectoryReference.Combine(Unreal.EngineDirectory, "Intermediate", "SymGen");

			/// <summary>
			/// Deletes a directory of copies. A leftover copy only takes space under Intermediate, so failures are logged rather than thrown, and
			/// can't fail the task or replace the error being thrown.
			/// </summary>
			/// <param name="directory">The directory to delete</param>
			private static void DeleteDirectory(DirectoryReference directory)
			{
				try
				{
					FileUtils.ForceDeleteDirectory(directory);
				}
				catch (Exception ex)
				{
					Logger.LogInformation("Unable to delete {Directory}: {Message}", directory.FullName, ex.Message);
				}
			}
		}

		/// <summary>
		/// Execute the task.
		/// </summary>
		/// <param name="job">Information about the current job</param>
		/// <param name="buildProducts">Set of build products produced by this node.</param>
		/// <param name="tagNameToFileSet">Mapping from tag names to the set of files they include</param>
		public override Task ExecuteAsync(JobContext job, HashSet<FileReference> buildProducts, Dictionary<string, HashSet<FileReference>> tagNameToFileSet)
		{
			bool bUseRadSym = _parameters.UseRadSym;

			// Path to Breakpad's dump_syms executable
			string symbolDumperExecutable = null;

			// Find the matching files
			FileReference[] sourceFiles = ResolveFilespec(Unreal.RootDirectory, _parameters.Files, tagNameToFileSet).OrderBy(x => x.FullName).ToArray();

			string radSymDymperExecuable = Unreal.RootDirectory + @"\Engine\Extras\rad\Binaries\Win64\radbin.exe";
			string radProcessSymExecuable = Unreal.RootDirectory + @"\Engine\Extras\rad\Binaries\Win64\symbol_path_fixer.exe";

			// Filter out all the symbol files
			FileReference[] symbolSourceFiles;
			string workingDirectory = null;
			if (BuildHostPlatform.Current.Platform == UnrealTargetPlatform.Win64)
			{
				symbolDumperExecutable = Unreal.RootDirectory + @"\Engine\Source\ThirdParty\Breakpad\src\tools\windows\binaries\dump_syms.exe";
				// Prefer the first listed format when several inputs name the same .psym.
				string[] symbolFileExtensions = { ".pdb", ".nss", ".nrs" };
				symbolSourceFiles = sourceFiles.Where(x => symbolFileExtensions.Contains(x.GetExtension()))
					.OrderBy(x => Array.IndexOf(symbolFileExtensions, x.GetExtension())).ToArray();
				// set working dir to find our version of msdia140.dll
				workingDirectory = Unreal.RootDirectory + @"\Engine\Binaries\Win64";
			}
			else if (BuildHostPlatform.Current.Platform == UnrealTargetPlatform.Mac)
			{
				symbolDumperExecutable = Unreal.RootDirectory + "/Engine/Source/ThirdParty/Breakpad/src/tools/mac/binaries/dump_syms";
				List<FileReference> files = sourceFiles.Where(x => x.HasExtension(".dSYM")).ToList();

				// find any zipped bundles
				Directory.CreateDirectory(Unreal.RootDirectory + "/Engine/Intermediate/Unzipped");
				FileReference[] zippedFiles = sourceFiles.Where(x => x.FullName.Contains(".dSYM.zip", StringComparison.InvariantCulture)).ToArray();
				foreach (FileReference sourceFile in zippedFiles)
				{
					string[] unzippedFiles = CommandUtils.UnzipFiles(sourceFile.FullName, Unreal.RootDirectory + "/Engine/Intermediate/Unzipped").ToArray();
					files.Add(new FileReference(Unreal.RootDirectory + "/Engine/Intermediate/Unzipped/" + sourceFile.GetFileNameWithoutExtension()));
				}
				foreach (FileReference sourceFile in files)
				{
					Logger.LogInformation("Source File: {Arg0}", sourceFile.FullName);
				}
				symbolSourceFiles = files.Where(x => x.HasExtension(".dSYM")).ToArray();
			}
			else if (BuildHostPlatform.Current.Platform == UnrealTargetPlatform.Linux)
			{
				symbolDumperExecutable = Unreal.RootDirectory + "/Engine/Binaries/Linux/dump_syms";
				string[] symbolFileExtensions = { ".debug" };
				symbolSourceFiles = sourceFiles.Where(x => symbolFileExtensions.Contains(x.GetExtension())).ToArray();
			}
			else
			{
				throw new AutomationException("Symbol generation failed: Unknown platform {0}", BuildHostPlatform.Current.Platform);
			}

			string moduleName = String.IsNullOrEmpty(_parameters.ModuleName) ? null : _parameters.ModuleName;
			if (moduleName != null)
			{
				if (moduleName.AsSpan().ContainsAny('/', '\\') || moduleName.Any(Char.IsControl) || Path.IsPathRooted(moduleName))
				{
					throw new AutomationException("Symbol generation failed: ModuleName '{0}' must be a plain file name", moduleName);
				}
				if (bUseRadSym)
				{
					throw new AutomationException("Symbol generation failed: ModuleName is not supported with UseRadSym");
				}
				if (symbolSourceFiles.Length != 1)
				{
					throw new AutomationException("Symbol generation failed: ModuleName '{0}' requires exactly one symbol source file, but found {1}: {2}", moduleName, symbolSourceFiles.Length, String.Join(", ", symbolSourceFiles.Select(x => x.FullName)));
				}
			}
			ILookup<string, FileReference> sourcesByOutput = symbolSourceFiles.ToLookup(x => GetSymbolFileName(x, moduleName), FileSystemReference.Comparer);
			if (_parameters.OutputDir != null)
			{
				// Sources from different directories must not map to the same symbol file (eg. A/Foo.pdb and B/Foo.pdb). Use UAT's shared path comparer.
				foreach (IGrouping<string, FileReference> group in sourcesByOutput)
				{
					if (group.Select(x => x.Directory).Distinct().Count() > 1)
					{
						throw new AutomationException("Symbol generation failed: Multiple symbol source files map to {0}: {1}", group.Key, String.Join(", ", group.Select(x => x.FullName)));
					}
				}

				DirectoryReference.CreateDirectory(_parameters.OutputDir);
			}

			// Remove any existing symbol files
			foreach (string fileName in sourcesByOutput.Select(group => group.Key))
			{
				if (File.Exists(fileName))
				{
					try
					{
						File.Delete(fileName);
					}
					catch (Exception ex)
					{
						throw new AutomationException("Symbol generation failed: Unable to delete existing symbol file: \"{0}\". Error: {1}", fileName, ex.Message.TrimEnd());
					}
				}
			}

			if (symbolSourceFiles.Length == 0)
			{
				Logger.LogInformation("No symbol files to convert.");
			}

			if (BuildHostPlatform.Current.Platform == UnrealTargetPlatform.Mac)
			{
				Arm64SliceCopy.DeleteLeftovers();
			}

			// Generate portable symbols from the symbol source files
			ConcurrentBag<FileReference> symbolFiles = new ConcurrentBag<FileReference>();

			Parallel.ForEach(sourcesByOutput, group =>
			{
				string symbolFileName = group.Key;
				FileReference sourceFile = group.First();
				foreach (FileReference skipped in group.Skip(1))
				{
					Logger.LogInformation("Skipping {SkippedSource} because {SelectedSource} supplies {SymbolFile}", skipped.FullName, sourceFile.FullName, symbolFileName);
				}
				string radSymbolTemp = Path.ChangeExtension(symbolFileName, ".radpsym");

				Logger.LogInformation("Dumping Symbols: {Arg0} to {SymbolFileName}", sourceFile.FullName, symbolFileName);

				string dumpSymsArgs;

				// The rad dumper only handles pdbs; other symbol files use dump_syms even when UseRadSym is set.
				bool bUseRadSymForFile = bUseRadSym && sourceFile.GetExtension() == ".pdb";

				// dsymutil --fat64 writes universal monolithic dSYMs with a header dump_syms can't read, so dump a copy of the arm64 slice instead
				using Arm64SliceCopy arm64Slice = BuildHostPlatform.Current.Platform == UnrealTargetPlatform.Mac && IsFat64MachO(sourceFile) ? Arm64SliceCopy.Create(sourceFile) : null;

				string symbolDumperExeForFile = symbolDumperExecutable;
				if (bUseRadSymForFile)
				{
					symbolDumperExeForFile = radSymDymperExecuable;
					dumpSymsArgs = $"--breakpad \"{sourceFile.FullName}\" -out:\"{radSymbolTemp}\"";
				}
				else
				{
					string extraOptions = "";
					if (BuildHostPlatform.Current.Platform == UnrealTargetPlatform.Mac && arm64Slice == null)
					{
						// dump_syms has a bug where if a universal binary is fed into it, on an Intel mac, it will fail to find the current architecture
						// (but not on Arm macs). Specify the host architecture as a param to cause expected behavior (until we make one output per Arch)
						if (ArchitecturesInBinary(sourceFile).bIsMultiArch)
						{
							// ExtraOptions = $"-a {MacExports.HostArchitecture.AppleName} ";
							// Since IBs are universal and we typically only care about arm symbols, force
							// the arch to always be arm.
							extraOptions = $"-a arm64 ";
						}
					}

					FileReference dumpSource = arm64Slice?.ThinFile ?? sourceFile;
					dumpSymsArgs = extraOptions + "\"" + dumpSource.FullName + "\"";
				}

				// The text writer buffers the dump. A second buffer here could retry a failed write during cleanup.
				using FileStream rawSymbols = bUseRadSymForFile ? null : new FileStream(
					Path.Combine(Path.GetDirectoryName(symbolFileName), Path.GetRandomFileName() + ".rawpsym.tmp"),
					FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None, bufferSize: 0, FileOptions.DeleteOnClose);
				if (rawSymbols != null && !OperatingSystem.IsWindows())
				{
					// Unlink before writing so the OS reclaims the spool even if AutomationTool is killed.
					File.Delete(rawSymbols.Name);
				}
				IProcessResult result = bUseRadSymForFile
					? CommandUtils.Run(symbolDumperExeForFile, dumpSymsArgs, null, CommandUtils.ERunOptions.AppMustExist, null, FilterSpew, null, workingDirectory)
					: RunAndSpoolOutput(symbolDumperExeForFile, dumpSymsArgs, rawSymbols, workingDirectory);
				if (result.ExitCode == 0)
				{
					if (bUseRadSymForFile)
					{
						// rad dumper outputs to a file, we thunk to a custom exe to do symbol munging for speed.
						CommandUtils.Run(radProcessSymExecuable, $"\"{radSymbolTemp}\" \"{Unreal.RootDirectory.FullName}\"", null, CommandUtils.ERunOptions.AppMustExist, null, FilterSpew, null, workingDirectory);

						File.Move(radSymbolTemp, symbolFileName);
						symbolFiles.Add(new FileReference(symbolFileName));

					}
					else
					{
						if (!result.IsOutputComplete)
						{
							throw new AutomationException($"Symbol generation failed: Output from {Path.GetFileName(symbolDumperExeForFile)} for {sourceFile.FullName} was cut off, so {symbolFileName} would be incomplete. A process it started may have kept the output open past -WaitForStdStreams.");
						}

						try
						{
							rawSymbols.Position = 0;
							using (StreamReader reader = new StreamReader(rawSymbols, bufferSize: 4096))
							using (StreamWriter writer = new StreamWriter(symbolFileName))
							{
								ProcessSymbols(reader, writer, moduleName);
							}
							symbolFiles.Add(new FileReference(symbolFileName));
						}
						catch (Exception ex)
						{
							// There was a problem generating symbols with the dump_syms tool
							throw new AutomationException($"Symbol generation failed: Error Generating Symbols for {symbolFileName}, Error: {ExceptionUtils.FormatException(ex)}");
						}
					}
				}
				else
				{
					// If we fail, re-run with -v to log the error. Only the Linux dump_syms has -v. The Windows one treats -v as the
					// input file and the next argument as an output file, which would truncate the source symbol file.
					// Quote the path so a space in it isn't split off as an output file either. The symbols go to /dev/null so
					// only the -v diagnostics on stderr are logged.
					if (BuildHostPlatform.Current.Platform == UnrealTargetPlatform.Linux && !bUseRadSymForFile)
					{
						CommandUtils.Run(symbolDumperExecutable, $"-v \"{sourceFile.FullName}\" /dev/null", null, CommandUtils.ERunOptions.AppMustExist | CommandUtils.ERunOptions.AllowSpew, null, null, null, workingDirectory);
					}

					// There was a problem generating symbols with the dump_syms tool
					throw new AutomationException("Symbol generation failed: Error Generating Symbols: {0}", symbolFileName);
				}
			});

			// Apply the optional tag to the build products
			foreach (string tagName in FindTagNamesFromList(_parameters.Tag))
			{
				FindOrAddTagSet(tagNameToFileSet, tagName).UnionWith(symbolFiles);
			}

			// Add them to the list of build products
			buildProducts.UnionWith(symbolFiles);
			return Task.CompletedTask;
		}

		/// <summary>
		/// Gets the portable symbol file name for a symbol source file
		/// </summary>
		/// <param name="sourceFile">The symbol source file (eg. a .pdb or .dSYM)</param>
		/// <param name="moduleName">If set, the module name to name the symbol file after, instead of the source file</param>
		string GetSymbolFileName(FileReference sourceFile, string moduleName)
		{
			if (moduleName == null && _parameters.OutputDir == null)
			{
				return Path.ChangeExtension(sourceFile.FullName, ".psym");
			}

			DirectoryReference outputDir = _parameters.OutputDir ?? sourceFile.Directory;
			return FileReference.Combine(outputDir, (moduleName ?? sourceFile.GetFileNameWithoutExtension()) + ".psym").FullName;
		}

		/// <summary>
		/// Runs a symbol dumper and writes its stdout and stderr lines to a file, as they would have been captured.
		/// A captured dump is kept in a single StringBuilder, which a dump over 2^31 characters overflows.
		/// </summary>
		static IProcessResult RunAndSpoolOutput(string executable, string arguments, FileStream rawSymbols, string workingDirectory)
		{
			object writeLock = new object();
			using StreamWriter writer = new StreamWriter(rawSymbols, bufferSize: 4096, leaveOpen: true);
			Exception writeException = null;
			bool closed = false;

			// Called from the stdout and stderr reader threads
			string SpoolLine(string line)
			{
				lock (writeLock)
				{
					if (closed || writeException != null)
					{
						return null;
					}
					try
					{
						writer.WriteLine(line);
					}
					catch (Exception ex)
					{
						writeException = ex;
					}
				}
				return null;
			}

			IProcessResult result;
			try
			{
				result = CommandUtils.Run(executable, arguments, null, CommandUtils.ERunOptions.AppMustExist | CommandUtils.ERunOptions.AllowSpew | CommandUtils.ERunOptions.NoStdOutCapture, null, SpoolLine, null, workingDirectory);
			}
			finally
			{
				// Run can time out waiting for redirected output. Serialize the final flush with any remaining callbacks.
				lock (writeLock)
				{
					try
					{
						writer.Flush();
					}
					catch (Exception ex)
					{
						writeException ??= ex;
					}
					closed = true;
				}
			}
			if (writeException != null)
			{
				throw new AutomationException(writeException, "Symbol generation failed: Unable to write {0}", rawSymbols.Name);
			}
			return result;
		}

		/// <summary>
		/// Processes the raw symbol dump
		/// </summary>

		static bool ProcessSymbols(TextReader reader, TextWriter writer, string moduleName)
		{
			char[] fieldSeparator = { ' ' };
			string rootDirectory = CommandUtils.ConvertSeparators(PathSeparator.Slash, Unreal.RootDirectory.FullName).TrimEnd('/');

			bool bSawModule = false;
			for (string record = reader.ReadLine(); record != null; record = reader.ReadLine())
			{
				ReadOnlySpan<char> lineSpan = record;
				if (lineSpan.Contains(" = ", StringComparison.InvariantCulture))
				{
					Logger.LogInformation("{Text}", lineSpan.ToString());
					continue;
				}
				// Ignore any output from symbol dump before MODULE, these may included erroneous warnings, etc
				if (!bSawModule)
				{
					if (!lineSpan.StartsWith("MODULE", StringComparison.InvariantCulture))
					{
						continue;
					}

					bSawModule = true;

					// Preserve OS, architecture and debug ID; replace only the module name.
					if (moduleName != null)
					{
						string[] moduleFields = lineSpan.ToString().Split(fieldSeparator, 5);
						if (moduleFields.Length != 5)
						{
							throw new AutomationException("Symbol generation failed: Unexpected MODULE record: {0}", lineSpan.ToString());
						}
						writer.WriteLine(String.Format("MODULE {0} {1} {2} {3}", moduleFields[1], moduleFields[2], moduleFields[3], moduleName));
						continue;
					}
				}

				// Process source reference FILE blocks
				if (lineSpan.StartsWith("FILE", StringComparison.InvariantCulture))
				{
					// Convert to string only for FILE lines that need processing
					string line = lineSpan.ToString();
					string[] fields = line.Split(fieldSeparator, 3);

					// Check we got all the expected fields
					if (fields.Length == 3)
					{
						string fileName = CommandUtils.ConvertSeparators(PathSeparator.Slash, fields[2]);

						// If the file exists locally, and is within the root, convert path
						if (File.Exists(fileName) && fileName.StartsWith(rootDirectory, StringComparison.OrdinalIgnoreCase))
						{
							// Restore proper filename case on Windows (the symbol dump filenames are all lowercase)
							if (BuildHostPlatform.Current.Platform == UnrealTargetPlatform.Win64)
							{
								fileName = FileUtils.FindCorrectCase(new FileInfo(fileName)).FullName;
							}

							// Shave off the root directory
							writer.WriteLine(String.Format("FILE {0} {1}", fields[1], fileName.Substring(rootDirectory.Length + 1).Replace('\\', '/')));
							continue;
						}
					}
				}

				writer.WriteLine(lineSpan);
			}

			return true;

		}

		/// <summary>
		///  Filters the output from the dump_syms executable, which depending on the platform can be pretty spammy
		/// </summary>
		string FilterSpew(string message)
		{
			foreach (string filterString in s_outputFilterStrings)
			{
				if (message.Contains(filterString, StringComparison.InvariantCulture))
				{
					return null;
				}
			}

			return message;
		}

		/// <summary>
		/// Array of source strings to filter from output
		/// </summary>
		static readonly string[] s_outputFilterStrings = new string[] { "the DIE at offset", "warning: function", "warning: failed", ": in compilation unit" };

		/// <summary>
		/// Output this task out to an XML writer.
		/// </summary>
		public override void Write(XmlWriter writer)
		{
			Write(writer, _parameters);
		}

		/// <summary>
		/// Find all the tags which are used as inputs to this task
		/// </summary>
		/// <returns>The tag names which are read by this task</returns>
		public override IEnumerable<string> FindConsumedTagNames()
		{
			return FindTagNamesFromFilespec(_parameters.Files);
		}

		/// <summary>
		/// Find all the tags which are modified by this task
		/// </summary>
		/// <returns>The tag names which are modified by this task</returns>
		public override IEnumerable<string> FindProducedTagNames()
		{
			return FindTagNamesFromList(_parameters.Tag);
		}
	}
}

namespace BuildScripts.Automation
{
	class GeneratePsyms : BuildCommand
	{
		public override ExitCode Execute()
		{
			BuildGraph.Tasks.SymGenTaskParameters symGenParams = new BuildGraph.Tasks.SymGenTaskParameters();
			symGenParams.Files = ParseRequiredStringParam("Files");
			symGenParams.ModuleName = ParseOptionalStringParam("ModuleName");
			symGenParams.OutputDir = ParseOptionalDirectoryReferenceParam("OutputDir");

			BuildGraph.Tasks.SymGenTask symGenTask = new BuildGraph.Tasks.SymGenTask(symGenParams);
			symGenTask.ExecuteAsync(null, new HashSet<FileReference>(), new Dictionary<string, HashSet<FileReference>>()).GetAwaiter().GetResult();

			return ExitCode.Success;
		}
	}
}

