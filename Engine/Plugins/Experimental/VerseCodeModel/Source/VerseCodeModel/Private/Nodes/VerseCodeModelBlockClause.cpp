// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelBlockClause.h"

#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Read/VerseCodeModelExtractBody.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "Write/VerseCodeModelWrite.h"
#include "uLang/Syntax/VstNode.h"

FVerseCodeModelBlockClause::FVerseCodeModelBlockClause(FPrivateToken, FString InBodyText)
	: BodyText(MoveTemp(InBodyText))
{
}

FVerseCodeModelBlockClause::~FVerseCodeModelBlockClause() = default;

int32 FVerseCodeModelBlockClause::GetIndex() const
{
	const FVerseCodeModelClass* Owner = CastNode<FVerseCodeModelClass>(GetParentNode());
	return Owner != nullptr ? UE::VerseCodeModel::FModelBuilder::FindBlockClauseIndex(*Owner, *this) : INDEX_NONE;
}

bool FVerseCodeModelBlockClause::IsModified() const
{
	return WriteIntent != EVerseCodeModelWriteIntent::Keep || SourceIndex != GetIndex();
}

void FVerseCodeModelBlockClause::GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const
{
	if (const TSharedPtr<const FVerseCodeModelBlockExpr> Current = GetBody().Pin())
	{
		OutChildren.Add(Current.Get());
	}
}

TOptional<FVerseCodeModelNodeStep> FVerseCodeModelBlockClause::GetStepTo(const FVerseCodeModelNode& Child) const
{
	// Not through GetBody: a path walk reaches here holding the child raw, and reading the tree again would free a
	// stale one under it.
	if (&Child != GetHeldBody() || !IsBodyCurrent())
	{
		return TOptional<FVerseCodeModelNodeStep>();
	}

	FVerseCodeModelNodeStep Step;
	Step.Slot = UE::VerseCodeModel::Slots::Body;
	Step.bImplied = true;
	return Step;
}

FString FVerseCodeModelBlockClause::GetOwnerDisplayName() const
{
	const FVerseCodeModelClass* Owner = CastNode<FVerseCodeModelClass>(GetParentNode());
	return Owner != nullptr
		? FString::Printf(TEXT("block clause %d of %s"), GetIndex(), *Owner->GetVersePath().ToString())
		: FString(TEXT("a block clause no class holds"));
}

UE::Core::FVersePath FVerseCodeModelBlockClause::GetAccessContextProgramVersePath() const
{
	const FVerseCodeModelClass* Owner = CastNode<FVerseCodeModelClass>(GetParentNode());
	return Owner != nullptr ? UE::VerseCodeModel::Private::GetProgramVersePath(*Owner) : UE::Core::FVersePath();
}

TSharedPtr<FVerseCodeModelBlockExpr> FVerseCodeModelBlockClause::ReadBodyFromText() const
{
	return UE::VerseCodeModel::FBodyExtractor::ExtractBodyFromText(BodyText);
}

bool FVerseCodeModelBlockClause::SetBodyText(const FString& NewBodyText)
{
	namespace Private = UE::VerseCodeModel::Private;

	if (GetParentNode() == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "The block clause is held by no class, so its body cannot change.");
		return false;
	}

	TOptional<FString> PrintedBodyText = Private::MakeBlockClauseBodyText(NewBodyText);
	if (!PrintedBodyText.IsSet())
	{
		UE_LOGF(LogVerseCodeModel, Log, "The text is not the body of a block clause, so %ls keeps its own.", *GetOwnerDisplayName());
		return false;
	}

	// The same body is not an edit. Compared as text too: a reprint could hide a difference in comments.
	const TOptional<FString> CurrentBodyText = Private::MakeBlockClauseBodyText(BodyText);
	if (CurrentBodyText.IsSet() && CurrentBodyText.GetValue() == PrintedBodyText.GetValue() && Private::StripIndentation(BodyText) == Private::StripIndentation(NewBodyText))
	{
		return true;
	}

	BodyText = MoveTemp(PrintedBodyText.GetValue());
	// Let go now rather than on the next read: a node still held from the tree then has no parent and no path, instead
	// of a parent that answers for text it no longer stands for.
	DropStaleBody();
	if (WriteIntent == EVerseCodeModelWriteIntent::Keep)
	{
		WriteIntent = EVerseCodeModelWriteIntent::Rewrite;
	}

	// A body that reads as the source's does is not left as an edit to write.
	UE::VerseCodeModel::FWriter::KeepBlockClauseDeclaredAsSource(*this);
	return true;
}

bool FVerseCodeModelBlockClause::ApplyRenderedBodyText(const FString& RenderedBodyText)
{
	return SetBodyText(RenderedBodyText);
}
