// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/VerseCodeModelEditSequence.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelHeld.h"
#include "Api/VerseCodeModelProgram.h"
#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CString.h"
#include "Misc/Paths.h"
#include "Tests/VerseCodeModelTestDescription.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/Class.h"
#include "VerseCodeModel.h"

namespace UE::VerseCodeModel::Tests
{

static const TCHAR* LexToString(EVerseCodeModelEditSequenceRun Run)
{
	switch (Run)
	{
	case EVerseCodeModelEditSequenceRun::CheckEveryStep:
		return TEXT("every step checked");
	case EVerseCodeModelEditSequenceRun::FailedBuild:
		return TEXT("ending in a failed build");
	case EVerseCodeModelEditSequenceRun::BuildWithoutSave:
		return TEXT("ending in a build without a save");
	case EVerseCodeModelEditSequenceRun::DiscardAndRedo:
		return TEXT("discarded and redone");
	}

	checkf(false, TEXT("Unhandled edit sequence run %d"), static_cast<int32>(Run));
	return TEXT("");
}

static FString JoinVersePathLines(const TArray<UE::Core::FVersePath>& VersePaths)
{
	TArray<FString> Texts;
	for (const UE::Core::FVersePath& VersePath : VersePaths)
	{
		Texts.Add(VersePath.ToString());
	}

	return FString::Join(Texts, TEXT("\n"));
}

/**
 * Which of a scope's files a class's source file is: INDEX_NONE for the snippet, the position among the other files
 * for one of those. Unset for any other file, which is one a class was added to alone.
 */
static TOptional<int32> FindScopeFileIndex(const FString& FilePath)
{
	const FString FileName = FPaths::GetBaseFilename(FilePath);
	if (FileName == TEXT("vcm_test_snippet"))
	{
		return INDEX_NONE;
	}

	FString Number;
	if (FileName.Split(TEXT("vcm_test_snippet_"), nullptr, &Number) && Number.IsNumeric())
	{
		return FCString::Atoi(*Number) - 1;
	}

	return TOptional<int32>();
}

/** What a file the run added holds once nothing is declared in it. */
static const TCHAR* const FreeFileText = TEXT("# Free for a class added to a file of its own.\n");

FString FVerseCodeModelEditSequenceTexts::ToString() const
{
	FString Text = Main;
	for (int32 Index = 0; Index < Others.Num(); ++Index)
	{
		// A file the run added and a later save emptied reads as no file: the texts compare equal to those of a run that never added it.
		if (Others[Index] == FreeFileText)
		{
			continue;
		}

		Text += FString::Printf(TEXT("\n# ---- file %d ----\n%s"), Index + 1, *Others[Index]);
	}

	return Text;
}

void FVerseCodeModelEditSequence::RunAll(FAutomationTestBase& Test, const FString& SnippetText, const TArray<FString>& OtherFileTexts, FScript Script)
{
	FVerseCodeModelEditSequenceBaseline Baseline;
	for (const EVerseCodeModelEditSequenceRun Run : { EVerseCodeModelEditSequenceRun::CheckEveryStep, EVerseCodeModelEditSequenceRun::FailedBuild, EVerseCodeModelEditSequenceRun::BuildWithoutSave, EVerseCodeModelEditSequenceRun::DiscardAndRedo })
	{
		// The later runs make the same edits: they would fail for the same reason, less clearly.
		if (!RunOne(Test, SnippetText, OtherFileTexts, Script, Run, Baseline))
		{
			return;
		}
	}
}

void FVerseCodeModelEditSequence::RunCheckingEveryStep(FAutomationTestBase& Test, const FString& SnippetText, const TArray<FString>& OtherFileTexts, FScript Script)
{
	FVerseCodeModelEditSequenceBaseline Baseline;
	RunOne(Test, SnippetText, OtherFileTexts, Script, EVerseCodeModelEditSequenceRun::CheckEveryStep, Baseline);
}

void FVerseCodeModelEditSequence::RunKnownGap(FAutomationTestBase& Test, const TCHAR* Gap, const FString& SnippetText, const TArray<FString>& OtherFileTexts, FScript Script,
	EVerseCodeModelEditSequenceRun EndingRun)
{
	FVerseCodeModelEditSequenceBaseline Baseline;
	FString Failure;
	if (RunOne(Test, SnippetText, OtherFileTexts, Script, EVerseCodeModelEditSequenceRun::CheckEveryStep, Baseline, &Failure)
		&& EndingRun != EVerseCodeModelEditSequenceRun::CheckEveryStep)
	{
		RunOne(Test, SnippetText, OtherFileTexts, Script, EndingRun, Baseline, &Failure);
	}

	if (!Failure.IsEmpty())
	{
		// The first line says which step and what: the descriptions that follow it are for a failure someone is fixing.
		TArray<FString> Lines;
		Failure.ParseIntoArrayLines(Lines);
		Test.AddWarning(FString::Printf(TEXT("Known gap: %s. %s"), Gap, *Lines[0]));
	}
}

bool FVerseCodeModelEditSequence::RunOne(FAutomationTestBase& Test, const FString& SnippetText, const TArray<FString>& OtherFileTexts, FScript Script,
	EVerseCodeModelEditSequenceRun Run, FVerseCodeModelEditSequenceBaseline& Baseline, FString* KnownGapFailure)
{
	const FVerseCodeModelTestScope Scope(SnippetText, OtherFileTexts);
	if (!Scope.ReportCompiled(Test))
	{
		return false;
	}

	FVerseCodeModelEditSequence Sequence(Test, Scope, OtherFileTexts, Run, Baseline, KnownGapFailure);
	Sequence.Begin();
	Script(Sequence);
	Sequence.End(Script);
	return !Sequence.HasFailed();
}

FVerseCodeModelEditSequence::FVerseCodeModelEditSequence(FAutomationTestBase& InTest, const FVerseCodeModelTestScope& InScope, const TArray<FString>& InOtherFileTexts,
	EVerseCodeModelEditSequenceRun InRun, FVerseCodeModelEditSequenceBaseline& InBaseline, FString* InKnownGapFailure)
	: Test(InTest)
	, Scope(InScope)
	, OtherFileTexts(InOtherFileTexts)
	, Run(InRun)
	, Baseline(InBaseline)
	, KnownGapFailure(InKnownGapFailure)
	, RootVersePath(GetVersePathParent(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("any_class"))))
	, CurrentStep(TEXT("before any edit"))
{
}

