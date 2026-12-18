// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelEditorCompiler.h"

#include "Compiler/VerseCodeModelCompiledProgram.h"
#include "Compiler/VerseCodeModelProjectSourceState.h"
#include "CoreGlobals.h"
#include "HAL/FileManager.h"
#include "ISolarisIde.h"
#include "Misc/AssertionMacros.h"
#include "Modules/ModuleManager.h"
#include "SolarisLoadCompilerModule.h"
#include "SolBuildResults.h"
#include "ULangUEUtils.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Toolchain/ProgramBuildManager.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"

namespace UE::VerseCodeModel
{

namespace Private
{
	/**
	 * The program of the editor's Verse build, read through Solaris's build manager at each call as Solaris rebuilds
	 * into it. Solaris hands its program out only this way, which is why this file, alone in the plugin, includes
	 * ProgramBuildManager.h.
	 */
	class FEditorProgramBuild final : public FProgramBuild
	{
	public:
		explicit FEditorProgramBuild(uLang::TSRef<uLang::CProgramBuildManager> InBuildManager)
			: BuildManager(MoveTemp(InBuildManager))
		{
		}

		virtual ~FEditorProgramBuild() override
		{
			// Solaris holds its build manager too, and it is left as it is; only a last owner frees what the build made.
			if (BuildManager->GetRefCount() == 1)
			{
				BuildManager->ReleaseCompilationArtifacts();
			}
		}

		//~ Begin FProgramBuild interface
		virtual const uLang::CSemanticProgram& GetSemanticProgram() const override
		{
			return *BuildManager->GetProgramContext()._Program;
		}

		virtual const uLang::TSRef<uLang::CSourceProject>& GetSourceProject() const override
		{
			return BuildManager->GetSourceProject();
		}

		virtual bool OwnsSourceProject() const override
		{
			return false;
		}
		//~ End FProgramBuild interface

	private:
		uLang::TSRef<uLang::CProgramBuildManager> BuildManager;
	};
}

FEditorCompiler::FEditorCompiler()
{
	ISolarisLoadCompilerModule& CompilerModule = ISolarisLoadCompilerModule::Get();
	BuildStartedHandle = CompilerModule.OnBuildStarted().AddRaw(this, &FEditorCompiler::HandleBuildStarted);
	BuildCompleteHandle = CompilerModule.OnBuildComplete().AddRaw(this, &FEditorCompiler::HandleBuildComplete);
}

FEditorCompiler::~FEditorCompiler()
{
	// AddRaw does not survive this object, so the handles have to come off by hand. The module may
	// already be gone during editor shutdown, hence GetModulePtr rather than Get.
	if (ISolarisLoadCompilerModule* CompilerModule = FModuleManager::GetModulePtr<ISolarisLoadCompilerModule>("SolarisLoadCompiler"))
	{
		CompilerModule->OnBuildStarted().Remove(BuildStartedHandle);
		CompilerModule->OnBuildComplete().Remove(BuildCompleteHandle);
	}
}

TSharedPtr<IVerseCodeModelProgram> FEditorCompiler::Compile()
{
	UE_LOGF(LogVerseCodeModel, Log, "The editor's Verse compiler builds on its own; nothing was compiled.");
	return nullptr;
}

TWeakPtr<IVerseCodeModelProgram> FEditorCompiler::GetProgram() const
{
	return Program;
}

bool FEditorCompiler::SaveSourceText(const FString& Path, const FString& Text)
{
	if (IFileManager::Get().IsReadOnly(*Path))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is read-only. Check it out before saving.", *Path);
		return false;
	}

	if (!ISolarisLoadCompilerModule::IsLoaded())
	{
		UE_LOGF(LogVerseCodeModel, Log, "The Verse compiler is not loaded.");
		return false;
	}

	const TSharedPtr<ISolarisIde> EditorIde = ISolarisLoadCompilerModule::Get().GetEditorIde();
	if (!EditorIde.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "No Verse IDE available. Compile Verse code once and try again.");
		return false;
	}

	const TSharedRef<ISolIdeDataSource> DataSource = EditorIde->AddDataSource(FULangConversionUtils::FStringToULangStr(Path));
	DataSource->ResetFromSourceTextNoBroadcasts(FULangConversionUtils::FStringToULangStr(Text));

	if (!DataSource->SaveToDisk())
	{
		UE_LOGF(LogVerseCodeModel, Log, "Could not write '%ls'.", *Path);
		return false;
	}

	return true;
}

bool FEditorCompiler::DeleteSourceFile(const FString& Path)
{
	// Emptied through the IDE first, so that a build reading the IDE's copy rather than the disk finds nothing either; the
	// empty file left behind compiles, should the delete fail.
	if (!SaveSourceText(Path, FString()))
	{
		return false;
	}

	if (!IFileManager::Get().Delete(*Path))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' was emptied but could not be deleted.", *Path);
		return false;
	}

	return true;
}
FVerseCodeModelBuildInputs FEditorCompiler::DescribeInputs() const
{
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::ReuseEditorDigests;
	Inputs.ProjectSource = ProjectSource;

	// The Verse path and scope the editor compiles its project under, which decide what its code may see and do: a
	// variant compiled under the defaults instead would report errors the editor's build does not.
	const TSharedPtr<ISolarisIde> Ide = ISolarisLoadCompilerModule::IsLoaded() ? ISolarisLoadCompilerModule::Get().GetEditorIde() : nullptr;
	if (Ide.IsValid())
	{
		const FSolIdeConfig& Config = Ide->GetConfig();
		Inputs.VersePath = Private::ToFString(uLang::CUTF8String(Config.VersePath));
		Inputs.VerseScope = static_cast<EVerseScope::Type>(Config.VerseScope);
	}
	return Inputs;
}

