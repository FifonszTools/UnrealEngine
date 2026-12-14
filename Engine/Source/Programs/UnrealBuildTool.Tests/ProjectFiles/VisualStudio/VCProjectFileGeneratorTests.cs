// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using Microsoft.Extensions.Logging.Abstractions;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool.Tests.TestUtilities;

namespace UnrealBuildTool.Tests;

/// <summary>
/// Tests for the solution formats that the Visual Studio generator writes
/// </summary>
[TestClass]
public class VCProjectFileGeneratorTests
{
	/// <summary>
	/// Checks that a .sln is always written for Visual Studio 2022
	/// </summary>
	[TestMethod]
	public void TestShouldWriteSlnForVisualStudio2022()
	{
		Assert.IsTrue(VCProjectFileGenerator.ShouldWriteSln(VCProjectFileFormat.VisualStudio2022, writeOnlySlnxForVisualStudio2026: false));
		Assert.IsTrue(VCProjectFileGenerator.ShouldWriteSln(VCProjectFileFormat.VisualStudio2022, writeOnlySlnxForVisualStudio2026: true));
	}

	/// <summary>
	/// Checks that -SlnxOnly stops the .sln for Visual Studio 2026
	/// </summary>
	[TestMethod]
	public void TestShouldWriteSlnForVisualStudio2026()
	{
		Assert.IsTrue(VCProjectFileGenerator.ShouldWriteSln(VCProjectFileFormat.VisualStudio2026, writeOnlySlnxForVisualStudio2026: false));
		Assert.IsFalse(VCProjectFileGenerator.ShouldWriteSln(VCProjectFileFormat.VisualStudio2026, writeOnlySlnxForVisualStudio2026: true));
	}

	/// <summary>
	/// Checks that a .sln is always written for an unresolved format
	/// </summary>
	[TestMethod]
	public void TestShouldWriteSlnForUnresolvedFormat()
	{
		Assert.IsTrue(VCProjectFileGenerator.ShouldWriteSln(VCProjectFileFormat.Default, writeOnlySlnxForVisualStudio2026: false));
		Assert.IsTrue(VCProjectFileGenerator.ShouldWriteSln(VCProjectFileFormat.Default, writeOnlySlnxForVisualStudio2026: true));
	}

	/// <summary>
	/// Checks that -SlnxOnly sets WriteOnlySlnxForVisualStudio2026
	/// </summary>
	[TestMethod]
	public void TestSlnxOnlyCommandLineOption()
	{
		VCProjectFileSettings settings = new();
		new CommandLineArguments([]).ApplyTo(settings);
		Assert.IsFalse(settings.WriteOnlySlnxForVisualStudio2026);

		CommandLineArguments arguments = new(["-SlnxOnly"]);
		arguments.ApplyTo(settings);
		Assert.IsTrue(settings.WriteOnlySlnxForVisualStudio2026);
		Assert.IsFalse(arguments.GetUnusedArguments().Any());
	}

	/// <summary>
	/// Checks that only a prefix followed by platform names, sorted and once each as -Platforms writes them, counts as a platform suffix
	/// </summary>
	[TestMethod]
	public void TestHasPlatformSuffix()
	{
		Assert.IsTrue(VCProjectFileGenerator.HasPlatformSuffix("UE_Win64", "UE_", s_platformNames));
		Assert.IsTrue(VCProjectFileGenerator.HasPlatformSuffix("UE_LinuxArm64Win64", "UE_", s_platformNames));
		Assert.IsTrue(VCProjectFileGenerator.HasPlatformSuffix("UE_LinuxLinuxArm64", "UE_", s_platformNames));
		Assert.IsFalse(VCProjectFileGenerator.HasPlatformSuffix("UE_", "UE_", s_platformNames));
		Assert.IsFalse(VCProjectFileGenerator.HasPlatformSuffix("UE_Mine", "UE_", s_platformNames));
		Assert.IsFalse(VCProjectFileGenerator.HasPlatformSuffix("UE_Win64Old", "UE_", s_platformNames));
		Assert.IsFalse(VCProjectFileGenerator.HasPlatformSuffix("UE_Win64Linux", "UE_", s_platformNames));
		Assert.IsFalse(VCProjectFileGenerator.HasPlatformSuffix("UE_Win64Win64", "UE_", s_platformNames));
		Assert.IsFalse(VCProjectFileGenerator.HasPlatformSuffix("Lyra_Win64", "UE_", s_platformNames));
	}

