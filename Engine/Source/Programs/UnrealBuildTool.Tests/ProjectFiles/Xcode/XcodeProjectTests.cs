// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using EpicGames.Core;
using Microsoft.Extensions.Logging.Abstractions;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool.Tests.TestUtilities;
using UnrealBuildTool.XcodeProjectXcconfig;

namespace UnrealBuildTool.Tests;

/// <summary>
/// Tests for the response files and the batch of each source file of the Xcode project
/// </summary>
[TestClass]
public class XcodeProjectTests
{
	/// <summary>
	/// Checks that the response file of Alpha with the toolchain definition ALPHA=1 and the toolchain undefinition BETA has -DALPHA=1, then -UBETA, after -DMONOLITHIC_BUILD=1
	/// </summary>
	[TestMethod]
	public void ResponseFileOfAlphaHasToolchainDefinitionAlphaEquals1ThenUndefinitionBetaAfterMonolithicBuild()
	{
		string text = GetResponseFileOfAlpha(new ToolchainDefines(["ALPHA=1"], ["BETA"]));

		StringAssert.Contains(text, " -D__INTELLISENSE__ -DMONOLITHIC_BUILD=1 -DALPHA=1 -UBETA", StringComparison.Ordinal);
	}

	/// <summary>
	/// Checks that the response file of Alpha quotes the toolchain definition ALPHA with the value "a b"
	/// </summary>
	[TestMethod]
	public void ResponseFileOfAlphaQuotesToolchainDefinitionAlphaWithTheValueAB()
	{
		string text = GetResponseFileOfAlpha(new ToolchainDefines(["ALPHA=a b"], []));

		StringAssert.Contains(text, " -D\"ALPHA=a b\"", StringComparison.Ordinal);
	}

	/// <summary>
	/// Checks that the response file of Alpha without toolchain defines has only the two IntelliSense definitions and no undefinition
	/// </summary>
	[TestMethod]
	public void ResponseFileOfAlphaWithNoToolchainDefinesHasOnlyTheTwoIntelliSenseDefinitions()
	{
		string text = GetResponseFileOfAlpha(new ToolchainDefines([], []));

		StringAssert.Contains(text, " -D__INTELLISENSE__ -DMONOLITHIC_BUILD=1 -fno-rtti", StringComparison.Ordinal);
		Assert.IsFalse(text.Contains(" -U", StringComparison.Ordinal), text);
	}

	/// <summary>
	/// Checks that a file in Alpha/Private goes to batch 0 when batches 0 and 1 are two modules of the rules of Alpha, as when two targets add Alpha
	/// </summary>
	[TestMethod]
	public void FileUnderAlphaGoesToTheFirstOfTwoAlphaBatches()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		DirectoryReference rootDirectory = new(testRootDirectory.TemporaryDirectory);
		(UEBuildModuleCPP alpha, _) = CreateAlphaAndBeta(rootDirectory);
		(UnrealBatchedFilesLookup lookup, List<UnrealBatchedFiles> batches) = CreateLookup(rootDirectory, [alpha, WithGeneratedCodeDirectory(alpha, alpha.GeneratedCodeDirectory)]);

