// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelScope.h"

#include "Api/VerseCodeModelValidation.h"
#include "Compiler/VerseCodeModelProgramReader.h"
#include "CoreGlobals.h"
#include "Misc/AssertionMacros.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRefusal.h"
#include "VerseCodeModelRenames.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseCodeModelScope)

#define LOCTEXT_NAMESPACE "VerseCodeModelScope"

FVerseCodeModelScope::FVerseCodeModelScope(FVerseCodeModel& InCodeModel, UE::Core::FVersePath InVersePath)
	: CodeModel(InCodeModel)
	, VersePath(MoveTemp(InVersePath))
{
}

FVerseCodeModelScope::~FVerseCodeModelScope()
{
	for (const TSharedRef<FVerseCodeModelField>& Field : Fields)
	{
		UE::VerseCodeModel::FModelBuilder::SetMemberOwner(*Field, nullptr);
	}

	for (const TSharedRef<FVerseCodeModelFunction>& Function : Functions)
	{
		UE::VerseCodeModel::FModelBuilder::SetMemberOwner(*Function, nullptr);
	}
}

const UE::Core::FVersePath& FVerseCodeModelScope::GetVersePath() const
{
	return VersePath;
}

const FVerseCodeModelNode* FVerseCodeModelScope::GetParentNode() const
{
	const UE::Core::FVersePath ParentVersePath = GetVersePathParent(VersePath);
	return ParentVersePath.IsValid() ? CodeModel.FindModule(ParentVersePath).Pin().Get() : nullptr;
}

void FVerseCodeModelScope::GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const
{
	OutChildren.Reserve(OutChildren.Num() + Fields.Num() + Functions.Num());
	for (const TSharedRef<FVerseCodeModelField>& Field : Fields)
	{
		OutChildren.Add(&Field.Get());
	}

	for (const TSharedRef<FVerseCodeModelFunction>& Function : Functions)
	{
		OutChildren.Add(&Function.Get());
	}
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelScope::GetStepTo(const FVerseCodeModelNode& Child) const
{
	const FVerseCodeModelMember* Member = CastNode<FVerseCodeModelMember>(&Child);
	if (Member == nullptr)
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	const bool bIsOwn = Fields.ContainsByPredicate([Member](const TSharedRef<FVerseCodeModelField>& Field) { return &Field.Get() == Member; })
		|| Functions.ContainsByPredicate([Member](const TSharedRef<FVerseCodeModelFunction>& Function) { return &Function.Get() == Member; });
	if (!bIsOwn)
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	FVerseCodeModelNodeStep Step;
	Step.Slot = Member->GetName();
	// The declaring scope, the overriding class for an override: the declaring path is what tells two inherited members
	// of one name apart.
	Step.OwnerTypeVersePath = GetVersePathParent(Member->GetVersePath());
	if (const FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(Member); Function != nullptr && IsNameAmbiguous(Function->GetName()))
	{
		Step.Signature = Function->GetSignature();
	}

	return Step;
}

const FVerseCodeModelNode* FVerseCodeModelScope::FindChild(const FVerseCodeModelNodeStep& Step) const
{
	if (Step.IsIndex() || Step.BlockClauseIndex != INDEX_NONE)
	{
		return nullptr;
	}

	// A class and an interface it implements may both declare the name: the step's owner picks between them, so every
	// candidate is tried rather than the first the inheritance walk lists.
	for (const TSharedRef<const FVerseCodeModelField>& Field : GetFields(EVerseCodeModelFieldFilter::All))
	{
		if (Field->GetName().IsEqual(Step.Slot, ENameCase::CaseSensitive)
			&& (!Step.OwnerTypeVersePath.IsValid() || GetVersePathParent(Field->GetVersePath()) == Step.OwnerTypeVersePath))
		{
			return &Field.Get();
		}
	}

	const FVerseCodeModelFunction* Found = nullptr;
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : GetFunctions(EVerseCodeModelFieldFilter::All))
	{
		if (Function->Matches(Step.Slot, Step.Signature)
			&& (!Step.OwnerTypeVersePath.IsValid() || GetVersePathParent(Function->GetVersePath()) == Step.OwnerTypeVersePath))
		{
			// As GetFunction: a step that fits two overloads names neither, rather than whichever is listed first.
			if (Found != nullptr)
			{
				UE_LOGF(LogVerseCodeModel, Log, "'%ls' has more than one function for the step '%ls'.", *GetVersePath().ToString(), *Step.ToString());
				return nullptr;
			}
			Found = &Function.Get();
		}
	}

	return Found;
}

