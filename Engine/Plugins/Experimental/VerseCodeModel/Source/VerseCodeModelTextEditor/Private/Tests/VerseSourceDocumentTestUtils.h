// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/TaskGraphInterfaces.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/IDelegateInstance.h"
#include "Documents/VerseSourceDocument.h"
#include "Documents/VerseSourceDocumentCompileScheduler.h"
#include "Documents/VerseSourceWorkspace.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModelTextEditor::Tests
{

/** Text without its spaces, tabs and line breaks: the printer chooses those. */
inline FString StripWhitespace(const FString& Text)
{
	return Text.Replace(TEXT(" "), TEXT("")).Replace(TEXT("\t"), TEXT("")).Replace(TEXT("\r"), TEXT("")).Replace(TEXT("\n"), TEXT(""));
}

/** Sets vce.CodeModel.EnableCompileAsYouType for a test's length, and puts back what it was. */
struct FScopedCompileAsYouType
{
	explicit FScopedCompileAsYouType(bool bEnabled)
		: Variable(IConsoleManager::Get().FindConsoleVariable(TEXT("vce.CodeModel.EnableCompileAsYouType")))
		, bWasEnabled(Variable != nullptr && Variable->GetBool())
	{
		if (Variable != nullptr)
		{
			Variable->Set(bEnabled, ECVF_SetByCode);
		}
	}

	~FScopedCompileAsYouType()
	{
		if (Variable != nullptr)
		{
			Variable->Set(bWasEnabled, ECVF_SetByCode);
		}
	}

	UE_NONCOPYABLE(FScopedCompileAsYouType);

	IConsoleVariable* Variable;

	bool bWasEnabled;
};

/**
 * A workspace with a test scope's model as its host, and a document of the scope's snippet: driven as
 * UVerseSourceDocumentSubsystem drives the editor's workspace, on a clock of the test's.
 */
struct FDocumentFixture
{
	FDocumentFixture(const UE::VerseCodeModel::Tests::FVerseCodeModelTestScope& Scope, const TCHAR* ClassName, const FString& SavedText)
		: CodeModel(Scope.GetMutableCodeModel())
		, FilePath(CodeModel.Source().GetClassSourceFilePath(UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(ClassName)))
		, Workspace(MakeShared<FVerseSourceWorkspace>(FVerseSourceWorkspace::FGetHostCodeModel::CreateLambda(
			[this]()
			{
				return &CodeModel;
			})))
		, Document(Workspace->OpenDocument(FilePath, SavedText))
	{
		ProgramChangedHandle = CodeModel.Event().OnProgramChanged().AddLambda(
			[this]()
			{
				Workspace->HandleHostProgramChanged(NowSeconds);
			});
		ModelChangedHandle = CodeModel.Event().OnModelChanged().AddLambda(
			[this]()
			{
				Workspace->HandleHostModelChanged();
			});
		ModelEditedHandle = CodeModel.Event().OnModelEdited().AddLambda(
			[this](const UE::Core::FVersePath& VersePath)
			{
				Workspace->RequestFoldHostModelEdits(VersePath);
			});
		CodeModel.Source().OnSaveAdoptedClass().BindLambda(
			[this](const FString& SavedFilePath, const UE::Core::FVersePath& VersePath)
			{
				return Workspace->SaveHostModelClass(SavedFilePath, VersePath);
			});
	}

	~FDocumentFixture()
	{
		CodeModel.Event().OnProgramChanged().Remove(ProgramChangedHandle);
		CodeModel.Event().OnModelChanged().Remove(ModelChangedHandle);
		CodeModel.Event().OnModelEdited().Remove(ModelEditedHandle);
		CodeModel.Source().OnSaveAdoptedClass().Unbind();
	}

	UE_NONCOPYABLE(FDocumentFixture);

	/** Types Text into the fixture's document, as a view does. */
	void Type(const FString& Text)
	{
		Document->SetText(Text, NowSeconds);
	}

	/** One frame. */
	void Tick()
	{
		Workspace->Tick(NowSeconds);
	}

	/** Lets a pause in typing pass and runs the compile it makes due, to its end. */
	void Pause()
	{
		NowSeconds += FVerseSourceDocumentCompileScheduler::DefaultDebounceSeconds;
		Workspace->Tick(NowSeconds);
		Workspace->Tick(NowSeconds);
		WaitForCompile();
	}

	/** Lets a pause in typing pass and starts the compile it makes due, which is left running. */
	void PauseAndStartCompile()
	{
		NowSeconds += FVerseSourceDocumentCompileScheduler::DefaultDebounceSeconds;
		Workspace->Tick(NowSeconds);
		Workspace->Tick(NowSeconds);
	}

	/**
	 * A compile started by a Tick ends on a later one in the editor: its build runs on a thread of its own, and its result
	 * comes back as a game thread task, which a test has to run itself as it is holding the game thread.
	 */
	bool WaitForCompile(double TimeoutSeconds = 120.0)
	{
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (Workspace->IsCompileRunning())
		{
			if (FPlatformTime::Seconds() > Deadline)
			{
				return false;
			}

			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			FPlatformProcess::Sleep(0.001f);
		}
		return true;
	}

	FVerseCodeModel& CodeModel;

	FString FilePath;

	TSharedRef<FVerseSourceWorkspace> Workspace;

	TSharedRef<FVerseSourceDocument> Document;

	double NowSeconds = 0.0;

	FDelegateHandle ProgramChangedHandle;

	FDelegateHandle ModelChangedHandle;

	FDelegateHandle ModelEditedHandle;
};

} // namespace UE::VerseCodeModelTextEditor::Tests
