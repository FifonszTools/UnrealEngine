// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Templates/SharedPointer.h"

namespace uLang
{
class CExprCodeBlock;
class CExpressionBase;
class CFunction;
class CSemanticProgram;
}

namespace Verse::Vst
{
struct Node;
}

namespace UE::VerseCodeModel
{

/**
 * Does what only extraction may do to an expression: set the text and comments read off the syntax tree, and empty a
 * block that was only ever a container. Private to the module by this header being Private, like FModelBuilder.
 */
struct FExprBuilder
{
	static void SetSourceText(FVerseCodeModelExpr& Expr, FString Text)
	{
		Expr.SourceText = MoveTemp(Text);
	}

	static void SetPrefixComment(FVerseCodeModelExpr& Expr, FString Comment)
	{
		Expr.PrefixComment = MoveTemp(Comment);
	}

	/** Empties a block that was only ever a container, handing its statements over detached. */
	static TArray<TSharedRef<FVerseCodeModelExpr>> TakeStatements(FVerseCodeModelBlockExpr& Block)
	{
		for (const TSharedRef<FVerseCodeModelExpr>& Statement : Block.Statements)
		{
			Block.Detach(*Statement);
		}
		return MoveTemp(Block.Statements);
	}

	static FString& GetMutableSourceText(FVerseCodeModelExpr& Expr)
	{
		return Expr.SourceText;
	}

	// Respellings after a rename, outside Edit: the node stays unmodified, so it keeps rendering its respelled source text
	// and its referent stays resolved.
	static void RenameReferent(FVerseCodeModelIdentifierExpr& Identifier, FName NewName, UE::Core::FVersePath NewVersePath)
	{
		Identifier.Name = NewName;
		Identifier.ReferentVersePath = MoveTemp(NewVersePath);
	}

	static void RenameArchetypeType(FVerseCodeModelArchetypeExpr& Archetype, FString NewTypeText, UE::Core::FVersePath NewVersePath)
	{
		Archetype.TypeText = MoveTemp(NewTypeText);
		Archetype.TypeVersePath = MoveTemp(NewVersePath);
	}

	static void RenameDefinitionDeclaredType(FVerseCodeModelDefinitionExpr& Definition, FString NewTypeText)
	{
		Definition.DeclaredTypeText = MoveTemp(NewTypeText);
	}

	static void RenameCallee(FVerseCodeModelInvocationExpr& Invocation, UE::Core::FVersePath NewVersePath)
	{
		Invocation.CalleeVersePath = MoveTemp(NewVersePath);
	}

	/**
	 * Has Target, a tree a build read, follow a rename of OldName to NewName: Respelled is the same body read from its
	 * respelled syntax. Where the two pair up, Target takes Respelled's text and names; where they do not, a name is
	 * respelled by its referent. Not an edit: no node becomes modified.
	 *
	 * @param RenamedPaths	The members the rename moved, old path to new.
	 */
	static void AdoptSpelling(
		FVerseCodeModelExpr& Target,
		const FVerseCodeModelExpr* Respelled,
		const TMap<UE::Core::FVersePath, UE::Core::FVersePath>& RenamedPaths,
		const FString& OldName,
		const FString& NewName);
};

/** Reads the body of a function or of a block clause into an owned expression tree: from the compiled program, or from syntax alone. */
struct FBodyExtractor
{
	/** The body of Function as a tree, structure from the semantic AST and text from the syntax tree, or null for a declaration without one. */
	static TSharedPtr<FVerseCodeModelBlockExpr> ExtractBody(const uLang::CSemanticProgram& Program, const uLang::CFunction& Function);

	/**
	 * The body of a parsed declaration as a tree, from syntax alone: the same kinds as ExtractBody gives, with no
	 * referent resolved, and a fallible cast reading as a call, which is all the syntax says. Null for a declaration
	 * without a body.
	 */
	static TSharedPtr<FVerseCodeModelBlockExpr> ExtractBodyVst(const Verse::Vst::Node& DeclarationVst);

	/** The body of a block clause's syntax as a tree, as ExtractBodyVst reads a function's. */
	static TSharedPtr<FVerseCodeModelBlockExpr> ExtractBlockClauseBodyVst(const Verse::Vst::Node& BlockClauseVst);

	/**
	 * One expression of the compiled program as a tree, read as a body's expressions are: structure and referents from the
	 * semantic AST, text from the syntax tree. What a field's initializer the catalog has no value for is held as.
	 */
	static TSharedRef<FVerseCodeModelExpr> ExtractExpression(const uLang::CSemanticProgram& Program, const uLang::CExpressionBase& Expression);

	/** One expression of a parsed syntax tree, from syntax alone, as ExtractBodyVst reads a body's: no referent resolved. */
	static TSharedRef<FVerseCodeModelExpr> ExtractExpressionVst(const Verse::Vst::Node& ExpressionVst);

	/** The body of a class's block clause as a tree, as ExtractBody reads a function's. */
	static TSharedRef<FVerseCodeModelBlockExpr> ExtractBlockClauseBody(const uLang::CSemanticProgram& Program, const uLang::CExprCodeBlock& BlockClause);

	/** Text parsed as a body's statements, as one tree from syntax alone: an empty block for empty text, null for text the parser refuses. */
	static TSharedPtr<FVerseCodeModelBlockExpr> ExtractBodyFromText(const FString& BodyText);

	/** Text parsed as the statements of a body, each as a detached tree. False, with the reason logged, for text the parser refuses. */
	static bool ExtractStatementsFromText(const FString& Text, TArray<TSharedRef<FVerseCodeModelExpr>>& OutStatements);
};

} // namespace UE::VerseCodeModel
