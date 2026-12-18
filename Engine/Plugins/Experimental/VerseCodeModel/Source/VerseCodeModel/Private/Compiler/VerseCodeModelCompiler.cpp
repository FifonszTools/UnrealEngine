// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelCompiler.h"

#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Compiler/VerseCodeModelEditorCompiler.h"
#include "Compiler/VerseCodeModelLocalCompiler.h"
#include "CoreGlobals.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SolBuildDiagnostic.h"
#include "Tasks/Pipe.h"
#include "Tasks/Task.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"

#include <atomic>

TSharedRef<FVerseCodeModelCompiler> FVerseCodeModelCompiler::MakeEditor()
{
	check(IsInGameThread());

	// Weak, so that the instance goes with its last holder rather than with this module's statics, after Solaris.
	static TWeakPtr<UE::VerseCodeModel::FEditorCompiler> Shared;
	if (const TSharedPtr<UE::VerseCodeModel::FEditorCompiler> Existing = Shared.Pin())
	{
		return Existing.ToSharedRef();
	}

	const TSharedRef<UE::VerseCodeModel::FEditorCompiler> Created = MakeShared<UE::VerseCodeModel::FEditorCompiler>();
	Shared = Created;
	return Created;
}

TSharedRef<FVerseCodeModelCompiler> FVerseCodeModelCompiler::MakeLocal(FVerseCodeModelBuildInputs Inputs)
{
	return MakeShared<UE::VerseCodeModel::FLocalCompiler>(MoveTemp(Inputs));
}

void FVerseCodeModelCompiler::CompileAsync(FCompileCompleted OnCompleted)
{
	OnCompleted(Compile());
}

void FVerseCodeModelCompiler::WaitForCompile()
{
}

namespace UE::VerseCodeModel
{
namespace Private
{
	/** The programs being freed off the game thread, one at a time. */
	static UE::Tasks::FPipe& GetProgramDisposalPipe()
	{
		static UE::Tasks::FPipe Pipe(TEXT("VerseCodeModelProgramDisposal"));
		return Pipe;
	}

	static std::atomic<bool> bProgramDisposalFinished{ false };
}

FCompiledProgram::~FCompiledProgram()
{
	if (bCanFreeOffGameThread && !Private::bProgramDisposalFinished.load())
	{
		// Moved, whole: the build is a unit that only one thread touches at a time, and this one lets go of it here.
		Private::GetProgramDisposalPipe().Launch(TEXT("VerseCodeModelProgramDisposal"),
			[DisposedBuild = MoveTemp(Build)]() mutable
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR("FCompiledProgram::DisposeOffGameThread");
				// Here rather than as the task goes, so that the build is freed inside the scope traced above.
				DisposedBuild.Reset();
			},
			UE::Tasks::ETaskPriority::BackgroundNormal);
		return;
	}

	// Where it is destroyed: the editor's program, a program over a project Solaris assembled for it, and one whose
	// build made something bound to the game thread.
	Build.Reset();
}

void FinishProgramDisposals()
{
	Private::bProgramDisposalFinished.store(true);
	WaitForProgramDisposals();
}

void WaitForProgramDisposals()
{
	Private::GetProgramDisposalPipe().WaitUntilEmpty();
}

TArray<FVerseCodeModelDiagnostic> ToDiagnostics(TConstArrayView<FSolDiagnostic> SolDiagnostics)
{
	TArray<FVerseCodeModelDiagnostic> Diagnostics;
	Diagnostics.Reserve(SolDiagnostics.Num());
	for (const FSolDiagnostic& SolDiagnostic : SolDiagnostics)
	{
		FVerseCodeModelDiagnostic& Diagnostic = Diagnostics.AddDefaulted_GetRef();
		Diagnostic.Path = SolDiagnostic.Location.FilePath;
		Diagnostic.Line = SolDiagnostic.Location.RowSpan.X;
		Diagnostic.Column = SolDiagnostic.Location.ColSpan.X;
		// Solaris adds one to each end of uLang's zero-based range; a locus it did not set stays at zero, hence the clamp.
		Diagnostic.Range.StartLine = FMath::Max(SolDiagnostic.Location.RowSpan.X - 1, 0);
		Diagnostic.Range.StartColumn = FMath::Max(SolDiagnostic.Location.ColSpan.X - 1, 0);
		Diagnostic.Range.EndLine = FMath::Max(SolDiagnostic.Location.RowSpan.Y - 1, Diagnostic.Range.StartLine);
		Diagnostic.Range.EndColumn = FMath::Max(SolDiagnostic.Location.ColSpan.Y - 1, 0);
		Diagnostic.Message = SolDiagnostic.Info.Message;
		Diagnostic.bIsError = SolDiagnostic.IsBuildFailure();
	}
	return Diagnostics;
}

} // namespace UE::VerseCodeModel
