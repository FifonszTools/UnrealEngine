// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Write/VerseCodeModelSourceSplicer.h"
#include "Write/VerseCodeModelSourceText.h"

namespace Verse::Vst
{
struct Node;
struct Snippet;
}

namespace UE::VerseCodeModel
{

/**
 * Whether Source is the text Root was parsed from, as far as the tree can tell without parsing it again: every name
 * and literal of the tree is spelled in the text at its locus, and the text has no name or number between them
 * that the tree does not have.
 *
 * @param OutMismatch	When given and the answer is no, what was found not to match
 */
bool IsSourceOfSnippet(const FSourceText& Source, const Verse::Vst::Snippet& Root, FString* OutMismatch = nullptr);

/**
 * Whether two trees are the same syntax: the same nodes, spelled the same, wherever each is written. Not compared:
 * comments, whether a clause is written with braces, a colon or line breaks, and whether a lone value is held in a clause
 * or in parentheses.
 *
 * @param OutDifference	When given and the answer is no, the first node found to differ
 */
bool IsSameSyntax(const Verse::Vst::Node& Node, const Verse::Vst::Node& Other, FString* OutDifference = nullptr);

/**
 * Printed text with the characters outside ASCII that the printer wrote into strings as one `{0oXX}` escape per
 * UTF-8 byte written as themselves, which is how a source spells them.
 */
FString UnescapeNonAscii(const FString& Printed);

/**
 * Edits to a snippet's syntax tree written as edits to the text it was parsed from: each call names nodes of the
 * tree as parsed and the text to write, and changes nothing but the span that edit needs. New text is laid out as
 * what it lands beside is: its indentation, its line breaks, its separators.
 *
 * A call returns false, with the reason kept for GetFailureReason, for an edit it cannot place for certain. Nothing
 * is to be applied after that: the caller prints the file whole instead.
 */
class FSnippetSplicer
{
public:
	explicit FSnippetSplicer(const FSourceText& InSource);

	/** Not copied: it may refer to a text it holds itself. */
	FSnippetSplicer(const FSnippetSplicer&) = delete;
	FSnippetSplicer& operator=(const FSnippetSplicer&) = delete;

	/** Respells an identifier or a literal. For a string literal, NewText is the string's value. */
	bool ReplaceAtom(const Verse::Vst::Node& Atom, FStringView NewText);

	/** Writes `-` before a literal that has none. */
	bool AddNegation(const Verse::Vst::Node& Literal);

	/** Takes away the `-` a negated literal is written with. */
	bool RemoveNegation(const Verse::Vst::Node& Literal);

	/** Writes `<SpecifierText>` after the specifiers Name already has. For a Mutation node, after those of its `var`. */
	bool AppendSpecifier(const Verse::Vst::Node& Name, FStringView SpecifierText);

	/**
	 * Writes SpecifierText in the place of everything between the angle brackets of a specifier written with a module
	 * list, `<scoped{/a, /b}>`, given the node of the whole specifier.
	 */
	bool ReplaceSpecifier(const Verse::Vst::Node& Specifier, FStringView SpecifierText);

	/** Writes AttributeText, `@name` with its arguments if any, after the attributes Declaration already has. */
	bool AppendAttribute(const Verse::Vst::Node& Declaration, FStringView AttributeText);

	/** Writes `var` before a declared name, as `var<VarSpecifierText>` when it is not empty. */
	bool MakeVar(const Verse::Vst::Node& Name, FStringView VarSpecifierText = FStringView());

	/** Takes away the `var` of a declared name, given its Mutation node. */
	bool MakeValue(const Verse::Vst::Node& Mutation);

	/** Writes ` = ValueText` after a declaration that has no initializer. */
	bool AppendInitializer(const Verse::Vst::Node& Declaration, FStringView ValueText);

	/** Adds an argument to an archetype or an element to an array, given its macro: `type{...}`, `array{...}`. */
	bool AppendArgument(const Verse::Vst::Node& Macro, FStringView ArgumentText);

	/** Adds a member after those the class already declares, given its macro. DeclarationText is laid out with four spaces a level. */
	bool AppendMember(const Verse::Vst::Node& ClassMacro, FStringView DeclarationText);

