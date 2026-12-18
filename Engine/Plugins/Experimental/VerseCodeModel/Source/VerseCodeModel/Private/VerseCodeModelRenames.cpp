// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelRenames.h"

#include "Compiler/VerseCodeModelProgramReader.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Read/VerseCodeModelExtractBody.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Templates/UnrealTemplate.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "Write/VerseCodeModelWrite.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelRenames"

namespace UE::VerseCodeModel::Private
{
bool RenameArchetypeMembers(FVerseCodeModelValue& Value, TConstArrayView<UE::Core::FVersePath> TypeVersePaths, FName Name, FName NewName)
{
	bool bRenamed = false;
	if (FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(&Value))
	{
		if (TypeVersePaths.Contains(Archetype->GetTypeVersePath()))
		{
			bRenamed = Archetype->RenameMember(Name, NewName);
		}

		// As a prototype below: what a member holds once left out spells the member too, and is no rename of the value.
		TArray<FVerseCodeModelValue*> OmittedValues;
		FModelBuilder::GetMutableOmittedValues(*Archetype, OmittedValues);
		for (FVerseCodeModelValue* Omitted : OmittedValues)
		{
			RenameArchetypeMembers(*Omitted, TypeVersePaths, Name, NewName);
		}
	}

	if (FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(&Value))
	{
		for (int32 Index = 0; Index < Composite->GetElementNum(); ++Index)
		{
			if (const TSharedPtr<FVerseCodeModelValue> Element = Composite->GetMutableElementValue(Index).Pin())
			{
				bRenamed |= RenameArchetypeMembers(*Element, TypeVersePaths, Name, NewName);
			}
		}
	}

	// What an array or an option makes its next value from spells the member too. Not counted as a rename of the value:
	// nothing the holder writes changes until it makes one.
	if (FVerseCodeModelValue* Prototype = FModelBuilder::GetMutablePrototype(Value))
	{
		RenameArchetypeMembers(*Prototype, TypeVersePaths, Name, NewName);
	}

	return bRenamed;
}

/** True when Class named OldVersePath somewhere. */
bool RenameClassReferencesIn(FVerseCodeModelClass& Class, const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath)
{
	const FString OldName = GetVersePathLeaf(OldVersePath);
	const FString NewName = GetVersePathLeaf(NewVersePath);

	// A member's path moves with its class.
	const auto Rebase = [&OldVersePath, &NewVersePath](const UE::Core::FVersePath& Path) -> TOptional<UE::Core::FVersePath>
	{
		if (Path == OldVersePath)
		{
			return NewVersePath;
		}
		if (Path.IsValid() && GetVersePathParent(Path) == OldVersePath)
		{
			return MakeChildVersePath(NewVersePath, GetVersePathLeaf(Path));
		}
		return TOptional<UE::Core::FVersePath>();
	};

	bool bRenamed = false;
	for (FVerseCodeModelSupertype& Supertype : FModelBuilder::GetMutableSupertypes(Class))
	{
		bRenamed |= FModelBuilder::RenameTypeVersePath(Supertype.Type, OldVersePath, NewVersePath);
	}

	for (const TSharedRef<FVerseCodeModelField>& Field : Class.GetMutableFields())
	{
		if (const TOptional<UE::Core::FVersePath> Overridden = Rebase(Field->GetOverriddenVersePath()))
		{
			FModelBuilder::SetMemberOverridden(*Field, Overridden.GetValue());
			bRenamed = true;
		}

		if (const TSharedPtr<FVerseCodeModelValue> Value = Field->GetMutableValue().Pin())
		{
			bRenamed |= FModelBuilder::RenameValueVersePaths(*Value, OldVersePath, NewVersePath);
		}
	}

	const bool bSameModule = GetVersePathParent(Class.GetVersePath()) == GetVersePathParent(OldVersePath);

	// Whether the body names the class: by what its names resolved to, or, for a body read from text alone, by the bare
	// name where the class's own module makes that the class.
	const auto RefersToClass = [&](const TArray<FVerseCodeModelExpr*>& Exprs)
	{
		bool bRefers = false;
		for (int32 Index = 0; Index < Exprs.Num() && !bRefers; ++Index)
		{
			if (const FVerseCodeModelIdentifierExpr* Identifier = CastNode<FVerseCodeModelIdentifierExpr>(Exprs[Index]))
			{
				bRefers = Rebase(Identifier->GetReferentVersePath()).IsSet()
					|| (bSameModule && !Identifier->GetReferentVersePath().IsValid() && Identifier->GetName().ToString() == OldName);
			}
			else if (const FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(Exprs[Index]))
			{
				bRefers = Archetype->GetTypeVersePath() == OldVersePath
					|| (bSameModule && !Archetype->GetTypeVersePath().IsValid() && Archetype->GetTypeText() == OldName);
			}
			else if (const FVerseCodeModelInvocationExpr* Invocation = CastNode<FVerseCodeModelInvocationExpr>(Exprs[Index]))
			{
				bRefers = Rebase(Invocation->GetCalleeVersePath()).IsSet();
			}
		}
		return bRefers;
	};

	const auto RespellBody = [&](const TArray<FVerseCodeModelExpr*>& Exprs)
	{
		// In place, not through Edit: an edit would reprint the body and lose its formatting, and a tree read back from
		// the text would lose its referents.
		for (FVerseCodeModelExpr* Expr : Exprs)
		{
			bRenamed |= ReplaceIdentifier(FExprBuilder::GetMutableSourceText(*Expr), OldName, NewName);

			// An unresolved name, a class added since the build, is matched by spelling as RefersToClass matched it, and stays
			// unresolved: the node must spell what its respelled source text does.
			if (FVerseCodeModelIdentifierExpr* Identifier = CastNode<FVerseCodeModelIdentifierExpr>(Expr))
			{
				if (const TOptional<UE::Core::FVersePath> Referent = Rebase(Identifier->GetReferentVersePath()))
				{
					FExprBuilder::RenameReferent(*Identifier, Identifier->GetReferentVersePath() == OldVersePath ? FName(*NewName) : Identifier->GetName(), Referent.GetValue());
					bRenamed = true;
				}
				else if (bSameModule && !Identifier->GetReferentVersePath().IsValid() && Identifier->GetName().ToString() == OldName)
				{
					FExprBuilder::RenameReferent(*Identifier, FName(*NewName), UE::Core::FVersePath());
					bRenamed = true;
				}
			}
			else if (FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(Expr))
			{
				const bool bUnresolvedSpelling = bSameModule && !Archetype->GetTypeVersePath().IsValid() && Archetype->GetTypeText() == OldName;
				if (Archetype->GetTypeVersePath() == OldVersePath || bUnresolvedSpelling)
				{
					FString TypeText = Archetype->GetTypeText();
					ReplaceIdentifier(TypeText, OldName, NewName);
					FExprBuilder::RenameArchetypeType(*Archetype, MoveTemp(TypeText), bUnresolvedSpelling ? UE::Core::FVersePath() : NewVersePath);
					bRenamed = true;
				}
			}
			else if (FVerseCodeModelDefinitionExpr* Definition = CastNode<FVerseCodeModelDefinitionExpr>(Expr))
			{
				FString TypeText = Definition->GetDeclaredTypeText();
				if (ReplaceIdentifier(TypeText, OldName, NewName))
				{
					FExprBuilder::RenameDefinitionDeclaredType(*Definition, MoveTemp(TypeText));
					bRenamed = true;
				}
			}
			else if (FVerseCodeModelInvocationExpr* Invocation = CastNode<FVerseCodeModelInvocationExpr>(Expr))
			{
				if (const TOptional<UE::Core::FVersePath> Callee = Rebase(Invocation->GetCalleeVersePath()))
				{
					FExprBuilder::RenameCallee(*Invocation, Callee.GetValue());
					bRenamed = true;
				}
			}
		}
	};

	// An initializer held as an expression is respelled as a body is, so that the class counts as naming the class and the
	// writer patches what the save keeps.
	for (const TSharedRef<FVerseCodeModelField>& Field : Class.GetMutableFields())
	{
		for (FVerseCodeModelExpressionValue* ExpressionValue : Field->FindAll<FVerseCodeModelExpressionValue>())
		{
			const TSharedPtr<FVerseCodeModelExpr> Expression = ExpressionValue->GetMutableExpression().Pin();
			const TArray<FVerseCodeModelExpr*> Exprs = Expression.IsValid() ? Expression->FindAll<FVerseCodeModelExpr>() : TArray<FVerseCodeModelExpr*>();
			if (RefersToClass(Exprs))
			{
				RespellBody(Exprs);
			}
		}
	}

	for (const TSharedRef<FVerseCodeModelFunction>& Function : Class.GetMutableFunctions())
	{
		if (const TOptional<UE::Core::FVersePath> Overridden = Rebase(Function->GetOverriddenVersePath()))
		{
			FModelBuilder::SetMemberOverridden(*Function, Overridden.GetValue());
			bRenamed = true;
		}

		// Only a function that refers to the class has its texts respelled.
		FVerseCodeModelBlockExpr* Body = FModelBuilder::GetHeldMutableFunctionBody(*Function);
		const TArray<FVerseCodeModelExpr*> Exprs = Body != nullptr ? Body->FindAll<FVerseCodeModelExpr>() : TArray<FVerseCodeModelExpr*>();
		const bool bRefers = RefersToClass(Exprs) || Function->GetParameters().ContainsByPredicate([&OldVersePath](const FVerseCodeModelFunctionParameter& Parameter)
		{
			return Parameter.Type.GetTerminalKind() == EVerseCodeModelTypeKind::Named && Parameter.Type.GetVersePath() == OldVersePath;
		});
		if (!bRefers)
		{
			continue;
		}

		RespellBody(Exprs);
		bRenamed |= FModelBuilder::RenameFunctionReferences(*Function, OldVersePath, NewVersePath);
	}

	for (const TSharedRef<FVerseCodeModelBlockClause>& BlockClause : FModelBuilder::GetBlockClauses(Class))
	{
		// The tree of the text as it stands: a body set as text or added since the build has no tree until one is read.
		const TSharedPtr<FVerseCodeModelBlockExpr> Body = BlockClause->GetMutableBody().Pin();
		const TArray<FVerseCodeModelExpr*> Exprs = Body.IsValid() ? Body->FindAll<FVerseCodeModelExpr>() : TArray<FVerseCodeModelExpr*>();
		if (RefersToClass(Exprs))
		{
			RespellBody(Exprs);
			bRenamed |= FModelBuilder::RenameBlockClauseReferences(*BlockClause, OldName, NewName);
		}
	}

	return bRenamed;
}
}