TArray<TSharedRef<const FVerseCodeModelField>> FVerseCodeModelScope::GetFields(EVerseCodeModelFieldFilter Filter) const
{
	TArray<TSharedRef<const FVerseCodeModelField>> Result;
	if (EnumHasAnyFlags(Filter, EVerseCodeModelFieldFilter::Own))
	{
		Result.Append(Fields);
	}

	return Result;
}

const TArray<TSharedRef<FVerseCodeModelField>>& FVerseCodeModelScope::GetMutableFields()
{
	return Fields;
}

TWeakPtr<const FVerseCodeModelField> FVerseCodeModelScope::GetField(FName FieldName) const
{
	for (const TSharedRef<const FVerseCodeModelField>& Field : GetFields(EVerseCodeModelFieldFilter::All))
	{
		if (Field->GetName().IsEqual(FieldName, ENameCase::CaseSensitive))
		{
			return Field;
		}
	}

	return nullptr;
}

TWeakPtr<FVerseCodeModelField> FVerseCodeModelScope::GetMutableField(FName FieldName)
{
	for (const TSharedRef<FVerseCodeModelField>& Field : Fields)
	{
		if (Field->GetName().IsEqual(FieldName, ENameCase::CaseSensitive))
		{
			return Field;
		}
	}

	return nullptr;
}

bool FVerseCodeModelScope::IsNameAmbiguous(FName FieldName) const
{
	int32 NameNum = 0;
	for (const TSharedRef<const FVerseCodeModelField>& Member : GetFields(EVerseCodeModelFieldFilter::All))
	{
		if (Member->GetName().IsEqual(FieldName, ENameCase::CaseSensitive))
		{
			++NameNum;
		}
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Member : GetFunctions(EVerseCodeModelFieldFilter::All))
	{
		if (Member->GetName().IsEqual(FieldName, ENameCase::CaseSensitive))
		{
			++NameNum;
		}
	}

	return NameNum > 1;
}

bool FVerseCodeModelScope::IsNameDeclared(FName Name, EVerseCodeModelFieldFilter Filter) const
{
	return GetFields(Filter).ContainsByPredicate(
			[Name](const TSharedRef<const FVerseCodeModelField>& Field)
			{
				return Field->GetName().IsEqual(Name, ENameCase::CaseSensitive);
			})
		|| GetFunctions(Filter).ContainsByPredicate(
			[Name](const TSharedRef<const FVerseCodeModelFunction>& Function)
			{
				return Function->GetName().IsEqual(Name, ENameCase::CaseSensitive);
			});
}

static FVerseCodeModelResult CheckFieldName(FName FieldName)
{
	const FString FieldNameText = FieldName.ToString();
	// Lexical only, so a keyword such as `class` passes here and fails at the next compile instead.
	// Catching it needs uLang::GetReservedSymbols, whose answer is gated on the Verse and UEFN versions of
	// the package this class belongs to - neither of which anything at this layer can reach.
	if (!UE::Core::FVersePath::IsValidIdent(*FieldNameText))
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotAnIdentifier", "'{0}' is not a Verse identifier."), FText::FromString(FieldNameText)));
	}

	return FVerseCodeModelResult::Ok();
}

