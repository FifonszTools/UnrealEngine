// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using EpicGames.Core;
using Microsoft.Build.Construction;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildBase;

namespace UnrealBuildTool.Tests;

/// <summary>
/// Tests for the path tokens, the configuration conditions, the combination lookup and the data sets of the per-configuration IntelliSense properties of the Visual Studio project files
/// </summary>
[TestClass]
public class VCIntelliSenseDataTests
{
	/// <summary>
	/// The name of the editor target of the test paths
	/// </summary>
	private const string EditorTargetName = "UnrealEditor";

	/// <summary>
	/// The name of the generated code folder of a target
	/// </summary>
	private const string GeneratedCodeFolderName = "Inc";

	/// <summary>
	/// The name of the generated code folder of the header tool in the generated code folder of a module
	/// </summary>
	private const string HeaderToolFolderName = "UHT";

	/// <summary>
	/// The file name of the definitions header of a module
	/// </summary>
	private const string DefinitionsFileName = "Definitions.h";

	/// <summary>
	/// A toolchain definition of the test modules
	/// </summary>
	private const string ToolchainDefinition = "TOOLCHAIN_DEFINITION=1";

	/// <summary>
	/// The module whose header tool folder both include path properties hold
	/// </summary>
	private const string SharedModuleName = "Core";

	/// <summary>
	/// The module whose header tool folder only the first include path property holds; it sorts before the shared module
	/// </summary>
	private const string ModuleOnlyModuleName = "Alpha";

	/// <summary>
	/// The text before the value of each include path property
	/// </summary>
	private const string IncludeSearchPathsValuePrefix = "$(NMakeIncludeSearchPath);";

	/// <summary>
	/// The 'Configuration|Platform' name of the Debug editor project configuration of the tests
	/// </summary>
	private const string DebugEditorConfigurationAndPlatformName = "Debug_Editor|x64";

	/// <summary>
	/// The 'Configuration|Platform' name of the DebugGame editor project configuration of the tests
	/// </summary>
	private const string DebugGameEditorConfigurationAndPlatformName = "DebugGame_Editor|x64";

	private ProjectFileGenerator? _currentGenerator;

	/// <summary>
	/// Saves the current project file generator and clears it, so paths are relative to the root directory
	/// </summary>
	[TestInitialize]
	public void ClearCurrentGenerator()
	{
		_currentGenerator = ProjectFileGenerator.Current;
		ProjectFileGenerator.Current = null;
	}

	/// <summary>
	/// Restores the current project file generator
	/// </summary>
	[TestCleanup]
	public void RestoreCurrentGenerator()
	{
		ProjectFileGenerator.Current = _currentGenerator;
	}

	/// <summary>
	/// Checks that the intermediate directory token of Intermediate\Build\Win64\UnrealEditorGPF\Development\Core under the root directory is Win64\UnrealEditorGPF\Development
	/// </summary>
	[TestMethod]
	public void GetIntermediateDirectoryTokenIsParentOfModuleFolder()
	{
		string targetFolder = UEBuildTarget.GetTargetIntermediateFolderName(EditorTargetName, UnrealIntermediateEnvironment.GenerateProjectFiles);
		DirectoryReference moduleDirectory = DirectoryReference.Combine(Unreal.RootDirectory, UEBuildTarget.GetPlatformIntermediateFolder(UnrealTargetPlatform.Win64, null, false), targetFolder, nameof(UnrealTargetConfiguration.Development), "Core");
		Assert.AreEqual(Path.Combine(UnrealTargetPlatform.Win64.ToString(), targetFolder, nameof(UnrealTargetConfiguration.Development)), VCProjectFile.GetIntermediateDirectoryToken(moduleDirectory));
	}

	/// <summary>
	/// Checks that the intermediate directory token of Source\Core under the root directory, which has no Intermediate\Build folder, is null
	/// </summary>
	[TestMethod]
	public void GetIntermediateDirectoryTokenIsNullOutsideBuild()
	{
		Assert.IsNull(VCProjectFile.GetIntermediateDirectoryToken(DirectoryReference.Combine(Unreal.RootDirectory, "Source", "Core")));
	}

	/// <summary>
	/// Checks that the generated code directory tokens of Intermediate\Build\Win64\UnrealEditor\Inc\Core\UHT and Source\Core\Public under the root directory are only Win64\UnrealEditor\Inc
	/// </summary>
	[TestMethod]
	public void GetGeneratedCodeDirectoryTokensKeepOnlyIncFolders()
	{
		DirectoryReference generatedCodeDirectory = DirectoryReference.Combine(Unreal.RootDirectory, UEBuildTarget.GetPlatformIntermediateFolder(UnrealTargetPlatform.Win64, null, false), EditorTargetName, GeneratedCodeFolderName, "Core", HeaderToolFolderName);
		DirectoryReference sourceDirectory = DirectoryReference.Combine(Unreal.RootDirectory, "Source", "Core", "Public");
		Assert.AreEqual(GetGeneratedCodeDirectoryToken(), String.Join(';', VCProjectFile.GetGeneratedCodeDirectoryTokens([generatedCodeDirectory, sourceDirectory])));
	}