namespace UE::VerseCodeModel::Private
{

/**
 * Respells, in a body edited since the last build, the uses of a member renamed from OldName to NewName: such a body is
 * written from the model, so the edit carries the rename. A use is a name resolved to one of RenamedPaths, or, where
 * bBareNamesAreMembers, a bare name nothing resolved yet.
 */
static bool RespellEditedBody(FVerseCodeModelBodyOwner& Owner, const TMap<UE::Core::FVersePath, UE::Core::FVersePath>& RenamedPaths, FName OldName, FName NewName, bool bBareNamesAreMembers)
{
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Owner.GetMutableBody().Pin();
	if (!Body.IsValid())
	{
		return false;
	}

	bool bRespelled = false;
	for (FVerseCodeModelIdentifierExpr* Identifier : Body->FindAll<FVerseCodeModelIdentifierExpr>())
	{
		if (!Identifier->GetName().IsEqual(OldName, ENameCase::CaseSensitive))
		{
			continue;
		}

		const bool bIsBareUnresolved = !Identifier->GetReferentVersePath().IsValid() && !Identifier->GetContext().IsValid() && Identifier->GetQualifier().IsEmpty();
		if (const UE::Core::FVersePath* NewVersePath = RenamedPaths.Find(Identifier->GetReferentVersePath()))
		{
			// SetName clears the referent, as for a name a client retypes. This name is still the member's, and has to
			// be found again by the next rename before a build.
			const UE::Core::FVersePath RenamedVersePath = *NewVersePath;
			if (Identifier->SetName(NewName))
			{
				FExprBuilder::RenameReferent(*Identifier, NewName, RenamedVersePath);
				bRespelled = true;
			}
		}
		else if (bBareNamesAreMembers && bIsBareUnresolved)
		{
			bRespelled |= Identifier->SetName(NewName);
		}
	}

	for (FVerseCodeModelArchetypeExpr* Archetype : Body->FindAll<FVerseCodeModelArchetypeExpr>())
	{
		if (Archetype->GetTypeVersePath().IsValid()
			&& RenamedPaths.Contains(MakeChildVersePath(Archetype->GetTypeVersePath(), OldName.ToString()))
			&& Archetype->FindArgument(OldName).IsValid())
		{
			bRespelled |= Archetype->SetArgumentName(OldName, NewName);
		}
	}

	return bRespelled;
}

} // namespace UE::VerseCodeModel::Private

