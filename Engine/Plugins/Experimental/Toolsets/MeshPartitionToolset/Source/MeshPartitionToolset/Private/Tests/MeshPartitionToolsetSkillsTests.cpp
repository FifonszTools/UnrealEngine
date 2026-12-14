// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshPartitionToolsetSkillDiscoveryTest, "AIAssistant.Toolsets.MeshPartitionToolset.SkillDiscovery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMeshPartitionToolsetSkillDiscoveryTest::RunTest(const FString& Parameters)
{
	// Checks the bundle files, not the published skill list: what is published depends on the host's skill provider and permissions.
	const TCHAR* const SkillNames[] =
	{
		TEXT("meshpartition"),
		TEXT("meshpartition-base-setup"),
		TEXT("meshpartition-modifier-stack"),
		TEXT("meshpartition-verification"),
		TEXT("meshpartition-reference-workflow"),
	};

	const FString SkillsDir = FPaths::Combine(FPaths::EnginePluginsDir(), TEXT("Experimental/MeshPartition/Skills"));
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

	const FString RootDir = FPaths::Combine(SkillsDir, TEXT("meshpartition"));
	FString Root;
	if (!TestTrue(TEXT("Root skill"), FFileHelper::LoadFileToString(Root, *FPaths::Combine(RootDir, TEXT("SKILL.md")))))
	{
		return false;
	}

	const TCHAR* const Sections[] =
	{
		TEXT("../meshpartition-base-setup/SKILL.md"),
		TEXT("../meshpartition-modifier-stack/SKILL.md"),
		TEXT("../meshpartition-verification/SKILL.md"),
		TEXT("../meshpartition-reference-workflow/SKILL.md"),
	};

	for (const TCHAR* Section : Sections)
	{
		TestTrue(*FString::Printf(TEXT("Root links to %s"), Section), Root.Contains(FString::Printf(TEXT("(%s)"), Section)));
		TestTrue(*FString::Printf(TEXT("Root link %s resolves to a file"), Section), IFileManager::Get().FileExists(*FPaths::Combine(RootDir, Section)));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
