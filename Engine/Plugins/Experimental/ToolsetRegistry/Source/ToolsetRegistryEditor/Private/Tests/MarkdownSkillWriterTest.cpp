// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreGlobals.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "PluginDescriptor.h"
#include "SourceControlHelpers.h"
#include "ToolsetRegistry/AgentSkill.h"
#include "ToolsetRegistry/ToolsetRegistrySettings.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMarkdownSkillWriterTest, "AIAssistant.AgentMarkdownSkills.CreateAndUpdate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMarkdownSkillWriterTest::RunTest(const FString& Parameters)
{
	IConsoleObject* RescanObject = IConsoleManager::Get().FindConsoleObject(TEXT("AgentMarkdownSkills.Refresh"), /*bTrackFrequentCalls*/ false);
	IConsoleCommand* Rescan = RescanObject ? RescanObject->AsCommand() : nullptr;
	if (!Rescan)
	{
		AddInfo(TEXT("Skipped: AgentMarkdownSkills.Enabled is off."));
		return true;
	}

	auto RescanAndPublish = [Rescan]()
	{
		Rescan->Execute(TArray<FString>(), nullptr, *GLog);
		UE::ToolsetRegistry::PublishAgentSkillSnapshotNow();
	};

	// A host may hide Markdown IDs through the path permission list or the name filters, which would hide the fixture skills.
	FPathPermissionList SavedPermissions = UAgentSkillToolset::GetSkillPathPermissionList();
	FPathPermissionList SavedWritePermissions = UAgentSkillToolset::GetSkillWritePathPermissionList();
	UToolsetRegistrySettings* Settings = GetMutableDefault<UToolsetRegistrySettings>();
	TArray<FString> SavedAllowedNames = Settings->AgentSkillAllowedNames;
	TArray<FString> SavedBlockedNames = Settings->AgentSkillBlockedNames;
	Settings->AgentSkillAllowedNames.Reset();
	Settings->AgentSkillBlockedNames.Reset();

	const FString PluginName = TEXT("MarkdownWriter") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Root = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), PluginName));
	const FString DescriptorPath = FPaths::Combine(Root, PluginName + TEXT(".uplugin"));
	IPluginManager& Plugins = IPluginManager::Get();
	IFileManager& FileManager = IFileManager::Get();
	ON_SCOPE_EXIT
	{
		Plugins.UnmountExplicitlyLoadedPlugin(PluginName, nullptr);
		Plugins.RemoveFromPluginsList(DescriptorPath);
		Settings->AgentSkillAllowedNames = MoveTemp(SavedAllowedNames);
		Settings->AgentSkillBlockedNames = MoveTemp(SavedBlockedNames);
		UAgentSkillToolset::SetSkillPathPermissionList() = MoveTemp(SavedPermissions);
		UAgentSkillToolset::SetSkillWritePathPermissionList() = MoveTemp(SavedWritePermissions);
		RescanAndPublish();
		FileManager.DeleteDirectory(*Root, /*bRequireExists*/ false, /*bTree*/ true);
	};

	FPluginDescriptor Descriptor;
	Descriptor.bExplicitlyLoaded = true;
	Descriptor.bCanContainContent = false;
	FText Failure;
	if (!TestTrue(TEXT("Fixture directory"), FileManager.MakeDirectory(*Root, /*bTree*/ true))
		|| !TestTrue(TEXT("Fixture descriptor"), Descriptor.Save(DescriptorPath, Failure))
		|| !TestTrue(TEXT("Plugin registered"), Plugins.AddToPluginsList(DescriptorPath, &Failure))
		|| !TestTrue(TEXT("Plugin mounted"), Plugins.MountExplicitlyLoadedPlugin(PluginName)))
	{
		return false;
	}

	// A host may deny a plugin's Markdown IDs as it mounts.
	UAgentSkillToolset::SetSkillPathPermissionList() = FPathPermissionList();
	UAgentSkillToolset::SetSkillWritePathPermissionList() = FPathPermissionList();

	const FString Location = TEXT("skill://") + PluginName;
	const FString Id = Location + TEXT("/made-here");
	// An unusual spelling shows that the writer uses the directory as it is on disk; a case-sensitive file system would otherwise gain a second one.
	const FString SkillsDirectory = FPaths::Combine(Root, TEXT("SKILLS"));
	if (!TestTrue(TEXT("Fixture skills directory"), FileManager.MakeDirectory(*SkillsDirectory, /*bTree*/ true)))
	{
		return false;
	}

	const FString File = FPaths::Combine(SkillsDirectory, TEXT("made-here/SKILL.md"));
	const FString Description(TEXT("Use when: \"quoted\" text, a \\ backslash and a # hash appear.\nSecond line."));
	FAgentSkillDetails Details;
	Details.Instructions = TEXT("Line one\n\nLine two");

	TestEqual(TEXT("Create returns the skill ID"), UAgentSkillToolset::CreateSkill(Location, TEXT("made-here"), Description, Details), Id);
	TestEqual(TEXT("A created skill is listed with its description"), UAgentSkillToolset::ListSkills().FindRef(Id), Description);
	TestTrue(TEXT("A created skill is readable with its body"), UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions.TrimEnd().EndsWith(TEXT("\n\nLine one\n\nLine two")));

	TArray<FString> SkillsDirectoryNames;
	FileManager.IterateDirectory(*Root, [&SkillsDirectoryNames](const TCHAR* Path, bool bDirectory)
	{
		const FString Name = FPaths::GetCleanFilename(Path);
		if (bDirectory && Name.Equals(TEXT("skills"), ESearchCase::IgnoreCase))
		{
			SkillsDirectoryNames.Add(Name);
		}

		return true;
	});
	TestEqual(TEXT("Create uses the existing skills directory under its own spelling"), SkillsDirectoryNames, TArray<FString>({ FString(TEXT("SKILLS")) }));

	TestTrue(TEXT("An existing skill is not created again"), UAgentSkillToolset::CreateSkill(Location, TEXT("made-here"), Description, Details).IsEmpty());
	TestTrue(TEXT("A name with path separators is refused"), UAgentSkillToolset::CreateSkill(Location, TEXT("../escape"), Description, Details).IsEmpty());
	TestFalse(TEXT("A refused name writes nothing outside the skills directory"), FileManager.DirectoryExists(*FPaths::Combine(Root, TEXT("escape"))));
	TestTrue(TEXT("A nested name is refused"), UAgentSkillToolset::CreateSkill(Location, TEXT("nested/escape"), Description, Details).IsEmpty());
	TestFalse(TEXT("A refused nested name leaves no parent directory behind"), FileManager.DirectoryExists(*FPaths::Combine(SkillsDirectory, TEXT("nested"))));
	TestTrue(TEXT("An unknown plugin is refused"), UAgentSkillToolset::CreateSkill(TEXT("skill://NoSuchPlugin") + PluginName, TEXT("orphan"), Description, Details).IsEmpty());
	TestTrue(TEXT("An empty description is refused"), UAgentSkillToolset::CreateSkill(Location, TEXT("no-description"), TEXT("  "), Details).IsEmpty());
	TestFalse(TEXT("A refused description writes nothing"), FileManager.DirectoryExists(*FPaths::Combine(SkillsDirectory, TEXT("no-description"))));

	Settings->AgentSkillBlockedNames = { TEXT("filtered-out") };
	TestTrue(TEXT("A skill that a name filter hides is refused"), UAgentSkillToolset::CreateSkill(Location, TEXT("filtered-out"), Description, Details).IsEmpty());
	TestFalse(TEXT("A skill that was written but not published is removed again"), FileManager.DirectoryExists(*FPaths::Combine(SkillsDirectory, TEXT("filtered-out"))));
	Settings->AgentSkillBlockedNames.Reset();

	const FString Authored(TEXT("---\r\nname: made-here\r\nlicense: MIT\r\ndescription: >-\r\n  Folded\r\n  description\r\n\r\nmetadata:\r\n  owner: test\r\n---\r\n\r\nOriginal body\r\n"));
	if (!TestTrue(TEXT("Hand-authored fixture"), FFileHelper::SaveStringToFile(Authored, *File, FFileHelper::EEncodingOptions::ForceUTF8)))
	{
		return false;
	}

	RescanAndPublish();
	TestEqual(TEXT("The hand-authored skill is listed"), UAgentSkillToolset::ListSkills().FindRef(Id), FString(TEXT("Folded description")));

	// What a read returns is sent back with one more line, as a caller editing a skill does.
	FAgentSkillDetails Edited;
	Edited.Instructions = UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions.TrimEnd() + TEXT("\nAdded line");
	TestTrue(TEXT("Update succeeds"), UAgentSkillToolset::UpdateSkill(Id, FString(TEXT("Changed: description")), Edited));
	FString Saved;
	FFileHelper::LoadFileToString(Saved, *File);
	TestEqual(TEXT("Update keeps other front matter and line endings, and drops the header a read adds"), Saved,
		FString(TEXT("---\r\nname: made-here\r\nlicense: MIT\r\ndescription: \"Changed: description\"\r\n\r\nmetadata:\r\n  owner: test\r\n---\r\n\r\nOriginal body\r\nAdded line\r\n")));
	TArray<uint8> SavedBytes;
	FFileHelper::LoadFileToArray(SavedBytes, *File);
	TestTrue(TEXT("Update keeps the byte order mark"), SavedBytes.Num() >= 3 && SavedBytes[0] == 0xEF && SavedBytes[1] == 0xBB && SavedBytes[2] == 0xBF);
	TestEqual(TEXT("The updated description is listed"), UAgentSkillToolset::ListSkills().FindRef(Id), FString(TEXT("Changed: description")));
	TestTrue(TEXT("The updated body is readable"), UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions.TrimEnd().EndsWith(TEXT("\n\nOriginal body\nAdded line")));

	Edited.Instructions = TEXT("Only the body");
	TestTrue(TEXT("Update without a description succeeds"), UAgentSkillToolset::UpdateSkill(Id, TOptional<FString>(), Edited));
	TestEqual(TEXT("The description is kept when none is given"), UAgentSkillToolset::ListSkills().FindRef(Id), FString(TEXT("Changed: description")));
	TestTrue(TEXT("The body changes when no description is given"), UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions.TrimEnd().EndsWith(TEXT("\n\nOnly the body")));
	TestTrue(TEXT("Update without details succeeds"), UAgentSkillToolset::UpdateSkill(Id, FString(TEXT("Only the description")), TOptional<FAgentSkillDetails>()));
	TestEqual(TEXT("The description changes when no details are given"), UAgentSkillToolset::ListSkills().FindRef(Id), FString(TEXT("Only the description")));
	TestTrue(TEXT("The body is kept when no details are given"), UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions.TrimEnd().EndsWith(TEXT("\n\nOnly the body")));

	FFileHelper::LoadFileToString(Saved, *File);
	TestTrue(TEXT("A description-only update leaves the text after the front matter as it was"), Saved.EndsWith(TEXT("---\r\n\r\nOnly the body\r\n"), ESearchCase::CaseSensitive));
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	PlatformFile.SetReadOnly(*File, true);
	TestFalse(TEXT("A read-only file that cannot be checked out is not updated"), UAgentSkillToolset::UpdateSkill(Id, FString(TEXT("Not written")), Edited));
	PlatformFile.SetReadOnly(*File, false);
	FString AfterRefusal;
	FFileHelper::LoadFileToString(AfterRefusal, *File);
	TestEqual(TEXT("A refused update leaves the file unchanged"), AfterRefusal, Saved);

	// A body edited on disk is not published until the next scan, so a caller would be replacing text it never read.
	const FString HandEdited = Saved.Replace(TEXT("Only the body"), TEXT("Edited by hand"), ESearchCase::CaseSensitive);
	FFileHelper::SaveStringToFile(HandEdited, *File, FFileHelper::EEncodingOptions::ForceUTF8);
	TestFalse(TEXT("A body changed on disk since the last scan is not overwritten"), UAgentSkillToolset::UpdateSkill(Id, TOptional<FString>(), Edited));
	FFileHelper::LoadFileToString(AfterRefusal, *File);
	TestEqual(TEXT("The body changed on disk is kept"), AfterRefusal, HandEdited);
	TestTrue(TEXT("The refusal publishes the body changed on disk"), UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions.TrimEnd().EndsWith(TEXT("\n\nEdited by hand")));
	TestTrue(TEXT("An update succeeds once the changed body is published"), UAgentSkillToolset::UpdateSkill(Id, TOptional<FString>(), Edited));
	FFileHelper::LoadFileToString(Saved, *File);

	TestFalse(TEXT("An unknown skill is not updated"), UAgentSkillToolset::UpdateSkill(Location + TEXT("/missing"), FString(TEXT("Not written")), Edited));
	const FName DenyOwner("MarkdownSkillWriterTest");
	UAgentSkillToolset::SetSkillPathPermissionList().AddDenyListItem(DenyOwner, Location + TEXT("/"));
	TestFalse(TEXT("A denied skill is not updated"), UAgentSkillToolset::UpdateSkill(Id, FString(TEXT("Not written")), Edited));
	TestTrue(TEXT("A denied skill is not created"), UAgentSkillToolset::CreateSkill(Location, TEXT("denied"), Description, Details).IsEmpty());
	TestFalse(TEXT("A denied create writes nothing"), FileManager.DirectoryExists(*FPaths::Combine(SkillsDirectory, TEXT("denied"))));
	UAgentSkillToolset::SetSkillPathPermissionList().UnregisterOwner(DenyOwner);
	FFileHelper::LoadFileToString(AfterRefusal, *File);
	TestEqual(TEXT("A denied update leaves the file unchanged"), AfterRefusal, Saved);

	// A host can let a skill be read without letting it be written, by allowing writes elsewhere only.
	UAgentSkillToolset::SetSkillWritePathPermissionList().AddAllowListItem(DenyOwner, TEXT("skill://NoSuchPlugin") + PluginName + TEXT("/"));
	TestFalse(TEXT("A skill outside the writable paths is not updated"), UAgentSkillToolset::UpdateSkill(Id, FString(TEXT("Not written")), Edited));
	TestTrue(TEXT("A skill outside the writable paths is not created"), UAgentSkillToolset::CreateSkill(Location, TEXT("unwritable"), Description, Details).IsEmpty());
	TestFalse(TEXT("A create outside the writable paths writes nothing"), FileManager.DirectoryExists(*FPaths::Combine(SkillsDirectory, TEXT("unwritable"))));
	TestTrue(TEXT("A skill outside the writable paths is still readable"), UAgentSkillToolset::GetSkills({ Id }).Contains(Id));
	FFileHelper::LoadFileToString(AfterRefusal, *File);
	TestEqual(TEXT("An update outside the writable paths leaves the file unchanged"), AfterRefusal, Saved);
	UAgentSkillToolset::SetSkillWritePathPermissionList().AddAllowListItem(DenyOwner, Location + TEXT("/"));
	TestTrue(TEXT("A skill inside the writable paths is updated"), UAgentSkillToolset::UpdateSkill(Id, FString(TEXT("Written again")), TOptional<FAgentSkillDetails>()));
	UAgentSkillToolset::SetSkillWritePathPermissionList().UnregisterOwner(DenyOwner);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMarkdownProjectSkillWriterTest, "AIAssistant.AgentMarkdownSkills.CreateAndUpdateProject",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMarkdownProjectSkillWriterTest::RunTest(const FString& Parameters)
{
	IConsoleObject* RescanObject = IConsoleManager::Get().FindConsoleObject(TEXT("AgentMarkdownSkills.Refresh"), /*bTrackFrequentCalls*/ false);
	IConsoleCommand* Rescan = RescanObject ? RescanObject->AsCommand() : nullptr;
	if (!Rescan)
	{
		AddInfo(TEXT("Skipped: AgentMarkdownSkills.Enabled is off."));
		return true;
	}

	const FString Location(TEXT("skill://Game"));
	const TSharedPtr<IPlugin> NamesakePlugin = IPluginManager::Get().FindPlugin(TEXT("Game"));
	if (!FPaths::IsProjectFilePathSet() || (NamesakePlugin && NamesakePlugin->IsEnabled() && NamesakePlugin->IsMounted()))
	{
		AddInfo(TEXT("Skipped: there is no project, or an enabled plugin has the name the project's skills are published under."));
		return true;
	}

	// Nothing stands in for the project, so the skill is written to its real Skills directory, where source control would open it for add.
	if (USourceControlHelpers::IsEnabled())
	{
		AddInfo(TEXT("Skipped: source control is enabled."));
		return true;
	}

	FPathPermissionList SavedPermissions = UAgentSkillToolset::GetSkillPathPermissionList();
	FPathPermissionList SavedWritePermissions = UAgentSkillToolset::GetSkillWritePathPermissionList();
	UToolsetRegistrySettings* Settings = GetMutableDefault<UToolsetRegistrySettings>();
	TArray<FString> SavedAllowedNames = Settings->AgentSkillAllowedNames;
	TArray<FString> SavedBlockedNames = Settings->AgentSkillBlockedNames;
	Settings->AgentSkillAllowedNames.Reset();
	Settings->AgentSkillBlockedNames.Reset();
	UAgentSkillToolset::SetSkillPathPermissionList() = FPathPermissionList();
	UAgentSkillToolset::SetSkillWritePathPermissionList() = FPathPermissionList();

	IFileManager& FileManager = IFileManager::Get();
	const FString ProjectDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
	auto FindSkillsDirectories = [&FileManager, &ProjectDirectory]()
	{
		TArray<FString> Directories;
		FileManager.IterateDirectory(*ProjectDirectory, [&Directories](const TCHAR* Path, bool bDirectory)
		{
			if (bDirectory && FPaths::GetCleanFilename(Path).Equals(TEXT("skills"), ESearchCase::IgnoreCase))
			{
				Directories.Add(Path);
			}

			return true;
		});
		return Directories;
	};

	const TArray<FString> SkillsDirectoriesBefore = FindSkillsDirectories();
	const FString Name = TEXT("writer-test-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Id = Location + TEXT("/") + Name;
	ON_SCOPE_EXIT
	{
		for (const FString& SkillsDirectory : FindSkillsDirectories())
		{
			FileManager.DeleteDirectory(*FPaths::Combine(SkillsDirectory, Name), /*bRequireExists*/ false, /*bTree*/ true);
			if (!SkillsDirectoriesBefore.Contains(SkillsDirectory))
			{
				// Not a tree delete, so a directory that gained other content meanwhile stays.
				FileManager.DeleteDirectory(*SkillsDirectory);
			}
		}

		Settings->AgentSkillAllowedNames = MoveTemp(SavedAllowedNames);
		Settings->AgentSkillBlockedNames = MoveTemp(SavedBlockedNames);
		UAgentSkillToolset::SetSkillPathPermissionList() = MoveTemp(SavedPermissions);
		UAgentSkillToolset::SetSkillWritePathPermissionList() = MoveTemp(SavedWritePermissions);
		Rescan->Execute(TArray<FString>(), nullptr, *GLog);
		UE::ToolsetRegistry::PublishAgentSkillSnapshotNow();
	};

	FAgentSkillDetails Details;
	Details.Instructions = TEXT("Project body");
	TestEqual(TEXT("Create in the project returns the skill ID"), UAgentSkillToolset::CreateSkill(Location, Name, TEXT("Project fixture"), Details), Id);
	TestEqual(TEXT("A created project skill is listed with its description"), UAgentSkillToolset::ListSkills().FindRef(Id), FString(TEXT("Project fixture")));

	// A case-sensitive file system can hold several spellings of the directory; the writer picks the one the scan reads.
	const bool bWritten = FindSkillsDirectories().ContainsByPredicate([&FileManager, &Name](const FString& SkillsDirectory)
	{
		return FileManager.FileExists(*FPaths::Combine(SkillsDirectory, Name, TEXT("SKILL.md")));
	});
	TestTrue(TEXT("The skill is written to a skills directory of the project"), bWritten);

	FAgentSkillDetails Edited;
	Edited.Instructions = TEXT("Changed body");
	TestTrue(TEXT("Update of a project skill succeeds"), UAgentSkillToolset::UpdateSkill(Id, FString(TEXT("Changed fixture")), Edited));
	TestEqual(TEXT("The updated description is listed"), UAgentSkillToolset::ListSkills().FindRef(Id), FString(TEXT("Changed fixture")));
	TestTrue(TEXT("The updated body is readable"), UAgentSkillToolset::GetSkills({ Id }).FindRef(Id).Instructions.TrimEnd().EndsWith(TEXT("\n\nChanged body")));

	TestFalse(TEXT("An ID in the wrong case is not updated"), UAgentSkillToolset::UpdateSkill(TEXT("skill://game/") + Name, FString(TEXT("Not written")), Edited));
	TestEqual(TEXT("The description is unchanged after the refused update"), UAgentSkillToolset::ListSkills().FindRef(Id), FString(TEXT("Changed fixture")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