FVerseCodeModel& FVerseCodeModelEditSequence::Model() const
{
	return Scope.GetMutableCodeModel();
}

UE::Core::FVersePath FVerseCodeModelEditSequence::Path(const TCHAR* RelativePath)
{
	return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath);
}

TSharedPtr<FVerseCodeModelClass> FVerseCodeModelEditSequence::Class(const TCHAR* ClassName)
{
	if (bFailed)
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelClass> Found = Model().FindClass(Path(ClassName)).Pin();
	if (!Found.IsValid())
	{
		Fail(FString::Printf(TEXT("The model has no class '%s'."), ClassName));
	}

	return Found;
}

TSharedPtr<FVerseCodeModelField> FVerseCodeModelEditSequence::Field(const TCHAR* ClassName, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelClass> Owner = Class(ClassName);
	const TSharedPtr<FVerseCodeModelField> Found = Owner.IsValid() ? Owner->GetMutableField(FieldName).Pin() : nullptr;
	if (Owner.IsValid() && !Found.IsValid())
	{
		Fail(FString::Printf(TEXT("'%s' has no field '%s'."), ClassName, FieldName));
	}

	return Found;
}

TSharedPtr<FVerseCodeModelFunction> FVerseCodeModelEditSequence::Function(const TCHAR* ClassName, const TCHAR* FunctionName)
{
	const TSharedPtr<FVerseCodeModelClass> Owner = Class(ClassName);
	const TSharedPtr<FVerseCodeModelFunction> Found = Owner.IsValid() ? Owner->GetMutableFunction(FunctionName).Pin() : nullptr;
	if (Owner.IsValid() && !Found.IsValid())
	{
		Fail(FString::Printf(TEXT("'%s' has no function '%s'."), ClassName, FunctionName));
	}

	return Found;
}

