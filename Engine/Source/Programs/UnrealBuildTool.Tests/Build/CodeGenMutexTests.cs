// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Generic;
using EpicGames.Core;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildBase;

namespace UnrealBuildTool.Tests;

/// <summary>
/// Tests for the key that names the mutex held while generating code for an app
/// </summary>
[TestClass]
public class CodeGenMutexTests
{
	/// <summary>
	/// Directory of the project that the test makefiles are for
	/// </summary>
	private static readonly DirectoryReference s_projectDirectory = DirectoryReference.Combine(Unreal.RootDirectory, "TestGame");

	/// <summary>
	/// Gets the generated code root of an app
	/// </summary>
	/// <param name="platform">Name of the platform</param>
	/// <param name="appName">Name of the app</param>
	/// <returns>The generated code root</returns>
	private static DirectoryReference GetGeneratedRoot(string platform, string appName) => DirectoryReference.Combine(s_projectDirectory, "Intermediate", "Build", platform, appName, "Inc");

	/// <summary>
	/// Creates a UObject module whose code is generated under a generated code root
	/// </summary>
	/// <param name="moduleName">Name of the module</param>
	/// <param name="generatedRoot">Generated code root of the app</param>
	/// <returns>The module</returns>
	private static UHTModuleInfo CreateUObjectModule(string moduleName, DirectoryReference generatedRoot) => new()
	{
		ModuleName = moduleName,
		ModuleRulesFile = FileReference.Combine(s_projectDirectory, "Source", moduleName, $"{moduleName}.Build.cs"),
		ModuleDirectories = [DirectoryItem.GetItemByDirectoryReference(DirectoryReference.Combine(s_projectDirectory, "Source", moduleName))],
		ModuleIncludePaths = [],
		ModuleType = "GameRuntime",
		OverrideModuleType = "None",
		GeneratedCodeDirectory = DirectoryItem.GetItemByDirectoryReference(DirectoryReference.Combine(generatedRoot, moduleName, "UHT")),
		GeneratedCPPFilenameBase = FileReference.Combine(generatedRoot, moduleName, "UHT", $"{moduleName}.gen").FullName,
		GeneratedCodeVersion = EGeneratedCodeVersion.None,
		IsReadOnly = false,
		VersePath = "",
		VerseModulePublicName = "",
		VerseScope = VerseScope.PublicUser,
		VerseMountPoint = "",
		VersePackageName = "",
		VerseDirectoryPath = "",
		HasVerse = false,
		VerseEnableVNI = false,
		AlwaysExportStructs = false,
		AlwaysExportEnums = false,
		AllowUETypesInNamespaces = false,
		MinimizeGeneratedIncludes = false,
		ForcePreserveMetaDataInShippingEditor = false,
	};

	/// <summary>
	/// Creates a VNI module whose code is generated under a generated code root
	/// </summary>
	/// <param name="moduleName">Name of the module</param>
	/// <param name="generatedRoot">Generated code root of the app</param>
	/// <returns>The module</returns>
	private static VNIModuleInfo CreateVniModule(string moduleName, DirectoryReference generatedRoot)
	{
		FileReference rulesFile = FileReference.Combine(s_projectDirectory, "Source", moduleName, $"{moduleName}.Build.cs");
		DirectoryItem generatedCodeDirectory = DirectoryItem.GetItemByDirectoryReference(DirectoryReference.Combine(generatedRoot, moduleName, "VNI"));
		return new VNIModuleInfo(moduleName, moduleName, "Game", $"/TestGame/{moduleName}", VerseScope.PublicUser, rulesFile, [], generatedCodeDirectory, true);
	}

	/// <summary>
	/// Creates a makefile for an intermediate environment of a target
	/// </summary>
	/// <param name="platform">Name of the platform</param>
	/// <param name="intermediateFolderName">Intermediate folder of the target, which includes the suffix of its intermediate environment</param>
	/// <param name="uobjectModules">UObject modules of the target</param>
	/// <param name="vniModules">VNI modules of the target</param>
	/// <returns>The makefile</returns>
	private static TargetMakefile CreateMakefile(string platform, string intermediateFolderName, List<UHTModuleInfo> uobjectModules, List<VNIModuleInfo> vniModules)
	{
		DirectoryReference intermediateDirectoryNoArch = DirectoryReference.Combine(s_projectDirectory, "Intermediate", "Build", platform, intermediateFolderName, "Development");
		DirectoryReference intermediateDirectory = DirectoryReference.Combine(s_projectDirectory, "Intermediate", "Build", platform, "x64", intermediateFolderName, "Development");
		FileReference executableFile = FileReference.Combine(s_projectDirectory, "Binaries", platform, "TestGame.exe");
		FileReference receiptFile = FileReference.Combine(s_projectDirectory, "Binaries", platform, "TestGame.target");
		Dictionary<ConfigDependencyKey, IReadOnlyList<string>?> configValues = [];
		TargetMakefile makefile = new("", executableFile, receiptFile, intermediateDirectory, intermediateDirectoryNoArch, TargetType.Game, new ConfigValueTracker(configValues), false, null, null, null);
		makefile.UObjectModules.AddRange(uobjectModules);
		makefile.VNIModules.AddRange(vniModules);
		return makefile;
	}

