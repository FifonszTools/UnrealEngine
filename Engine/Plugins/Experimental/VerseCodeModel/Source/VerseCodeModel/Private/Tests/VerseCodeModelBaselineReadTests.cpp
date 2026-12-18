// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelEvent.h"
#include "Api/VerseCodeModelValidation.h"
#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/IDelegateInstance.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelBaselineReadTestsPrivate
{

const TCHAR* const MaterialTypePath = TEXT("/Verse.org/Assets/material");
const TCHAR* const MaterialPathFieldPath = TEXT("/Verse.org/Assets/material/MaterialPath");
const TCHAR* const ModuleVersePath = TEXT("/vcm_baseline_read_tests");
const TCHAR* const SubjectClassPath = TEXT("/vcm_baseline_read_tests/baseline_read_subject");

TSharedRef<FVerseCodeModelCompiler> MakeSubjectCompiler()
{
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::ReuseEditorDigests;
	Inputs.VersePath = ModuleVersePath;
	Inputs.Snippets.Add({ TEXT("baseline_read_subject.verse"), TEXT("baseline_read_subject<public> := class:\n    Value<public>:int = 1\n") });
	return FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs));
}

} // namespace VerseCodeModelBaselineReadTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBaselineReadBeforeFirstBuildTest, "System.VerseCodeModel.NativePackages.ReadBeforeFirstBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBaselineReadBeforeFirstBuildTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBaselineReadTestsPrivate;

	// A compiler that never compiled: the editor's before the first Verse build of a session.
	FVerseCodeModel CodeModel(MakeSubjectCompiler());
	if (!TestFalse(TEXT("No program of its own"), CodeModel.IsProgramAvailable()))
	{
		return false;
	}

	TestTrue(TEXT("A native class reads from the native packages' program"), CodeModel.FindClass(MakeVersePath(MaterialTypePath)).IsValid());
	TestFalse(TEXT("The snippet's class is in no program"), CodeModel.FindClass(MakeVersePath(SubjectClassPath)).IsValid());

	const FVerseCodeModelAccessCheck Check = CodeModel.Validation().CanRead(MakeVersePath(MaterialTypePath), MakeVersePath(MaterialPathFieldPath));
	TestTrue(TEXT("Access is checked against the native packages' program"), Check.bAllowed && !Check.bUnverified);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBaselineReadDuringBuildTest, "System.VerseCodeModel.NativePackages.NothingDuringBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBaselineReadDuringBuildTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelBaselineReadTestsPrivate;

	const TSharedRef<FVerseCodeModelCompiler> Compiler = MakeSubjectCompiler();
	const UE::Core::FVersePath SubjectPath = MakeVersePath(SubjectClassPath);

	// Subscribed before the model: a multicast delegate calls its newest subscriber first, so the reader's own handler,
	// which empties the caches, runs before this one. The window before it is the compiler's: the
	// released program is gone and the caches still point into it.
	TUniquePtr<FVerseCodeModel> CodeModel;
	TWeakPtr<FVerseCodeModelClass> Subject;
	bool bWasBuilding = false;
	bool bNativeRead = false;
	bool bSubjectKept = false;
	const FDelegateHandle CompileStartedHandle = Compiler->OnCompileStarted().AddLambda(
		[&CodeModel, &SubjectPath, &Subject, &bWasBuilding, &bNativeRead, &bSubjectKept]()
		{
			if (!CodeModel.IsValid() || !Subject.IsValid())
			{
				return;
			}
			bWasBuilding = CodeModel->GetState() == EVerseCodeModelState::Building;
			bNativeRead = CodeModel->FindClass(MakeVersePath(MaterialTypePath)).IsValid();
			bSubjectKept = CodeModel->FindClass(SubjectPath).Pin() == Subject.Pin();
		});

	CodeModel = MakeUnique<FVerseCodeModel>(Compiler);
	if (!TestTrue(TEXT("The snippet compiles"), Compiler->Compile()->Succeeded()))
	{
		Compiler->OnCompileStarted().Remove(CompileStartedHandle);
		return false;
	}

	Subject = CodeModel->FindClass(SubjectPath);
	if (!TestTrue(TEXT("The subject opens"), Subject.IsValid()))
	{
		Compiler->OnCompileStarted().Remove(CompileStartedHandle);
		return false;
	}

	int32 ProgramChanges = 0;
	const FDelegateHandle ProgramChangedHandle = CodeModel->Event().OnProgramChanged().AddLambda([&ProgramChanges]() { ++ProgramChanges; });
	const bool bRecompiled = Compiler->Compile()->Succeeded();
	Compiler->OnCompileStarted().Remove(CompileStartedHandle);
	CodeModel->Event().OnProgramChanged().Remove(ProgramChangedHandle);

	TestTrue(TEXT("The snippet compiles again"), bRecompiled);
	TestTrue(TEXT("The model was building"), bWasBuilding);
	TestFalse(TEXT("Nothing is read while the build is in flight"), bNativeRead);
	TestTrue(TEXT("The open instance is kept through the build"), bSubjectKept);
	TestEqual(TEXT("One program change, at the end"), ProgramChanges, 1);
	TestTrue(TEXT("The subject resolves after the build"), CodeModel->FindClass(SubjectPath).IsValid());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