	/// <summary>
	/// Checks that the most frequent token of B, A and B is B
	/// </summary>
	[TestMethod]
	public void GetMostFrequentTokenIsTheMostFrequentValue()
	{
		Assert.AreEqual("B", VCProjectFile.GetMostFrequentToken(["B", "A", "B"]));
	}

	/// <summary>
	/// Checks that the most frequent token of B and A, which are equally frequent, is the ordinally smaller A
	/// </summary>
	[TestMethod]
	public void GetMostFrequentTokenBreaksTiesOrdinally()
	{
		Assert.AreEqual("A", VCProjectFile.GetMostFrequentToken(["B", "A"]));
	}

	/// <summary>
	/// Checks that the most frequent token of no values is null
	/// </summary>
	[TestMethod]
	public void GetMostFrequentTokenIsNullForNoValues()
	{
		Assert.IsNull(VCProjectFile.GetMostFrequentToken([]));
	}

	/// <summary>
	/// Checks that UEIntDir with the value Win64\UnrealEditorGPF\Development turns $(SolutionDir)Engine\Intermediate\Build\Win64\UnrealEditorGPF\Development\Core\Definitions.h into $(SolutionDir)Engine\Intermediate\Build\$(UEIntDir)\Core\Definitions.h
	/// </summary>
	[TestMethod]
	public void InsertTokenReplacesValueAfterIntermediateBuild()
	{
		string token = GetIntermediateDirectoryToken(UnrealTargetConfiguration.Development);
		string path = "$(SolutionDir)" + Path.Combine("Engine", UEBuildTarget.GetPlatformIntermediateFolder(UnrealTargetPlatform.Win64, null, false), GetEditorTargetFolder(), nameof(UnrealTargetConfiguration.Development), "Core", DefinitionsFileName);
		string expected = "$(SolutionDir)" + Path.Combine("Engine", "Intermediate", "Build", $"$({VCProjectFile.IntermediateDirectoryTokenName})", "Core", DefinitionsFileName);
		Assert.AreEqual(expected, VCProjectFile.InsertToken(path, VCProjectFile.IntermediateDirectoryTokenName, token));
	}

	/// <summary>
	/// Checks that UEIncDir with the value Win64\UnrealEditor\Inc turns ..\Build\Win64\UnrealEditor\Inc\Core\UHT, the form of an engine include path in Engine\Intermediate\ProjectFiles, into ..\Build\$(UEIncDir)\Core\UHT
	/// </summary>
	[TestMethod]
	public void InsertTokenReplacesValueAfterRelativeBuildFolder()
	{
		string path = ProjectFile.NormalizeProjectPath(DirectoryReference.Combine(Unreal.EngineDirectory, UEBuildTarget.GetPlatformIntermediateFolder(UnrealTargetPlatform.Win64, null, false), EditorTargetName, GeneratedCodeFolderName, "Core", HeaderToolFolderName));
		string expected = Path.Combine("..", "Build", $"$({VCProjectFile.GeneratedCodeDirectoryTokenName})", "Core", HeaderToolFolderName);
		Assert.AreEqual(expected, VCProjectFile.InsertToken(path, VCProjectFile.GeneratedCodeDirectoryTokenName, GetGeneratedCodeDirectoryToken()));
	}

	/// <summary>
	/// Checks that UEIntDir with the value Win64\UnrealEditorGPF\Development turns $(SolutionDir)Intermediate\Build\Win64\UnrealEditorGPF\Development\Game\Definitions.h, the form of a file in the Intermediate\Build folder of the solution directory, into $(SolutionDir)Intermediate\Build\$(UEIntDir)\Game\Definitions.h
	/// </summary>
	[TestMethod]
	public void InsertTokenReplacesValueAfterSolutionBuildFolder()
	{
		string token = GetIntermediateDirectoryToken(UnrealTargetConfiguration.Development);
		string path = "$(SolutionDir)" + Path.Combine(UEBuildTarget.GetPlatformIntermediateFolder(UnrealTargetPlatform.Win64, null, false), GetEditorTargetFolder(), nameof(UnrealTargetConfiguration.Development), "Game", DefinitionsFileName);
		string expected = "$(SolutionDir)" + Path.Combine("Intermediate", "Build", $"$({VCProjectFile.IntermediateDirectoryTokenName})", "Game", DefinitionsFileName);
		Assert.AreEqual(expected, VCProjectFile.InsertToken(path, VCProjectFile.IntermediateDirectoryTokenName, token));
	}

	/// <summary>
	/// Checks that UEIncDir with the value Win64\UnrealEditor\Inc keeps Intermediate\Build\Win64\UnrealEditor\IncX\Core under the root directory, whose folder IncX only starts with Inc
	/// </summary>
	[TestMethod]
	public void InsertTokenKeepsPathWhoseFolderOnlyStartsWithValue()
	{
		string path = DirectoryReference.Combine(Unreal.RootDirectory, UEBuildTarget.GetPlatformIntermediateFolder(UnrealTargetPlatform.Win64, null, false), EditorTargetName, GeneratedCodeFolderName + "X", "Core").FullName;
		Assert.AreEqual(path, VCProjectFile.InsertToken(path, VCProjectFile.GeneratedCodeDirectoryTokenName, GetGeneratedCodeDirectoryToken()));
	}