void FVerseCodeModelEditSequence::Step(const TCHAR* What, TFunctionRef<bool()> Edit)
{
	if (bFailed)
	{
		return;
	}

	++StepNum;
	CurrentStep = What;
	if (!Edit())
	{
		Fail(TEXT("The edit was refused, or did not do what the step says."));
		return;
	}

	if (Run == EVerseCodeModelEditSequenceRun::CheckEveryStep)
	{
		CheckAgainstBuildOfSave();
	}
}

void FVerseCodeModelEditSequence::Check(const TCHAR* What, bool bValue)
{
	if (!bFailed && !bValue)
	{
		Fail(What);
	}
}

void FVerseCodeModelEditSequence::Begin()
{
	if (Run != EVerseCodeModelEditSequenceRun::CheckEveryStep)
	{
		checkf(Baseline.bCaptured, TEXT("The run that checks every step comes first: it reads the baseline."));
		NotedPaths.Append(Baseline.QueryPaths);
		return;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	Baseline.ClassPaths = GatherClassPaths(CodeModel);
	for (const UE::Core::FVersePath& ClassPath : Baseline.ClassPaths)
	{
		const TSharedPtr<FVerseCodeModelClass> Opened = CodeModel.FindClass(ClassPath).Pin();
		if (!Opened.IsValid())
		{
			Fail(FString::Printf(TEXT("'%s' is listed and cannot be opened."), *ClassPath.ToString()));
			return;
		}

		Baseline.Descriptions.Add(ClassPath, DescribeClass(*Opened));
		NotePaths(*Opened);
	}

	Baseline.QueryPaths = GetNotedPaths();
	Baseline.Queries = DescribeQueries(CodeModel, Baseline.QueryPaths, Baseline.ClassPaths);
	for (const UE::Core::FVersePath& VersePath : Baseline.QueryPaths)
	{
		if (CodeModel.Program().HasVersePath(VersePath))
		{
			Baseline.ProgramPaths.Add(VersePath);
		}
	}

	if (!RegenerateFiles(Baseline.Texts))
	{
		return;
	}
	Baseline.bCaptured = true;

	// A model nobody edited is as a build of its save too.
	CheckAgainstBuildOfSave();
}

void FVerseCodeModelEditSequence::End(FScript Script)
{
	if (bFailed)
	{
		return;
	}

	CurrentStep = TEXT("after the last edit");
	switch (Run)
	{
	case EVerseCodeModelEditSequenceRun::CheckEveryStep:
		SaveAndBuild();
		break;
	case EVerseCodeModelEditSequenceRun::FailedBuild:
		EndInFailedBuild();
		break;
	case EVerseCodeModelEditSequenceRun::BuildWithoutSave:
		EndInBuildWithoutSave();
		break;
	case EVerseCodeModelEditSequenceRun::DiscardAndRedo:
		EndInDiscardAndRedo(Script);
		break;
	}
}

void FVerseCodeModelEditSequence::EndInFailedBuild()
{
	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TMap<UE::Core::FVersePath, FHeldClass> Edited = SnapshotClasses(/*bOpen*/ true);
	if (bFailed)
	{
		return;
	}

	if (!Scope.RecompileBroken(Test))
	{
		Fail(TEXT("The broken build did not fail."));
		return;
	}
	Check(TEXT("A failed build leaves the model LastBuildFailed."), CodeModel.GetState() == EVerseCodeModelState::LastBuildFailed);
	CheckSameAsSnapshot(TEXT("a failed build"), Edited);

	Scope.SimulateEmptyBuild();
	Check(TEXT("A build that compiles nothing leaves the model LastBuildFailed."), CodeModel.GetState() == EVerseCodeModelState::LastBuildFailed);
	CheckSameAsSnapshot(TEXT("a failed build and one that compiled nothing"), Edited);
	if (bFailed)
	{
		return;
	}

	if (!Scope.Recompile())
	{
		Fail(TEXT("The sources as they were did not compile."));
		return;
	}
	Check(TEXT("A build that succeeds leaves the model Available."), CodeModel.GetState() == EVerseCodeModelState::Available);
	CheckBackToBaseline(TEXT("a build of the sources as they were"), /*bAddedClassesStay*/ true);
	CheckNodesSurvived(TEXT("a build of the sources as they were"), Edited);

	// What the build kept, the classes added and never saved, still has to make a program with what it put back.
	CheckAgainstBuildOfSave();
}

void FVerseCodeModelEditSequence::EndInBuildWithoutSave()
{
	const TMap<UE::Core::FVersePath, FHeldClass> Edited = SnapshotClasses(/*bOpen*/ false);
	Scope.SimulateEmptyBuild();
	Check(TEXT("A build that compiles nothing leaves the model Available."), Scope.GetCodeModel().GetState() == EVerseCodeModelState::Available);
	CheckBackToBaseline(TEXT("a build that compiled nothing"), /*bAddedClassesStay*/ true);
	CheckNodesSurvived(TEXT("a build that compiled nothing"), Edited);

	// As after any build without a save: what it kept still has to make a program with what it put back.
	CheckAgainstBuildOfSave();
}

void FVerseCodeModelEditSequence::EndInDiscardAndRedo(FScript Script)
{
	const TMap<UE::Core::FVersePath, FHeldClass> Edited = SnapshotClasses(/*bOpen*/ false);
	const FVerseCodeModelResult Discarded = Model().DiscardEdits();
	if (!Discarded.bOk)
	{
		Fail(FString::Printf(TEXT("The edits were not discarded: %s"), *Discarded.Reason.ToString()));
		return;
	}

	CheckBackToBaseline(TEXT("discarding the edits"), /*bAddedClassesStay*/ false);
	CheckNodesSurvived(TEXT("discarding the edits"), Edited);

	// A model the edits were discarded from takes them again as a new one does.
	Script(*this);
	if (bFailed)
	{
		return;
	}

	CurrentStep = TEXT("after the last edit, made again");
	CheckAgainstBuildOfSave();
	SaveAndBuild();
}

FString FVerseCodeModelEditSequence::Context() const
{
	return FString::Printf(TEXT("[%s, step %d: %s]"), LexToString(Run), StepNum, *CurrentStep);
}

void FVerseCodeModelEditSequence::Fail(const FString& Message)
{
	bFailed = true;

	const FString Failure = FString::Printf(TEXT("%s %s"), *Context(), *Message);
	if (KnownGapFailure == nullptr)
	{
		Test.AddError(Failure);
	}
	else if (KnownGapFailure->IsEmpty())
	{
		*KnownGapFailure = Failure;
	}
}

bool FVerseCodeModelEditSequence::Same(const FString& What, const FString& Expected, const FString& Actual)
{
	const FString Difference = FindDescriptionDifference(What, Expected, Actual);
	if (Difference.IsEmpty())
	{
		return true;
	}

	Fail(Difference);
	return false;
}

FString FVerseCodeModelEditSequence::DescribeModifiedMembers(const FVerseCodeModelClass& Class)
{
	TArray<FString> Modified;
	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields())
	{
		if (Field->IsModified())
		{
			Modified.Add(FString::Printf(TEXT("field %s"), *Field->GetName().ToString()));
		}
	}
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions())
	{
		if (Function->IsModified())
		{
			Modified.Add(FString::Printf(TEXT("function %s"), *Function->GetName().ToString()));
		}
	}
	for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class.GetBlockClauses())
	{
		if (BlockClause->IsModified())
		{
			Modified.Add(FString::Printf(TEXT("block clause %d"), BlockClause->GetIndex()));
		}
	}

	return Modified.IsEmpty() ? FString(TEXT("no member of it is: its declaration or its member lists are")) : FString::Join(Modified, TEXT(", "));
}