FVerseCodeModelRenames::FVerseCodeModelRenames(FVerseCodeModel& InCodeModel)
	: CodeModel(InCodeModel)
{
}

UE::Core::FVersePath FVerseCodeModelRenames::ToProgramVersePath(const UE::Core::FVersePath& VersePath) const
{
	if (RenamedClassPaths.IsEmpty() || !VersePath.IsValid())
	{
		return VersePath;
	}

	if (const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.ClassInstances.Find(VersePath))
	{
		return UE::VerseCodeModel::Private::GetProgramVersePath(Instance->Get());
	}

	const UE::Core::FVersePath OwnerVersePath = GetVersePathParent(VersePath);
	if (const TSharedRef<FVerseCodeModelClass>* Owner = OwnerVersePath.IsValid() ? CodeModel.ClassInstances.Find(OwnerVersePath) : nullptr;
		Owner != nullptr && (*Owner)->GetSourceVersePath().IsValid() && (*Owner)->GetSourceVersePath() != OwnerVersePath)
	{
		return MakeChildVersePath((*Owner)->GetSourceVersePath(), GetVersePathLeaf(VersePath));
	}

	return VersePath;
}

UE::Core::FVersePath FVerseCodeModelRenames::FromProgramVersePath(const UE::Core::FVersePath& ProgramVersePath) const
{
	if (RenamedClassPaths.IsEmpty() || !ProgramVersePath.IsValid())
	{
		return ProgramVersePath;
	}

	if (const UE::Core::FVersePath* RenamedVersePath = RenamedClassPaths.Find(ProgramVersePath))
	{
		return *RenamedVersePath;
	}

	if (const UE::Core::FVersePath* RenamedOwnerVersePath = RenamedClassPaths.Find(GetVersePathParent(ProgramVersePath)))
	{
		return MakeChildVersePath(*RenamedOwnerVersePath, GetVersePathLeaf(ProgramVersePath));
	}

	return ProgramVersePath;
}