	/// <summary>
	/// Checks that the solutions with a platform suffix and the project file folders of those solutions are deleted, and nothing else
	/// </summary>
	[TestMethod]
	public void TestDeletePlatformSuffixedProjectFiles()
	{
		using SafeTestDirectory testDirectory = TestDirs.Create();
		DirectoryReference root = new(testDirectory.TemporaryDirectory);
		string[] deletedFiles = ["UE_Win64.sln", "UE_Win64.slnx", "UE_LinuxWin64.sln", "DotNet_UE_Mac.slnx", "Automation_UE_Win64.sln"];
		string[] keptFiles = ["UE.sln", "UE_Mine.sln", "UE_Win64Linux.sln", "UE_Win64.sln.DotSettings.user", "Lyra_Win64.sln"];
		foreach (string file in deletedFiles.Concat(keptFiles))
		{
			FileReference.WriteAllText(FileReference.Combine(root, file), file);
		}
		DirectoryReference intermediateProjectFiles = DirectoryReference.Combine(root, "Intermediate", "ProjectFiles");
		string[] deletedFolders = ["ProjectFilesWin64", "ProjectFilesLinuxWin64", "ProjectFilesMac"];
		string[] keptFolders = ["ProjectFiles", "ProjectFilesBackup", "ProjectFilesLinux"];
		foreach (string folder in deletedFolders.Concat(keptFolders))
		{
			DirectoryReference.CreateDirectory(DirectoryReference.Combine(root, "Intermediate", folder));
		}

		VCProjectFileGenerator.DeletePlatformSuffixedProjectFiles(root, "UE", intermediateProjectFiles, s_platformNames, NullLogger.Instance);

		Assert.IsFalse(deletedFiles.Any(x => FileReference.Exists(FileReference.Combine(root, x))));
		Assert.IsTrue(keptFiles.All(x => FileReference.Exists(FileReference.Combine(root, x))));
		Assert.IsFalse(deletedFolders.Any(x => DirectoryReference.Exists(DirectoryReference.Combine(root, "Intermediate", x))));
		Assert.IsTrue(keptFolders.All(x => DirectoryReference.Exists(DirectoryReference.Combine(root, "Intermediate", x))));
	}

	/// <summary>
	/// Checks that the .slnx text is built while the .sln text is built, that the result is true, that the .sln and the .slnx hold their texts, and that the .sln path and then the .slnx path are logged
	/// </summary>
	[TestMethod]
	public void TestWriteSolutionFilesBuildsSlnxWhileSlnIsBuilt()
	{
		using SafeTestDirectory testDirectory = TestDirs.Create();
		DirectoryReference root = new(testDirectory.TemporaryDirectory);
		FileReference slnFilePath = FileReference.Combine(root, "UE.sln");
		FileReference slnxFilePath = slnFilePath.ChangeExtension(".slnx");
		CapturingLogger logger = new();
		using ManualResetEventSlim slnxBuilding = new();
		bool slnxBuiltWhileSlnIsBuilt = false;

		string BuildSolution(bool forSlnx)
		{
			if (forSlnx)
			{
				slnxBuilding.Set();
				return SlnxText;
			}
			slnxBuiltWhileSlnIsBuilt = slnxBuilding.Wait(TimeSpan.FromMinutes(1));
			return SlnText;
		}

		bool success = VCProjectFileGenerator.WriteSolutionFiles(slnFilePath, writeSln: true, BuildSolution, logger);

		Assert.IsTrue(slnxBuiltWhileSlnIsBuilt, "The .slnx text was not built while the .sln text was built");
		Assert.IsTrue(success);
		Assert.AreEqual(SlnText, FileReference.ReadAllText(slnFilePath));
		Assert.AreEqual(SlnxText, FileReference.ReadAllText(slnxFilePath));
		FileReference[] expectedLoggedPaths = [slnFilePath, slnxFilePath];
		CollectionAssert.AreEqual(expectedLoggedPaths, logger.FileReferences);
	}

	/// <summary>
	/// Checks that an exception of the .slnx build surfaces as the same object after the .sln is written with its text, that no .slnx is written, and that only the .sln path is logged
	/// </summary>
	[TestMethod]
	public void TestWriteSolutionFilesWritesSlnBeforeSlnxExceptionSurfaces()
	{
		using SafeTestDirectory testDirectory = TestDirs.Create();
		DirectoryReference root = new(testDirectory.TemporaryDirectory);
		FileReference slnFilePath = FileReference.Combine(root, "UE.sln");
		FileReference slnxFilePath = slnFilePath.ChangeExtension(".slnx");
		CapturingLogger logger = new();
		InvalidOperationException slnxException = new("The .slnx build failed");

		string BuildSolution(bool forSlnx) => forSlnx ? throw slnxException : SlnText;

		InvalidOperationException thrown = Assert.ThrowsExactly<InvalidOperationException>(() => VCProjectFileGenerator.WriteSolutionFiles(slnFilePath, writeSln: true, BuildSolution, logger));

		Assert.AreSame(slnxException, thrown);
		Assert.AreEqual(SlnText, FileReference.ReadAllText(slnFilePath));
		Assert.IsFalse(FileReference.Exists(slnxFilePath));
		FileReference[] expectedLoggedPaths = [slnFilePath];
		CollectionAssert.AreEqual(expectedLoggedPaths, logger.FileReferences);
	}