TArray<UE::Core::FVersePath> FVerseCodeModelEditSequence::GatherClassPaths(const FVerseCodeModel& CodeModel) const
{
	TArray<UE::Core::FVersePath> ClassPaths;
	CodeModel.Query().GatherClassVersePaths(RootVersePath, ClassPaths);
	ClassPaths.RemoveAll([&CodeModel](const UE::Core::FVersePath& ClassPath)
	{
		const TSharedPtr<FVerseCodeModelClass> Held = CodeModel.Held().FindClass(ClassPath).Pin();
		return Held.IsValid() && Held->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated;
	});
	ClassPaths.Sort(FVersePathLess());
	return ClassPaths;
}

void FVerseCodeModelEditSequence::NotePaths(const FVerseCodeModelClass& Class)
{
	NotedPaths.Add(Class.GetVersePath());
	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields())
	{
		NotedPaths.Add(Field->GetVersePath());
	}
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions())
	{
		NotedPaths.Add(Function->GetVersePath());
	}
}

TArray<UE::Core::FVersePath> FVerseCodeModelEditSequence::GetNotedPaths() const
{
	TArray<UE::Core::FVersePath> VersePaths = NotedPaths.Array();
	VersePaths.Sort(FVersePathLess());
	return VersePaths;
}