void FVerseCodeModelRenames::FromProgramVersePaths(TArrayView<UE::Core::FVersePath> VersePaths) const
{
	if (RenamedClassPaths.IsEmpty())
	{
		return;
	}

	for (UE::Core::FVersePath& VersePath : VersePaths)
	{
		VersePath = FromProgramVersePath(VersePath);
	}
}

const UE::Core::FVersePath* FVerseCodeModelRenames::FindRenamedClassPath(const UE::Core::FVersePath& ProgramVersePath) const
{
	return RenamedClassPaths.Find(ProgramVersePath);
}

void FVerseCodeModelRenames::RekeyClass(const UE::Core::FVersePath& SourceVersePath, const UE::Core::FVersePath& OldVersePath, const UE::Core::FVersePath& NewVersePath)
{
	if (SourceVersePath.IsValid())
	{
		if (SourceVersePath == NewVersePath)
		{
			RenamedClassPaths.Remove(SourceVersePath);
		}
		else
		{
			RenamedClassPaths.Add(SourceVersePath, NewVersePath);
		}
	}

	if (TSet<UE::Core::FVersePath> Targets; RenamePropagationTargets.RemoveAndCopyValue(OldVersePath, Targets))
	{
		RenamePropagationTargets.Add(NewVersePath, MoveTemp(Targets));
	}
	for (TPair<UE::Core::FVersePath, TSet<UE::Core::FVersePath>>& Pair : RenamePropagationTargets)
	{
		if (Pair.Value.Remove(OldVersePath) > 0)
		{
			Pair.Value.Add(NewVersePath);
		}
	}
}

void FVerseCodeModelRenames::RecordRenamesSaved(TConstArrayView<UE::Core::FVersePath> VersePaths)
{
	for (const UE::Core::FVersePath& VersePath : VersePaths)
	{
		const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.ClassInstances.Find(VersePath);
		if (Instance != nullptr && (*Instance)->GetSourceVersePath().IsValid() && (*Instance)->GetSourceVersePath() != VersePath)
		{
			SavedRenamedClassPaths.Add(VersePath);
		}
	}
}

void FVerseCodeModelRenames::RecordAllRenamesSaved()
{
	for (const TPair<UE::Core::FVersePath, UE::Core::FVersePath>& Pair : RenamedClassPaths)
	{
		SavedRenamedClassPaths.Add(Pair.Value);
	}
}