	/** Adds supertypes after those the class already names, given its macro. */
	bool AppendSupertypes(const Verse::Vst::Node& ClassMacro, TConstArrayView<FString> Names);

	/**
	 * Replaces a node's text. NewText is laid out with four spaces a level.
	 *
	 * @param bWithComments	Also replaces the comments written with the node, which NewText then has to bring
	 */
	bool ReplaceNode(const Verse::Vst::Node& Node, FStringView NewText, bool bWithComments = false);

	/**
	 * ReplaceNode for PrintedText, a tree built or parsed elsewhere and printed: the characters outside ASCII that the
	 * printer escapes in strings are written as themselves.
	 */
	bool ReplaceNodeWith(const Verse::Vst::Node& Node, FStringView PrintedText);

	/**
	 * ReplaceNodeWith that also replaces the comments written with the node, for a tree printed with its own comments
	 * that takes the place of another instead of changing it.
	 */
	bool ReplaceNodeAndComments(const Verse::Vst::Node& Node, FStringView PrintedText);

	/** The text of a node of a tree made elsewhere, laid out with four spaces a level, with or without the comments above it. */
	using FPrintNode = TFunctionRef<FString(const Verse::Vst::Node& Node, bool bWithComments)>;

	/**
	 * Writes what New, a tree made elsewhere, differs from Old by, and nothing where the two are the same syntax: a
	 * node that differs in itself is replaced by New's printed, one that differs under its children is left to them,
	 * and the items a list lost or gained are removed or added among those it keeps. The comment above a node is
	 * written only when New has another, or has none where it could have one: on a line of its own.
	 *
	 * False, with no edit made and no failure kept, when the difference cannot be written or what it writes, parsed
	 * alone, is not the syntax of New: the caller replaces Old whole instead.
	 *
	 * @param OutIsPrintedWhole	Whether Old was replaced whole, for having no smaller difference that can be written
	 * @param OutReason	When the answer is false, why
	 */
	bool SpliceDiff(const Verse::Vst::Node& Old, const Verse::Vst::Node& New, FPrintNode Print, bool& bOutIsPrintedWhole, FString& OutReason);

	/** Takes a node out of what holds it: a member, a declaration, an argument, an element, a supertype, an attribute, a specifier. */
	bool RemoveNode(const Verse::Vst::Node& Node);

	/** Adds `using { ModulePath }` lines after those the snippet already has. */
	bool AppendUsings(const Verse::Vst::Snippet& Root, TConstArrayView<FString> ModulePaths);

	/** Adds a declaration after everything Root declares at its top level. DeclarationText is laid out with four spaces a level. */
	bool AppendTopLevelDeclaration(const Verse::Vst::Snippet& Root, FStringView DeclarationText);

	/**
	 * Whether the text every edit made so far lands in is the text its tree was parsed from, to the character: the
	 * lines of each definition of Root an edit is in are parsed again and compared with the tree.
	 *
	 * @param InOutVerified	The definitions of Root found so before, which are not parsed again; gains those found so now
	 */
	bool VerifyEditedText(const Verse::Vst::Snippet& Root, TSet<const Verse::Vst::Node*>& InOutVerified);

	/** The text with every edit made. False when the edits cannot be made together. */
	bool Apply(FString& OutText);

	/**
	 * Whether an edit made so far adds, removes or replaces something, where the others respell a name or a literal
	 * or add a word to a declaration. The caller parses what such edits wrote before it keeps it.
	 */
	bool ChangesStructure() const
	{
		return bChangesStructure;
	}

	const FString& GetFailureReason() const
	{
		return FailureReason;
	}

	/** What the edits made so far come to. */
	struct FStats
	{
		/** Complete once Apply has run: edits to lists become splices only then. */
		FSourceSplicer::FStats Splices;

		/** Definitions VerifyEditedText parsed again from their own lines. */
		int32 ReparsedDefinitionNum = 0;

		/** Whether VerifyEditedText parsed the whole text again. */
		bool bReparsedWholeText = false;
	};

	FStats GetStats() const
	{
		FStats Result = Stats;
		Result.Splices = Splicer.GetStats();
		return Result;
	}

private:
	/** The edits to the items of one node: those taken out and those added after the last. */
	struct FListEdit
	{
		const Verse::Vst::Node* Container = nullptr;