static FVerseCodeModelResult RefuseUndeclared(const UE::Core::FVersePath& ScopeVersePath, FName Name)
{
	return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("NotDeclared", "'{0}' does not declare '{1}'."), ScopeVersePath.AsText(), FText::FromName(Name)));
}

static FVerseCodeModelResult RefuseDeclared(const UE::Core::FVersePath& ScopeVersePath, FName Name)
{
	return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("AlreadyDeclared", "'{0}' already declares '{1}'."), ScopeVersePath.AsText(), FText::FromName(Name)));
}

static FVerseCodeModelResult RefuseOverrideRename(FName Name)
{
	return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("OverrideKeepsName", "'{0}' overrides an inherited member, so it has to keep that member's name."), FText::FromName(Name)));
}

FName FVerseCodeModelScope::MakeUniqueFieldName(FName BaseName) const
{
	const FString BaseNameText = BaseName.ToString();
	for (int32 Suffix = 0;; ++Suffix)
	{
		const FString CandidateText = Suffix == 0 ? BaseNameText : BaseNameText + FString::FromInt(Suffix);
		if (IsNameDeclared(FName(*CandidateText)))
		{
			continue;
		}

		const FString PathSuffix = TEXT("/") + CandidateText;
		const bool bIsFieldPathTaken = GetFields(EVerseCodeModelFieldFilter::All).ContainsByPredicate(
			[&PathSuffix](const TSharedRef<const FVerseCodeModelField>& Member)
			{
				return Member->GetVersePath().ToString().EndsWith(PathSuffix, ESearchCase::CaseSensitive);
			});
		const bool bIsFunctionPathTaken = GetFunctions(EVerseCodeModelFieldFilter::All).ContainsByPredicate(
			[&PathSuffix](const TSharedRef<const FVerseCodeModelFunction>& Member)
			{
				return Member->GetVersePath().ToString().EndsWith(PathSuffix, ESearchCase::CaseSensitive);
			});

		if (!bIsFieldPathTaken && !bIsFunctionPathTaken)
		{
			return FName(*CandidateText);
		}
	}
}

TVerseCodeModelNodeResult<FVerseCodeModelField> FVerseCodeModelScope::AddField(FName FieldName, TSharedRef<FVerseCodeModelValue> InitialValue)
{
	if (const FVerseCodeModelResult NameCheck = CheckFieldName(FieldName); !NameCheck)
	{
		return NameCheck;
	}

	const FString FieldNameText = FieldName.ToString();
	if (IsNameDeclared(FieldName))
	{
		return RefuseDeclared(VersePath, FieldName);
	}

	// The declaration is written from scratch, so a value the writer could not spell must not get in.
	if (const FVerseCodeModelResult CanDeclare = UE::VerseCodeModel::Private::CanDeclareValue(InitialValue.Get(), FieldNameText); !CanDeclare)
	{
		return CanDeclare;
	}

	const FVerseCodeModelAccessCheck AccessCheck = UE::VerseCodeModel::Private::CheckHoldAccess(CodeModel, VersePath, InitialValue.Get());
	if (!AccessCheck.bAllowed)
	{
		return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("FieldValueNotAccessible", "'{0}' cannot be declared in '{1}': {2}"), FText::FromName(FieldName), VersePath.AsText(), FText::FromString(AccessCheck.Reason)));
	}

	if (const FVerseCodeModelResult CanDeclare = CanDeclareNewMember(); !CanDeclare)
	{
		return CanDeclare;
	}

	const TSharedRef<FVerseCodeModelField>& Added = Fields.Add_GetRef(UE::VerseCodeModel::FModelBuilder::MakeAddedField(FieldName, UE::VerseCodeModel::Private::MakeChildVersePath(VersePath, FieldNameText), MoveTemp(InitialValue)));
	UE::VerseCodeModel::FModelBuilder::SetMemberOwner(*Added, this);
	return Added;
}