void FVerseCodeModelRenames::RevertRenamesNotBuilt(bool bKeepSavedRenames)
{
	TMap<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& ClassInstances = CodeModel.ClassInstances;
	const FVerseCodeModelProgramReader& Reader = *CodeModel.Reader;

	RenamePropagationTargets.Empty();

	// A rename the build did not see goes back, other edits kept. Seen means a save wrote it and the program has the new
	// path: the source path still being declared says nothing, since after a swap it is the other class's compiled name.
	TArray<TPair<TSharedRef<FVerseCodeModelClass>, UE::Core::FVersePath>> Reverted;
	for (const TPair<UE::Core::FVersePath, UE::Core::FVersePath>& Pair : RenamedClassPaths)
	{
		const bool bSeen = bKeepSavedRenames && SavedRenamedClassPaths.Contains(Pair.Value) && Reader.HasVersePath(Pair.Value);
		if (!bSeen && Reader.HasVersePath(Pair.Key) && ClassInstances.Contains(Pair.Value))
		{
			UE_LOGF(LogVerseCodeModel, Log, "'%ls' was renamed from '%ls', which the build still declares; the rename is put back.", *Pair.Value, *Pair.Key);
			Reverted.Emplace(ClassInstances.FindAndRemoveChecked(Pair.Value), Pair.Key);
		}
	}
	// All out before any goes back: in a swap, each one's compiled path is the key the other still holds.
	TArray<UE::Core::FVersePath> RenamedVersePaths;
	for (const TPair<TSharedRef<FVerseCodeModelClass>, UE::Core::FVersePath>& Pair : Reverted)
	{
		const UE::Core::FVersePath RenamedVersePath = Pair.Key->GetVersePath();
		RenamedVersePaths.Add(RenamedVersePath);
		UE::VerseCodeModel::FModelBuilder::RenameClass(*Pair.Key, Pair.Value);
		ClassInstances.Add(Pair.Value, Pair.Key);
	}

	// A class added and not built yet is not read again from the program: what it spells stays, so it is respelled for
	// each rename put back. Through a name nothing has first, so that two classes that had swapped names stay two.
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : ClassInstances)
	{
		if (Reverted.IsEmpty() || !UE::VerseCodeModel::FModelBuilder::IsClassAdded(Instance.Value.Get()))
		{
			continue;
		}

		TArray<UE::Core::FVersePath> PlaceholderVersePaths;
		for (int32 Index = 0; Index < Reverted.Num(); ++Index)
		{
			PlaceholderVersePaths.Add(MakeChildVersePath(GetVersePathParent(RenamedVersePaths[Index]), FString::Printf(TEXT("vcm_rename_put_back_%d"), Index)));
			UE::VerseCodeModel::Private::RenameClassReferencesIn(Instance.Value.Get(), RenamedVersePaths[Index], PlaceholderVersePaths[Index]);
		}
		for (int32 Index = 0; Index < Reverted.Num(); ++Index)
		{
			UE::VerseCodeModel::Private::RenameClassReferencesIn(Instance.Value.Get(), PlaceholderVersePaths[Index], Reverted[Index].Value);
		}
	}

	RenamedClassPaths.Reset();
	SavedRenamedClassPaths.Reset();
}

void FVerseCodeModelRenames::RecordRenamedClasses()
{
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : CodeModel.ClassInstances)
	{
		const UE::Core::FVersePath& SourceVersePath = Instance.Value->GetSourceVersePath();
		if (SourceVersePath.IsValid() && SourceVersePath != Instance.Key)
		{
			RenamedClassPaths.Add(SourceVersePath, Instance.Key);
		}
	}
}

const TSet<UE::Core::FVersePath>* FVerseCodeModelRenames::FindPropagationTargets(const UE::Core::FVersePath& VersePath) const
{
	return RenamePropagationTargets.Find(VersePath);
}

void FVerseCodeModelRenames::GatherPropagationSources(const UE::Core::FVersePath& TargetVersePath, TArray<UE::Core::FVersePath>& OutVersePaths) const
{
	for (const TPair<UE::Core::FVersePath, TSet<UE::Core::FVersePath>>& Pair : RenamePropagationTargets)
	{
		if (Pair.Value.Contains(TargetVersePath))
		{
			OutVersePaths.Add(Pair.Key);
		}
	}
}

void FVerseCodeModelRenames::RecordPropagationSaved(const UE::Core::FVersePath& VersePath, TSet<UE::Core::FVersePath> UnsavedTargets)
{
	if (UnsavedTargets.IsEmpty())
	{
		RenamePropagationTargets.Remove(VersePath);
	}
	else
	{
		RenamePropagationTargets.Add(VersePath, MoveTemp(UnsavedTargets));
	}

	for (TPair<UE::Core::FVersePath, TSet<UE::Core::FVersePath>>& Pair : RenamePropagationTargets)
	{
		Pair.Value.Remove(VersePath);
	}
}