		TArray<const Verse::Vst::Node*> Removed;

		TArray<FString> Appended;

		/** What separates the items when the text does not show it: `;` between members, `,` between arguments. */
		bool bItemsAreLines = false;
	};

	struct FDiffEdit;

	bool Fail(const TCHAR* Reason);

	/** Gathers the edits SpliceDiff makes for Old. False, with OutEdits as it was, when only replacing a node above Old writes the difference. */
	bool PlanDiff(const Verse::Vst::Node& Old, const Verse::Vst::Node& New, bool bIsRoot, FPrintNode Print, TArray<FDiffEdit>& OutEdits) const;

	bool PlanListDiff(const Verse::Vst::Node& Old, const Verse::Vst::Node& New, FPrintNode Print, TArray<FDiffEdit>& OutEdits) const;

	bool MakeDiffEdits(TConstArrayView<FDiffEdit> Edits, const Verse::Vst::Node* Root, FPrintNode Print, bool& bOutIsPrintedWhole);

	/** The text Old is written with, on one line, with what New differs from it by written in it; unset when that cannot be had. */
	TOptional<FString> SpellAs(const Verse::Vst::Node& Old, const Verse::Vst::Node& New, FPrintNode Print) const;

	bool GetSpan(const Verse::Vst::Node& Node, FSourceSpan& OutSpan);

	/** The span of everything a node is written with, its attributes, specifiers, quotes and parentheses included. */
	bool GetExtent(const Verse::Vst::Node& Node, FSourceSpan& OutExtent);

	FListEdit& FindOrAddListEdit(const Verse::Vst::Node& Container, bool bItemsAreLines);

	/** Whether the lines Definition is written on, parsed alone, give the tree Definition is. */
	bool IsParsedFromItsLines(const Verse::Vst::Node& Definition);

	bool ResolveListEdit(const FListEdit& Edit);

	bool AppendToEmptyList(const FListEdit& Edit);

	/** Takes out the attributes RemoveNode was given: one by one, or with their line when nothing else is on it. */
	bool ResolveAttributeRemovals();

	bool RemoveSpecifier(const Verse::Vst::Node& Specifier);

	/** Whether nothing but blanks and block comments precedes the span on its first line. */
	bool StartsItsLine(const FSourceSpan& Extent) const;

	/** Whether nothing but blanks, block comments, a separator and a line comment follows the span on its last line. */
	bool EndsItsLine(const FSourceSpan& Extent) const;

	bool OwnsItsLines(const FSourceSpan& Extent) const
	{
		return StartsItsLine(Extent) && EndsItsLine(Extent);
	}

	int32 GetLastLine(const FSourceSpan& Extent) const
	{
		return Source.GetLineIndex(FMath::Max(Extent.End - 1, Extent.Begin));
	}

	/** Whether text added at the end of Line would be in a comment. */
	bool IsLineEndInComment(int32 Line) const;

	/** The first of the comment lines directly above FirstLine and below FloorLine, which are about what FirstLine starts; FirstLine when there are none. */
	int32 FindAttachedCommentLine(int32 FirstLine, int32 FloorLine) const;

	/** The unit one level of indentation is written with around Offset. */
	FString GetIndentUnit(int32 Offset) const;

	/** Text laid out with four spaces a level and LF, laid out with the unit and LineBreak instead and every line but the first given BaseIndent. */
	FString Reindent(FStringView Text, FStringView BaseIndent, FStringView IndentUnit, FStringView LineBreak) const;

	/**
	 * The text with a line break at its end, when it is given without one: every line can then be removed and added
	 * whole, and Apply takes the break off again.
	 */
	TOptional<FSourceText> PaddedSource;

	const FSourceText& Source;

	FSourceSplicer Splicer;

	TArray<FListEdit> ListEdits;

	/** The node each edit was made to. */
	TArray<const Verse::Vst::Node*> EditedNodes;

	TArray<FSourceSpan> RemovedAttributes;

	bool bChangesStructure = false;

	FString FailureReason;

	/** Its Splices are filled by GetStats. */
	FStats Stats;
};

} // namespace UE::VerseCodeModel
