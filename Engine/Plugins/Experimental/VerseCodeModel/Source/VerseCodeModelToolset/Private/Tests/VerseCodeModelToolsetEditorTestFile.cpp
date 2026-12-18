// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelToolsetEditorTestFile.h"

#if WITH_AUTOMATION_TESTS

#include "AssetRegistry/IAssetRegistry.h"
#include "HAL/FileManager.h"
#include "ISolarisEditorModule.h"
#include "ISolarisModule.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "PluginDescriptor.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"

namespace UE::VerseCodeModel::Toolset::Tests
{

namespace Private
{

// Apart from the code model tests' folder, so neither fixture deletes the other's.
static const TCHAR* const TestsFolderName = TEXT("VerseCodeModelToolsetTests");

/** A project plugin, never an engine one, as the tests write under its content; the first by name, so every run writes to the same place. */
static TSharedPtr<IPlugin> FindHostPlugin()
{
	TSharedPtr<IPlugin> Host;
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
	{
		const FPluginDescriptor& Descriptor = Plugin->GetDescriptor();
		if (Plugin->GetLoadedFrom() != EPluginLoadedFrom::Project || !Descriptor.bCanContainVerse || Descriptor.VersePath.IsEmpty())
		{
			continue;
		}

		if (!Host.IsValid() || Plugin->GetName() < Host->GetName())
		{
			Host = Plugin;
		}
	}
	return Host;
}

} // namespace Private

FToolsetEditorTestFile::FToolsetEditorTestFile(const FString& InClassName, const FString& InClassText)
	: ClassText(InClassText)
{
	const TSharedPtr<IPlugin> Host = Private::FindHostPlugin();
	if (!Host.IsValid())
	{
		return;
	}

	FString HostModulePath = Host->GetDescriptor().VersePath;
	HostModulePath.RemoveFromEnd(TEXT("/"));
	ModulePath = MakeVersePath(FString::Printf(TEXT("%s/%s"), *HostModulePath, Private::TestsFolderName));
	ClassPath = MakeVersePath(FString::Printf(TEXT("%s/%s/%s"), *HostModulePath, Private::TestsFolderName, *InClassName));
	FilePath = FPaths::Combine(Host->GetContentDir(), Private::TestsFolderName, InClassName + TEXT(".verse"));

	const UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
	bCompiled = Subsystem != nullptr
		&& FFileHelper::SaveStringToFile(ClassText, *FilePath)
		&& IAssetRegistry::GetChecked().VerseCreated(FilePath)
		&& Rebuild()
		&& Subsystem->GetCodeModel().FindClass(ClassPath).IsValid();
}

FToolsetEditorTestFile::~FToolsetEditorTestFile()
{
	if (FilePath.IsEmpty())
	{
		return;
	}

	IFileManager::Get().Delete(*FilePath, /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
	IAssetRegistry::GetChecked().VerseDeleted(FilePath);
	// Only while nothing else is in it: another test's file may be there.
	IFileManager::Get().DeleteDirectory(*FPaths::GetPath(FilePath), /*bRequireExists*/ false, /*bTree*/ false);
	Rebuild();
}

bool FToolsetEditorTestFile::ReportCompiled(FAutomationTestBase& Test) const
{
	if (bCompiled)
	{
		return true;
	}

	if (FilePath.IsEmpty())
	{
		Test.AddError(TEXT("No enabled project plugin can contain Verse, so there is nowhere to write a class for the editor to compile."));
	}
	else
	{
		Test.AddError(FString::Printf(TEXT("'%s' did not compile into the editor's program; the build's diagnostics say why. Its text:\n%s"), *FilePath, *ClassText));
	}
	return false;
}

bool FToolsetEditorTestFile::Rebuild()
{
	ISolarisModule::Get().InvalidateCachedAllVersePackages();
	return ISolarisEditorModule::Get().BuildScripts(ISolarisEditorModule::EBuildScriptsInstigator::Unattended);
}

} // namespace UE::VerseCodeModel::Toolset::Tests

#endif // WITH_AUTOMATION_TESTS
