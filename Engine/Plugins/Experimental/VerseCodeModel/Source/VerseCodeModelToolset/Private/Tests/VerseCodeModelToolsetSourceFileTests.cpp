// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelSource.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetEditorTestFile.h"
#include "VerseCodeModelToolsetTypes.h"

/** The editor's own program: a class read from a file has one on disk, a generated class none, an added class only once a save wrote it and while it stays. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetSourceFileOnDiskTest, "System.VerseCodeModelToolset.SourceFileOnDisk", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetSourceFileOnDiskTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::Tests;

	const FToolsetEditorTestFile Host(TEXT("vcm_toolset_sourcefile_host"), TEXT("vcm_toolset_sourcefile_host<public> := class {}\n"));
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	TestTrue(TEXT("A class the build read has its file"),
		UVerseCodeModelTools::GetClassInfo(MakeChildVersePath(Host.GetModulePath(), TEXT("vcm_toolset_sourcefile_host")).ToString()).bHasSourceFileOnDisk);

	// Paths no earlier run has used, so no file of a previous run answers for this one.
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower();
	const UE::Core::FVersePath GeneratedPath = MakeChildVersePath(Host.GetModulePath(), FString::Printf(TEXT("vcm_toolset_sourcefile_generated_%s"), *Suffix));
	if (TestTrue(TEXT("Generated"), CodeModel.AddGeneratedClass(GeneratedPath).IsValid()))
	{
		TestFalse(TEXT("A generated class has no file on disk"), UVerseCodeModelTools::GetClassInfo(GeneratedPath.ToString()).bHasSourceFileOnDisk);
		CodeModel.RemoveClass(GeneratedPath);
	}

	const UE::Core::FVersePath ClassPath = MakeChildVersePath(Host.GetModulePath(), FString::Printf(TEXT("vcm_toolset_sourcefile_%s"), *Suffix));
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.AddClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Added"), Class.Get()))
	{
		return false;
	}

	TestFalse(TEXT("Nothing on disk before a save"), UVerseCodeModelTools::GetClassInfo(ClassPath.ToString()).bHasSourceFileOnDisk);

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
	if (TestTrue(TEXT("Saved"), CodeModel.Save(ClassPath)))
	{
		TestTrue(TEXT("Still added until a build sees it"), Class->IsDeclarationAdded());
		TestTrue(TEXT("On disk after the save"), UVerseCodeModelTools::GetClassInfo(ClassPath.ToString()).bHasSourceFileOnDisk);

		IFileManager::Get().Delete(*FilePath, /*RequireExists*/ false, /*EvenReadOnly*/ true);
		TestFalse(TEXT("Gone with its file"), UVerseCodeModelTools::GetClassInfo(ClassPath.ToString()).bHasSourceFileOnDisk);
	}

	// The file of a forgotten class stays, so it is taken away here: an added class the next build would otherwise see.
	TestTrue(TEXT("Forgotten"), CodeModel.RemoveClass(ClassPath).bOk);
	IFileManager::Get().Delete(*FilePath, /*RequireExists*/ false, /*EvenReadOnly*/ true);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