FVerseCodeModelResult FVerseCodeModelScope::RemoveField(FName FieldName)
{
	const int32 Index = Fields.IndexOfByPredicate(
		[FieldName](const TSharedRef<FVerseCodeModelField>& Candidate)
		{
			return Candidate->GetName().IsEqual(FieldName, ENameCase::CaseSensitive);
		});
	if (Index == INDEX_NONE)
	{
		return RefuseUndeclared(VersePath, FieldName);
	}

	if (IsNameAmbiguous(FieldName))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("AmbiguousRemove", "'{0}' has more than one member named '{1}', so the name does not say which one to remove."),
			VersePath.AsText(), FText::FromName(FieldName)));
	}

	UE::VerseCodeModel::FModelBuilder::SetMemberOwner(*Fields[Index], nullptr);
	Fields.RemoveAt(Index);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelScope::RenameField(FName FieldName, FName NewFieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = GetMutableField(FieldName).Pin();
	if (!Field.IsValid())
	{
		return RefuseUndeclared(VersePath, FieldName);
	}

	if (NewFieldName.IsEqual(FieldName, ENameCase::CaseSensitive))
	{
		return FVerseCodeModelResult::Ok();
	}

	if (Field->GetOrigin() == EVerseCodeModelMemberOrigin::Override)
	{
		return RefuseOverrideRename(FieldName);
	}

	if (IsNameAmbiguous(FieldName))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("AmbiguousRename", "'{0}' has more than one member named '{1}', so the name does not say which one to rename."),
			VersePath.AsText(), FText::FromName(FieldName)));
	}

	if (const FVerseCodeModelResult NameCheck = CheckFieldName(NewFieldName); !NameCheck)
	{
		return NameCheck;
	}

	if (IsNameDeclared(NewFieldName))
	{
		return RefuseDeclared(VersePath, NewFieldName);
	}

	if (const FVerseCodeModelResult CanRename = CodeModel.Renames->CanRenameMember(*this, *Field, NewFieldName); !CanRename)
	{
		return CanRename;
	}

	const FName OldName = Field->GetName();
	UE::VerseCodeModel::FModelBuilder::RenameMember(*Field, NewFieldName);
	CodeModel.Renames->PropagateMemberRename(*this, *Field, OldName);
	return FVerseCodeModelResult::Ok();
}

bool FVerseCodeModelScope::CanStateAccessLevel(EVerseCodeModelAccess Level) const
{
	return FVerseCodeModelAccess::CanRewrite(Level);
}

TArray<TSharedRef<const FVerseCodeModelFunction>> FVerseCodeModelScope::GetFunctions(EVerseCodeModelFieldFilter Filter) const
{
	TArray<TSharedRef<const FVerseCodeModelFunction>> Result;
	if (EnumHasAnyFlags(Filter, EVerseCodeModelFieldFilter::Own))
	{
		Result.Append(Functions);
	}

	return Result;
}

const TArray<TSharedRef<FVerseCodeModelFunction>>& FVerseCodeModelScope::GetMutableFunctions()
{
	return Functions;
}

TWeakPtr<const FVerseCodeModelFunction> FVerseCodeModelScope::GetFunction(FName FunctionName, const FString& Signature) const
{
	TSharedPtr<const FVerseCodeModelFunction> Found;
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : GetFunctions(EVerseCodeModelFieldFilter::All))
	{
		if (!Function->Matches(FunctionName, Signature))
		{
			continue;
		}

		if (Found.IsValid())
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' has more than one function '%ls' for signature '%ls'.", *VersePath, *FunctionName.ToString(), *Signature);
			return nullptr;
		}

		Found = Function;
	}

	return Found;
}

TWeakPtr<FVerseCodeModelFunction> FVerseCodeModelScope::GetMutableFunction(FName FunctionName, const FString& Signature)
{
	TSharedPtr<FVerseCodeModelFunction> Found;
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Functions)
	{
		if (!Function->Matches(FunctionName, Signature))
		{
			continue;
		}

		if (Found.IsValid())
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' declares more than one function '%ls' for signature '%ls'.", *VersePath, *FunctionName.ToString(), *Signature);
			return nullptr;
		}

		Found = Function;
	}

	return Found;
}