void FEditorCompiler::HandleBuildStarted(const TSharedRef<FSolBuildResults>& BuildResults)
{
	// Readers cache pointers into the program unsynchronised. Solaris broadcasts this from FSolBuildResultsFactory and
	// rebuilds can be requested asynchronously, so assert the assumption rather than let an off-thread build corrupt
	// them silently.
	check(IsInGameThread());

	// In this order, so that a listener of the first reads the program Solaris is about to rebuild while it is whole,
	// and the readers bound to the second let go of it only then.
	ProgramReleasingEvent.Broadcast();
	CompileStartedEvent.Broadcast();

	// Released here rather than on completion: a rebuild frees the old trees at its start.
	bBuildInFlight = true;
	Program.Reset();
	ProjectSource.Reset();
}

void FEditorCompiler::HandleBuildComplete(const TSharedRef<FSolBuildResults>& BuildResults)
{
	check(IsInGameThread());

	// Both, because bSuccess is documented as not always reflecting the errors in the diagnostics.
	const bool bHasFailures = BuildResults->HasBuildFailures();
	const bool bSucceeded = BuildResults->bSuccess && !bHasFailures;
	UE_CLOGF(!bSucceeded, LogVerseCodeModel, Warning,
		"Verse build %d failed (bSuccess: %ls, failure diagnostics: %ls, %d diagnostics); the code model is read-only until a build compiles successfully.",
		BuildResults->BuildId, BuildResults->bSuccess ? TEXT("true") : TEXT("false"), bHasFailures ? TEXT("yes") : TEXT("no"),
		BuildResults->BuildDiagnostics.Num());

	// Solaris counts packages only for a build that succeeded, so a failed build reports none.
	const bool bCompiledAnything = !bSucceeded || BuildResults->NumPackagesCompiled > 0;
	if (bCompiledAnything)
	{
		bProgramSucceeded = bSucceeded;
	}

	bBuildInFlight = false;
	Program.Reset();
	ProjectSource.Reset();
	const TSharedPtr<ISolarisIde> Ide = ISolarisLoadCompilerModule::Get().GetEditorIde();
	const uLang::TSPtr<uLang::CProgramBuildManager> BuildManager = Ide.IsValid() ? Ide->GetBuildManager() : nullptr;
	// Trap: a commandlet's build releases its artifacts before it reports itself complete
	// (FSolarisLoadCompilerModule::ReleaseVerseBuildMemory), which leaves a program that was never initialized: no
	// definition resolves in it, and the compiler asserts when asked to convert effects against it. It is told by its
	// missing symbol table, which CSemanticProgram::Initialize gives every other program, and is held as no program.
	if (BuildManager.IsValid() && BuildManager->GetProgramContext()._Program->GetSymbols().IsValid())
	{
		Program = MakeShared<FCompiledProgram>(MakeUnique<Private::FEditorProgramBuild>(BuildManager.AsRef()), bProgramSucceeded, ToDiagnostics(BuildResults->BuildDiagnostics));

		// Taken from the build only when its project is known to be the one the .vproject was written from: the build
		// was not completed from a snapshot, and left on the build manager the project it ran over. A failed build
		// qualifies, as Solaris writes the file after every build, failed or not, and what is taken is only where each
		// package has its source. Otherwise each local compile assembles its project on the game thread.
		const TSharedPtr<ISolIdeSourceProject>& EditorProject = ISolarisLoadCompilerModule::Get().GetSourceProject();
		const bool bIsProgramProject = EditorProject.IsValid() && &*EditorProject->GetProject() == &*BuildManager->GetSourceProject();
		const bool bTakeEditorProject = !BuildResults->bIsBuildFromSnapshot && bIsProgramProject;
		ProjectSource = bTakeEditorProject ? FProjectSourceAccess::MakeFromEditorBuild(*EditorProject) : FProjectSourceAccess::Make();
		UE_CLOGF(!bTakeEditorProject, LogVerseCodeModel, Log,
			"The project source of the local Verse compiles is not taken from Verse build %d (succeeded: %ls, from snapshot: %ls, its project is the program's: %ls); each local compile assembles its project on the game thread.",
			BuildResults->BuildId, bSucceeded ? TEXT("yes") : TEXT("no"), BuildResults->bIsBuildFromSnapshot ? TEXT("yes") : TEXT("no"), bIsProgramProject ? TEXT("yes") : TEXT("no"));
	}

	CompileFinishedEvent.Broadcast(bSucceeded, bCompiledAnything);
}

} // namespace UE::VerseCodeModel