	/// <summary>
	/// Checks that the build and query makefiles of a target get the same key, although their first modules generate code into the project and CoreUObject into the engine
	/// </summary>
	[TestMethod]
	public void TestIntermediateEnvironmentsShareCodeGenMutex()
	{
		DirectoryReference engineRoot = DirectoryReference.Combine(Unreal.EngineDirectory, "Intermediate", "Build", "Win64", "UnrealEditor", "Inc");
		DirectoryReference projectRoot = GetGeneratedRoot("Win64", "UnrealEditor");
		TargetMakefile buildMakefile = CreateMakefile("Win64", "TestGameEditor", [CreateUObjectModule("TestGameCore", projectRoot), CreateUObjectModule("CoreUObject", engineRoot)], []);
		TargetMakefile queryMakefile = CreateMakefile("Win64", "TestGameEditorQRY", [CreateUObjectModule("CoreUObject", engineRoot), CreateUObjectModule("TestGameEditorTools", projectRoot)], [CreateVniModule("TestGameVerse", projectRoot)]);

		Assert.AreEqual(("Win64", "UnrealEditor"), UEBuildTarget.GetCodeGenMutexKey(buildMakefile));
		Assert.AreEqual(("Win64", "UnrealEditor"), UEBuildTarget.GetCodeGenMutexKey(queryMakefile));
	}

	/// <summary>
	/// Checks that a different app or platform gets a different key
	/// </summary>
	[TestMethod]
	public void TestDifferentAppOrPlatformGetsDifferentCodeGenMutex()
	{
		Assert.AreEqual(("Win64", "TestGame"), UEBuildTarget.GetCodeGenMutexKey(CreateMakefile("Win64", "TestGame", [CreateUObjectModule("CoreUObject", GetGeneratedRoot("Win64", "TestGame"))], [])));
		Assert.AreEqual(("Win64", "TestServer"), UEBuildTarget.GetCodeGenMutexKey(CreateMakefile("Win64", "TestServer", [CreateUObjectModule("CoreUObject", GetGeneratedRoot("Win64", "TestServer"))], [])));
		Assert.AreEqual(("Linux", "TestGame"), UEBuildTarget.GetCodeGenMutexKey(CreateMakefile("Linux", "TestGame", [CreateUObjectModule("CoreUObject", GetGeneratedRoot("Linux", "TestGame"))], [])));
	}

	/// <summary>
	/// Checks that plugin, external and binaries subfolder roots and VNI modules give the key of the app, and that a makefile without UObject or VNI modules has no mutex
	/// </summary>
	[TestMethod]
	public void TestCodeGenMutexKeyCoversEveryGeneratedCodeFolder()
	{
		DirectoryReference pluginRoot = DirectoryReference.Combine(s_projectDirectory, "Plugins", "TestPlugin", "Intermediate", "Build", "Win64", "UnrealEditor", "Inc");
		DirectoryReference externalRoot = DirectoryReference.Combine(s_projectDirectory, "Intermediate", "External", "Build", "Win64", "UnrealEditor", "Inc");
		DirectoryReference binariesSubFolderRoot = DirectoryReference.Combine(GetGeneratedRoot("Win64", "UnrealEditor"), "Tools");

		Assert.AreEqual(("Win64", "UnrealEditor"), UEBuildTarget.GetCodeGenMutexKey(CreateMakefile("Win64", "TestGameEditor", [CreateUObjectModule("TestPluginRuntime", pluginRoot)], [])));
		Assert.AreEqual(("Win64", "UnrealEditor"), UEBuildTarget.GetCodeGenMutexKey(CreateMakefile("Win64", "TestGameEditor", [CreateUObjectModule("TestExternalRuntime", externalRoot)], [])));
		Assert.AreEqual(("Win64", "UnrealEditor"), UEBuildTarget.GetCodeGenMutexKey(CreateMakefile("Win64", "TestGameEditor", [CreateUObjectModule("TestGameTools", binariesSubFolderRoot)], [])));
		Assert.AreEqual(("Win64", "UnrealEditor"), UEBuildTarget.GetCodeGenMutexKey(CreateMakefile("Win64", "TestGameEditor", [], [CreateVniModule("TestGameVerse", pluginRoot)])));
		Assert.IsNull(UEBuildTarget.GetCodeGenMutexKey(CreateMakefile("Win64", "TestGameEditor", [], [])));
	}

	/// <summary>
	/// Checks that the UHT manifest a build writes gets the same key as the build's makefile, and that a manifest without modules, or whose outputs an IDE has redirected to a temporary folder, has no mutex
	/// </summary>
	[TestMethod]
	public void TestManifestGetsCodeGenMutexOfMakefile()
	{
		DirectoryReference engineRoot = DirectoryReference.Combine(Unreal.EngineDirectory, "Intermediate", "Build", "Win64", "UnrealEditor", "Inc");
		TargetMakefile makefile = CreateMakefile("Win64", "TestGameEditor", [CreateUObjectModule("CoreUObject", engineRoot), CreateUObjectModule("TestGameCore", GetGeneratedRoot("Win64", "UnrealEditor"))], []);
		UHTManifest manifest = UHTExecution.CreateUHTManifest(makefile, "TestGameEditor", FileReference.Combine(s_projectDirectory, "Intermediate", "Build", "Win64", "UnrealEditor", "TestGameEditor.deps"));

		Assert.AreEqual(("Win64", "UnrealEditor"), UEBuildTarget.GetCodeGenMutexKey(makefile));
		Assert.AreEqual(("Win64", "UnrealEditor"), UEBuildTarget.GetCodeGenMutexKey(manifest));

		foreach (UHTManifest.Module module in manifest.Modules)
		{
			module.OutputDirectory = DirectoryReference.Combine(DirectoryReference.GetTempPath(), "TestIde", module.Name).FullName;
		}
		Assert.IsNull(UEBuildTarget.GetCodeGenMutexKey(manifest));
		Assert.IsNull(UEBuildTarget.GetCodeGenMutexKey(new UHTManifest()));
	}
}