FVerseCodeModelResult FVerseCodeModelScope::RemoveFunction(FName FunctionName)
{
	if (IsNameAmbiguous(FunctionName))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("AmbiguousRemove", "'{0}' has more than one member named '{1}', so the name does not say which one to remove."),
			VersePath.AsText(), FText::FromName(FunctionName)));
	}

	const TSharedPtr<FVerseCodeModelFunction> Function = GetMutableFunction(FunctionName).Pin();
	if (!Function.IsValid())
	{
		return RefuseUndeclared(VersePath, FunctionName);
	}

	return RemoveFunction(*Function);
}

FVerseCodeModelResult FVerseCodeModelScope::RemoveFunction(const FVerseCodeModelFunction& Function)
{
	const int32 Index = Functions.IndexOfByPredicate(
		[&Function](const TSharedRef<FVerseCodeModelFunction>& Candidate)
		{
			return &*Candidate == &Function;
		});
	if (Index == INDEX_NONE)
	{
		return RefuseUndeclared(VersePath, Function.GetName());
	}

	UE::VerseCodeModel::FModelBuilder::SetMemberOwner(*Functions[Index], nullptr);
	Functions.RemoveAt(Index);
	return FVerseCodeModelResult::Ok();
}

FVerseCodeModelResult FVerseCodeModelScope::RenameFunction(FName FunctionName, FName NewFunctionName)
{
	if (IsNameAmbiguous(FunctionName))
	{
		return FVerseCodeModelResult::Refused(FText::Format(
			LOCTEXT("AmbiguousRename", "'{0}' has more than one member named '{1}', so the name does not say which one to rename."),
			VersePath.AsText(), FText::FromName(FunctionName)));
	}

	const TSharedPtr<FVerseCodeModelFunction> Function = GetMutableFunction(FunctionName).Pin();
	if (!Function.IsValid())
	{
		return RefuseUndeclared(VersePath, FunctionName);
	}

	if (NewFunctionName.IsEqual(FunctionName, ENameCase::CaseSensitive))
	{
		return FVerseCodeModelResult::Ok();
	}

	return RenameFunction(*Function, NewFunctionName);
}

FVerseCodeModelResult FVerseCodeModelScope::RenameFunction(const FVerseCodeModelFunction& Function, FName NewFunctionName)
{
	const TSharedRef<FVerseCodeModelFunction>* Own = Functions.FindByPredicate(
		[&Function](const TSharedRef<FVerseCodeModelFunction>& Candidate)
		{
			return &*Candidate == &Function;
		});
	if (Own == nullptr)
	{
		return RefuseUndeclared(VersePath, Function.GetName());
	}

	if (NewFunctionName.IsEqual(Function.GetName(), ENameCase::CaseSensitive))
	{
		return FVerseCodeModelResult::Ok();
	}

	if (Function.GetOrigin() == EVerseCodeModelMemberOrigin::Override)
	{
		return RefuseOverrideRename(Function.GetName());
	}

	if (const FVerseCodeModelResult NameCheck = CheckFieldName(NewFunctionName); !NameCheck)
	{
		return NameCheck;
	}

	if (IsNameDeclared(NewFunctionName))
	{
		return RefuseDeclared(VersePath, NewFunctionName);
	}

	if (const FVerseCodeModelResult CanRename = CodeModel.Renames->CanRenameMember(*this, Function, NewFunctionName); !CanRename)
	{
		return CanRename;
	}

	const FName OldName = Function.GetName();
	UE::VerseCodeModel::FModelBuilder::RenameFunction(**Own, NewFunctionName);
	CodeModel.Renames->PropagateMemberRename(*this, Function, OldName);
	return FVerseCodeModelResult::Ok();
}

