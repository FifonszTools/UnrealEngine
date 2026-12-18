// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"

#define UE_API VERSECODEMODEL_API

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

class FVerseCodeModelArchetypeExpr;
class FVerseCodeModelBlockExpr;
class FVerseCodeModelExpr;
class FVerseCodeModelIdentifierExpr;
class FVerseCodeModelNode;

/**
 * What a function and a block clause share: a statement body, as text and as a tree, and the scope its expressions
 * resolve in. Not a node: the function or block clause derives from this beside its node base.
 */
class FVerseCodeModelBodyOwner
{
public:
	UE_NONCOPYABLE(FVerseCodeModelBodyOwner)

	UE_API virtual ~FVerseCodeModelBodyOwner();

	/** The function or block clause whose body Node is in, Node itself included; null for a node in no body. */
	UE_API static const FVerseCodeModelBodyOwner* FindBodyOwner(const FVerseCodeModelNode& Node);

	UE_API const FVerseCodeModelNode& GetBodyOwnerNode() const;

	/**
	 * The body as a tree. After a build it is the build's: structure from the semantic AST, with referents, each
	 * node's text from the syntax tree. After the body text changed, whether by SetBodyText, by a function's
	 * SetDeclarationText, by an import or by undo, it is read from the text alone: the same kinds, with no referent
	 * resolved until the next build. An edit through the tree's own mutators keeps the tree and re-renders the text.
	 * Null for a declaration without a body (a function Missing or Native), for one removed, and for text the parser
	 * refuses.
	 */
	UE_API TWeakPtr<const FVerseCodeModelBlockExpr> GetBody() const;

	/** GetBody, for an edit through the expression mutators. */
	UE_API TWeakPtr<FVerseCodeModelBlockExpr> GetMutableBody();

	/**
	 * Verse text as a detached subtree, to insert with the block and invocation mutators: one statement or expression
	 * as its own node, several statements as a Block of them. No referent is resolved. Null, with the reason logged,
	 * for text the parser refuses or for empty text.
	 */
	UE_API TSharedPtr<FVerseCodeModelExpr> ParseExpr(const FString& Text) const;

	/**
	 * Verse text as the statements it spells, each a detached tree, in order; none for empty text. False, with the
	 * reason logged, for text the parser refuses.
	 */
	UE_API bool ParseStatements(const FString& Text, TArray<TSharedRef<FVerseCodeModelExpr>>& OutStatements) const;

	/**
	 * Whether this body may read the definition at TargetVersePath: FVerseCodeModelValidation::CanRead from the
	 * function, or from the class of the block clause. Refused, with the reason, for a body no class holds.
	 */
	UE_API FVerseCodeModelAccessCheck CanRead(const UE::Core::FVersePath& TargetVersePath) const;

	/** Whether this body may construct the class or struct at TypeVersePath: FVerseCodeModelValidation::CanConstruct, from where CanRead checks. */
	UE_API FVerseCodeModelAccessCheck CanConstruct(const UE::Core::FVersePath& TypeVersePath) const;

	/**
	 * A detached identifier naming the definition at DefinitionVersePath as this body spells it (see
	 * FVerseCodeModelText::SpellReference); `A.B` is B read through A. A target the program lacks gets its simple name.
	 * No referent is set until the next build.
	 *
	 * @return Null, with the reason logged, when CanRead refuses the target or no name reaches it from here
	 */
	UE_API TSharedPtr<FVerseCodeModelIdentifierExpr> MakeIdentifier(const UE::Core::FVersePath& DefinitionVersePath) const;

	/**
	 * A detached `type{}` for the class or struct at TypeVersePath, spelled as MakeIdentifier would, with no arguments:
	 * add them with SetArgument. No type path is set until the next build.
	 *
	 * @return Null, with the reason logged, when CanConstruct refuses the type or no name reaches it from here
	 */
	UE_API TSharedPtr<FVerseCodeModelArchetypeExpr> MakeArchetype(const UE::Core::FVersePath& TypeVersePath) const;

protected:
	FVerseCodeModelBodyOwner() = default;

	virtual const FVerseCodeModelNode& GetOwnerNode() const = 0;

	/** What logs call the owner. */
	virtual FString GetOwnerDisplayName() const = 0;

	/** The path access is checked from, as the program has it: the function's, or the block clause's class's. */
	virtual UE::Core::FVersePath GetAccessContextProgramVersePath() const = 0;

	virtual const FString& GetOwnedBodyText() const = 0;

	/** Whether the owner is on its way out of its class, so that it hands out no body. */
	virtual bool IsOwnerRemoved() const = 0;

	virtual bool DeclaresBody() const = 0;

	/** The tree of the body text as it stands, read from syntax alone; null for text the parser refuses. */
	virtual TSharedPtr<FVerseCodeModelBlockExpr> ReadBodyFromText() const = 0;

	/** Takes text rendered from the tree as the body, validated as text a client wrote; false, with nothing changed, when it is refused. */
	virtual bool ApplyRenderedBodyText(const FString& RenderedBodyText) = 0;

	/** Takes InBody as the tree of the body text as it stands now. */
	UE_API void SetBody(TSharedPtr<FVerseCodeModelBlockExpr> InBody) const;

	/** Lets go of a tree the body text moved on from, at once rather than on the next read. */
	UE_API void DropStaleBody() const;

	/** Whether the held tree is the tree of the body as it stands: declared with a body, not removed, and the text not moved on. */
	UE_API bool IsBodyCurrent() const;

	/** The tree held, whether GetBody hands it out or withholds it. */
	const FVerseCodeModelBlockExpr* GetHeldBody() const { return Body.Get(); }

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	/** Reads the tree from the body text when the text has moved on from the tree. */
	void SyncBody() const;

	/**
	 * Renders the tree as the body text and validates it; false, with nothing changed, when the parser refuses it or
	 * when the text moved on from the tree, so that a tree still held from before a text edit cannot write over it.
	 */
	bool HandleBodyEdited();

	/** The tree of BodyTextOfTree; see GetBody for when it is handed out. Read on demand, so set through a const path. */
	mutable TSharedPtr<FVerseCodeModelBlockExpr> Body;

	/** The body text Body was extracted from or last rendered to; a different owned body text means the tree is behind. */
	mutable FString BodyTextOfTree;
};

#undef UE_API