FString FVerseCodeModelEditSequence::DescribeQueries(const FVerseCodeModel& CodeModel, const TArray<UE::Core::FVersePath>& VersePaths, const TArray<UE::Core::FVersePath>& ClassPaths) const
{
	TArray<FString> Lines;
	for (const UE::Core::FVersePath& VersePath : VersePaths)
	{
		Lines.Add(FString::Printf(TEXT("%s kind=%s class=%d"), *VersePath.ToString(), *UEnum::GetValueAsString(CodeModel.Query().GetVersePathKind(VersePath)),
			CodeModel.Query().HasVersePath(VersePath) ? 1 : 0));
	}

	for (const UE::Core::FVersePath& ClassPath : ClassPaths)
	{
		TArray<UE::Core::FVersePath> Supertypes;
		CodeModel.Query().GatherSupertypes(ClassPath, Supertypes);
		Lines.Add(FString::Printf(TEXT("supertypes of %s: %s"), *ClassPath.ToString(), *JoinSortedVersePaths(MoveTemp(Supertypes))));

		TArray<UE::Core::FVersePath> Implementors;
		CodeModel.Query().GatherImplementors(ClassPath, Implementors);
		Lines.Add(FString::Printf(TEXT("implementors of %s: %s"), *ClassPath.ToString(), *JoinSortedVersePaths(MoveTemp(Implementors))));
	}

	return FString::Join(Lines, TEXT("\n"));
}

bool FVerseCodeModelEditSequence::RegenerateFiles(FVerseCodeModelEditSequenceTexts& OutTexts)
{
	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

	TMap<FString, TArray<UE::Core::FVersePath>> ClassPathsByFile;
	for (const UE::Core::FVersePath& ClassPath : GatherClassPaths(CodeModel))
	{
		if (!CodeModel.FindClass(ClassPath).IsValid())
		{
			Fail(FString::Printf(TEXT("'%s' is listed and cannot be opened."), *ClassPath.ToString()));
			return false;
		}

		ClassPathsByFile.FindOrAdd(CodeModel.Source().GetClassSourceFilePath(ClassPath)).Add(ClassPath);
	}
	ClassPathsByFile.KeySort(TLess<FString>());

	OutTexts.Main.Reset();
	OutTexts.Others = OtherFileTexts;
	bool bMainWritten = false;
	TArray<bool> OtherWritten;
	OtherWritten.Init(false, OtherFileTexts.Num());
	TArray<FString> OwnFileTexts;
	for (const TPair<FString, TArray<UE::Core::FVersePath>>& File : ClassPathsByFile)
	{
		// Regenerating any class writes every class of its file, so each has to write the same text.
		FString FileText;
		for (const UE::Core::FVersePath& ClassPath : File.Value)
		{
			FString ClassFileText;
			if (!CodeModel.Source().RegenerateClassSourceText(ClassPath, ClassFileText))
			{
				Fail(FString::Printf(TEXT("The file of '%s' is not regenerated."), *ClassPath.ToString()));
				return false;
			}

			if (&ClassPath != &File.Value[0] && ClassFileText != FileText)
			{
				Fail(FString::Printf(TEXT("'%s' and '%s' share a file and regenerate it differently.\nThe first:\n%s\nThe second:\n%s"),
					*File.Value[0].ToString(), *ClassPath.ToString(), *FileText, *ClassFileText));
				return false;
			}
			FileText = MoveTemp(ClassFileText);
		}

		const TOptional<int32> FileIndex = FindScopeFileIndex(File.Key);
		if (!FileIndex.IsSet())
		{
			OwnFileTexts.Add(MoveTemp(FileText));
		}
		else if (FileIndex.GetValue() == INDEX_NONE)
		{
			OutTexts.Main = MoveTemp(FileText);
			bMainWritten = true;
		}
		else
		{
			if (!OutTexts.Others.IsValidIndex(FileIndex.GetValue()))
			{
				OutTexts.Others.SetNum(FileIndex.GetValue() + 1);
				OtherWritten.SetNumZeroed(FileIndex.GetValue() + 1);
			}
			OutTexts.Others[FileIndex.GetValue()] = MoveTemp(FileText);
			OtherWritten[FileIndex.GetValue()] = true;
		}
	}

	if (!bMainWritten)
	{
		Fail(TEXT("No class is left in the snippet's file to regenerate it from: keep one there."));
		return false;
	}

	// The builds name their files by number, so a file a class was added to alone takes the place of one that declares
	// nothing, or of one more. The one more stays a file of the run: a later save that leaves it out has to empty it.
	for (FString& OwnFileText : OwnFileTexts)
	{
		const int32 FreeIndex = OtherWritten.Find(false);
		if (FreeIndex == INDEX_NONE)
		{
			OtherFileTexts.Add(FreeFileText);
			OutTexts.Others.Add(MoveTemp(OwnFileText));
			OtherWritten.Add(true);
			continue;
		}

		OutTexts.Others[FreeIndex] = MoveTemp(OwnFileText);
		OtherWritten[FreeIndex] = true;
	}

	return true;
}