	/// <summary>
	/// Checks that UEIntDir with a null value keeps $(SolutionDir)Engine\Intermediate\Build\Win64\UnrealEditorGPF\Development\Core\Definitions.h
	/// </summary>
	[TestMethod]
	public void InsertTokenKeepsPathForNoValue()
	{
		string path = "$(SolutionDir)" + Path.Combine("Engine", UEBuildTarget.GetPlatformIntermediateFolder(UnrealTargetPlatform.Win64, null, false), GetEditorTargetFolder(), nameof(UnrealTargetConfiguration.Development), "Core", DefinitionsFileName);
		Assert.AreEqual(path, VCProjectFile.InsertToken(path, VCProjectFile.IntermediateDirectoryTokenName, null));
	}

	/// <summary>
	/// Checks that the condition of Debug_Editor|x64 and DebugGame_Editor|x64 is '$(Configuration)|$(Platform)'=='Debug_Editor|x64' or '$(Configuration)|$(Platform)'=='DebugGame_Editor|x64'
	/// </summary>
	[TestMethod]
	public void GetConfigurationConditionJoinsNamesWithOr()
	{
		Assert.AreEqual($"'$(Configuration)|$(Platform)'=='{DebugEditorConfigurationAndPlatformName}' or '$(Configuration)|$(Platform)'=='{DebugGameEditorConfigurationAndPlatformName}'", VCProjectFile.GetConfigurationCondition([DebugEditorConfigurationAndPlatformName, DebugGameEditorConfigurationAndPlatformName]));
	}

	/// <summary>
	/// Checks that the combination of Win64 client Shipping is the stored Win64 client Shipping combination, not the client Development one
	/// </summary>
	[TestMethod]
	public void FindCombinationGivesTheExactCombination()
	{
		ProjectTarget client = CreateTarget("Client");
		VCIntelliSenseCombination development = CreateCombination(client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development);
		VCIntelliSenseCombination shipping = CreateCombination(client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Shipping);
		Assert.AreSame(shipping, VCProjectFile.FindCombination([development, shipping], client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Shipping));
	}

	/// <summary>
	/// Checks that the combination of Win64 client Shipping is the stored Win64 client Development combination when no client Shipping combination is stored
	/// </summary>
	[TestMethod]
	public void FindCombinationFallsBackToDevelopmentOfTheTarget()
	{
		ProjectTarget client = CreateTarget("Client");
		ProjectTarget server = CreateTarget("Server");
		VCIntelliSenseCombination serverShipping = CreateCombination(server, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Shipping);
		VCIntelliSenseCombination clientDevelopment = CreateCombination(client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development);
		Assert.AreSame(clientDevelopment, VCProjectFile.FindCombination([serverShipping, clientDevelopment], client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Shipping));
	}

	/// <summary>
	/// Checks that the combination of Linux client Development is the stored Win64 client Development combination
	/// </summary>
	[TestMethod]
	public void FindCombinationFallsBackToDevelopmentOfAnotherPlatform()
	{
		ProjectTarget client = CreateTarget("Client");
		VCIntelliSenseCombination clientDevelopment = CreateCombination(client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development);
		Assert.AreSame(clientDevelopment, VCProjectFile.FindCombination([clientDevelopment], client, UnrealTargetPlatform.Linux, UnrealTargetConfiguration.Development));
	}

	/// <summary>
	/// Checks that the combination of Win64 server Development is null when only Win64 client Development is stored
	/// </summary>
	[TestMethod]
	public void FindCombinationIsNullForTargetWithoutCombination()
	{
		ProjectTarget client = CreateTarget("Client");
		ProjectTarget server = CreateTarget("Server");
		VCIntelliSenseCombination clientDevelopment = CreateCombination(client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development);
		Assert.IsNull(VCProjectFile.FindCombination([clientDevelopment], server, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development));
	}

	/// <summary>
	/// Checks that the combination of Win64 client Development is null when the stored Win64 client Development combination has no modules
	/// </summary>
	[TestMethod]
	public void FindCombinationIsNullForCombinationWithoutModules()
	{
		ProjectTarget client = CreateTarget("Client");
		VCIntelliSenseCombination clientDevelopment = new(new TestProjectFile(client.ProjectFilePath), client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development, []);
		Assert.IsNull(VCProjectFile.FindCombination([clientDevelopment], client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development));
	}

	/// <summary>
	/// Checks that the token group of Debug_Editor|x64 with Win64\UnrealEditorGPF\Debug and Win64\UnrealEditor\Inc sets UEIntDir, then UEIncDir under the condition of Debug_Editor|x64
	/// </summary>
	[TestMethod]
	public void AppendTokenGroupWritesBothTokensUnderTheCondition()
	{
		string condition = VCProjectFile.GetConfigurationCondition([DebugEditorConfigurationAndPlatformName]);
		string intermediateDirectoryToken = GetIntermediateDirectoryToken(UnrealTargetConfiguration.Debug);
		ProjectRootElement root = MSBuildFile.Create();
		VCProjectFile.AppendTokenGroup(root, condition, intermediateDirectoryToken, GetGeneratedCodeDirectoryToken(), null);
		string expected = MSBuildFileTests.GetProjectText(
			$"  <PropertyGroup Condition=\"{condition}\">",
			$"    <{VCProjectFile.IntermediateDirectoryTokenName}>{intermediateDirectoryToken}</{VCProjectFile.IntermediateDirectoryTokenName}>",
			$"    <{VCProjectFile.GeneratedCodeDirectoryTokenName}>{GetGeneratedCodeDirectoryToken()}</{VCProjectFile.GeneratedCodeDirectoryTokenName}>",
			"  </PropertyGroup>");
		Assert.AreEqual(expected, MSBuildFile.Save(root));
	}

