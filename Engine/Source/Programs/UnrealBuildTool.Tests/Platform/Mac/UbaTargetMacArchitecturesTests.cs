// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Linq;
using EpicGames.Core;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool.Tests.TestUtilities;

namespace UnrealBuildTool.Tests;

/// <summary>
/// Tests for the Mac architectures of the UBA targets
/// </summary>
[TestClass]
public class UbaTargetMacArchitecturesTests
{
	private const string TargetName = "UbaAgent";

	/// <summary>
	/// Checks that the descriptor of the command line "UbaAgent Mac Development" has every architecture that the Mac platform supports, arm64 and x64
	/// </summary>
	[TestMethod]
	[OSCondition(OperatingSystems.OSX)]
	public void CommandLineDescriptorHasEveryMacArchitecture()
	{
		UnrealArchitectureConfig architectureConfig = UnrealArchitectureConfig.ForPlatform(UnrealTargetPlatform.Mac);
		AssertInconclusiveIfEveryArchitectureIsActive(architectureConfig);
		CommandLineArguments arguments = new([TargetName, UnrealTargetPlatform.Mac.ToString(), UnrealTargetConfiguration.Development.ToString()]);

		TargetDescriptor descriptor = TargetDescriptor.ParseCommandLine(arguments, false, false, false, new TestLogger()).Single();

		CollectionAssert.AreEquivalent(architectureConfig.AllSupportedArchitectures.Architectures, descriptor.Architectures.Architectures);
	}

	/// <summary>
	/// Checks that the active Mac architectures of UbaAgent without a project are the same before and after its Mac Development rules are created without architectures
	/// </summary>
	[TestMethod]
	[OSCondition(OperatingSystems.OSX)]
	public void CreatingMacRulesKeepsActiveArchitectures()
	{
		UnrealArchitectureConfig architectureConfig = UnrealArchitectureConfig.ForPlatform(UnrealTargetPlatform.Mac);
		AssertInconclusiveIfEveryArchitectureIsActive(architectureConfig);
		string expected = architectureConfig.ActiveArchitectures(null, TargetName).ToString();
		TestLogger logger = new();
		RulesAssembly rulesAssembly = RulesCompiler.CreateTargetRulesAssembly(null, TargetName, false, false, false, null, false, logger);

		rulesAssembly.CreateTargetRules(TargetName, UnrealTargetPlatform.Mac, UnrealTargetConfiguration.Development, null, null, null, logger, false, TargetRulesValidationOptions.ValidateNothing, UnrealIntermediateEnvironment.GenerateProjectFiles);

		Assert.AreEqual(expected, architectureConfig.ActiveArchitectures(null, TargetName).ToString());
	}

	/// <summary>
	/// Ends the test as inconclusive when UbaAgent without a project has every Mac architecture
	/// </summary>
	/// <param name="architectureConfig">The architecture config of the Mac platform</param>
	private static void AssertInconclusiveIfEveryArchitectureIsActive(UnrealArchitectureConfig architectureConfig)
	{
		if (architectureConfig.ActiveArchitectures(null, TargetName).Architectures.Count == architectureConfig.AllSupportedArchitectures.Architectures.Count)
		{
			Assert.Inconclusive("UbaAgent without a project already has every Mac architecture, so the test cannot fail");
		}
	}
}
