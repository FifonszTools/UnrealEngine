// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Containers/UnrealString.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseCodeModelEditorTestFile.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelBaselineProgramTestsPrivate
{

const TCHAR* const MaterialTypePath = TEXT("/Verse.org/Assets/material");

FVerseCodeModelBuildInputs MakeNativeInputs()
{
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::NativePackagesOnly;
	return Inputs;
}

} // namespace VerseCodeModelBaselineProgramTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBaselineNativePackagesTest, "System.VerseCodeModel.NativePackages.Compile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBaselineNativePackagesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBaselineProgramTestsPrivate;

	const TSharedRef<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(MakeNativeInputs());
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	if (!TestTrue(TEXT("The native packages compile"), Program.IsValid() && Program->Succeeded()))
	{
		return false;
	}

	FVerseCodeModel CodeModel(Compiler);
	TestTrue(TEXT("A native class resolves"), CodeModel.FindClass(MakeVersePath(MaterialTypePath)).IsValid());
	const FString ProjectModulePath = UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile::FindHostModulePath();
	TestTrue(TEXT("The project's own module is not compiled"), ProjectModulePath.IsEmpty() || !CodeModel.Query().HasVersePath(MakeVersePath(ProjectModulePath)));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBaselineRefusesSourceTest, "System.VerseCodeModel.NativePackages.TakeNoSource", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBaselineRefusesSourceTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBaselineProgramTestsPrivate;

	FVerseCodeModelBuildInputs Inputs = MakeNativeInputs();
	Inputs.Snippets.Add({ TEXT("vcm_baseline_snippet.verse"), TEXT("baseline_subject<public> := class {}") });
	const TSharedPtr<IVerseCodeModelProgram> Program = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs))->Compile();
	TestTrue(TEXT("A snippet is refused"), Program.IsValid() && !Program->Succeeded());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