		AssertBatch(batches[0], lookup, batches, FileReference.Combine(alpha.ModuleDirectory, "Private", "Alpha.cpp"));
	}

	/// <summary>
	/// Checks that a file in Alpha/Generated goes to batch 0 (Alpha) and not to the nearer batch 1 (Beta) when Alpha/Generated is the generated code directory of Beta
	/// </summary>
	[TestMethod]
	public void FirstMatchingBatchWinsOverTheNearestDirectory()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		DirectoryReference rootDirectory = new(testRootDirectory.TemporaryDirectory);
		(UEBuildModuleCPP alpha, UEBuildModuleCPP beta) = CreateAlphaAndBeta(rootDirectory);
		DirectoryReference generatedCodeDirectory = DirectoryReference.Combine(alpha.ModuleDirectory, "Generated");
		(UnrealBatchedFilesLookup lookup, List<UnrealBatchedFiles> batches) = CreateLookup(rootDirectory, [alpha, WithGeneratedCodeDirectory(beta, generatedCodeDirectory)]);

		AssertBatch(batches[0], lookup, batches, FileReference.Combine(generatedCodeDirectory, "Beta.gen.cpp"));
	}

	/// <summary>
	/// Checks that a file in Intermediate/Beta/Inc goes to batch 1 (Beta) when Intermediate/Beta/Inc is the generated code directory of Beta and batch 0 is Alpha
	/// </summary>
	[TestMethod]
	public void FileUnderGeneratedCodeDirectoryGoesToItsBatch()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		DirectoryReference rootDirectory = new(testRootDirectory.TemporaryDirectory);
		(UEBuildModuleCPP alpha, UEBuildModuleCPP beta) = CreateAlphaAndBeta(rootDirectory);
		DirectoryReference generatedCodeDirectory = DirectoryReference.Combine(beta.IntermediateDirectory, "Inc");
		(UnrealBatchedFilesLookup lookup, List<UnrealBatchedFiles> batches) = CreateLookup(rootDirectory, [alpha, WithGeneratedCodeDirectory(beta, generatedCodeDirectory)]);

		AssertBatch(batches[1], lookup, batches, FileReference.Combine(generatedCodeDirectory, "Beta.gen.cpp"));
	}

	/// <summary>
	/// Checks that a file in Other, outside the module directories of Alpha and Beta, has no batch
	/// </summary>
	[TestMethod]
	public void FileOutsideEveryModuleHasNoBatch()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		DirectoryReference rootDirectory = new(testRootDirectory.TemporaryDirectory);
		(UEBuildModuleCPP alpha, UEBuildModuleCPP beta) = CreateAlphaAndBeta(rootDirectory);
		(UnrealBatchedFilesLookup lookup, List<UnrealBatchedFiles> batches) = CreateLookup(rootDirectory, [alpha, beta]);

		AssertBatch(null, lookup, batches, FileReference.Combine(rootDirectory, "Other", "Other.cpp"));
	}

	/// <summary>
	/// Adds Alpha of a stub target with a stub compile environment, then its toolchain defines, to the data of a new Xcode project in a test directory, and writes the response file of its batch
	/// </summary>
	/// <param name="toolchainDefines">The toolchain defines of Alpha</param>
	/// <returns>The text of the response file</returns>
	private static string GetResponseFileOfAlpha(ToolchainDefines toolchainDefines)
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		DirectoryReference rootDirectory = new(testRootDirectory.TemporaryDirectory);
		UEBuildTarget target = TestStubTargets.CreateStubTarget(rootDirectory, [(UEBuildBinaryType.DynamicLinkLibrary, ["Alpha"])], out _);
		UEBuildModuleCPP module = target.Binaries[0].Modules.OfType<UEBuildModuleCPP>().Single(x => x.Name == "Alpha");
		UnrealData unrealData = new(FileReference.Combine(rootDirectory, "Test.xcodeproj"), false, false, "", "", false);

		unrealData.AddModuleForIntelliSense(module, TestStubTargets.CreateGlobalCompileEnvironment());
		unrealData.AddToolchainDefinesForIntelliSense(module, toolchainDefines);
		UnrealBatchedFiles batch = unrealData.BatchedFiles[module.Rules.Target.Platform].Single();
		batch.GenerateResponseFile();

		return FileReference.ReadAllText(batch.ResponseFile);
	}

	/// <summary>
	/// Creates a stub target with Alpha and Beta in one binary
	/// </summary>
	/// <param name="rootDirectory">The test directory</param>
	/// <returns>The modules Alpha and Beta</returns>
	private static (UEBuildModuleCPP Alpha, UEBuildModuleCPP Beta) CreateAlphaAndBeta(DirectoryReference rootDirectory)
	{
		UEBuildTarget target = TestStubTargets.CreateStubTarget(rootDirectory, [(UEBuildBinaryType.DynamicLinkLibrary, ["Alpha", "Beta"])], out _);
		UEBuildModuleCPP[] modules = [.. target.Binaries[0].Modules.OfType<UEBuildModuleCPP>()];
		return (modules.Single(x => x.Name == "Alpha"), modules.Single(x => x.Name == "Beta"));
	}

	/// <summary>
	/// Creates another module of the rules of a module, with a generated code directory
	/// </summary>
	/// <param name="module">The module whose rules and intermediate directories the new module gets</param>
	/// <param name="generatedCodeDirectory">The generated code directory, or null for none</param>
	/// <returns>The new module</returns>
	private static UEBuildModuleCPP WithGeneratedCodeDirectory(UEBuildModuleCPP module, DirectoryReference? generatedCodeDirectory)
	{
		return new(module.Rules, module.IntermediateDirectory, module.IntermediateDirectoryNoArch, generatedCodeDirectory, NullLogger.Instance);
	}

	/// <summary>
	/// Adds modules with a stub compile environment, in order, to the data of a new Xcode project in a test directory, and creates the lookup of their batches
	/// </summary>
	/// <param name="rootDirectory">The test directory</param>
	/// <param name="modules">The modules, all of one platform</param>
	/// <returns>The lookup and the batches in their order</returns>
	private static (UnrealBatchedFilesLookup Lookup, List<UnrealBatchedFiles> Batches) CreateLookup(DirectoryReference rootDirectory, UEBuildModuleCPP[] modules)
	{
		UnrealData unrealData = new(FileReference.Combine(rootDirectory, "Test.xcodeproj"), false, false, "", "", false);
		foreach (UEBuildModuleCPP module in modules)
		{
			unrealData.AddModuleForIntelliSense(module, TestStubTargets.CreateGlobalCompileEnvironment());
		}

		List<UnrealBatchedFiles> batches = unrealData.BatchedFiles[modules[0].Rules.Target.Platform];
		return (new UnrealBatchedFilesLookup(batches), batches);
	}

	/// <summary>
	/// Checks that the lookup finds the expected batch of a file, and the first batch whose module contains the file
	/// </summary>
	/// <param name="expected">The expected batch, or null for none</param>
	/// <param name="lookup">The lookup of the batches</param>
	/// <param name="batches">The batches in their order</param>
	/// <param name="file">The file</param>
	private static void AssertBatch(UnrealBatchedFiles? expected, UnrealBatchedFilesLookup lookup, List<UnrealBatchedFiles> batches, FileReference file)
	{
		UnrealBatchedFiles? batch = lookup.Find(file);

		Assert.AreSame(expected, batch);
		Assert.AreSame(batches.FirstOrDefault(x => x.Module.ContainsFile(file)), batch);
		Assert.AreSame(batch, lookup.Find(file));
	}
}