bool FVerseCodeModelScope::AreMembersModified() const
{
	int32 RetainedSourceFieldNum = 0;
	for (const TSharedRef<FVerseCodeModelField>& Field : Fields)
	{
		// A declaration waiting to be inserted or taken out is itself the change, and is reported here
		// rather than below - by then the field may be showing the value it is about to inherit, and the
		// check below would skip it as though nothing had happened.
		if (UE::VerseCodeModel::FModelBuilder::GetMemberWriteIntent(*Field) != EVerseCodeModelWriteIntent::Keep)
		{
			return true;
		}

		if (Field->IsModified())
		{
			return true;
		}

		++RetainedSourceFieldNum;
	}

	int32 RetainedSourceFunctionNum = 0;
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Functions)
	{
		if (UE::VerseCodeModel::FModelBuilder::GetMemberWriteIntent(*Function) != EVerseCodeModelWriteIntent::Keep
			|| Function->IsModified())
		{
			return true;
		}

		++RetainedSourceFunctionNum;
	}

	// Counted rather than recorded, the same way the writer recovers which members were removed.
	return RetainedSourceFieldNum != SourceFieldNum || RetainedSourceFunctionNum != SourceFunctionNum;
}

TVerseCodeModelNodeResult<FVerseCodeModelField> FVerseCodeModelScope::ImportFieldVerseText(const FString& Text)
{
	check(IsInGameThread());

	if (const FVerseCodeModelResult Held = CheckHeldForImport(); !Held)
	{
		return Held;
	}

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	const TSharedPtr<FVerseCodeModelField> Imported = CodeModel.Reader->ImportFieldVerseText(Text, *this, Reasons).Pin();
	if (!Imported.IsValid())
	{
		return FVerseCodeModelResult::Refused(Reasons.GetReason(FText::Format(LOCTEXT("FieldTextNotImported", "The text declares no member '{0}' can take."), GetVersePath().AsText())));
	}

	return Imported.ToSharedRef();
}

FVerseCodeModelResult FVerseCodeModelScope::CanImportFieldVerseText(const FString& Text) const
{
	if (const FVerseCodeModelResult Held = CheckHeldForImport(); !Held)
	{
		return Held;
	}

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	if (!CodeModel.Reader->CanImportFieldVerseText(Text, *this, Reasons))
	{
		return FVerseCodeModelResult::Refused(Reasons.GetReason(FText::Format(LOCTEXT("FieldTextDoesNotFit", "The text declares no member '{0}' can take."), GetVersePath().AsText())));
	}

	return FVerseCodeModelResult::Ok();
}

TVerseCodeModelNodeResult<FVerseCodeModelFunction> FVerseCodeModelScope::ImportFunctionVerseText(const FString& Text)
{
	check(IsInGameThread());

	if (const FVerseCodeModelResult Held = CheckHeldForImport(); !Held)
	{
		return Held;
	}

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	const TSharedPtr<FVerseCodeModelFunction> Imported = CodeModel.Reader->ImportFunctionVerseText(Text, *this, Reasons).Pin();
	if (!Imported.IsValid())
	{
		return FVerseCodeModelResult::Refused(Reasons.GetReason(FText::Format(LOCTEXT("FunctionTextNotImported", "The text declares no function '{0}' can take."), GetVersePath().AsText())));
	}

	return Imported.ToSharedRef();
}

FVerseCodeModelResult FVerseCodeModelScope::CanImportFunctionVerseText(const FString& Text) const
{
	if (const FVerseCodeModelResult Held = CheckHeldForImport(); !Held)
	{
		return Held;
	}

	UE::VerseCodeModel::Private::FRefusalReasons Reasons;
	if (!CodeModel.Reader->CanImportFunctionVerseText(Text, *this, Reasons))
	{
		return FVerseCodeModelResult::Refused(Reasons.GetReason(FText::Format(LOCTEXT("FunctionTextDoesNotFit", "The text declares no function '{0}' can take."), GetVersePath().AsText())));
	}

	return FVerseCodeModelResult::Ok();
}

#undef LOCTEXT_NAMESPACE
