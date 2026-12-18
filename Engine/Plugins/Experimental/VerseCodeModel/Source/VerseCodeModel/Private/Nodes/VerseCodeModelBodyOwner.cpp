// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelBodyOwner.h"

#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Read/VerseCodeModelExtractBody.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelLog.h"

FVerseCodeModelBodyOwner::~FVerseCodeModelBodyOwner()
{
	// Not through SetBody, which asks the derived owner for its text: that part is already gone.
	if (Body.IsValid())
	{
		UE::VerseCodeModel::FModelBuilder::SetBodyParent(*Body, nullptr);
	}
}

const FVerseCodeModelBodyOwner* FVerseCodeModelBodyOwner::FindBodyOwner(const FVerseCodeModelNode& Node)
{
	for (const FVerseCodeModelNode* Current = &Node; Current != nullptr; Current = Current->GetParentNode())
	{
		if (const FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(Current))
		{
			return Function;
		}
		if (const FVerseCodeModelBlockClause* BlockClause = CastNode<FVerseCodeModelBlockClause>(Current))
		{
			return BlockClause;
		}
	}

	return nullptr;
}

const FVerseCodeModelNode& FVerseCodeModelBodyOwner::GetBodyOwnerNode() const
{
	return GetOwnerNode();
}

TWeakPtr<const FVerseCodeModelBlockExpr> FVerseCodeModelBodyOwner::GetBody() const
{
	if (IsOwnerRemoved())
	{
		return nullptr;
	}

	SyncBody();
	return Body;
}

TWeakPtr<FVerseCodeModelBlockExpr> FVerseCodeModelBodyOwner::GetMutableBody()
{
	if (IsOwnerRemoved())
	{
		return nullptr;
	}

	SyncBody();
	return Body;
}

bool FVerseCodeModelBodyOwner::ParseStatements(const FString& Text, TArray<TSharedRef<FVerseCodeModelExpr>>& OutStatements) const
{
	return UE::VerseCodeModel::FBodyExtractor::ExtractStatementsFromText(Text, OutStatements);
}

TSharedPtr<FVerseCodeModelExpr> FVerseCodeModelBodyOwner::ParseExpr(const FString& Text) const
{
	TArray<TSharedRef<FVerseCodeModelExpr>> Statements;
	if (!ParseStatements(Text, Statements))
	{
		return nullptr;
	}
	if (Statements.IsEmpty())
	{
		UE_LOGF(LogVerseCodeModel, Log, "The text spells no statement.");
		return nullptr;
	}

	if (Statements.Num() == 1)
	{
		return MoveTemp(Statements[0]);
	}
	return FVerseCodeModelExpr::Make<FVerseCodeModelBlockExpr>(MoveTemp(Statements));
}

static const FVerseCodeModelValidation* FindOwnerValidation(const FVerseCodeModelNode& OwnerNode)
{
	const FVerseCodeModelScope* OwnerScope = OwnerNode.GetOwningScope();
	return OwnerScope != nullptr ? &OwnerScope->GetCodeModel()->Validation() : nullptr;
}

static FVerseCodeModelAccessCheck RefuseUnowned(const FString& OwnerDisplayName)
{
	FVerseCodeModelAccessCheck Refused;
	Refused.Reason = FString::Printf(TEXT("'%s' is held by no module or class, so access from it cannot be checked."), *OwnerDisplayName);
	return Refused;
}

FVerseCodeModelAccessCheck FVerseCodeModelBodyOwner::CanRead(const UE::Core::FVersePath& TargetVersePath) const
{
	const FVerseCodeModelValidation* Validation = FindOwnerValidation(GetOwnerNode());
	return Validation != nullptr ? Validation->CanRead(GetAccessContextProgramVersePath(), TargetVersePath) : RefuseUnowned(GetOwnerDisplayName());
}

FVerseCodeModelAccessCheck FVerseCodeModelBodyOwner::CanConstruct(const UE::Core::FVersePath& TypeVersePath) const
{
	const FVerseCodeModelValidation* Validation = FindOwnerValidation(GetOwnerNode());
	return Validation != nullptr ? Validation->CanConstruct(GetAccessContextProgramVersePath(), TypeVersePath) : RefuseUnowned(GetOwnerDisplayName());
}