void FVerseCodeModelRenames::FindImplementorClasses(const FVerseCodeModelScope& Scope, TArray<TSharedPtr<FVerseCodeModelClass>>& OutImplementors) const
{
	if (!Scope.IsA<FVerseCodeModelClass>())
	{
		return;
	}

	TArray<UE::Core::FVersePath> ImplementorVersePaths;
	CodeModel.Query().GatherImplementors(Scope.GetVersePath(), ImplementorVersePaths);

	for (const UE::Core::FVersePath& ImplementorVersePath : ImplementorVersePaths)
	{
		if (const TSharedPtr<FVerseCodeModelClass> Implementor = CodeModel.FindClass(ImplementorVersePath).Pin())
		{
			OutImplementors.Add(Implementor);
		}
	}
}

UE::Core::FVersePath FVerseCodeModelRenames::RenameClass(FVerseCodeModelClass& Class, const UE::Core::FVersePath& NewVersePath)
{
	using UE::VerseCodeModel::FModelBuilder;

	const UE::Core::FVersePath OldVersePath = Class.GetVersePath();
	const bool bIsOwnSourceVersePath = Class.GetSourceVersePath() == NewVersePath;

	// Whether the files can be written is the save's question, as it is for every other edit.
	const bool bIsAdded = FModelBuilder::IsClassAdded(Class);

	// An unbuilt class is spelled by edits alone, which only held classes carry.
	TArray<TSharedRef<FVerseCodeModelClass>> Candidates;
	CodeModel.ClassInstances.GenerateValueArray(Candidates);
	if (!bIsAdded)
	{
		TArray<UE::Core::FVersePath> SpellingVersePaths;
		CodeModel.Reader->GatherClassesSpellingName(GetVersePathLeaf(OldVersePath), SpellingVersePaths);
		for (const UE::Core::FVersePath& SpellingVersePath : SpellingVersePaths)
		{
			const TSharedPtr<FVerseCodeModelClass> Spelling = CodeModel.FindClass(FromProgramVersePath(SpellingVersePath)).Pin();
			if (Spelling.IsValid() && !Candidates.Contains(Spelling.ToSharedRef()))
			{
				Candidates.Add(Spelling.ToSharedRef());
			}
		}
	}

	CodeModel.ClassAboutToChangeEvent.Broadcast(OldVersePath);
	for (const TSharedRef<FVerseCodeModelClass>& Candidate : Candidates)
	{
		if (&Candidate.Get() != &Class)
		{
			CodeModel.ClassAboutToChangeEvent.Broadcast(Candidate->GetVersePath());
		}
	}

	CodeModel.RekeyClassInstance(OldVersePath, NewVersePath);
	UE::VerseCodeModel::Private::RenameClassReferencesIn(Class, OldVersePath, NewVersePath);

	// Recorded by compiled path, which is what the writer resolves the compiled declarations by. Renamed back to it,
	// there is nothing left to respell.
	const UE::Core::FVersePath ProgramVersePath = UE::VerseCodeModel::Private::GetProgramVersePath(Class);
	TSet<UE::Core::FVersePath>& Targets = RenamePropagationTargets.FindOrAdd(NewVersePath);
	for (const TSharedRef<FVerseCodeModelClass>& Candidate : Candidates)
	{
		if (&Candidate.Get() == &Class)
		{
			continue;
		}

		const bool bRespelled = UE::VerseCodeModel::Private::RenameClassReferencesIn(*Candidate, OldVersePath, NewVersePath);
		if (bIsOwnSourceVersePath)
		{
			FModelBuilder::RemoveRenamedReference(*Candidate, ProgramVersePath);
		}
		else if (bRespelled && !bIsAdded)
		{
			FModelBuilder::AddRenamedReference(*Candidate, ProgramVersePath);
		}

		if (bRespelled)
		{
			Targets.Add(Candidate->GetVersePath());
			CodeModel.EventApi.NotifyModelEdited(Candidate->GetVersePath());
		}
	}

	CodeModel.ClassRenamedEvent.Broadcast(OldVersePath, NewVersePath);
	CodeModel.EventApi.NotifyModelEdited(NewVersePath);
	return NewVersePath;
}

