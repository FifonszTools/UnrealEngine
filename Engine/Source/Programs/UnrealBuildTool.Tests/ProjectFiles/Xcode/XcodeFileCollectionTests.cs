// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using EpicGames.Core;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool.Tests.TestUtilities;
using UnrealBuildTool.XcodeProjectXcconfig;

namespace UnrealBuildTool.Tests;

/// <summary>
/// Tests for the walk from a source directory to the nearest *.Build.cs file in the Xcode file collection
/// </summary>
[TestClass]
public class XcodeFileCollectionTests
{
	/// <summary>
	/// Checks that after the walk from Source/Alpha/Private/A, the walk from Source/Alpha/Private/B gives the length of the full name of Source/Alpha, which holds the *.Build.cs file, and checks only Source/Alpha/Private/B for one
	/// </summary>
	[TestMethod]
	public void BuildFileWalkScansOnlyTheNewDirectoryOfASibling()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		(DirectoryReference alpha, _, DirectoryReference directoryA, DirectoryReference directoryB) = GetDirectories(new DirectoryReference(testRootDirectory.TemporaryDirectory));
		Dictionary<DirectoryReference, int> directoryToOffset = [];
		List<DirectoryReference> checkedDirectories = [];
		Func<DirectoryReference, bool> hasBuildFile = RecordChecks(checkedDirectories, alpha);
		XcodeFileCollection.GetBuildFileOffset(directoryA, directoryToOffset, hasBuildFile);
		checkedDirectories.Clear();

		int offset = XcodeFileCollection.GetBuildFileOffset(directoryB, directoryToOffset, hasBuildFile);

		Assert.AreEqual(alpha.FullName.Length, offset);
		Assert.IsTrue(checkedDirectories.SequenceEqual([directoryB]));
	}

	/// <summary>
	/// Checks that the walk from Source/Alpha/Private/A gives Source/Alpha/Private/A, Source/Alpha/Private and Source/Alpha the length of the full name of Source/Alpha, which holds the *.Build.cs file
	/// </summary>
	[TestMethod]
	public void BuildFileWalkCachesEveryDirectoryItVisits()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		(DirectoryReference alpha, DirectoryReference privateDirectory, DirectoryReference directoryA, _) = GetDirectories(new DirectoryReference(testRootDirectory.TemporaryDirectory));
		Dictionary<DirectoryReference, int> directoryToOffset = [];

		XcodeFileCollection.GetBuildFileOffset(directoryA, directoryToOffset, directory => directory == alpha);

		Assert.IsTrue(directoryToOffset.Keys.OrderByDescending(x => x.FullName.Length).SequenceEqual([directoryA, privateDirectory, alpha]));
		Assert.IsTrue(directoryToOffset.Values.All(x => x == alpha.FullName.Length));
	}

	/// <summary>
	/// Checks that the walk from Source/Alpha/Private/A gives NoBuildFileOffset to Source/Alpha/Private/A and to each of its parents up to the root when no directory holds a *.Build.cs file
	/// </summary>
	[TestMethod]
	public void BuildFileWalkGivesNoOffsetWithoutABuildFile()
	{
		using SafeTestDirectory testRootDirectory = TestDirs.Create();
		(_, _, DirectoryReference directoryA, _) = GetDirectories(new DirectoryReference(testRootDirectory.TemporaryDirectory));
		Dictionary<DirectoryReference, int> directoryToOffset = [];

		int offset = XcodeFileCollection.GetBuildFileOffset(directoryA, directoryToOffset, _ => false);

		Assert.AreEqual(XcodeFileCollection.NoBuildFileOffset, offset);
		Assert.IsTrue(directoryToOffset.Keys.OrderByDescending(x => x.FullName.Length).SequenceEqual(GetDirectoryAndParents(directoryA)));
		Assert.IsTrue(directoryToOffset.Values.All(x => x == XcodeFileCollection.NoBuildFileOffset));
	}

	/// <summary>
	/// Gets the directories of the walks under a test directory
	/// </summary>
	/// <param name="rootDirectory">The test directory</param>
	/// <returns>Source/Alpha, its Private directory, and A and B in Private</returns>
	private static (DirectoryReference Alpha, DirectoryReference Private, DirectoryReference A, DirectoryReference B) GetDirectories(DirectoryReference rootDirectory)
	{
		DirectoryReference alpha = DirectoryReference.Combine(rootDirectory, "Source", "Alpha");
		DirectoryReference privateDirectory = DirectoryReference.Combine(alpha, "Private");
		return (alpha, privateDirectory, DirectoryReference.Combine(privateDirectory, "A"), DirectoryReference.Combine(privateDirectory, "B"));
	}

	/// <summary>
	/// Creates a check for a *.Build.cs file that records each directory it checks
	/// </summary>
	/// <param name="checkedDirectories">Receives each checked directory</param>
	/// <param name="buildFileDirectory">The only directory that holds a *.Build.cs file</param>
	/// <returns>The check</returns>
	private static Func<DirectoryReference, bool> RecordChecks(List<DirectoryReference> checkedDirectories, DirectoryReference buildFileDirectory)
	{
		return directory =>
		{
			checkedDirectories.Add(directory);
			return directory == buildFileDirectory;
		};
	}

	/// <summary>
	/// Gets a directory and each of its parents up to the root
	/// </summary>
	/// <param name="directory">The directory</param>
	/// <returns>The directory, then its parents from the nearest to the root</returns>
	private static IEnumerable<DirectoryReference> GetDirectoryAndParents(DirectoryReference directory)
	{
		for (DirectoryReference? current = directory; current != null; current = current.ParentDirectory)
		{
			yield return current;
		}
	}
}
