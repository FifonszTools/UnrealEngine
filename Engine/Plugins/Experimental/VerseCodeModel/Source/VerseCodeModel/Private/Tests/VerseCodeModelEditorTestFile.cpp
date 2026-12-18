// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/VerseCodeModelEditorTestFile.h"

#if WITH_AUTOMATION_TESTS

#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Array.h"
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

namespace UE::VerseCodeModel::Tests
{

// Not named Private: in a unity build it would hide UE::VerseCodeModel::Private from the other tests in the same file.
namespace EditorTestFilePrivate
{

static const TCHAR* const TestsFolderName = TEXT("VerseCodeModelTests");

/**
 * A project plugin, never an engine one, as the tests write under its content. One whose Verse scope is InternalUser before any
 * other: the tests' classes derive epic_internal classes such as mesh_component, which a PublicUser package cannot, PublicUser being
 * the scope IPluginManager::IsVerseAssetReflectionEnabledForAllContent gives a content plugin it makes a Verse package. Then the
 * first by name, so every run writes to the same place.
 */
static TSharedPtr<IPlugin> FindHostPlugin()
{
	TSharedPtr<IPlugin> Host;
	bool bIsHostInternalUser = false;
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
	{
		const FPluginDescriptor& Descriptor = Plugin->GetDescriptor();
		if (Plugin->GetLoadedFrom() != EPluginLoadedFrom::Project || !Descriptor.bCanContainVerse || Descriptor.VersePath.IsEmpty())
		{
			continue;
		}

		const bool bIsInternalUser = Descriptor.VerseScope == EVerseScope::InternalUser;
		if (!Host.IsValid() || (bIsInternalUser && !bIsHostInternalUser) || (bIsInternalUser == bIsHostInternalUser && Plugin->GetName() < Host->GetName()))
		{
			Host = Plugin;
			bIsHostInternalUser = bIsInternalUser;
		}
	}
	return Host;
}

static FString GetHostModulePath(const IPlugin& Host)
{
	FString VersePath = Host.GetDescriptor().VersePath;
	VersePath.RemoveFromEnd(TEXT("/"));
	return VersePath;
}

} // namespace EditorTestFilePrivate

FVerseCodeModelEditorTestFile::FVerseCodeModelEditorTestFile(const FString& InClassName, const FString& InClassText)
	: ClassText(InClassText)
{
	const TSharedPtr<IPlugin> Host = EditorTestFilePrivate::FindHostPlugin();
	if (!Host.IsValid())
	{
		return;
	}

	const FString HostModulePath = EditorTestFilePrivate::GetHostModulePath(*Host);
	ModulePath = MakeVersePath(FString::Printf(TEXT("%s/%s"), *HostModulePath, EditorTestFilePrivate::TestsFolderName));
	ClassPath = MakeVersePath(FString::Printf(TEXT("%s/%s/%s"), *HostModulePath, EditorTestFilePrivate::TestsFolderName, *InClassName));
	FilePath = FPaths::Combine(Host->GetContentDir(), EditorTestFilePrivate::TestsFolderName, InClassName + TEXT(".verse"));

	const UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
	bCompiled = Subsystem != nullptr
		&& FFileHelper::SaveStringToFile(ClassText, *FilePath)
		&& IAssetRegistry::GetChecked().VerseCreated(FilePath)
		&& Rebuild()
		&& Subsystem->GetCodeModel().FindClass(ClassPath).IsValid();
}

FVerseCodeModelEditorTestFile::~FVerseCodeModelEditorTestFile()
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

bool FVerseCodeModelEditorTestFile::ReportCompiled(FAutomationTestBase& Test) const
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

FString FVerseCodeModelEditorTestFile::FindHostModulePath()
{
	const TSharedPtr<IPlugin> Host = EditorTestFilePrivate::FindHostPlugin();
	return Host.IsValid() ? EditorTestFilePrivate::GetHostModulePath(*Host) : FString();
}

bool FVerseCodeModelEditorTestFile::Rebuild()
{
	ISolarisModule::Get().InvalidateCachedAllVersePackages();
	return ISolarisEditorModule::Get().BuildScripts(ISolarisEditorModule::EBuildScriptsInstigator::Unattended);
}

} // namespace UE::VerseCodeModel::Tests

#endif // WITH_AUTOMATION_TESTS