FVerseCodeModelResult FVerseCodeModelRenames::CanRenameMember(const FVerseCodeModelScope& Scope, const FVerseCodeModelMember& Member, FName NewName) const
{
	TArray<TSharedPtr<FVerseCodeModelClass>> Implementors;
	FindImplementorClasses(Scope, Implementors);

	for (const TSharedPtr<FVerseCodeModelClass>& Implementor : Implementors)
	{
		// Own members only: every implementor inherits the renamed member, so under its new name the full
		// lookup would always answer yes.
		if (Implementor->IsNameDeclared(NewName, EVerseCodeModelFieldFilter::Own))
		{
			return FVerseCodeModelResult::Refused(FText::Format(LOCTEXT("ImplementorDeclaresName", "'{0}' already declares '{1}'."), Implementor->GetVersePath().AsText(), FText::FromName(NewName)));
		}
	}

	return FVerseCodeModelResult::Ok();
}

void FVerseCodeModelRenames::PropagateMemberRename(const FVerseCodeModelScope& Scope, const FVerseCodeModelMember& Member, FName OldName)
{
	using UE::VerseCodeModel::FModelBuilder;

	TArray<TSharedPtr<FVerseCodeModelClass>> Implementors;
	FindImplementorClasses(Scope, Implementors);

	// The classes whose source spells the name are opened before anything changes, so that a body using the member is
	// respelled whoever holds it, and so that each is announced before it is touched.
	const UE::Core::FVersePath MemberProgramVersePath = UE::VerseCodeModel::Private::GetProgramVersePath(Member);
	const bool bIsBuilt = Member.GetSourceVersePath().IsValid() && CodeModel.IsProgramAvailable();
	UE_CLOGF(Member.GetSourceVersePath().IsValid() && !bIsBuilt, LogVerseCodeModel, Log,
		"There is no sound program to find the uses of '%ls' in, so the bodies the classes keep from their source are not respelled by this rename.", *MemberProgramVersePath);
	TSet<UE::Core::FVersePath> SpellingVersePaths;
	if (bIsBuilt)
	{
		TArray<UE::Core::FVersePath> SpellingProgramVersePaths;
		CodeModel.Reader->GatherClassesSpellingName(GetVersePathLeaf(MemberProgramVersePath), SpellingProgramVersePaths);
		for (const UE::Core::FVersePath& SpellingProgramVersePath : SpellingProgramVersePaths)
		{
			if (const TSharedPtr<FVerseCodeModelClass> Spelling = CodeModel.FindClass(FromProgramVersePath(SpellingProgramVersePath)).Pin())
			{
				SpellingVersePaths.Add(Spelling->GetVersePath());
			}
		}
	}

	// Over a copy: a listener's snapshot may extract a supertype into ClassInstances.
	TArray<TSharedRef<FVerseCodeModelClass>> Instances;
	CodeModel.ClassInstances.GenerateValueArray(Instances);
	for (const TSharedRef<FVerseCodeModelClass>& Instance : Instances)
	{
		if (&Instance.Get() != &Scope)
		{
			CodeModel.ClassAboutToChangeEvent.Broadcast(Instance->GetVersePath());
		}
	}

	TSet<UE::Core::FVersePath>& Targets = RenamePropagationTargets.FindOrAdd(Scope.GetVersePath());

	// A worklist rather than one pass: an override points at the nearest overridden declaration, which may
	// itself be an override renamed later in the list.
	TArray<const FVerseCodeModelMember*> Renamed;
	Renamed.Add(&Member);
	for (int32 Index = 0; Index < Renamed.Num(); ++Index)
	{
		for (const TSharedPtr<FVerseCodeModelClass>& Implementor : Implementors)
		{
			for (const TSharedRef<FVerseCodeModelMember>& Override : Implementor->RenameOverridesOf(*Renamed[Index], OldName, Member.GetName()))
			{
				Renamed.Add(&Override.Get());
				Targets.Add(Implementor->GetVersePath());
			}
		}
	}

	TArray<UE::Core::FVersePath> TypeVersePaths;
	TypeVersePaths.Add(Scope.GetVersePath());
	for (const TSharedPtr<FVerseCodeModelClass>& Implementor : Implementors)
	{
		TypeVersePaths.Add(Implementor->GetVersePath());
	}

	for (const TSharedRef<FVerseCodeModelClass>& Instance : Instances)
	{
		for (const TSharedRef<FVerseCodeModelField>& Field : Instance->GetMutableFields())
		{
			const TSharedPtr<FVerseCodeModelValue> Value = Field->GetMutableValue().Pin();
			if (Value.IsValid() && UE::VerseCodeModel::Private::RenameArchetypeMembers(*Value, TypeVersePaths, OldName, Member.GetName()) && &Instance.Get() != &Scope)
			{
				Targets.Add(Instance->GetVersePath());
			}
		}
	}

	// The uses in bodies: the member's own path and each renamed override's, before and after.
	TMap<UE::Core::FVersePath, UE::Core::FVersePath> RenamedPaths;
	for (const FVerseCodeModelMember* RenamedMember : Renamed)
	{
		RenamedPaths.Add(UE::VerseCodeModel::Private::MakeChildVersePath(GetVersePathParent(RenamedMember->GetVersePath()), OldName.ToString()), RenamedMember->GetVersePath());
	}

	const FVerseCodeModelFunction* MemberFunction = CastNode<FVerseCodeModelFunction>(&Member);
	const FString Signature = MemberFunction != nullptr ? MemberFunction->GetSignature() : FString();
	const bool bIsSourceName = Member.GetName().ToString().Equals(GetVersePathLeaf(MemberProgramVersePath), ESearchCase::CaseSensitive);
	for (const TSharedRef<FVerseCodeModelClass>& Instance : Instances)
	{
		const bool bIsOwner = &Instance.Get() == &Scope;
		bool bRespelled = false;

		// The save respells kept declarations where the program resolved a name to the member; the model's texts take the
		// same spelling now. Only a class whose source spells the name can hold such a use.
		if (SpellingVersePaths.Contains(Instance->GetVersePath()) && UE::VerseCodeModel::FWriter::KeptDeclarationsUseMember(*CodeModel.Reader, Instance.Get(), MemberProgramVersePath, Signature))
		{
			if (bIsSourceName)
			{
				FModelBuilder::RemoveRenamedReference(Instance.Get(), MemberProgramVersePath);
			}
			else if (!bIsOwner)
			{
				FModelBuilder::AddRenamedReference(Instance.Get(), MemberProgramVersePath);
			}

			UE::VerseCodeModel::FWriter::RespellKeptBodies(*CodeModel.Reader, Instance.Get(), RenamedPaths, OldName.ToString(), Member.GetName().ToString());
			bRespelled = true;
		}

		const bool bBareNamesAreMembers = bIsOwner || Implementors.Contains(Instance);
		for (const TSharedRef<FVerseCodeModelFunction>& Function : Instance->GetMutableFunctions())
		{
			if (FModelBuilder::GetMemberWriteIntent(*Function) != EVerseCodeModelWriteIntent::Keep)
			{
				bRespelled |= UE::VerseCodeModel::Private::RespellEditedBody(*Function, RenamedPaths, OldName, Member.GetName(), bBareNamesAreMembers);
			}
		}
		for (const TSharedRef<FVerseCodeModelBlockClause>& BlockClause : Instance->GetMutableBlockClauses())
		{
			if (BlockClause->GetWriteIntent() != EVerseCodeModelWriteIntent::Keep)
			{
				bRespelled |= UE::VerseCodeModel::Private::RespellEditedBody(*BlockClause, RenamedPaths, OldName, Member.GetName(), bBareNamesAreMembers);
			}
		}

		if (bRespelled && !bIsOwner)
		{
			Targets.Add(Instance->GetVersePath());
		}
	}
}

