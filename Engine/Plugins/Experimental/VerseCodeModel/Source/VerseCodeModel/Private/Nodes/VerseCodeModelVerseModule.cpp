// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelVerseModule.h"

#include "Compiler/VerseCodeModelProgramReader.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Templates/UnrealTemplate.h"
#include "Types/VerseCodeModelPath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelMember.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRenames.h"

FVerseCodeModelVerseModule::FVerseCodeModelVerseModule(FPrivateToken, FVerseCodeModel& InCodeModel, UE::Core::FVersePath InVersePath, bool bInEditable)
	: FVerseCodeModelScope(InCodeModel, MoveTemp(InVersePath))
	, bEditable(bInEditable)
{
}

TArray<UE::Core::FVersePath> FVerseCodeModelVerseModule::GetSubmoduleVersePaths() const
{
	TArray<UE::Core::FVersePath> Submodules;
	TArray<UE::Core::FVersePath> Classes;
	bool bIsEditable = false;
	CodeModel.Reader->DescribeModule(VersePath, Submodules, Classes, bIsEditable);

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>& Module : CodeModel.ModuleInstances)
	{
		if (GetVersePathParent(Module.Key) != VersePath)
		{
			continue;
		}

		if (Module.Value->IsDeclarationRemoved())
		{
			Submodules.Remove(Module.Key);
		}
		else if (Module.Value->IsDeclarationAdded())
		{
			Submodules.AddUnique(Module.Key);
		}
	}

	return Submodules;
}

TArray<UE::Core::FVersePath> FVerseCodeModelVerseModule::GetClassVersePaths() const
{
	TArray<UE::Core::FVersePath> Submodules;
	TArray<UE::Core::FVersePath> Classes;
	bool bIsEditable = false;
	CodeModel.Reader->DescribeModule(VersePath, Submodules, Classes, bIsEditable);
	CodeModel.Renames->FromProgramVersePaths(Classes);

	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Class : CodeModel.ClassInstances)
	{
		if (GetVersePathParent(Class.Key) != VersePath)
		{
			continue;
		}

		if (Class.Value->IsDeclarationRemoved())
		{
			Classes.Remove(Class.Key);
		}
		else
		{
			// A class the model added, or one renamed into this name: either way the model has it here.
			Classes.AddUnique(Class.Key);
		}
	}

	return Classes;
}

TWeakPtr<FVerseCodeModelVerseModule> FVerseCodeModelVerseModule::GetSubmodule(const UE::Core::FVersePath& InVersePath) const
{
	return GetSubmoduleVersePaths().Contains(InVersePath) ? CodeModel.FindModule(InVersePath) : nullptr;
}

TWeakPtr<FVerseCodeModelClass> FVerseCodeModelVerseModule::GetClass(const UE::Core::FVersePath& InVersePath) const
{
	return GetClassVersePaths().Contains(InVersePath) ? CodeModel.FindClass(InVersePath) : nullptr;
}

TArray<TSharedRef<FVerseCodeModelClass>> FVerseCodeModelVerseModule::GetClassesDerivedFrom(const UE::Core::FVersePath& SupertypeVersePath) const
{
	TArray<TSharedRef<FVerseCodeModelClass>> Derived;
	for (const UE::Core::FVersePath& ClassVersePath : GetClassVersePaths())
	{
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassVersePath).Pin();
		if (Class.IsValid() && (ClassVersePath == SupertypeVersePath || Class->IsSubtypeOf(SupertypeVersePath)))
		{
			Derived.Add(Class.ToSharedRef());
		}
	}

	return Derived;
}

void FVerseCodeModelVerseModule::GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const
{
	// Pinned and dropped at once: the cache keeps each instance alive, so the raw pointer stays good until the next
	// model change, as a class's own children do.
	for (const UE::Core::FVersePath& SubmoduleVersePath : GetSubmoduleVersePaths())
	{
		if (const TSharedPtr<FVerseCodeModelVerseModule> Submodule = CodeModel.FindModule(SubmoduleVersePath).Pin())
		{
			OutChildren.Add(Submodule.Get());
		}
	}

	for (const UE::Core::FVersePath& ClassVersePath : GetClassVersePaths())
	{
		if (const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassVersePath).Pin())
		{
			OutChildren.Add(Class.Get());
		}
	}

	FVerseCodeModelScope::GetChildNodes(OutChildren);
}

EVerseCodeModelWriteIntent FVerseCodeModelVerseModule::GetWriteIntent() const
{
	return WriteIntent;
}

bool FVerseCodeModelVerseModule::IsDeclarationAdded() const
{
	return WriteIntent == EVerseCodeModelWriteIntent::Insert;
}

bool FVerseCodeModelVerseModule::IsDeclarationRemoved() const
{
	return WriteIntent == EVerseCodeModelWriteIntent::Remove;
}

bool FVerseCodeModelVerseModule::IsModified() const
{
	return WriteIntent != EVerseCodeModelWriteIntent::Keep || AreMembersModified();
}

FVerseCodeModelResult FVerseCodeModelVerseModule::CanDeclareNewMember() const
{
	if (CodeModel.Reader->IsModuleFromDigest(VersePath))
	{
		return FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelVerseModule", "NotEditable", "'{0}' has no source in this project to declare a member in."), VersePath.AsText()));
	}

	if (CodeModel.GetModuleNewMemberFilePath(*this).IsEmpty())
	{
		return FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelVerseModule", "NoOwnFile", "'{0}' has no file of its own to declare a member in."), VersePath.AsText()));
	}

	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelVerseModule::CheckHeldForImport() const
{
	const TSharedRef<FVerseCodeModelVerseModule>* Held = CodeModel.ModuleInstances.Find(VersePath);
	if (Held == nullptr || &Held->Get() != this || IsDeclarationRemoved())
	{
		return FVerseCodeModelResult::Refused(FText::Format(NSLOCTEXT("VerseCodeModelVerseModule", "NotHeldForImport", "'{0}' is not a module the code model holds, so no text is imported into it."), VersePath.AsText()));
	}

	return FVerseCodeModelResult::Ok();
}