	/// <summary>
	/// Checks that the token group of Debug_Editor|x64 without token values appends nothing to the file
	/// </summary>
	[TestMethod]
	public void AppendTokenGroupAppendsNothingForNoValues()
	{
		ProjectRootElement root = MSBuildFile.Create();
		VCProjectFile.AppendTokenGroup(root, VCProjectFile.GetConfigurationCondition([DebugEditorConfigurationAndPlatformName]), null, null, null);
		Assert.AreEqual(MSBuildFileTests.GetProjectText(), MSBuildFile.Save(root));
	}

	/// <summary>
	/// Checks that the data set of the modules Beta (A=2) and Alpha (A=1) has UEIntDir Win64\UnrealEditorGPF\Debug, UEIncDir Win64\UnrealEditor\Inc, the $(SolutionDir) form of each Definitions.h as the forced includes of its module directory, no precompiled header and the definitions A=1;TOOLCHAIN_DEFINITION=1
	/// </summary>
	[TestMethod]
	public void IntelliSenseDataGivesTokensForcedIncludesAndDefinitions()
	{
		VCIntelliSenseModule alpha = CreateModule("Alpha", "A=1");
		VCIntelliSenseModule beta = CreateModule("Beta", "A=2");
		VCIntelliSenseModule[] modules = [beta, alpha];
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData(modules, true);

		Assert.AreEqual(GetIntermediateDirectoryToken(UnrealTargetConfiguration.Debug), data.IntermediateDirectoryToken);
		Assert.AreEqual(GetGeneratedCodeDirectoryToken(), data.GeneratedCodeDirectoryToken);
		foreach (VCIntelliSenseModule module in modules)
		{
			Assert.AreEqual("$(SolutionDir)" + module.ForceIncludeFiles[0].MakeRelativeTo(Unreal.RootDirectory), data.ModuleDirToForceIncludePaths[module.ModuleDirectory], module.Name);
		}
		Assert.AreEqual(0, data.ModuleDirToPchHeaderFile.Count);
		Assert.AreEqual(String.Join(';', "A=1", ToolchainDefinition), String.Join(';', data.PreprocessorDefinitions));
	}

	/// <summary>
	/// Checks that the token group of Debug_Editor|x64 with the data set of module Alpha (A=1) sets UEIntDir Win64\UnrealEditorGPF\Debug, UEIncDir Win64\UnrealEditor\Inc, then UEDefines ;A=1;TOOLCHAIN_DEFINITION=1 under the condition of Debug_Editor|x64
	/// </summary>
	[TestMethod]
	public void AppendTokenGroupWritesDefinitionsAfterBothTokens()
	{
		string condition = VCProjectFile.GetConfigurationCondition([DebugEditorConfigurationAndPlatformName]);
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData([CreateModule("Alpha", "A=1")], true);
		ProjectRootElement root = MSBuildFile.Create();
		VCProjectFile.AppendTokenGroup(root, condition, data.IntermediateDirectoryToken, data.GeneratedCodeDirectoryToken, VCProjectFile.GetDefinitionsText(data.PreprocessorDefinitions));
		string expected = MSBuildFileTests.GetProjectText(
			$"  <PropertyGroup Condition=\"{condition}\">",
			$"    <{VCProjectFile.IntermediateDirectoryTokenName}>{GetIntermediateDirectoryToken(UnrealTargetConfiguration.Debug)}</{VCProjectFile.IntermediateDirectoryTokenName}>",
			$"    <{VCProjectFile.GeneratedCodeDirectoryTokenName}>{GetGeneratedCodeDirectoryToken()}</{VCProjectFile.GeneratedCodeDirectoryTokenName}>",
			$"    <{VCProjectFile.DefinitionsPropertyName}>;{String.Join(';', "A=1", ToolchainDefinition)}</{VCProjectFile.DefinitionsPropertyName}>",
			"  </PropertyGroup>");
		Assert.AreEqual(expected, MSBuildFile.Save(root));
	}

	/// <summary>
	/// Checks that the token group of Debug_Editor|x64 without token values and with the definitions of the data set of module Alpha (A=1) sets only UEDefines ;A=1;TOOLCHAIN_DEFINITION=1 under the condition of Debug_Editor|x64
	/// </summary>
	[TestMethod]
	public void AppendTokenGroupWritesDefinitionsWithoutTokens()
	{
		string condition = VCProjectFile.GetConfigurationCondition([DebugEditorConfigurationAndPlatformName]);
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData([CreateModule("Alpha", "A=1")], true);
		ProjectRootElement root = MSBuildFile.Create();
		VCProjectFile.AppendTokenGroup(root, condition, null, null, VCProjectFile.GetDefinitionsText(data.PreprocessorDefinitions));
		string expected = MSBuildFileTests.GetProjectText(
			$"  <PropertyGroup Condition=\"{condition}\">",
			$"    <{VCProjectFile.DefinitionsPropertyName}>;{String.Join(';', "A=1", ToolchainDefinition)}</{VCProjectFile.DefinitionsPropertyName}>",
			"  </PropertyGroup>");
		Assert.AreEqual(expected, MSBuildFile.Save(root));
	}

