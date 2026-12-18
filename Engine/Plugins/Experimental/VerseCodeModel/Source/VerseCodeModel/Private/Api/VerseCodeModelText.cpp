// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Api/VerseCodeModelText.h"

#include "Compiler/VerseCodeModelProgramReader.h"
#include "Misc/AssertionMacros.h"
#include "Nodes/VerseCodeModelClass.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRefusal.h"
#include "VerseCodeModelRenames.h"
#include "Write/VerseCodeModelWrite.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelText"

bool FVerseCodeModelText::BuildClassDeclarationText(const UE::Core::FVersePath& VersePath, FString& OutText) const
{
	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.ClassInstances.Find(VersePath);
	if (Instance == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "No open class at '%ls'.", *VersePath);
		return false;
	}

	return UE::VerseCodeModel::FWriter::BuildDeclarationText(*CodeModel.Reader, Instance->Get(), OutText);
}

FString FVerseCodeModelText::ExportClassText(const UE::Core::FVersePath& VersePath) const
{
	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.ClassInstances.Find(VersePath);
	if (Instance == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "No open class at '%ls'.", *VersePath);
		return FString();
	}

	return CodeModel.Reader->ExportClassText(Instance->Get());
}

FVerseCodeModelResult FVerseCodeModelText::ImportClassText(const FString& Text, const UE::Core::FVersePath& VersePath)
{
	check(IsInGameThread());

	if (const FVerseCodeModelResult CanAdd = CodeModel.CanAddClassAt(VersePath); !CanAdd)
	{
		return CanAdd;
	}

	// Made but not yet registered: the import is tried on it first, and an instance that refuses it is dropped here.
	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.Reader->MakeAddedClass(CodeModel, VersePath);
	if (!Added.IsValid())
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ImportedClassNotMade", "'{0}' could not be added: LogVerseCodeModel has the reason."), VersePath.AsText()));
	}

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	if (!CodeModel.Reader->ImportClassText(Text, *Added, Reasons))
	{
		return FVerseCodeModelResult::Refused(Reasons.GetReason(FText::Format(LOCTEXT("ClassTextNotImported", "The text could not be imported as '{0}'."), VersePath.AsText())));
	}

	CodeModel.ClassInstances.Add(VersePath, Added.ToSharedRef());
	return FVerseCodeModelResult::Ok();
}

FString FVerseCodeModelText::GetClassNameFromText(const FString& Text) const
{
	return CodeModel.Reader->GetClassNameFromText(Text);
}

TOptional<FVerseCodeModelType> FVerseCodeModelText::ParseType(const FString& Text, const UE::Core::FVersePath& ContextVersePath) const
{
	const TSharedPtr<FVerseCodeModelScope> Class = CodeModel.FindScope(ContextVersePath).Pin();
	if (!Class.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "No class or module at '%ls' to read the type '%ls' from.", *ContextVersePath, *Text);
		return TOptional<FVerseCodeModelType>();
	}

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	TOptional<FVerseCodeModelType> Type = CodeModel.Reader->ParseType(Text, *Class, Reasons);
	Reasons.Log();
	return Type;
}

TSharedPtr<FVerseCodeModelValue> FVerseCodeModelText::ParseValue(const FString& Text, const FVerseCodeModelType& Type, const UE::Core::FVersePath& ContextVersePath) const
{
	const TSharedPtr<FVerseCodeModelScope> Class = CodeModel.FindScope(ContextVersePath).Pin();
	if (!Class.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "No class or module at '%ls' to read the value '%ls' from.", *ContextVersePath, *Text);
		return nullptr;
	}

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	TSharedPtr<FVerseCodeModelValue> Value = CodeModel.Reader->ParseValue(Text, Type, *Class, Reasons);
	Reasons.Log();
	return Value;
}

TOptional<FString> FVerseCodeModelText::SpellUnbuiltReference(const UE::Core::FVersePath& TargetVersePath, const FVerseCodeModelScope& Context) const
{
	const UE::Core::FVersePath OwnerVersePath = GetVersePathParent(TargetVersePath);
	const FString Name = GetVersePathLeaf(TargetVersePath);

	const EVersePathKind OwnerKind = CodeModel.Query().GetVersePathKind(OwnerVersePath);
	if (OwnerKind == EVersePathKind::Class || OwnerKind == EVersePathKind::Interface || OwnerKind == EVersePathKind::Struct)
	{
		const FVerseCodeModelClass* ContextClass = CastNode<FVerseCodeModelClass>(&Context);
		if (ContextClass != nullptr && (ContextClass->GetVersePath() == OwnerVersePath || ContextClass->IsSubtypeOf(OwnerVersePath)))
		{
			return Name;
		}

		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is a member of '%ls', which '%ls' reaches only through an instance: give the identifier a context.",
			*TargetVersePath, *OwnerVersePath, *Context.GetVersePath());
		return TOptional<FString>();
	}

	for (UE::Core::FVersePath Enclosing = Context.GetVersePath(); Enclosing.IsValid(); Enclosing = GetVersePathParent(Enclosing))
	{
		if (Enclosing == OwnerVersePath)
		{
			return Name;
		}
	}

	// Choice: always read through the owner from outside it. A `using` for the owner would reach the bare name, but no
	// build has said whether that name is unique there.
	const TOptional<FString> OwnerSpelling = SpellReference(OwnerVersePath, Context.GetVersePath());
	if (!OwnerSpelling.IsSet())
	{
		return TOptional<FString>();
	}
	return *OwnerSpelling + TEXT(".") + Name;
}

TOptional<FString> FVerseCodeModelText::SpellReference(const UE::Core::FVersePath& TargetVersePath, const UE::Core::FVersePath& ContextVersePath) const
{
	const TSharedPtr<FVerseCodeModelScope> Class = CodeModel.FindScope(ContextVersePath).Pin();
	if (!Class.IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "No class or module at '%ls' to spell '%ls' from.", *ContextVersePath, *TargetVersePath);
		return TOptional<FString>();
	}

	// Spelled where the program declares it, then given the name it has now.
	const UE::Core::FVersePath ProgramVersePath = CodeModel.Renames->ToProgramVersePath(TargetVersePath);
	if (CodeModel.Reader->GetVersePathKind(ProgramVersePath) == EVersePathKind::Unknown && CodeModel.Query().GetVersePathKind(TargetVersePath) != EVersePathKind::Unknown)
	{
		return SpellUnbuiltReference(TargetVersePath, *Class);
	}

	TOptional<FString> Spelling = CodeModel.Reader->SpellReference(ProgramVersePath, *Class);
	if (Spelling.IsSet() && ProgramVersePath != TargetVersePath)
	{
		int32 LastDot = INDEX_NONE;
		Spelling->FindLastChar(TEXT('.'), LastDot);
		Spelling = Spelling->Left(LastDot + 1) + GetVersePathLeaf(TargetVersePath);
	}

	return Spelling;
}

#undef LOCTEXT_NAMESPACE