/** Unset, with the reason logged, when Access refused. A target the program lacks is spelled by its simple name for the next build to judge. */
static TOptional<FString> SpellFromOwner(const FVerseCodeModelNode& OwnerNode, const FString& OwnerDisplayName, const UE::Core::FVersePath& VersePath, const FVerseCodeModelAccessCheck& Access)
{
	if (!Access.bAllowed)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' cannot be named in '%ls': %ls", *VersePath, *OwnerDisplayName, *Access.Reason);
		return TOptional<FString>();
	}

	const FVerseCodeModelScope& OwnerScope = *OwnerNode.GetOwningScope();
	const FVerseCodeModel& CodeModel = *OwnerScope.GetCodeModel();

	// Unverified also covers a generated context reading a target the program has, which spells like any other.
	if (Access.bUnverified && !CodeModel.Program().HasVersePath(VersePath))
	{
		return GetVersePathLeaf(VersePath);
	}

	const TOptional<FString> Spelling = CodeModel.Text().SpellReference(VersePath, OwnerScope.GetVersePath());
	// A generated context before the first build has no enclosing scope in the program to spell from.
	if (!Spelling.IsSet() && Access.bUnverified)
	{
		return GetVersePathLeaf(VersePath);
	}
	return Spelling;
}

TSharedPtr<FVerseCodeModelIdentifierExpr> FVerseCodeModelBodyOwner::MakeIdentifier(const UE::Core::FVersePath& DefinitionVersePath) const
{
	const TOptional<FString> Spelling = SpellFromOwner(GetOwnerNode(), GetOwnerDisplayName(), DefinitionVersePath, CanRead(DefinitionVersePath));
	if (!Spelling.IsSet())
	{
		return nullptr;
	}

	TArray<FString> Names;
	Spelling->ParseIntoArray(Names, TEXT("."));
	TSharedPtr<FVerseCodeModelIdentifierExpr> Identifier;
	for (const FString& Part : Names)
	{
		Identifier = FVerseCodeModelExpr::Make<FVerseCodeModelIdentifierExpr>(FName(*Part), TSharedPtr<FVerseCodeModelExpr>(Identifier));
	}
	return Identifier;
}

TSharedPtr<FVerseCodeModelArchetypeExpr> FVerseCodeModelBodyOwner::MakeArchetype(const UE::Core::FVersePath& TypeVersePath) const
{
	const TOptional<FString> Spelling = SpellFromOwner(GetOwnerNode(), GetOwnerDisplayName(), TypeVersePath, CanConstruct(TypeVersePath));
	if (!Spelling.IsSet())
	{
		return nullptr;
	}

	return FVerseCodeModelExpr::Make<FVerseCodeModelArchetypeExpr>(UE::Core::FVersePath(), Spelling.GetValue(), TArray<FVerseCodeModelArchetypeExpr::FArgument>());
}

void FVerseCodeModelBodyOwner::SyncBody() const
{
	if (!DeclaresBody())
	{
		if (Body.IsValid())
		{
			SetBody(nullptr);
		}
		return;
	}
	if (Body.IsValid() && BodyTextOfTree == GetOwnedBodyText())
	{
		return;
	}

	SetBody(ReadBodyFromText());
}

bool FVerseCodeModelBodyOwner::HandleBodyEdited()
{
	if (!IsBodyCurrent())
	{
		UE_LOGF(LogVerseCodeModel, Log, "The body text of '%ls' moved on from the tree being edited; read the body again first.", *GetOwnerDisplayName());
		return false;
	}

	// Taking the text drops a tree whose text moved on, as this one's just did: hold it and put it back as the new text's.
	const TSharedPtr<FVerseCodeModelBlockExpr> Tree = Body;
	if (!ApplyRenderedBodyText(Tree->ToVerseText()))
	{
		return false;
	}

	SetBody(Tree);
	return true;
}

void FVerseCodeModelBodyOwner::DropStaleBody() const
{
	if (Body.IsValid() && BodyTextOfTree != GetOwnedBodyText())
	{
		SetBody(nullptr);
	}
}

bool FVerseCodeModelBodyOwner::IsBodyCurrent() const
{
	return Body.IsValid() && !IsOwnerRemoved() && DeclaresBody() && BodyTextOfTree == GetOwnedBodyText();
}

void FVerseCodeModelBodyOwner::SetBody(TSharedPtr<FVerseCodeModelBlockExpr> InBody) const
{
	if (Body.IsValid())
	{
		UE::VerseCodeModel::FModelBuilder::SetBodyParent(*Body, nullptr);
	}

	Body = MoveTemp(InBody);
	BodyTextOfTree = GetOwnedBodyText();

	if (Body.IsValid())
	{
		UE::VerseCodeModel::FModelBuilder::SetBodyParent(*Body, &GetOwnerNode());
	}
}