	/// <summary>
	/// Checks that the definitions text of the data set of no modules, which has no definitions, is the empty string
	/// </summary>
	[TestMethod]
	public void DefinitionsTextIsEmptyForADataSetWithoutDefinitions()
	{
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData([], true);
		Assert.AreEqual(String.Empty, VCProjectFile.GetDefinitionsText(data.PreprocessorDefinitions));
	}

	/// <summary>
	/// Checks that the definitions text of an empty definition and TOOLCHAIN_DEFINITION=1 is ;TOOLCHAIN_DEFINITION=1, the text of TOOLCHAIN_DEFINITION=1 alone
	/// </summary>
	[TestMethod]
	public void DefinitionsTextLeavesOutLeadingEmptyDefinitions()
	{
		Assert.AreEqual(VCProjectFile.GetDefinitionsText([ToolchainDefinition]), VCProjectFile.GetDefinitionsText([String.Empty, ToolchainDefinition]));
	}

	/// <summary>
	/// Checks that the definitions text of TOOLCHAIN_DEFINITION=1, an empty definition and TOOLCHAIN_DEFINITION=1 is ;TOOLCHAIN_DEFINITION=1;;TOOLCHAIN_DEFINITION=1, which keeps the empty definition between the two
	/// </summary>
	[TestMethod]
	public void DefinitionsTextKeepsAnEmptyDefinitionBetweenTwoDefinitions()
	{
		Assert.AreEqual(VCProjectFile.GetDefinitionsText([ToolchainDefinition]) + ";" + VCProjectFile.GetDefinitionsText([ToolchainDefinition]), VCProjectFile.GetDefinitionsText([ToolchainDefinition, String.Empty, ToolchainDefinition]));
	}

	/// <summary>
	/// Checks that Intermediate\Build\Win64\UnrealEditor\Inc\Alpha\UHT and Intermediate\Build\Linux\UnrealEditor\Inc\Alpha\UHT under the root directory with UEIncDir Win64\UnrealEditor\Inc inserted give Intermediate\Build\Linux\UnrealEditor\Inc\Alpha\UHT, then Intermediate\Build\$(UEIncDir)\Alpha\UHT
	/// </summary>
	[TestMethod]
	public void DirectoryPropertyValueSortsBeforeInsertingTokens()
	{
		VCIntelliSenseModule module = CreateModule("Alpha", "A=1");
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData([module], true);
		string InsertGeneratedCodeToken(string path) => VCProjectFile.InsertToken(path, VCProjectFile.GeneratedCodeDirectoryTokenName, data.GeneratedCodeDirectoryToken);
		string win64Path = GetHeaderToolDirectory(module.Name).FullName;
		string linuxPath = GetHeaderToolDirectory(UnrealTargetPlatform.Linux, module.Name).FullName;
		Dictionary<string, string> entryToProperty = [];
		Assert.AreEqual(String.Join(';', linuxPath, InsertGeneratedCodeToken(win64Path)), VCProjectFile.GetDirectoryPropertyValue(String.Join(';', win64Path, linuxPath), entryToProperty, InsertGeneratedCodeToken, x => x));
	}

	/// <summary>
	/// Checks that an empty value of a data set stays empty when the default value is Intermediate\Build\Win64\UnrealEditor\Inc\Alpha\UHT under the root directory
	/// </summary>
	[TestMethod]
	public void DirectoryValueKeepsAnEmptyValueOfTheDataSet()
	{
		Assert.AreEqual(String.Empty, VCProjectFile.GetDirectoryValue(String.Empty, GetHeaderToolDirectory(ModuleOnlyModuleName).FullName, x => x));
	}

	/// <summary>
	/// Checks that a data set without a value gets the default value Intermediate\Build\Win64\UnrealEditor\Inc\Alpha\UHT under the root directory
	/// </summary>
	[TestMethod]
	public void DirectoryValueIsTheDefaultValueWithoutAValue()
	{
		string defaultValue = GetHeaderToolDirectory(ModuleOnlyModuleName).FullName;
		Assert.AreEqual(defaultValue, VCProjectFile.GetDirectoryValue(null, defaultValue, x => x));
	}

	/// <summary>
	/// Checks that a data set without a value gets null when the default value is empty
	/// </summary>
	[TestMethod]
	public void DirectoryValueIsNullWithoutAValueAndWithAnEmptyDefaultValue()
	{
		Assert.IsNull(VCProjectFile.GetDirectoryValue(null, String.Empty, x => x));
	}