void FVerseCodeModelEditSequence::CheckAgainstBuildOfSave()
{
	if (bFailed)
	{
		return;
	}

	FVerseCodeModelEditSequenceTexts Texts;
	if (!RegenerateFiles(Texts))
	{
		return;
	}

	const FVerseCodeModelTestScope BuildOfSave(Texts.Main, Texts.Others);
	if (!BuildOfSave.IsValid())
	{
		Fail(FString::Printf(TEXT("What a save would write does not compile:\n%s"), *Texts.ToString()));
		return;
	}

	const FVerseCodeModel& Held = Scope.GetCodeModel();
	const FVerseCodeModel& Built = BuildOfSave.GetCodeModel();
	const TArray<UE::Core::FVersePath> HeldClassPaths = GatherClassPaths(Held);

	Same(TEXT("The classes, as a build of the save lists them (expected) and as the model does (actual)"),
		JoinVersePathLines(GatherClassPaths(Built)), JoinVersePathLines(HeldClassPaths));

	for (const UE::Core::FVersePath& ClassPath : HeldClassPaths)
	{
		const TSharedPtr<FVerseCodeModelClass> HeldClass = Held.FindClass(ClassPath).Pin();
		const TSharedPtr<FVerseCodeModelClass> BuiltClass = Built.FindClass(ClassPath).Pin();
		if (!HeldClass.IsValid() || !BuiltClass.IsValid())
		{
			continue;
		}

		NotePaths(*HeldClass);
		NotePaths(*BuiltClass);
		Same(FString::Printf(TEXT("'%s', as a build of the save reads it (expected) and as the model holds it (actual)"), *ClassPath.ToString()),
			DescribeClass(*BuiltClass), DescribeClass(*HeldClass));
	}

	const TArray<UE::Core::FVersePath> QueryPaths = GetNotedPaths();
	Same(TEXT("The queries, as a build of the save answers them (expected) and as the model does (actual)"),
		DescribeQueries(Built, QueryPaths, HeldClassPaths), DescribeQueries(Held, QueryPaths, HeldClassPaths));

	if (bFailed)
	{
		if (KnownGapFailure == nullptr)
		{
			Test.AddInfo(FString::Printf(TEXT("%s What a save would write:\n%s"), *Context(), *Texts.ToString()));
		}
		return;
	}

	CheckProgramView();
}

void FVerseCodeModelEditSequence::CheckProgramView()
{
	if (!bProgramIsBaseline)
	{
		return;
	}

	// Edits that are only held change nothing of what the last build compiled.
	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	for (const UE::Core::FVersePath& VersePath : NotedPaths)
	{
		const bool bDeclared = CodeModel.Program().HasVersePath(VersePath);
		if (bDeclared != Baseline.ProgramPaths.Contains(VersePath))
		{
			Fail(FString::Printf(TEXT("The program %s '%s', which no build has seen change."), bDeclared ? TEXT("declares") : TEXT("no longer declares"), *VersePath.ToString()));
			return;
		}
	}
}

