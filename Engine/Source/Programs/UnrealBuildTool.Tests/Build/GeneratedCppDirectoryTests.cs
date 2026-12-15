// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.IO;
using System.Linq;
using EpicGames.Core;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildBase;

namespace UnrealBuildTool.Tests;

/// <summary>
/// Tests for the generated files that a module compiles from a generated code directory
/// </summary>
[TestClass]
public class GeneratedCppDirectoryTests
{
	/// <summary>
	/// Name of the file that UHT declares it will write
	/// </summary>
	private const string DeclaredFileName = "Declared.gen.cpp";

	/// <summary>
	/// Creates a UHT directory that declares Declared.gen.cpp, after its prepopulated listing was reset as build scripts reset it
	/// </summary>
	/// <param name="root">Root directory of the test</param>
	/// <param name="filesOnDisk">Names of the files in the directory</param>
	/// <returns>The generated code directory</returns>
	private static UEBuildModuleCPP.GeneratedCppDirectory CreateResetDirectory(DirectoryReference root, string[] filesOnDisk)
	{
		DirectoryReference location = DirectoryReference.Combine(root, "UHT");
		DirectoryReference.CreateDirectory(location);
		foreach (string fileName in filesOnDisk)
		{
			FileReference.WriteAllText(FileReference.Combine(location, fileName), "");
		}

		DirectoryItem directory = DirectoryItem.GetItemByDirectoryReference(location);
		directory.PrepopulateCache([DeclaredFileName]);
		directory.ResetCachedInfo();
		return new(directory, [FileItem.GetItemByFileReference(FileReference.Combine(location, DeclaredFileName))]);
	}

	/// <summary>
	/// Gets the sorted names of the files to compile from a generated code directory
	/// </summary>
	/// <param name="directory">The generated code directory</param>
	/// <param name="includeUndeclaredFiles">Whether the target has UHT plugins</param>
	/// <returns>The file names</returns>
	private static string[] GetFileNames(UEBuildModuleCPP.GeneratedCppDirectory directory, bool includeUndeclaredFiles) => [.. directory.GetFiles(includeUndeclaredFiles).Select(file => file.Name).Order(StringComparer.Ordinal)];

	/// <summary>
	/// Checks that Deleted.gen.cpp, left by a header that no longer exists, is not compiled when the target has no UHT plugins
	/// </summary>
	[TestMethod]
	public void TestStaleFileIsSkippedWithoutUhtPlugins()
	{
		DirectoryReference root = DirectoryReference.Combine(new DirectoryReference(Path.GetTempPath()), Guid.NewGuid().ToString());
		try
		{
			UEBuildModuleCPP.GeneratedCppDirectory directory = CreateResetDirectory(root, [DeclaredFileName, "Deleted.gen.cpp"]);
			string[] names = GetFileNames(directory, false);
			Assert.IsTrue(names.SequenceEqual([DeclaredFileName]), String.Join(", ", names));
		}
		finally
		{
			DirectoryReference.Delete(root, true);
		}
	}

	/// <summary>
	/// Checks that Declared.rpc.gen.cpp, written by a UHT plugin exporter, is compiled when the target has UHT plugins
	/// </summary>
	[TestMethod]
	public void TestUndeclaredFileIsFoundWithUhtPlugins()
	{
		DirectoryReference root = DirectoryReference.Combine(new DirectoryReference(Path.GetTempPath()), Guid.NewGuid().ToString());
		try
		{
			UEBuildModuleCPP.GeneratedCppDirectory directory = CreateResetDirectory(root, [DeclaredFileName, "Declared.rpc.gen.cpp"]);
			string[] names = GetFileNames(directory, true);
			Assert.IsTrue(names.SequenceEqual([DeclaredFileName, "Declared.rpc.gen.cpp"]), String.Join(", ", names));
		}
		finally
		{
			DirectoryReference.Delete(root, true);
		}
	}
}
