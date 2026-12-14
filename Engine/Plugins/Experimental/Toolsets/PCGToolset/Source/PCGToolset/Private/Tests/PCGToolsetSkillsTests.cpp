// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPCGToolsetSkillDiscoveryTest, "AIAssistant.Toolsets.PCGToolset.SkillDiscovery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPCGToolsetSkillDiscoveryTest::RunTest(const FString& Parameters)
{
	// Checks the bundle files, not the published skill list: what is published depends on the host's skill provider and permissions.
	const TCHAR* const SkillNames[] =
	{
		TEXT("pcg"),
		TEXT("pcg-runtime-generation-setup"),
		TEXT("pcg-landscape-grass-setup"),
		TEXT("pcg-meshterrain-grass-setup"),
		TEXT("pcg-runtime-generation-validation"),
		TEXT("pcg-landscape-grass-validation"),
		TEXT("pcg-meshterrain-grass-validation"),
		TEXT("pcg-runtime-generation-low-end-devices"),
		TEXT("pcg-performance"),
		TEXT("pcg-debug-inspection"),
		TEXT("pcg-manual-edit"),
	};

	const FString SkillsDir = FPaths::Combine(FPaths::EnginePluginsDir(), TEXT("PCG/Skills"));
	for (const TCHAR* SkillName : SkillNames)
	{
		const FString SkillFile = FPaths::Combine(SkillsDir, SkillName, TEXT("SKILL.md"));
		FString Text;
		if (!TestTrue(*SkillFile, FFileHelper::LoadFileToString(Text, *SkillFile)))
		{
			continue;
		}

		Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		// A bundle whose front matter name differs from its directory is not published.
		TestTrue(*FString::Printf(TEXT("%s: front matter name matches the bundle directory"), SkillName),
			Text.StartsWith(FString::Printf(TEXT("---\nname: %s\n"), SkillName), ESearchCase::CaseSensitive));
		TestTrue(*FString::Printf(TEXT("%s: front matter has a description"), SkillName), Text.Contains(TEXT("\ndescription: ")));
		TestTrue(*FString::Printf(TEXT("%s: body has a Markdown heading"), SkillName), Text.Contains(TEXT("\n# ")));
	}

	const TCHAR* const ToolsetSkillNames[] =
	{
		TEXT("pcg-instant-level-operations"),
		TEXT("pcg-asset-zoo"),
		TEXT("pcg-biome-core"),
		TEXT("pcg-biome-core-refinement"),
		TEXT("pcg-graph-generation"),
		TEXT("pcg-instancing-on-mesh-actor"),
		TEXT("pcg-mesh-partition"),
		TEXT("pcg-shape-grammar-definition"),
	};

	const FString ToolsetSkillsDir = FPaths::Combine(FPaths::EnginePluginsDir(), TEXT("Experimental/Toolsets/PCGToolset/Skills"));
	for (const TCHAR* SkillName : ToolsetSkillNames)
	{
		const FString SkillFile = FPaths::Combine(ToolsetSkillsDir, SkillName, TEXT("SKILL.md"));
		FString Text;
		if (!TestTrue(*SkillFile, FFileHelper::LoadFileToString(Text, *SkillFile)))
		{
			continue;
		}

		Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		TestTrue(*FString::Printf(TEXT("%s: front matter name matches the bundle directory"), SkillName),
			Text.StartsWith(FString::Printf(TEXT("---\nname: %s\n"), SkillName), ESearchCase::CaseSensitive));
		TestTrue(*FString::Printf(TEXT("%s: front matter has a description"), SkillName), Text.Contains(TEXT("\ndescription: ")));
	}

	// The graph inventories are not stored in the file: the skill sends the agent to the tools that list them.
	FString GraphGeneration;
	if (TestTrue(TEXT("Graph generation skill"), FFileHelper::LoadFileToString(GraphGeneration, *FPaths::Combine(ToolsetSkillsDir, TEXT("pcg-graph-generation/SKILL.md")))))
	{
		TestTrue(TEXT("Graph generation names the subgraph inventory tool"),
			GraphGeneration.Contains(TEXT("`ListAvailableSubgraphs` of the `PCGToolset.PCGToolset` toolset")));
		TestTrue(TEXT("Graph generation names the example graph inventory tool"),
			GraphGeneration.Contains(TEXT("`ListAvailableSubgraphs` of the `PCGEditor.PCGEditorSubsystem` toolset with `packagePaths`")));
		TestFalse(TEXT("Graph generation has no unfilled inventory placeholder"),
			GraphGeneration.Contains(TEXT("{Subgraphs}")) || GraphGeneration.Contains(TEXT("{Examples}")));
	}

	const FString RootDir = FPaths::Combine(SkillsDir, TEXT("pcg"));
	FString Root;
	if (!TestTrue(TEXT("Root skill"), FFileHelper::LoadFileToString(Root, *FPaths::Combine(RootDir, TEXT("SKILL.md")))))
	{
		return false;
	}

	const TCHAR* const Sections[] =
	{
		TEXT("../pcg-runtime-generation-setup/SKILL.md"),
		TEXT("../pcg-runtime-generation-validation/SKILL.md"),
		TEXT("../pcg-performance/SKILL.md"),
		TEXT("../pcg-debug-inspection/SKILL.md"),
		TEXT("../pcg-manual-edit/SKILL.md"),
	};

	for (const TCHAR* Section : Sections)
	{
		TestTrue(*FString::Printf(TEXT("Root links to %s"), Section), Root.Contains(FString::Printf(TEXT("(%s)"), Section)));
		TestTrue(*FString::Printf(TEXT("Root link %s resolves to a file"), Section), IFileManager::Get().FileExists(*FPaths::Combine(RootDir, Section)));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