void FVerseCodeModelRenames::RecordRenameDependent(const FVerseCodeModelMember& Member, const FVerseCodeModelClass& Dependent)
{
	// Up the override chain to a compiled declaration: a requested override has none of its own and spells the name
	// of whatever it overrides.
	const FVerseCodeModelMember* Current = &Member;
	while (Current != nullptr)
	{
		const UE::Core::FVersePath SourceVersePath = Current->GetSourceVersePath();
		if (SourceVersePath.IsValid())
		{
			if (SourceVersePath != Current->GetVersePath())
			{
				RenamePropagationTargets.FindOrAdd(GetVersePathParent(Current->GetVersePath())).Add(Dependent.GetVersePath());
			}

			return;
		}

		const UE::Core::FVersePath& OverriddenVersePath = Current->GetOverriddenVersePath();
		if (!OverriddenVersePath.IsValid())
		{
			// A member added to the model that overrides nothing, as asset reflection declares a material's parameters:
			// never compiled, so the chain ends here with no rename to follow.
			return;
		}

		if (const FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(Current))
		{
			Current = CodeModel.FindFunction(OverriddenVersePath, Function->GetSignature()).Pin().Get();
		}
		else
		{
			Current = CodeModel.FindField(OverriddenVersePath).Pin().Get();
		}
	}
}

#undef LOCTEXT_NAMESPACE
