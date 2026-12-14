// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Threading;
using EpicGames.Core;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildBase;
using UnrealBuildTool.Tests.TestUtilities;

namespace UnrealBuildTool.Tests;

/// <summary>
/// Tests for the active architectures that the Android architecture config reads from the settings of each project
/// </summary>
[TestClass]
public class AndroidArchitectureConfigTests
{
	private const string AndroidRuntimeSettingsSection = "[/Script/AndroidRuntimeSettings.AndroidRuntimeSettings]";

	/// <summary>
	/// Checks that ActiveArchitectures throws a BuildException on both of two calls for a project with bBuildForArm64=False and bBuildForx8664=False, after a call for a project with only arm64
	/// </summary>
	[TestMethod]
	public void ActiveArchitecturesThrowsOnEveryCallForAProjectWithoutArchitectures()
	{
		using SafeTestDirectory testDirectory = TestDirs.Create();
		DirectoryReference rootDirectory = new(testDirectory.TemporaryDirectory);
		FileReference arm64Project = CreateProject(rootDirectory, "Arm64", true, false);
		FileReference noArchitectureProject = CreateProject(rootDirectory, "NoArchitecture", false, false);
		UnrealArchitectureConfig config = UnrealArchitectureConfig.ForPlatform(UnrealTargetPlatform.Android);

		Assert.AreEqual(UnrealArch.Arm64, config.ActiveArchitectures(arm64Project, null).SingleArchitecture);

		Assert.ThrowsExactly<BuildException>(() => config.ActiveArchitectures(noArchitectureProject, null), "first call");
		Assert.ThrowsExactly<BuildException>(() => config.ActiveArchitectures(noArchitectureProject, null), "second call");
	}

	/// <summary>
	/// Checks that 10000 parallel ActiveArchitectures calls that alternate between a project with only arm64 and a project with only x64 each return the architecture of their project
	/// </summary>
	[TestMethod]
	public void ActiveArchitecturesReturnsTheArchitectureOfEachProjectWhenCalledInParallel()
	{
		if (Parallel2.MaxHelperCount == 0)
		{
			Assert.Inconclusive("Parallel2 runs every item on the calling thread when there is one processor");
		}
		const int CallCount = 10000;
		using SafeTestDirectory testDirectory = TestDirs.Create();
		DirectoryReference rootDirectory = new(testDirectory.TemporaryDirectory);
		FileReference[] projects = [CreateProject(rootDirectory, "Arm64", true, false), CreateProject(rootDirectory, "X64", false, true)];
		UnrealArch[] expected = [UnrealArch.Arm64, UnrealArch.X64];
		UnrealArchitectureConfig config = UnrealArchitectureConfig.ForPlatform(UnrealTargetPlatform.Android);
		int wrongCount = 0;

		Parallel2.For(0, CallCount, index =>
		{
			if (config.ActiveArchitectures(projects[index % 2], null).SingleArchitecture != expected[index % 2])
			{
				Interlocked.Increment(ref wrongCount);
			}
		});

		Assert.AreEqual(0, wrongCount, "calls that returned the architecture of the other project");
	}

	/// <summary>
	/// Creates a project file in its own folder, with the Android architectures that the project builds for
	/// </summary>
	/// <param name="rootDirectory">The folder that holds the project folder</param>
	/// <param name="name">The name of the project</param>
	/// <param name="buildForArm64">Whether the project builds for arm64</param>
	/// <param name="buildForX64">Whether the project builds for x64</param>
	/// <returns>The project file</returns>
	private static FileReference CreateProject(DirectoryReference rootDirectory, string name, bool buildForArm64, bool buildForX64)
	{
		DirectoryReference projectDirectory = DirectoryReference.Combine(rootDirectory, name);
		DirectoryReference configDirectory = DirectoryReference.Combine(projectDirectory, "Config");
		DirectoryReference.CreateDirectory(configDirectory);
		FileReference projectFile = FileReference.Combine(projectDirectory, $"{name}.uproject");
		FileReference.Copy(FileReference.Combine(TestDirs.Stubs, "UprojectStubs", "TestStub.uproject.ubttest"), projectFile);
		// The project UserEngine.ini overrides the machine and user config files
		FileReference.WriteAllText(FileReference.Combine(configDirectory, "UserEngine.ini"), $"{AndroidRuntimeSettingsSection}\nbBuildForArm64={buildForArm64}\nbBuildForx8664={buildForX64}\n");
		return projectFile;
	}
}