	/// <summary>
	/// Checks that an exception of the .sln build surfaces as the same object only after the .slnx build has ended with its own exception, that neither file is written, and that nothing is logged
	/// </summary>
	[TestMethod]
	public void TestWriteSolutionFilesWaitsForSlnxBeforeSlnException()
	{
		using SafeTestDirectory testDirectory = TestDirs.Create();
		DirectoryReference root = new(testDirectory.TemporaryDirectory);
		FileReference slnFilePath = FileReference.Combine(root, "UE.sln");
		FileReference slnxFilePath = slnFilePath.ChangeExtension(".slnx");
		CapturingLogger logger = new();
		using ManualResetEventSlim slnFailing = new();
		using ManualResetEventSlim slnxReleased = new();
		using ManualResetEventSlim slnxEnded = new();
		InvalidOperationException slnException = new("The .sln build failed");
		InvalidOperationException slnxException = new("The .slnx build failed");
		bool slnxReleasedInTime = false;
		Exception? thrown = null;
		bool slnxEndedWhenThrown = false;

		string BuildSolution(bool forSlnx)
		{
			if (!forSlnx)
			{
				slnFailing.Set();
				throw slnException;
			}
			try
			{
				slnxReleasedInTime = slnxReleased.Wait(TimeSpan.FromMinutes(1));
				throw slnxException;
			}
			finally
			{
				slnxEnded.Set();
			}
		}

		Thread caller = new(() =>
		{
			try
			{
				_ = VCProjectFileGenerator.WriteSolutionFiles(slnFilePath, writeSln: true, BuildSolution, logger);
			}
			catch (Exception exception)
			{
				slnxEndedWhenThrown = slnxEnded.IsSet;
				thrown = exception;
			}
		})
		{
			IsBackground = true
		};
		caller.Start();
		// The .slnx build is released only once the caller waits for it, so a method that skips the wait has always thrown first
		bool callerBlockedOrEnded = SpinWait.SpinUntil(() => !caller.IsAlive || (slnFailing.IsSet && caller.ThreadState.HasFlag(ThreadState.WaitSleepJoin)), TimeSpan.FromMinutes(1));
		slnxReleased.Set();
		bool callerEnded = caller.Join(TimeSpan.FromMinutes(1));

		Assert.IsTrue(callerBlockedOrEnded, "The method neither blocked nor threw after the .sln build failed");
		Assert.IsTrue(callerEnded, "The method did not end after the .slnx build was released");
		Assert.AreSame(slnException, thrown);
		Assert.IsTrue(slnxEndedWhenThrown, "The method threw before the .slnx build ended");
		Assert.IsTrue(slnxReleasedInTime, "The .slnx build was not released in time");
		Assert.IsFalse(FileReference.Exists(slnFilePath));
		Assert.IsFalse(FileReference.Exists(slnxFilePath));
		Assert.AreEqual(0, logger.FileReferences.Length);
	}

	/// <summary>
	/// Checks that without the .sln only the .slnx text is built, the stale .sln is deleted, the .slnx holds its text, the result is true, and the deleted .sln path and then the .slnx path are logged
	/// </summary>
	[TestMethod]
	public void TestWriteSolutionFilesDeletesStaleSlnWhenSlnIsNotWritten()
	{
		using SafeTestDirectory testDirectory = TestDirs.Create();
		DirectoryReference root = new(testDirectory.TemporaryDirectory);
		FileReference slnFilePath = FileReference.Combine(root, "UE.sln");
		FileReference slnxFilePath = slnFilePath.ChangeExtension(".slnx");
		FileReference.WriteAllText(slnFilePath, "Stale solution");
		CapturingLogger logger = new();
		List<bool> arguments = [];

		string BuildSolution(bool forSlnx)
		{
			arguments.Add(forSlnx);
			return forSlnx ? SlnxText : SlnText;
		}

		bool success = VCProjectFileGenerator.WriteSolutionFiles(slnFilePath, writeSln: false, BuildSolution, logger);

		bool[] expectedArguments = [true];
		CollectionAssert.AreEqual(expectedArguments, arguments);
		Assert.IsFalse(FileReference.Exists(slnFilePath));
		Assert.AreEqual(SlnxText, FileReference.ReadAllText(slnxFilePath));
		Assert.IsTrue(success);
		FileReference[] expectedLoggedPaths = [slnFilePath, slnxFilePath];
		CollectionAssert.AreEqual(expectedLoggedPaths, logger.FileReferences);
	}

