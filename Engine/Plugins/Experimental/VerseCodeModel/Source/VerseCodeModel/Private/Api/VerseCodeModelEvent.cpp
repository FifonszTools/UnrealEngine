// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Api/VerseCodeModelEvent.h"

#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelProgramReader.h"
#include "VerseCodeModel.h"

FSimpleMulticastDelegate& FVerseCodeModelEvent::OnModelChanged()
{
	return CodeModel.ModelChangedEvent;
}

FSimpleMulticastDelegate& FVerseCodeModelEvent::OnProgramChanged()
{
	return CodeModel.ProgramChangedEvent;
}

FSimpleMulticastDelegate& FVerseCodeModelEvent::OnBuildStarting()
{
	// The compiler's own event, raised before the OnCompileStarted its readers follow.
	return CodeModel.Reader->GetCompiler().OnProgramReleasing();
}

TMulticastDelegate<void(const UE::Core::FVersePath&)>& FVerseCodeModelEvent::OnClassSaved()
{
	return CodeModel.ClassSavedEvent;
}

TMulticastDelegate<void(const UE::Core::FVersePath&)>& FVerseCodeModelEvent::OnModuleSaved()
{
	return CodeModel.ModuleSavedEvent;
}

TMulticastDelegate<void(const UE::Core::FVersePath&)>& FVerseCodeModelEvent::OnModelEdited()
{
	return CodeModel.ModelEditedEvent;
}

TMulticastDelegate<void(const UE::Core::FVersePath&)>& FVerseCodeModelEvent::OnClassAboutToChange()
{
	return CodeModel.ClassAboutToChangeEvent;
}

TMulticastDelegate<void(const UE::Core::FVersePath&, const UE::Core::FVersePath&)>& FVerseCodeModelEvent::OnClassRenamed()
{
	return CodeModel.ClassRenamedEvent;
}

void FVerseCodeModelEvent::NotifyModelEdited(const UE::Core::FVersePath& VersePath)
{
	if (CodeModel.ModelEditedHoldDepth > 0)
	{
		CodeModel.HeldModelEdited.AddUnique(VersePath);
		return;
	}

	CodeModel.ModelEditedEvent.Broadcast(VersePath);
}

void FVerseCodeModelEvent::HoldModelEdited()
{
	++CodeModel.ModelEditedHoldDepth;
}

TArray<UE::Core::FVersePath> FVerseCodeModelEvent::ReleaseModelEdited()
{
	check(CodeModel.ModelEditedHoldDepth > 0);
	if (--CodeModel.ModelEditedHoldDepth > 0)
	{
		return TArray<UE::Core::FVersePath>();
	}

	return MoveTemp(CodeModel.HeldModelEdited);
}