	/// <summary>
	/// Checks that the value Intermediate\Build\Win64\UnrealEditor\Inc\Alpha\UHT under the root directory with UEIncDir Win64\UnrealEditor\Inc inserted is Intermediate\Build\$(UEIncDir)\Alpha\UHT, not the default value Intermediate\Build\Linux\UnrealEditor\Inc\Alpha\UHT
	/// </summary>
	[TestMethod]
	public void DirectoryValueInsertsTheTokensIntoTheValue()
	{
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData([CreateModule(ModuleOnlyModuleName, "A=1")], true);
		string InsertGeneratedCodeToken(string path) => VCProjectFile.InsertToken(path, VCProjectFile.GeneratedCodeDirectoryTokenName, data.GeneratedCodeDirectoryToken);
		string win64Path = GetHeaderToolDirectory(ModuleOnlyModuleName).FullName;
		Assert.AreEqual(InsertGeneratedCodeToken(win64Path), VCProjectFile.GetDirectoryValue(win64Path, GetHeaderToolDirectory(UnrealTargetPlatform.Linux, ModuleOnlyModuleName).FullName, InsertGeneratedCodeToken));
	}

	/// <summary>
	/// Checks that the override of UEAID for source 0 with its default value Intermediate\Build\Win64\UnrealEditor\Inc\Alpha\UHT;Intermediate\Build\Win64\UnrealEditor\Inc\Core\UHT under the root directory, written with the data set of module Core, expands to the Core folder, then the Alpha folder, as UEAID without token data
	/// </summary>
	[TestMethod]
	public void LiteralOverrideKeepsTheOrderOfTheDefaultValue()
	{
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData([CreateModule(SharedModuleName, "A=1")], true);
		VCProjectFile.DirectoryProperty[] properties = CreateIncludeSearchPathProperties(value => value);
		List<(string Name, string Value)> baseProperties = [];
		VCProjectFile.AddDirectoryProperties(properties, VCProjectFile.CommonIncludeSearchPathsPropertyName, VCProjectFile.LiteralCommonIncludeSearchPathsPropertyName, IncludeSearchPathsValuePrefix, null, baseProperties, [], []);
		List<(string Name, string Value)> projectFileProperties = [];
		Dictionary<string, string> tokenizedValueToCommonProperty = [];
		Dictionary<string, string> valueToLiteralCommonProperty = [];
		VCProjectFile.AddDirectoryProperties(properties, VCProjectFile.CommonIncludeSearchPathsPropertyName, VCProjectFile.LiteralCommonIncludeSearchPathsPropertyName, IncludeSearchPathsValuePrefix, data, projectFileProperties, tokenizedValueToCommonProperty, valueToLiteralCommonProperty);
		ProjectPropertyGroupElement group = MSBuildFile.AppendPropertyGroup(MSBuildFile.Create(), VCProjectFile.GetConfigurationCondition([DebugEditorConfigurationAndPlatformName]));
		VCProjectFile.AddOverrideProperties(group, properties, 0, data, IncludeSearchPathsValuePrefix, tokenizedValueToCommonProperty, valueToLiteralCommonProperty);
		string name = properties[0].Name;
		Assert.AreEqual(ExpandReferences(GetPropertyValue(baseProperties, name), baseProperties), ExpandReferences(GetPropertyValue(group, name), projectFileProperties));
	}

	/// <summary>
	/// Checks that UEAID and UEAID_1 without an override, written with the data set of module Core, add no property whose name starts with AIDL
	/// </summary>
	[TestMethod]
	public void LiteralCommonPropertiesNeedALiteralOverride()
	{
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData([CreateModule(SharedModuleName, "A=1")], true);
		List<(string Name, string Value)> projectFileProperties = [];
		VCProjectFile.AddDirectoryProperties(CreateIncludeSearchPathProperties(null), VCProjectFile.CommonIncludeSearchPathsPropertyName, VCProjectFile.LiteralCommonIncludeSearchPathsPropertyName, IncludeSearchPathsValuePrefix, data, projectFileProperties, [], []);
		Assert.AreEqual(0, projectFileProperties.Count(x => x.Name.StartsWith(VCProjectFile.LiteralCommonIncludeSearchPathsPropertyName, StringComparison.Ordinal)));
	}

	/// <summary>
	/// Checks that the override of UEAID for source 0 with UEIncDir Win64\UnrealEditor\Inc inserted into its default value and Source\Gamma\Public under the root directory added is $(NMakeIncludeSearchPath);$(AID);Intermediate\Build\$(UEIncDir)\Alpha\UHT;Source\Gamma\Public
	/// </summary>
	[TestMethod]
	public void TokenizedOverrideRefersToTheCommonProperties()
	{
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData([CreateModule(SharedModuleName, "A=1")], true);
		string InsertGeneratedCodeToken(string path) => VCProjectFile.InsertToken(path, VCProjectFile.GeneratedCodeDirectoryTokenName, data.GeneratedCodeDirectoryToken);
		string extraPath = DirectoryReference.Combine(Unreal.RootDirectory, "Source", "Gamma", "Public").FullName;
		VCProjectFile.DirectoryProperty[] properties = CreateIncludeSearchPathProperties(value => String.Join(';', value.Split(';').Select(InsertGeneratedCodeToken).Append(extraPath)));
		List<(string Name, string Value)> projectFileProperties = [];
		Dictionary<string, string> tokenizedValueToCommonProperty = [];
		Dictionary<string, string> valueToLiteralCommonProperty = [];
		VCProjectFile.AddDirectoryProperties(properties, VCProjectFile.CommonIncludeSearchPathsPropertyName, VCProjectFile.LiteralCommonIncludeSearchPathsPropertyName, IncludeSearchPathsValuePrefix, data, projectFileProperties, tokenizedValueToCommonProperty, valueToLiteralCommonProperty);
		ProjectPropertyGroupElement group = MSBuildFile.AppendPropertyGroup(MSBuildFile.Create(), VCProjectFile.GetConfigurationCondition([DebugEditorConfigurationAndPlatformName]));
		VCProjectFile.AddOverrideProperties(group, properties, 0, data, IncludeSearchPathsValuePrefix, tokenizedValueToCommonProperty, valueToLiteralCommonProperty);
		string expected = IncludeSearchPathsValuePrefix + String.Join(';', $"$({VCProjectFile.CommonIncludeSearchPathsPropertyName})", InsertGeneratedCodeToken(GetHeaderToolDirectory(ModuleOnlyModuleName).FullName), extraPath);
		Assert.AreEqual(expected, GetPropertyValue(group, properties[0].Name));
	}

