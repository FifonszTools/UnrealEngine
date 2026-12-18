// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBodyOwner.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"

#define UE_API VERSECODEMODEL_API

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

/**
 * A `block:` clause of a class body: statements run when an instance is created, in the order the class lists its block
 * clauses. It has no name and no Verse path: its position among them is its identity, and how a build's refresh finds
 * its node again. Where it sits among the fields and functions is not part of the model.
 *
 * Its parent node is the class whose list holds it; null once taken out.
 */
class FVerseCodeModelBlockClause : public FVerseCodeModelNode, public FVerseCodeModelBodyOwner
{
private:
	struct FPrivateToken
	{
		explicit FPrivateToken() = default;
	};

public:
	static constexpr EVerseCodeModelNodeKind StaticKind = EVerseCodeModelNodeKind::BlockClause;

	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return InTestedKind == StaticKind; }

	FVerseCodeModelBlockClause(FPrivateToken, FString InBodyText);

	UE_API virtual ~FVerseCodeModelBlockClause() override;

	UE_NONCOPYABLE(FVerseCodeModelBlockClause)

	virtual EVerseCodeModelNodeKind GetNodeKind() const override { return StaticKind; }

	/** The body's statements as text, at no indentation, as the model has it. */
	const FString& GetBodyText() const { return BodyText; }

	/**
	 * Replaces the body as text: statements at no indentation, or nothing for an empty block. GetBody then hands out a
	 * tree read from this text. Text equal to the current body changes nothing, and text that reads as the source's body
	 * does leaves the clause with nothing to write.
	 *
	 * @return False, with the reason logged and nothing changed, for a clause no class holds and for text the parser refuses
	 */
	UE_API bool SetBodyText(const FString& NewBodyText);

	/** The clause's position among the block clauses of its class, as the model has it; INDEX_NONE for a clause no class holds. */
	UE_API int32 GetIndex() const;

	/** Keep for a clause the source has, Rewrite while its body differs from the source's, Insert for one it lacks. Never Remove: a clause taken out leaves the list. */
	EVerseCodeModelWriteIntent GetWriteIntent() const { return WriteIntent; }

	/** Whether the next save has anything to write for the clause: its body, or its place among the block clauses. */
	UE_API virtual bool IsModified() const override;

	UE_API virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const override;

	/** The implied Body slot, for the body; unset for anything else. */
	UE_API virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const override;

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	virtual const FVerseCodeModelNode& GetOwnerNode() const override { return *this; }

	virtual FString GetOwnerDisplayName() const override;

	virtual UE::Core::FVersePath GetAccessContextProgramVersePath() const override;

	virtual const FString& GetOwnedBodyText() const override { return BodyText; }

	virtual bool IsOwnerRemoved() const override { return GetParentNode() == nullptr; }

	virtual bool DeclaresBody() const override { return true; }

	virtual TSharedPtr<FVerseCodeModelBlockExpr> ReadBodyFromText() const override;

	virtual bool ApplyRenderedBodyText(const FString& RenderedBodyText) override;

	FString BodyText;

	/** Which of the source's block clauses this one was read from, counted from the first; INDEX_NONE for one the source does not have. */
	int32 SourceIndex = INDEX_NONE;

	EVerseCodeModelWriteIntent WriteIntent = EVerseCodeModelWriteIntent::Keep;
};

#undef UE_API