TMap<UE::Core::FVersePath, FVerseCodeModelEditSequence::FHeldClass> FVerseCodeModelEditSequence::SnapshotClasses(bool bOpen)
{
	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	TMap<UE::Core::FVersePath, FHeldClass> Snapshot;
	for (const UE::Core::FVersePath& ClassPath : GatherClassPaths(CodeModel))
	{
		const TSharedPtr<FVerseCodeModelClass> Found = bOpen ? CodeModel.FindClass(ClassPath).Pin() : CodeModel.Held().FindClass(ClassPath).Pin();
		if (!Found.IsValid())
		{
			if (bOpen)
			{
				Fail(FString::Printf(TEXT("'%s' is listed and cannot be opened."), *ClassPath.ToString()));
			}
			continue;
		}

		FHeldClass& Held = Snapshot.Add(ClassPath);
		Held.Class = Found;
		Held.SourceVersePath = Found->GetSourceVersePath();
		Held.Description = DescribeClass(*Found);
		Held.bModified = Found->IsModified();
	}

	return Snapshot;
}

void FVerseCodeModelEditSequence::CheckSameAsSnapshot(const TCHAR* After, const TMap<UE::Core::FVersePath, FHeldClass>& Before)
{
	if (bFailed)
	{
		return;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	for (const TPair<UE::Core::FVersePath, FHeldClass>& Class : Before)
	{
		const TSharedPtr<FVerseCodeModelClass> Now = CodeModel.Held().FindClass(Class.Key).Pin();
		if (Now != Class.Value.Class)
		{
			Fail(FString::Printf(TEXT("'%s' is not the node it was, after %s."), *Class.Key.ToString(), After));
			continue;
		}

		Same(FString::Printf(TEXT("'%s', as it was (expected) and after %s (actual)"), *Class.Key.ToString(), After),
			Class.Value.Description, DescribeClass(*Now));
		if (Now->IsModified() != Class.Value.bModified)
		{
			Fail(FString::Printf(TEXT("'%s' %s after %s."), *Class.Key.ToString(),
				Class.Value.bModified ? TEXT("was modified and no longer is") : TEXT("was not modified and now is"), After));
		}
	}
}

void FVerseCodeModelEditSequence::CheckNodesSurvived(const TCHAR* After, const TMap<UE::Core::FVersePath, FHeldClass>& Before)
{
	if (bFailed)
	{
		return;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	for (const TPair<UE::Core::FVersePath, FHeldClass>& Class : Before)
	{
		if (Class.Value.SourceVersePath.IsValid() && CodeModel.FindClass(Class.Value.SourceVersePath).Pin() != Class.Value.Class)
		{
			Fail(FString::Printf(TEXT("The class built as '%s' is not the node it was, after %s."), *Class.Value.SourceVersePath.ToString(), After));
			return;
		}
	}
}

void FVerseCodeModelEditSequence::CheckBackToStart()
{
	CheckBackToBaseline(TEXT("the edits were undone one by one"), /*bAddedClassesStay*/ false);
}

void FVerseCodeModelEditSequence::CheckBackToBaseline(const TCHAR* After, bool bAddedClassesStay)
{
	if (bFailed)
	{
		return;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TArray<UE::Core::FVersePath> ClassPaths = GatherClassPaths(CodeModel);
	for (const UE::Core::FVersePath& ClassPath : ClassPaths)
	{
		if (Baseline.ClassPaths.Contains(ClassPath))
		{
			continue;
		}

		const TSharedPtr<FVerseCodeModelClass> Extra = CodeModel.Held().FindClass(ClassPath).Pin();
		if (!bAddedClassesStay || !Extra.IsValid() || !Extra->IsDeclarationAdded())
		{
			Fail(FString::Printf(TEXT("The model still lists '%s' after %s."), *ClassPath.ToString(), After));
		}
	}

	for (const UE::Core::FVersePath& ClassPath : Baseline.ClassPaths)
	{
		const TSharedPtr<FVerseCodeModelClass> Now = CodeModel.FindClass(ClassPath).Pin();
		if (!ClassPaths.Contains(ClassPath) || !Now.IsValid())
		{
			Fail(FString::Printf(TEXT("The model no longer has '%s' after %s."), *ClassPath.ToString(), After));
			continue;
		}

		Same(FString::Printf(TEXT("'%s', as before any edit (expected) and after %s (actual)"), *ClassPath.ToString(), After),
			Baseline.Descriptions[ClassPath], DescribeClass(*Now));
		if (Now->IsModified())
		{
			Fail(FString::Printf(TEXT("'%s' is still modified after %s: %s."), *ClassPath.ToString(), After, *DescribeModifiedMembers(*Now)));
		}
	}

	if (!bFailed && ClassPaths.Num() == Baseline.ClassPaths.Num())
	{
		Same(FString::Printf(TEXT("The queries, as before any edit (expected) and after %s (actual)"), After),
			Baseline.Queries, DescribeQueries(CodeModel, Baseline.QueryPaths, Baseline.ClassPaths));

		for (const UE::Core::FVersePath& VersePath : NotedPaths)
		{
			if (!Baseline.QueryPaths.Contains(VersePath) && CodeModel.Query().GetVersePathKind(VersePath) != EVersePathKind::Unknown)
			{
				Fail(FString::Printf(TEXT("'%s', which an edit made, still names something after %s."), *VersePath.ToString(), After));
			}
		}

		FVerseCodeModelEditSequenceTexts Texts;
		if (RegenerateFiles(Texts))
		{
			Same(FString::Printf(TEXT("The files, as a save would have written them before any edit (expected) and after %s (actual)"), After),
				Baseline.Texts.ToString(), Texts.ToString());
		}
	}
}

void FVerseCodeModelEditSequence::SaveAndBuild()
{
	if (bFailed)
	{
		return;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	FVerseCodeModelEditSequenceTexts Texts;
	if (!RegenerateFiles(Texts))
	{
		return;
	}

	const TMap<UE::Core::FVersePath, FHeldClass> Edited = SnapshotClasses(/*bOpen*/ true);
	const TArray<UE::Core::FVersePath> ClassPaths = GatherClassPaths(CodeModel);
	const TArray<UE::Core::FVersePath> QueryPaths = GetNotedPaths();
	const FString QueriesBefore = DescribeQueries(CodeModel, QueryPaths, ClassPaths);
	if (bFailed)
	{
		return;
	}

	if (!Scope.RecompileWithTexts(Texts.Main, Texts.Others))
	{
		Fail(FString::Printf(TEXT("What the save wrote does not compile:\n%s"), *Texts.ToString()));
		return;
	}
	bProgramIsBaseline = false;

	const TCHAR* After = TEXT("the save and its build");
	Check(TEXT("A build that succeeds leaves the model Available."), CodeModel.GetState() == EVerseCodeModelState::Available);
	Same(FString::Printf(TEXT("The classes, as the model listed them (expected) and after %s (actual)"), After),
		JoinVersePathLines(ClassPaths), JoinVersePathLines(GatherClassPaths(CodeModel)));

	for (const TPair<UE::Core::FVersePath, FHeldClass>& Class : Edited)
	{
		const TSharedPtr<FVerseCodeModelClass> Now = CodeModel.FindClass(Class.Key).Pin();
		if (Now != Class.Value.Class)
		{
			Fail(FString::Printf(TEXT("'%s' is not the node it was, after %s."), *Class.Key.ToString(), After));
			continue;
		}

		Same(FString::Printf(TEXT("'%s', as the model held it (expected) and after %s (actual)"), *Class.Key.ToString(), After),
			Class.Value.Description, DescribeClass(*Now));
		if (Now->IsModified())
		{
			Fail(FString::Printf(TEXT("'%s' is still modified after %s: %s."), *Class.Key.ToString(), After, *DescribeModifiedMembers(*Now)));
		}
	}

	Same(FString::Printf(TEXT("The queries, as the model answered them (expected) and after %s (actual)"), After),
		QueriesBefore, DescribeQueries(CodeModel, QueryPaths, ClassPaths));

	if (bFailed && KnownGapFailure == nullptr)
	{
		Test.AddInfo(FString::Printf(TEXT("%s What the save wrote:\n%s"), *Context(), *Texts.ToString()));
	}
}

} // namespace UE::VerseCodeModel::Tests

#endif // WITH_AUTOMATION_TESTS