	/// <summary>
	/// Checks that the override of UEAID for source 0 with Intermediate\Build\Win64\UnrealEditor\Inc\Alpha\UHT and Intermediate\Build\Linux\UnrealEditor\Inc\Alpha\UHT under the root directory, written with UEIncDir Win64\UnrealEditor\Inc, has the Linux folder first, as the value sorted before the tokens are inserted
	/// </summary>
	[TestMethod]
	public void TokenizedOverrideSortsBeforeInsertingTokens()
	{
		VCIntelliSenseData data = VCProjectFile.CreateIntelliSenseData([CreateModule(ModuleOnlyModuleName, "A=1")], true);
		string InsertGeneratedCodeToken(string path) => VCProjectFile.InsertToken(path, VCProjectFile.GeneratedCodeDirectoryTokenName, data.GeneratedCodeDirectoryToken);
		string win64Path = GetHeaderToolDirectory(ModuleOnlyModuleName).FullName;
		string linuxPath = GetHeaderToolDirectory(UnrealTargetPlatform.Linux, ModuleOnlyModuleName).FullName;
		string value = String.Join(';', win64Path, linuxPath);
		VCProjectFile.DirectoryProperty[] properties = [new(VCProjectFile.IncludeSearchPathsPropertyName, value, [(0, String.Join(';', InsertGeneratedCodeToken(win64Path), linuxPath))])];
		Dictionary<string, string> entryToProperty = [];
		ProjectPropertyGroupElement group = MSBuildFile.AppendPropertyGroup(MSBuildFile.Create(), VCProjectFile.GetConfigurationCondition([DebugEditorConfigurationAndPlatformName]));
		VCProjectFile.AddOverrideProperties(group, properties, 0, data, IncludeSearchPathsValuePrefix, entryToProperty, entryToProperty);
		Assert.AreEqual(IncludeSearchPathsValuePrefix + String.Join(';', linuxPath, InsertGeneratedCodeToken(win64Path)), GetPropertyValue(group, properties[0].Name));
	}

	/// <summary>
	/// Gets the intermediate folder name of the editor target in project file generation
	/// </summary>
	/// <returns>UnrealEditorGPF</returns>
	private static string GetEditorTargetFolder() => UEBuildTarget.GetTargetIntermediateFolderName(EditorTargetName, UnrealIntermediateEnvironment.GenerateProjectFiles);

	/// <summary>
	/// Gets the intermediate directory token of the editor target in project file generation
	/// </summary>
	/// <param name="configuration">The module configuration</param>
	/// <returns>Win64\UnrealEditorGPF\ followed by the configuration</returns>
	private static string GetIntermediateDirectoryToken(UnrealTargetConfiguration configuration) => Path.Combine(UnrealTargetPlatform.Win64.ToString(), GetEditorTargetFolder(), configuration.ToString());

	/// <summary>
	/// Gets the generated code directory token of the editor target
	/// </summary>
	/// <returns>Win64\UnrealEditor\Inc</returns>
	private static string GetGeneratedCodeDirectoryToken() => Path.Combine(UnrealTargetPlatform.Win64.ToString(), EditorTargetName, GeneratedCodeFolderName);

	/// <summary>
	/// Creates a target without rules
	/// </summary>
	/// <param name="name">The name of the target</param>
	/// <returns>The target</returns>
	private static ProjectTarget CreateTarget(string name)
	{
		DirectoryReference directory = DirectoryReference.GetCurrentDirectory();
		return new ProjectTarget(FileReference.Combine(directory, $"{name}.Target.cs"), FileReference.Combine(directory, $"{name}.vcxproj"), null, null, [], (_, _) => throw new NotSupportedException(), (_, _, _) => throw new NotSupportedException());
	}

	/// <summary>
	/// Creates a combination of a target with module Alpha
	/// </summary>
	/// <param name="target">The target</param>
	/// <param name="platform">The platform</param>
	/// <param name="configuration">The configuration</param>
	/// <returns>The combination</returns>
	private static VCIntelliSenseCombination CreateCombination(ProjectTarget target, UnrealTargetPlatform platform, UnrealTargetConfiguration configuration)
	{
		return new VCIntelliSenseCombination(new TestProjectFile(target.ProjectFilePath), target, platform, configuration, [CreateModule(ModuleOnlyModuleName, "A=1")]);
	}