	/// <summary>
	/// Checks that the .slnx build sees the ProjectFileGenerator.Current of the caller, and that the .slnx holds its text
	/// </summary>
	[TestMethod]
	public void TestWriteSolutionFilesBuildsSlnxWithTheCallerGenerator()
	{
		using SafeTestDirectory testDirectory = TestDirs.Create();
		DirectoryReference root = new(testDirectory.TemporaryDirectory);
		FileReference slnFilePath = FileReference.Combine(root, "UE.sln");
		FileReference slnxFilePath = slnFilePath.ChangeExtension(".slnx");
		CapturingLogger logger = new();
		ProjectFileGenerator? previousGenerator = ProjectFileGenerator.Current;
		try
		{
			TestProjectFileGenerator generator = new();
			ProjectFileGenerator.Current = generator;
			ProjectFileGenerator? slnxGenerator = null;

			string BuildSolution(bool forSlnx)
			{
				if (forSlnx)
				{
					slnxGenerator = ProjectFileGenerator.Current;
					return SlnxText;
				}
				return SlnText;
			}

			_ = VCProjectFileGenerator.WriteSolutionFiles(slnFilePath, writeSln: true, BuildSolution, logger);

			Assert.AreSame(generator, slnxGenerator);
			Assert.AreEqual(SlnxText, FileReference.ReadAllText(slnxFilePath));
		}
		finally
		{
			ProjectFileGenerator.Current = previousGenerator;
		}
	}

	/// <summary>
	/// Text of the .sln in the WriteSolutionFiles tests
	/// </summary>
	private const string SlnText = "Microsoft Visual Studio Solution File, Format Version 12.00";

	/// <summary>
	/// Text of the .slnx in the WriteSolutionFiles tests
	/// </summary>
	private const string SlnxText = "<Solution />";

	/// <summary>
	/// Logger that records, in call order, every FileReference value in the structured state of each log call
	/// </summary>
	private sealed class CapturingLogger : ILogger
	{
		/// <summary>
		/// Guards the recorded values
		/// </summary>
		private readonly Lock _lock = new();

		/// <summary>
		/// The recorded values, in call order
		/// </summary>
		private readonly List<FileReference> _fileReferences = [];

		/// <summary>
		/// A copy of the recorded values, in call order
		/// </summary>
		public FileReference[] FileReferences
		{
			get
			{
				lock (_lock)
				{
					return [.. _fileReferences];
				}
			}
		}

		/// <inheritdoc/>
		public IDisposable? BeginScope<TState>(TState state) where TState : notnull => null;

		/// <inheritdoc/>
		public bool IsEnabled(LogLevel logLevel) => true;

		/// <inheritdoc/>
		public void Log<TState>(LogLevel logLevel, EventId eventId, TState state, Exception? exception, Func<TState, Exception?, string> formatter)
		{
			if (state is IEnumerable<KeyValuePair<string, object?>> values)
			{
				lock (_lock)
				{
					_fileReferences.AddRange(values.Select(x => x.Value).OfType<FileReference>());
				}
			}
		}
	}

	/// <summary>
	/// Project file with no content
	/// </summary>
	/// <param name="projectFilePath">Path to the project file</param>
	private sealed class TestProjectFile(FileReference projectFilePath) : ProjectFile(projectFilePath, projectFilePath.Directory);

	/// <summary>
	/// Project file generator that writes nothing
	/// </summary>
	private sealed class TestProjectFileGenerator() : ProjectFileGenerator(null, new CSharpProjectCache(NullLogger.Instance))
	{
		/// <inheritdoc/>
		public override string ProjectFileExtension => ".test";

		/// <inheritdoc/>
		public override void CleanProjectFiles(DirectoryReference inPrimaryProjectDirectory, string inPrimaryProjectName, DirectoryReference inIntermediateProjectFilesDirectory, ILogger logger)
		{
		}

		/// <inheritdoc/>
		protected override ProjectFile AllocateProjectFile(FileReference initFilePath, DirectoryReference baseDir) => new TestProjectFile(initFilePath);

		/// <inheritdoc/>
		protected override bool WritePrimaryProjectFile(ProjectFile? ubtProject, PlatformProjectGeneratorCollection platformProjectGenerators, ILogger logger) => true;
	}

	private static readonly string[] s_platformNames = ["Linux", "LinuxArm64", "Mac", "Win64"];
}