	/// <summary>
	/// Creates a Debug editor module under the root directory with a Definitions.h forced include, its generated code folder and its Public folder as include paths, the default C++ standard, no coroutines and the toolchain definition
	/// </summary>
	/// <param name="name">The name of the module</param>
	/// <param name="definition">The definition of the module</param>
	/// <returns>The module</returns>
	private static VCIntelliSenseModule CreateModule(string name, string definition)
	{
		string platformFolder = UEBuildTarget.GetPlatformIntermediateFolder(UnrealTargetPlatform.Win64, null, false);
		DirectoryReference moduleDirectory = DirectoryReference.Combine(Unreal.RootDirectory, "Source", name);
		DirectoryReference intermediateDirectory = DirectoryReference.Combine(Unreal.RootDirectory, platformFolder, GetEditorTargetFolder(), nameof(UnrealTargetConfiguration.Debug), name);
		ToolchainDefines toolchainDefines = new([ToolchainDefinition], []);
		return new VCIntelliSenseModule(name, moduleDirectory, [moduleDirectory], intermediateDirectory, [definition], [GetHeaderToolDirectory(name), DirectoryReference.Combine(moduleDirectory, "Public")], [], [FileReference.Combine(intermediateDirectory, DefinitionsFileName)], null, CppStandardVersion.Default, false, toolchainDefines);
	}

	/// <summary>
	/// Gets the generated code folder of the header tool of a module of the editor target under the root directory
	/// </summary>
	/// <param name="name">The name of the module</param>
	/// <returns>Intermediate\Build\Win64\UnrealEditor\Inc\ followed by the name and UHT</returns>
	private static DirectoryReference GetHeaderToolDirectory(string name) => GetHeaderToolDirectory(UnrealTargetPlatform.Win64, name);

	/// <summary>
	/// Gets the generated code folder of the header tool of a module of the editor target for a platform under the root directory
	/// </summary>
	/// <param name="platform">The platform</param>
	/// <param name="name">The name of the module</param>
	/// <returns>Intermediate\Build\ followed by the platform, UnrealEditor\Inc, the name and UHT</returns>
	private static DirectoryReference GetHeaderToolDirectory(UnrealTargetPlatform platform, string name) => DirectoryReference.Combine(Unreal.RootDirectory, UEBuildTarget.GetPlatformIntermediateFolder(platform, null, false), EditorTargetName, GeneratedCodeFolderName, name, HeaderToolFolderName);

	/// <summary>
	/// Creates two include path properties: UEAID with the header tool folders of Alpha and Core, which UEAID_1 also holds, and UEAID_1 with the header tool folder of Core
	/// </summary>
	/// <param name="getOverride">Gets the value of source 0 from the value of UEAID, or null for no override</param>
	/// <returns>The properties</returns>
	private static VCProjectFile.DirectoryProperty[] CreateIncludeSearchPathProperties(Func<string, string>? getOverride)
	{
		string sharedPath = GetHeaderToolDirectory(SharedModuleName).FullName;
		string value = String.Join(';', GetHeaderToolDirectory(ModuleOnlyModuleName).FullName, sharedPath);
		(int Source, string Value)[] overrides = getOverride == null ? [] : [(0, getOverride(value))];
		return [new(VCProjectFile.IncludeSearchPathsPropertyName, value, overrides), new($"{VCProjectFile.IncludeSearchPathsPropertyName}_1", sharedPath, [])];
	}

	/// <summary>
	/// Replaces each entry of a semicolon-separated value that is a property reference with the value written for that property
	/// </summary>
	/// <param name="value">The value</param>
	/// <param name="properties">The written properties</param>
	/// <returns>The value with the references replaced; other entries unchanged</returns>
	private static string ExpandReferences(string value, IReadOnlyList<(string Name, string Value)> properties)
	{
		return String.Join(';', value.Split(';').Select(entry => properties.FirstOrDefault(property => String.Equals(entry, $"$({property.Name})", StringComparison.Ordinal)).Value ?? entry));
	}

	/// <summary>
	/// Gets the value of a property of a property group
	/// </summary>
	/// <param name="group">The property group</param>
	/// <param name="name">The property name</param>
	/// <returns>The unevaluated value</returns>
	private static string GetPropertyValue(ProjectPropertyGroupElement group, string name) => group.Properties.Single(x => String.Equals(x.Name, name, StringComparison.Ordinal)).Value;

	/// <summary>
	/// Gets the value of a written property
	/// </summary>
	/// <param name="properties">The written properties</param>
	/// <param name="name">The property name</param>
	/// <returns>The value</returns>
	private static string GetPropertyValue(IReadOnlyList<(string Name, string Value)> properties, string name) => properties.Single(x => String.Equals(x.Name, name, StringComparison.Ordinal)).Value;

	/// <summary>
	/// Project file that adds nothing for IntelliSense
	/// </summary>
	/// <param name="projectFilePath">Path to the project file</param>
	private sealed class TestProjectFile(FileReference projectFilePath) : ProjectFile(projectFilePath, projectFilePath.Directory)
	{
		/// <inheritdoc/>
		public override void AddModuleForIntelliSense(UEBuildModuleCPP module, CppCompileEnvironment compileEnvironment)
		{
		}
	}
}
