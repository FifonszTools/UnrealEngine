// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Write/VerseCodeModelWriteSplice.h"

#include "Containers/BitArray.h"
#include "Containers/StringConv.h"
#include "HAL/UnrealMemory.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Parse.h"
#include "Misc/StringBuilder.h"
#include "Templates/Function.h"
#include "VerseCodeModelInternal.h"
#include "Write/VerseCodeModelWrite.h"

#include "uLang/Syntax/VstNode.h"
#include "uLang/Syntax/vsyntax_types.h"

namespace UE::VerseCodeModel
{

static bool IsBlankChar(TCHAR Char)
{
	return Char == TEXT(' ') || Char == TEXT('\t');
}

static bool IsPrependAttributeHolder(const Verse::Vst::Node& Node)
{
	return Node.GetElementType() == Verse::Vst::NodeType::Clause
		&& Node.As<Verse::Vst::Clause>().GetForm() == Verse::Vst::Clause::EForm::IsPrependAttributeHolder;
}

static bool IsAuxOfItsParent(const Verse::Vst::Node& Node)
{
	const Verse::Vst::Node* Parent = Node.GetParent();
	return Parent != nullptr && Parent->GetAux().IsValid() && &*Parent->GetAux() == &Node;
}

/** `class(base):` holds its supertypes in a clause of its own between the keyword and the body, told by its tag. */
static bool IsSuperClause(const Verse::Vst::Node& Node)
{
	const Verse::Vst::Node* Parent = Node.GetParent();
	return Node.GetElementType() == Verse::Vst::NodeType::Clause
		&& Node.GetTag<vsyntax::res_t>() == vsyntax::res_of
		&& Parent != nullptr
		&& Parent->GetElementType() == Verse::Vst::NodeType::Macro
		&& Parent->GetChildCount() > 2
		&& &*Parent->GetChildren()[1] == &Node;
}

/**
 * The node as a name or a literal that holds the text it is written with; null for any other node. By kind, and not
 * by the node info's bIsCAtom: that is set for a char literal, which is no CAtom.
 */
static const Verse::Vst::CAtom* AsSpelledAtom(const Verse::Vst::Node& Node)
{
	switch (Node.GetElementType())
	{
	case Verse::Vst::NodeType::Identifier:
		return &Node.As<Verse::Vst::Identifier>();

	case Verse::Vst::NodeType::IntLiteral:
		return &Node.As<Verse::Vst::IntLiteral>();

	case Verse::Vst::NodeType::FloatLiteral:
		return &Node.As<Verse::Vst::FloatLiteral>();

	case Verse::Vst::NodeType::StringLiteral:
		return &Node.As<Verse::Vst::StringLiteral>();

	case Verse::Vst::NodeType::PathLiteral:
		return &Node.As<Verse::Vst::PathLiteral>();

	default:
		return nullptr;
	}
}

/** Every node under Node, itself included, with the attributes and specifiers of each. Stops when Visit returns false. */
static bool VisitTree(const Verse::Vst::Node& Node, TFunctionRef<bool(const Verse::Vst::Node&)> Visit)
{
	if (!Visit(Node))
	{
		return false;
	}

	if (Node.GetAux().IsValid() && !VisitTree(*Node.GetAux(), Visit))
	{
		return false;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (!VisitTree(*Child, Visit))
		{
			return false;
		}
	}

	return true;
}

/** The node as an atom the text spells as the tree keeps it: a name, a literal or an operator. Null for any other. */
static const Verse::Vst::CAtom* AsWrittenAtom(const Verse::Vst::Node& Node)
{
	return Node.GetElementType() == Verse::Vst::NodeType::Operator ? &Node.As<Verse::Vst::Operator>() : AsSpelledAtom(Node);
}

/** Whether two nodes of one kind hold the same of what a node keeps beside its tag and its children: a keyword, a value. */
static bool HasSameKeyword(const Verse::Vst::Node& Node, const Verse::Vst::Node& Other)
{
	switch (Node.GetElementType())
	{
	case Verse::Vst::NodeType::Mutation:
		return Node.As<Verse::Vst::Mutation>()._Keyword == Other.As<Verse::Vst::Mutation>()._Keyword
			&& Node.As<Verse::Vst::Mutation>()._bLive == Other.As<Verse::Vst::Mutation>()._bLive;

	case Verse::Vst::NodeType::Control:
		return Node.As<Verse::Vst::Control>()._Keyword == Other.As<Verse::Vst::Control>()._Keyword;

	case Verse::Vst::NodeType::CharLiteral:
		return Node.As<Verse::Vst::CharLiteral>()._Value == Other.As<Verse::Vst::CharLiteral>()._Value;

	// `(X, Y)` is a tuple and `(X; Y)` is `Y`.
	case Verse::Vst::NodeType::Parens:
		return Node.As<Verse::Vst::Parens>().GetForm() == Other.As<Verse::Vst::Parens>().GetForm();

	default:
		return true;
	}
}

/**
 * Whether Parsed, parsed from lines of the text Node was parsed from that start RowOffset lines into it, is the
 * tree Node is: the same nodes, spelled the same, at the same places. Comments are not compared.
 */
static bool IsSameParse(const Verse::Vst::Node& Node, const Verse::Vst::Node& Parsed, int32 RowOffset)
{
	if (Node.GetElementType() != Parsed.GetElementType()
		|| Node.GetTag<uint8>() != Parsed.GetTag<uint8>()
		|| Node.GetChildCount() != Parsed.GetChildCount()
		|| !HasSameKeyword(Node, Parsed))
	{
		return false;
	}

	const Verse::Vst::Clause* Clause = Node.AsNullable<Verse::Vst::Clause>();
	if (Clause != nullptr
		&& (Clause->GetForm() != Parsed.As<Verse::Vst::Clause>().GetForm() || Clause->GetPunctuation() != Parsed.As<Verse::Vst::Clause>().GetPunctuation()))
	{
		return false;
	}

	if (const Verse::Vst::CAtom* Atom = AsWrittenAtom(Node))
	{
		if (Atom->GetSourceText() != AsWrittenAtom(Parsed)->GetSourceText())
		{
			return false;
		}
	}

	// The locus of what holds other nodes may run on to the next text after it, which lines parsed alone do not have.
	if (Node.GetChildCount() == 0 && Node.GetElementType() != Verse::Vst::NodeType::Comment)
	{
		const Verse::SLocus& Whence = Node.Whence();
		const Verse::SLocus& ParsedWhence = Parsed.Whence();
		if (Whence.BeginRow() != ParsedWhence.BeginRow() + RowOffset
			|| Whence.EndRow() != ParsedWhence.EndRow() + RowOffset
			|| Whence.BeginColumn() != ParsedWhence.BeginColumn()
			|| Whence.EndColumn() != ParsedWhence.EndColumn())
		{
			return false;
		}
	}

	if (Node.GetAux().IsValid() != Parsed.GetAux().IsValid()
		|| (Node.GetAux().IsValid() && !IsSameParse(*Node.GetAux(), *Parsed.GetAux(), RowOffset)))
	{
		return false;
	}

	for (int32 Index = 0; Index < Node.GetChildCount(); ++Index)
	{
		if (!IsSameParse(*Node.GetChildren()[Index], *Parsed.GetChildren()[Index], RowOffset))
		{
			return false;
		}
	}

	return true;
}

/**
 * Whether the parser reads Word as syntax and keeps it as the kind of a node, not as a name in it: the only words a
 * text spells between the names and literals of its tree. Case matters.
 */
static bool IsSyntaxWord(FStringView Word)
{
	static const FStringView Words[] = { TEXTVIEW("var"), TEXTVIEW("set"), TEXTVIEW("live"), TEXTVIEW("ref"), TEXTVIEW("if"), TEXTVIEW("then"),
		TEXTVIEW("else"), TEXTVIEW("not"), TEXTVIEW("and"), TEXTVIEW("or"), TEXTVIEW("return"), TEXTVIEW("break"), TEXTVIEW("continue"),
		TEXTVIEW("yield"), TEXTVIEW("where"), TEXTVIEW("do"), TEXTVIEW("until"), TEXTVIEW("catch"), TEXTVIEW("of"), TEXTVIEW("in"), TEXTVIEW("to"),
		TEXTVIEW("at"), TEXTVIEW("is"), TEXTVIEW("over"), TEXTVIEW("when"), TEXTVIEW("while"), TEXTVIEW("next"), TEXTVIEW("upon"), TEXTVIEW("with"),
		TEXTVIEW("defer") };

	for (const FStringView& SyntaxWord : Words)
	{
		if (Word.Equals(SyntaxWord, ESearchCase::CaseSensitive))
		{
			return true;
		}
	}

	return false;
}

static bool IsLineBreakChar(TCHAR Char)
{
	return Char == TEXT('\n') || Char == TEXT('\r');
}

/** Whether `<#` is at Offset and opens a block comment: `<#>` opens an indented one, and is text inside any comment. */
static bool StartsBlockComment(FStringView Text, int32 Offset)
{
	return Offset + 1 < Text.Len() && Text[Offset] == TEXT('<') && Text[Offset + 1] == TEXT('#')
		&& (Offset + 2 >= Text.Len() || Text[Offset + 2] != TEXT('>'));
}

static bool StartsIndentedComment(FStringView Text, int32 Offset)
{
	return Offset + 2 < Text.Len() && Text[Offset] == TEXT('<') && Text[Offset + 1] == TEXT('#') && Text[Offset + 2] == TEXT('>');
}

static int32 SkipBlockComment(FStringView Text, int32 Offset);

/**
 * Where the line comment that Offset is in ends: at the break of its line, or of the line a block comment opened in
 * it closes on.
 */
static int32 SkipLineComment(FStringView Text, int32 Offset)
{
	int32 Index = Offset + 1;
	while (Index < Text.Len() && !IsLineBreakChar(Text[Index]))
	{
		if (StartsIndentedComment(Text, Index))
		{
			Index += 3;
		}
		else if (StartsBlockComment(Text, Index))
		{
			Index = SkipBlockComment(Text, Index);
		}
		else
		{
			++Index;
		}
	}

	return Index;
}

/**
 * Past the block comment that opens at Offset. Block comments nest, and a line comment in one runs to the end of
 * its line. The length of Text when the comment is not closed.
 */
static int32 SkipBlockComment(FStringView Text, int32 Offset)
{
	int32 Index = Offset + 2;
	while (Index < Text.Len())
	{
		if (Text[Index] == TEXT('#'))
		{
			if (Index + 1 < Text.Len() && Text[Index + 1] == TEXT('>'))
			{
				return Index + 2;
			}

			Index = SkipLineComment(Text, Index);
		}
		else if (StartsIndentedComment(Text, Index))
		{
			Index += 3;
		}
		else if (StartsBlockComment(Text, Index))
		{
			Index = SkipBlockComment(Text, Index);
		}
		else
		{
			++Index;
		}
	}

	return Text.Len();
}

/** Past the indented comment that opens at Offset with `<#>`: the rest of its line and every line under it that is indented further than its own. */
static int32 SkipIndentedComment(FStringView Text, int32 Offset)
{
	int32 LineBegin = Offset;
	while (LineBegin > 0 && !IsLineBreakChar(Text[LineBegin - 1]))
	{
		--LineBegin;
	}

	int32 Indent = 0;
	while (LineBegin + Indent < Offset && (Text[LineBegin + Indent] == TEXT(' ') || Text[LineBegin + Indent] == TEXT('\t')))
	{
		++Indent;
	}

	int32 Index = SkipLineComment(Text, Offset + 2);
	while (Index < Text.Len())
	{
		int32 NextLine = Index;
		while (NextLine < Text.Len() && IsLineBreakChar(Text[NextLine]))
		{
			++NextLine;
		}

		int32 NextIndent = 0;
		while (NextLine + NextIndent < Text.Len() && (Text[NextLine + NextIndent] == TEXT(' ') || Text[NextLine + NextIndent] == TEXT('\t')))
		{
			++NextIndent;
		}

		const int32 NextContent = NextLine + NextIndent;
		const bool bIsBlank = NextContent >= Text.Len() || IsLineBreakChar(Text[NextContent]);
		if (NextLine >= Text.Len() || (!bIsBlank && NextIndent <= Indent))
		{
			break;
		}

		Index = NextContent;
		while (Index < Text.Len() && !IsLineBreakChar(Text[Index]))
		{
			++Index;
		}
	}

	return Index;
}

/** Past the comment that starts at Offset, of any of the three forms; Offset when none starts there. */
static int32 SkipComment(FStringView Text, int32 Offset)
{
	if (StartsIndentedComment(Text, Offset))
	{
		return SkipIndentedComment(Text, Offset);
	}

	if (StartsBlockComment(Text, Offset))
	{
		return SkipBlockComment(Text, Offset);
	}

	return Offset < Text.Len() && Text[Offset] == TEXT('#') ? SkipLineComment(Text, Offset) : Offset;
}

static int32 GetDepth(const Verse::Vst::Node& Node)
{
	int32 Depth = 0;
	for (const Verse::Vst::Node* Parent = Node.GetParent(); Parent != nullptr; Parent = Parent->GetParent())
	{
		++Depth;
	}

	return Depth;
}

/**
 * The rank of an insertion that ends Node's text, among those made at one offset: what ends a node goes before what
 * ends the node holding it, and before anything that starts the text after.
 */
static int32 GetTrailingRank(const Verse::Vst::Node& Node)
{
	return -GetDepth(Node) - 1;
}

/** The rank of an insertion that starts Node's text: what starts a node goes before what starts a node it holds. */
static int32 GetLeadingRank(const Verse::Vst::Node& Node)
{
	return GetDepth(Node) + 1;
}

static bool IsWordChar(TCHAR Char)
{
	constexpr TCHAR ByteOrderMark = 0xFEFF;
	return FChar::IsAlnum(Char) || Char == TEXT('_') || (Char >= 0x80 && Char != ByteOrderMark);
}

/**
 * The first word of Text[Begin, End) that is neither in a comment nor syntax; empty when there is none. The tree
 * does not hold every comment, so they are read off the text.
 *
 * @param bOutCommentRunsPast	Set when a comment that starts in the range ends after it: what follows the range is then inside a comment
 */
static FStringView FindUnexpectedWord(const FString& Text, int32 Begin, int32 End, bool& bOutCommentRunsPast)
{
	for (int32 Index = Begin; Index < End;)
	{
		const int32 CommentEnd = SkipComment(Text, Index);
		if (CommentEnd != Index)
		{
			if (CommentEnd > End)
			{
				bOutCommentRunsPast = true;
				return FStringView();
			}

			Index = CommentEnd;
			continue;
		}

		if (!IsWordChar(Text[Index]))
		{
			++Index;
			continue;
		}

		const int32 WordBegin = Index;
		while (Index < End && IsWordChar(Text[Index]))
		{
			++Index;
		}

		const FStringView Word(*Text + WordBegin, Index - WordBegin);
		if (!IsSyntaxWord(Word))
		{
			return Word;
		}
	}

	return FStringView();
}

enum class ESpellingMatch : uint8
{
	Same,
	Differs,
	/** The text and the spelling are not of one length: the tree does not keep the spelling as the text writes it. */
	OtherLength
};

/** Compares a span of the text with a spelling the tree keeps as UTF-8. Called for every name of a file, so it converts the spelling only when it is not ASCII. */
static ESpellingMatch MatchSpelling(FStringView Span, const uLang::CUTF8String& Spelling)
{
	const char* Chars = Spelling.AsCString();
	int32 Len = 0;
	for (; Chars[Len] != '\0'; ++Len)
	{
		if (static_cast<uint8>(Chars[Len]) >= 0x80)
		{
			const FString Converted = Private::ToFString(Spelling);
			if (Converted.Len() != Span.Len())
			{
				return ESpellingMatch::OtherLength;
			}

			return Span.Equals(Converted, ESearchCase::CaseSensitive) ? ESpellingMatch::Same : ESpellingMatch::Differs;
		}
	}

	if (Len != Span.Len())
	{
		return ESpellingMatch::OtherLength;
	}

	for (int32 Index = 0; Index < Len; ++Index)
	{
		if (Span[Index] != static_cast<TCHAR>(Chars[Index]))
		{
			return ESpellingMatch::Differs;
		}
	}

	return ESpellingMatch::Same;
}

bool IsSourceOfSnippet(const FSourceText& Source, const Verse::Vst::Snippet& Root, FString* OutMismatch)
{
	const FString& Text = Source.GetText();
	const auto Mismatch = [OutMismatch](FString&& What)
	{
		if (OutMismatch != nullptr)
		{
			*OutMismatch = MoveTemp(What);
		}

		return false;
	};

	// Every span the tree accounts for: its names, literals and operators.
	TArray<FSourceSpan> Spelled;
	FString Problem;
	const TFunction<bool(const Verse::Vst::Node&)> Collect = [&Source, &Spelled, &Problem, &Collect](const Verse::Vst::Node& Node)
	{
		const FSourceSpan Span = Source.ToSpan(Node.Whence());
		if (!Span.IsValid())
		{
			Problem = TEXT("a node's locus is not in the text");
			return false;
		}

		// A name or a literal the parser read as it is written has a locus as long as its spelling, and is found
		// there. One it keeps another way, an escaped string say, is the text's own to spell.
		if (const Verse::Vst::CAtom* Atom = AsWrittenAtom(Node))
		{
			if (MatchSpelling(Source.View(Span), Atom->GetSourceText()) == ESpellingMatch::Differs)
			{
				Problem = FString::Printf(TEXT("'%s' is spelled '%s' at line %d"),
					*Private::ToFString(Atom->GetSourceText()), *FString(Source.View(Span)), Source.GetLineIndex(Span.Begin) + 1);
				return false;
			}
		}

		// A comment the tree holds is read off the text like those it does not hold.
		const Verse::Vst::NodeType NodeType = Node.GetElementType();
		if (Node.GetChildCount() == 0 && NodeType != Verse::Vst::NodeType::Clause && NodeType != Verse::Vst::NodeType::Comment)
		{
			Spelled.Add(Span);
		}
		else if (NodeType == Verse::Vst::NodeType::Identifier)
		{
			// `(qualifier:)name`: the qualifier is under the identifier, and the locus of the two ends with the name.
			const FString Spelling = Private::ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText());
			const FSourceSpan NameSpan{ Span.End - Spelling.Len(), Span.End };
			if (NameSpan.Begin < Span.Begin || !Source.View(NameSpan).Equals(Spelling, ESearchCase::CaseSensitive))
			{
				Problem = FString::Printf(TEXT("'%s' is spelled '%s' at line %d"), *Spelling, *FString(Source.View(Span)), Source.GetLineIndex(Span.Begin) + 1);
				return false;
			}

			Spelled.Add(NameSpan);
		}

		if (Node.GetAux().IsValid() && !Collect(*Node.GetAux()))
		{
			return false;
		}

		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
		{
			if (!Collect(*Child))
			{
				return false;
			}
		}

		return true;
	};

	if (!Collect(Root))
	{
		return Mismatch(MoveTemp(Problem));
	}

	Spelled.Sort([](const FSourceSpan& A, const FSourceSpan& B)
		{
			return A.Begin < B.Begin;
		});

	// Between them the text may hold punctuation, blanks and the words the language reserves, and nothing else: a
	// name or a number there is one the tree does not have.
	int32 Offset = 0;
	for (const FSourceSpan& Span : Spelled)
	{
		if (Span.Begin > Offset)
		{
			bool bCommentRunsPast = false;
			const FStringView Word = FindUnexpectedWord(Text, Offset, Span.Begin, bCommentRunsPast);
			if (!Word.IsEmpty())
			{
				return Mismatch(FString::Printf(TEXT("'%s' at line %d is not in the syntax tree"), *FString(Word), Source.GetLineIndex(Offset) + 1));
			}

			if (bCommentRunsPast)
			{
				return Mismatch(FString::Printf(TEXT("what the syntax tree has at line %d is in a comment"), Source.GetLineIndex(Span.Begin) + 1));
			}
		}

		Offset = FMath::Max(Offset, Span.End);
	}

	bool bCommentRunsPast = false;
	const FStringView Word = FindUnexpectedWord(Text, Offset, Text.Len(), bCommentRunsPast);
	return Word.IsEmpty() || Mismatch(FString::Printf(TEXT("'%s' after line %d is not in the syntax tree"), *FString(Word), Source.GetLineIndex(Offset) + 1));
}

/** Past the blanks and the block comments from Offset on, no further than End. */
static int32 SkipBlanksAndBlockComments(const FString& Text, int32 Offset, int32 End)
{
	for (;;)
	{
		while (Offset < End && IsBlankChar(Text[Offset]))
		{
			++Offset;
		}

		if (Offset >= End || !StartsBlockComment(Text, Offset))
		{
			return Offset;
		}

		const int32 CommentEnd = SkipBlockComment(Text, Offset);
		if (CommentEnd > End)
		{
			return Offset;
		}

		Offset = CommentEnd;
	}
}

/** Where the first `,` or `;` of Text that is not in a comment is; INDEX_NONE when it has none. */
static int32 FindSeparator(FStringView Text)
{
	for (int32 Index = 0; Index < Text.Len(); ++Index)
	{
		const TCHAR Char = Text[Index];
		if (Char == TEXT(',') || Char == TEXT(';'))
		{
			return Index;
		}

		// The line break that ends a comment is looked at again: it is no separator.
		if (StartsBlockComment(Text, Index))
		{
			Index = SkipBlockComment(Text, Index) - 1;
		}
		else if (Char == TEXT('#') || StartsIndentedComment(Text, Index))
		{
			Index = SkipLineComment(Text, Index) - 1;
		}
	}

	return INDEX_NONE;
}

static bool ContainsLineBreak(FStringView Text)
{
	int32 Unused = INDEX_NONE;
	return Text.FindChar(TEXT('\n'), Unused) || Text.FindChar(TEXT('\r'), Unused);
}

/**
 * Offset, moved past the comments written from it on that run on to another line, a block comment or an indented
 * one: such a comment is written with what it follows, whose lines end where the comment closes.
 */
static int32 SkipCommentsRunningPastLine(const FString& Text, int32 Offset)
{
	int32 Result = Offset;
	for (int32 Index = Offset;;)
	{
		while (Index < Text.Len() && IsBlankChar(Text[Index]))
		{
			++Index;
		}

		if (!StartsBlockComment(Text, Index) && !StartsIndentedComment(Text, Index))
		{
			return Result;
		}

		const int32 CommentEnd = SkipComment(Text, Index);
		if (ContainsLineBreak(FStringView(*Text + Index, CommentEnd - Index)))
		{
			Result = CommentEnd;
		}

		Index = CommentEnd;
	}
}

/** Where the specifiers written after a name end: past every `<...>` that follows it directly. */
static int32 SkipSpecifiers(const FString& Text, int32 Offset)
{
	// `<#` opens a comment, not a specifier.
	while (Offset < Text.Len() && Text[Offset] == TEXT('<') && !StartsBlockComment(Text, Offset) && !StartsIndentedComment(Text, Offset))
	{
		int32 Depth = 0;
		int32 Index = Offset;
		for (; Index < Text.Len(); ++Index)
		{
			if (Text[Index] == TEXT('<'))
			{
				++Depth;
			}
			else if (Text[Index] == TEXT('>') && --Depth == 0)
			{
				break;
			}
			else if (Text[Index] == TEXT('\n') || Text[Index] == TEXT('\r'))
			{
				return Offset;
			}
		}

		if (Index >= Text.Len())
		{
			return Offset;
		}

		Offset = Index + 1;
	}

	return Offset;
}

/**
 * Where the specifiers written after a name end, Offset being the end of the name: they may be written after
 * blanks and block comments (`class <final>`), which then stand before them and not after the last.
 */
static int32 FindSpecifiersEnd(const FString& Text, int32 Offset)
{
	for (int32 End = Offset;;)
	{
		const int32 Next = SkipBlanksAndBlockComments(Text, End, Text.Len());
		const int32 AfterNext = SkipSpecifiers(Text, Next);
		if (AfterNext == Next)
		{
			return End;
		}

		End = AfterNext;
	}
}

/**
 * The characters a node is written with: its locus, widened for the kinds whose locus leaves out the quotes or the
 * parentheses they are written between. Invalid when the locus is not in the text.
 */
static FSourceSpan FindNodeSpan(const FSourceText& Source, const Verse::Vst::Node& Node)
{
	FSourceSpan Span = Source.ToSpan(Node.Whence());
	if (!Span.IsValid())
	{
		return Span;
	}

	const FString& Text = Source.GetText();
	switch (Node.GetElementType())
	{
	case Verse::Vst::NodeType::StringLiteral:
	case Verse::Vst::NodeType::InterpolatedString:
		if (Span.Begin > 0 && Span.End < Text.Len() && Text[Span.Begin - 1] == TEXT('"') && Text[Span.End] == TEXT('"'))
		{
			--Span.Begin;
			++Span.End;
		}
		break;

	case Verse::Vst::NodeType::Parens:
	{
		int32 Open = Span.Begin - 1;
		while (Open >= 0 && FChar::IsWhitespace(Text[Open]))
		{
			--Open;
		}

		int32 Close = Span.End;
		while (Close < Text.Len() && FChar::IsWhitespace(Text[Close]))
		{
			++Close;
		}

		if (Open >= 0 && Close < Text.Len() && Text[Open] == TEXT('(') && Text[Close] == TEXT(')'))
		{
			Span = FSourceSpan{ Open, Close + 1 };
		}
		break;
	}

	default:
		break;
	}

	return Span;
}

/**
 * The span of everything a node is written with, its attributes and specifiers included, and with bWithComments
 * the comments attached to it. Invalid when a locus is not in the text.
 */
static FSourceSpan FindExtent(const FSourceText& Source, const Verse::Vst::Node& Node, bool bWithComments)
{
	FSourceSpan Extent;
	bool bAllValid = true;
	const auto Include = [&Source, &Extent, &bAllValid](const Verse::Vst::Node& Included)
	{
		const FSourceSpan Span = FindNodeSpan(Source, Included);
		if (!Span.IsValid())
		{
			bAllValid = false;
			return;
		}

		Extent.Begin = Extent.IsValid() ? FMath::Min(Extent.Begin, Span.Begin) : Span.Begin;
		Extent.End = FMath::Max(Extent.End, Span.End);
	};

	VisitTree(Node, [&Include, &bAllValid, bWithComments](const Verse::Vst::Node& Visited)
		{
			Include(Visited);
			if (bWithComments)
			{
				for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Comment : Visited.GetPrefixComments())
				{
					Include(*Comment);
				}
				for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Comment : Visited.GetPostfixComments())
				{
					Include(*Comment);
				}
			}
			return bAllValid;
		});

	if (!bAllValid)
	{
		return FSourceSpan();
	}

	// A locus may take in the indentation before its node and the line breaks after it.
	const FString& Text = Source.GetText();
	while (Extent.Begin < Extent.End && FChar::IsWhitespace(Text[Extent.Begin]))
	{
		++Extent.Begin;
	}

	while (Extent.End > Extent.Begin && FChar::IsWhitespace(Text[Extent.End - 1]))
	{
		--Extent.End;
	}

	return Extent;
}

/**
 * What is between the quotes of a string literal, given its locus: the locus itself, except for the empty string,
 * whose locus is its two quotes. False when the literal is not written between quotes.
 */
static bool FindStringContent(const FString& Text, const FSourceSpan& Span, FSourceSpan& OutContent)
{
	if (Span.Len() == 2 && Text[Span.Begin] == TEXT('"') && Text[Span.Begin + 1] == TEXT('"'))
	{
		OutContent = FSourceSpan{ Span.Begin + 1, Span.Begin + 1 };
		return true;
	}

	if (Span.Begin == 0 || Span.End >= Text.Len() || Text[Span.Begin - 1] != TEXT('"') || Text[Span.End] != TEXT('"'))
	{
		return false;
	}

	OutContent = Span;
	return true;
}

/**
 * What goes between a string literal's quotes for Value. As uLang::VerseStringEscaping::EscapeString writes it, but
 * for the characters outside ASCII, which that writes as one escape per UTF-8 byte and a source may spell as they are.
 */
static FString EscapeStringLiteral(FStringView Value)
{
	TStringBuilder<256> Escaped;
	for (const TCHAR Char : Value)
	{
		switch (Char)
		{
		case TEXT('\t'): Escaped.Append(TEXT("\\t")); break;
		case TEXT('\n'): Escaped.Append(TEXT("\\n")); break;
		case TEXT('\r'): Escaped.Append(TEXT("\\r")); break;
		case TEXT('"'):
		case TEXT('#'):
		case TEXT('&'):
		case TEXT('\''):
		case TEXT('<'):
		case TEXT('>'):
		case TEXT('\\'):
		case TEXT('{'):
		case TEXT('}'):
		case TEXT('~'):
			Escaped.AppendChar(TEXT('\\'));
			Escaped.AppendChar(Char);
			break;

		default:
			if (Char < 0x20 || Char == 0x7F)
			{
				Escaped.Appendf(TEXT("{0o%02x}"), static_cast<uint32>(Char));
			}
			else
			{
				Escaped.AppendChar(Char);
			}
			break;
		}
	}

	return FString(Escaped);
}

FString UnescapeNonAscii(const FString& Printed)
{
	constexpr int32 EscapeLen = 6;
	const auto ReadEscapedByte = [&Printed](int32 Index, uint8& OutByte)
	{
		if (Index + EscapeLen > Printed.Len()
			|| Printed[Index] != TEXT('{') || Printed[Index + 1] != TEXT('0') || Printed[Index + 2] != TEXT('o')
			|| !FChar::IsHexDigit(Printed[Index + 3]) || !FChar::IsHexDigit(Printed[Index + 4]) || Printed[Index + 5] != TEXT('}'))
		{
			return false;
		}

		OutByte = static_cast<uint8>(FParse::HexDigit(Printed[Index + 3]) * 16 + FParse::HexDigit(Printed[Index + 4]));
		return OutByte >= 0x80;
	};

	TStringBuilder<512> Result;
	for (int32 Index = 0; Index < Printed.Len();)
	{
		TArray<ANSICHAR, TInlineAllocator<16>> Bytes;
		int32 RunEnd = Index;
		for (uint8 Byte = 0; ReadEscapedByte(RunEnd, Byte); RunEnd += EscapeLen)
		{
			Bytes.Add(static_cast<ANSICHAR>(Byte));
		}

		// Only a run that is well-formed UTF-8, which comes back as the same bytes.
		if (!Bytes.IsEmpty())
		{
			const FUTF8ToTCHAR Decoded(Bytes.GetData(), Bytes.Num());
			const FTCHARToUTF8 Encoded(Decoded.Get(), Decoded.Length());
			if (Encoded.Length() == Bytes.Num() && FMemory::Memcmp(Encoded.Get(), Bytes.GetData(), Bytes.Num()) == 0)
			{
				Result.Append(Decoded.Get(), Decoded.Length());
				Index = RunEnd;
				continue;
			}
		}

		Result.AppendChar(Printed[Index]);
		++Index;
	}

	return FString(Result);
}

/** Whether something under Node is written as an indented block, which nothing can follow on its last line. */
static bool HasIndentedBlock(const Verse::Vst::Node& Node)
{
	return !VisitTree(Node, [](const Verse::Vst::Node& Visited)
		{
			const Verse::Vst::Clause* Clause = Visited.AsNullable<Verse::Vst::Clause>();
			return Clause == nullptr
				|| (Clause->GetPunctuation() != Verse::Vst::Clause::EPunctuation::Colon && Clause->GetPunctuation() != Verse::Vst::Clause::EPunctuation::Indentation);
		});
}

/** The span of a clause with the brackets it is written between, whether or not its locus takes them in. */
static bool FindBracketedSpan(const FString& Text, FSourceSpan Span, TCHAR Open, TCHAR Close, FSourceSpan& OutSpan)
{
	// The locus of a body starts at the specifiers of the keyword before it when it has no supertypes to start after.
	int32 Inner = SkipSpecifiers(Text, Span.Begin);
	while (Inner < Span.End && FChar::IsWhitespace(Text[Inner]))
	{
		++Inner;
	}

	if (Span.End - Inner >= 2 && Text[Inner] == Open && Text[Span.End - 1] == Close)
	{
		OutSpan = FSourceSpan{ Inner, Span.End };
		return true;
	}

	// White space and block comments may stand between a bracket and the span.
	int32 Begin = Span.Begin - 1;
	while (Begin >= 0)
	{
		if (FChar::IsWhitespace(Text[Begin]))
		{
			--Begin;
		}
		else if (Begin >= 3 && Text[Begin] == TEXT('>') && Text[Begin - 1] == TEXT('#'))
		{
			// The comment that closes here opens at the `<#` from which a comment runs to here: one that opens
			// later is a comment inside it.
			int32 CommentBegin = Begin;
			do
			{
				CommentBegin = Text.Find(TEXT("<#"), ESearchCase::CaseSensitive, ESearchDir::FromEnd, CommentBegin);
			}
			while (CommentBegin != INDEX_NONE && SkipBlockComment(Text, CommentBegin) != Begin + 1);

			if (CommentBegin == INDEX_NONE)
			{
				break;
			}

			Begin = CommentBegin - 1;
		}
		else
		{
			break;
		}
	}

	int32 End = Span.End;
	while (End < Text.Len())
	{
		if (FChar::IsWhitespace(Text[End]))
		{
			++End;
		}
		else if (StartsBlockComment(Text, End))
		{
			End = SkipBlockComment(Text, End);
		}
		else
		{
			break;
		}
	}

	if (Begin < 0 || End >= Text.Len() || Text[Begin] != Open || Text[End] != Close)
	{
		return false;
	}

	OutSpan = FSourceSpan{ Begin, End + 1 };
	return true;
}

/** Where the colon of a clause written `:` and an indented block is; INDEX_NONE for a clause written otherwise. */
static int32 FindColon(const FString& Text, const Verse::Vst::Node& Clause, const FSourceSpan& Span)
{
	if (Clause.GetElementType() != Verse::Vst::NodeType::Clause
		|| Clause.As<Verse::Vst::Clause>().GetPunctuation() != Verse::Vst::Clause::EPunctuation::Colon)
	{
		return INDEX_NONE;
	}

	// The locus of a body starts at the specifiers of the keyword before it when it has no supertypes to start after.
	int32 Offset = SkipSpecifiers(Text, Span.Begin);
	while (Offset < Span.End && IsBlankChar(Text[Offset]))
	{
		++Offset;
	}

	return Offset < Text.Len() && Text[Offset] == TEXT(':') ? Offset : INDEX_NONE;
}

/** Writes `{}` in place of the colon of a body every item is taken out of: a colon with nothing under it does not parse as an empty body. */
static void ReplaceColonWithBraces(FSourceSplicer& Splicer, const FString& Text, int32 ColonOffset)
{
	const bool bNeedsSpace = ColonOffset > 0 && !FChar::IsWhitespace(Text[ColonOffset - 1]);
	Splicer.Replace(FSourceSpan{ ColonOffset, ColonOffset + 1 }, bNeedsSpace ? TEXTVIEW(" {}") : TEXTVIEW("{}"));
}

static TOptional<FSourceText> MakePaddedSource(const FSourceText& Source)
{
	const FString& Text = Source.GetText();
	if (Text.IsEmpty() || IsLineBreakChar(Text[Text.Len() - 1]))
	{
		return TOptional<FSourceText>();
	}

	return TOptional<FSourceText>(InPlace, Text + FString(Source.GetLineBreak(Source.GetLineNum() - 1)));
}

FSnippetSplicer::FSnippetSplicer(const FSourceText& InSource)
	: PaddedSource(MakePaddedSource(InSource))
	, Source(PaddedSource.IsSet() ? *PaddedSource : InSource)
	, Splicer(Source)
{
}

bool FSnippetSplicer::Fail(const TCHAR* Reason)
{
	if (FailureReason.IsEmpty())
	{
		FailureReason = Reason;
	}

	return false;
}

bool FSnippetSplicer::GetSpan(const Verse::Vst::Node& Node, FSourceSpan& OutSpan)
{
	OutSpan = Source.ToSpan(Node.Whence());
	return OutSpan.IsValid() || Fail(TEXT("a node's locus is not in the text"));
}

bool FSnippetSplicer::GetExtent(const Verse::Vst::Node& Node, FSourceSpan& OutExtent)
{
	OutExtent = FindExtent(Source, Node, /*bWithComments*/ false);
	return OutExtent.IsValid() || Fail(TEXT("a node's locus is not in the text"));
}

bool FSnippetSplicer::StartsItsLine(const FSourceSpan& Extent) const
{
	const int32 LineStart = Source.GetLineStart(Source.GetLineIndex(Extent.Begin));
	return SkipBlanksAndBlockComments(Source.GetText(), LineStart, Extent.Begin) == Extent.Begin;
}

bool FSnippetSplicer::EndsItsLine(const FSourceSpan& Extent) const
{
	const FString& Text = Source.GetText();
	const int32 ContentEnd = Source.GetLineContentEnd(GetLastLine(Extent));

	int32 Index = SkipBlanksAndBlockComments(Text, Extent.End, ContentEnd);
	if (Index < ContentEnd && (Text[Index] == TEXT(',') || Text[Index] == TEXT(';')))
	{
		Index = SkipBlanksAndBlockComments(Text, Index + 1, ContentEnd);
	}

	return Index >= ContentEnd || Text[Index] == TEXT('#') || StartsIndentedComment(Text, Index);
}

bool FSnippetSplicer::IsLineEndInComment(int32 Line) const
{
	const FString& Text = Source.GetText();
	const FStringView LineText = Source.View(FSourceSpan{ Source.GetLineStart(Line), Source.GetLineContentEnd(Line) });

	// Any `#` on the line is taken for one: a line comment, or a block comment that is not worth telling apart.
	int32 Unused = INDEX_NONE;
	if (LineText.FindChar(TEXT('#'), Unused))
	{
		return true;
	}

	// One of the lines an indented comment holds: under a `<#>` on a line that is indented less.
	int32 IndentLen = Source.GetLineIndent(Line).Len();
	for (int32 Above = Line - 1; Above >= 0 && IndentLen > 0; --Above)
	{
		if (Source.IsLineBlank(Above))
		{
			continue;
		}

		const int32 AboveIndentLen = Source.GetLineIndent(Above).Len();
		if (AboveIndentLen < IndentLen)
		{
			const FStringView AboveText = Source.View(FSourceSpan{ Source.GetLineStart(Above), Source.GetLineContentEnd(Above) });
			if (AboveText.Contains(TEXTVIEW("<#>")))
			{
				return true;
			}

			IndentLen = AboveIndentLen;
		}
	}

	return false;
}

int32 FSnippetSplicer::FindAttachedCommentLine(int32 FirstLine, int32 FloorLine) const
{
	const FString& Text = Source.GetText();
	const int32 End = Source.GetLineStart(FirstLine);

	// The lines from the floor on are read forward, as the comments on them may run over several: the last run of
	// lines that hold comments and nothing else, with no blank line in it or under it, is what is attached.
	int32 AttachedLine = INDEX_NONE;
	for (int32 Line = FloorLine; Line < FirstLine;)
	{
		int32 Offset = Source.GetLineStart(Line) + Source.GetLineIndent(Line).Len();
		bool bHoldsOnlyComments = !Source.IsLineBlank(Line);
		while (bHoldsOnlyComments && Offset < End && !IsLineBreakChar(Text[Offset]))
		{
			// An indented comment holds the lines under it: it is a block of its own, not a line about the next.
			const int32 CommentEnd = SkipComment(Text, Offset);
			if (CommentEnd == Offset || StartsIndentedComment(Text, Offset))
			{
				bHoldsOnlyComments = false;
				break;
			}

			Offset = CommentEnd;
			while (Offset < End && IsBlankChar(Text[Offset]))
			{
				++Offset;
			}
		}

		if (!bHoldsOnlyComments)
		{
			AttachedLine = INDEX_NONE;
			++Line;
			continue;
		}

		// A comment that runs up to the line it would be attached to is not above it.
		if (Offset >= End)
		{
			return FirstLine;
		}

		if (AttachedLine == INDEX_NONE)
		{
			AttachedLine = Line;
		}

		Line = Source.GetLineIndex(Offset) + 1;
	}

	// A comment that starts the file is the file's, whatever is declared under it.
	return AttachedLine == INDEX_NONE || AttachedLine == 0 ? FirstLine : AttachedLine;
}

FString FSnippetSplicer::GetIndentUnit(int32 Offset) const
{
	const int32 Line = Source.GetLineIndex(Offset);
	const FStringView Indent = Source.GetLineIndent(Line);

	// The nearest line above that is indented less, and by a prefix of this line's indentation, is what this line is
	// nested in: what it adds is one level.
	for (int32 Above = Line - 1; Above >= 0 && !Indent.IsEmpty(); --Above)
	{
		// A comment line is indented as its writer liked.
		const FStringView AboveIndent = Source.GetLineIndent(Above);
		const int32 AboveContent = Source.GetLineStart(Above) + AboveIndent.Len();
		if (Source.IsLineBlank(Above) || SkipComment(Source.GetText(), AboveContent) != AboveContent)
		{
			continue;
		}

		if (AboveIndent.Len() < Indent.Len())
		{
			if (Indent.StartsWith(AboveIndent))
			{
				return FString(Indent.RightChop(AboveIndent.Len()));
			}

			break;
		}
	}

	// Else the shortest indentation a line of code has in the file: what is declared at the first level, under a
	// header that may itself run over several lines indented as their writer liked.
	const FString& Text = Source.GetText();
	FStringView Shortest;
	bool bIsInBlockComment = false;
	for (int32 Other = 0; Other < Source.GetLineNum(); ++Other)
	{
		const FStringView OtherIndent = Source.GetLineIndent(Other);
		const int32 ContentBegin = Source.GetLineStart(Other) + OtherIndent.Len();
		const int32 ContentEnd = Source.GetLineContentEnd(Other);

		// A line a block comment runs into is indented as the comment's writer liked.
		const bool bStartsInBlockComment = bIsInBlockComment;
		for (int32 Index = ContentBegin; Index + 1 < ContentEnd; ++Index)
		{
			if (!bIsInBlockComment && Text[Index] == TEXT('<') && Text[Index + 1] == TEXT('#'))
			{
				bIsInBlockComment = true;
				++Index;
			}
			else if (bIsInBlockComment && Text[Index] == TEXT('#') && Text[Index + 1] == TEXT('>'))
			{
				bIsInBlockComment = false;
				++Index;
			}
		}

		if (bStartsInBlockComment || OtherIndent.IsEmpty() || ContentBegin >= ContentEnd || Text[ContentBegin] == TEXT('#'))
		{
			continue;
		}

		if (Shortest.IsEmpty() || OtherIndent.Len() < Shortest.Len())
		{
			Shortest = OtherIndent;
		}
	}

	if (!Shortest.IsEmpty())
	{
		return FString(Shortest);
	}

	return FString(TEXT("    "));
}

FString FSnippetSplicer::Reindent(FStringView Text, FStringView BaseIndent, FStringView IndentUnit, FStringView LineBreak) const
{
	constexpr int32 PrinterIndentLen = 4;

	TStringBuilder<512> Result;
	bool bFirstLine = true;
	while (!Text.IsEmpty())
	{
		int32 LineLen = 0;
		const bool bHasBreak = Text.FindChar(TEXT('\n'), LineLen);
		FStringView Line = bHasBreak ? Text.Left(LineLen) : Text;
		Text = bHasBreak ? Text.RightChop(LineLen + 1) : FStringView();
		Line.TrimEndInline();

		if (!bFirstLine)
		{
			Result.Append(LineBreak);
		}

		int32 SpaceNum = 0;
		while (SpaceNum < Line.Len() && Line[SpaceNum] == TEXT(' '))
		{
			++SpaceNum;
		}

		if (!Line.IsEmpty())
		{
			if (!bFirstLine)
			{
				Result.Append(BaseIndent);
			}

			for (int32 Level = 0; Level < SpaceNum / PrinterIndentLen; ++Level)
			{
				Result.Append(IndentUnit);
			}

			Result.Append(Line.RightChop(SpaceNum - SpaceNum % PrinterIndentLen));
		}

		bFirstLine = false;
	}

	return FString(Result);
}

bool FSnippetSplicer::ReplaceAtom(const Verse::Vst::Node& Atom, FStringView NewText)
{
	EditedNodes.Add(&Atom);

	FSourceSpan Span;
	if (!GetSpan(Atom, Span))
	{
		return false;
	}

	if (Atom.GetElementType() == Verse::Vst::NodeType::StringLiteral)
	{
		FSourceSpan Content;
		if (!FindStringContent(Source.GetText(), Span, Content))
		{
			return Fail(TEXT("a string literal is not written between quotes"));
		}

		Splicer.Replace(Content, EscapeStringLiteral(NewText));
		return true;
	}

	// `(qualifier:)name`: the locus takes in the qualifier, and the name is what ends it.
	if (const Verse::Vst::Identifier* Identifier = Atom.AsNullable<Verse::Vst::Identifier>())
	{
		const FString Spelling = Private::ToFString(Identifier->GetSourceText());
		if (Span.Len() > Spelling.Len())
		{
			const FSourceSpan NameSpan{ Span.End - Spelling.Len(), Span.End };
			if (!Source.View(NameSpan).Equals(Spelling, ESearchCase::CaseSensitive))
			{
				return Fail(TEXT("a name is not what its locus ends with"));
			}

			Splicer.Replace(NameSpan, NewText);
			return true;
		}
	}

	Splicer.Replace(Span, NewText);
	return true;
}

bool FSnippetSplicer::AddNegation(const Verse::Vst::Node& Literal)
{
	EditedNodes.Add(&Literal);

	FSourceSpan Span;
	if (!GetSpan(Literal, Span))
	{
		return false;
	}

	Splicer.Insert(Span.Begin, TEXTVIEW("-"), GetLeadingRank(Literal));
	return true;
}

bool FSnippetSplicer::RemoveNegation(const Verse::Vst::Node& Literal)
{
	EditedNodes.Add(&Literal);

	const Verse::Vst::Node* Negation = Literal.GetParent();
	FSourceSpan NegationSpan;
	FSourceSpan LiteralSpan;
	if (Negation == nullptr || !GetExtent(*Negation, NegationSpan) || !GetSpan(Literal, LiteralSpan))
	{
		return Fail(TEXT("a negated literal has no negation in the text"));
	}

	const FSourceSpan SignSpan{ NegationSpan.Begin, LiteralSpan.Begin };
	if (!SignSpan.IsValid() || !Source.View(SignSpan).StartsWith(TEXT('-')) || !Source.View(SignSpan).RightChop(1).TrimStartAndEnd().IsEmpty())
	{
		return Fail(TEXT("a negated literal is not written with a leading minus"));
	}

	Splicer.Remove(SignSpan);
	return true;
}

static const FStringView VarKeyword = TEXTVIEW("var");

bool FSnippetSplicer::AppendSpecifier(const Verse::Vst::Node& Name, FStringView SpecifierText)
{
	EditedNodes.Add(&Name);

	FSourceSpan Span;
	if (!GetSpan(Name, Span))
	{
		return false;
	}

	// The locus of a Mutation ends on its name, whose specifiers are not the var's: the var's follow the keyword.
	int32 NameEnd = Span.End;
	if (Name.GetElementType() == Verse::Vst::NodeType::Mutation)
	{
		NameEnd = Span.Begin + VarKeyword.Len();
		if (NameEnd > Span.End || !Source.View(FSourceSpan{ Span.Begin, NameEnd }).Equals(VarKeyword, ESearchCase::CaseSensitive))
		{
			return Fail(TEXT("a var is not written as `var` and its name"));
		}
	}

	const int32 Offset = FindSpecifiersEnd(Source.GetText(), NameEnd);
	Splicer.Insert(Offset, WriteToString<64>(TEXT("<"), SpecifierText, TEXT(">")), GetTrailingRank(Name));
	return true;
}

bool FSnippetSplicer::AppendAttribute(const Verse::Vst::Node& Declaration, FStringView AttributeText)
{
	bChangesStructure = true;
	EditedNodes.Add(&Declaration);

	// The declaration's own first character: past the attributes it already has, which are written before it.
	int32 OwnBegin = INDEX_NONE;
	const TFunction<bool(const Verse::Vst::Node&)> FindOwnBegin = [this, &OwnBegin, &FindOwnBegin](const Verse::Vst::Node& Node)
	{
		const FSourceSpan Span = Source.ToSpan(Node.Whence());
		if (!Span.IsValid())
		{
			return false;
		}

		bool bHasPrependedAttribute = false;
		if (Node.GetAux().IsValid())
		{
			for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Holder : Node.GetAux()->GetChildren())
			{
				bHasPrependedAttribute |= IsPrependAttributeHolder(*Holder);
			}
		}

		// A node's own locus may start at its attributes, so only what is under it tells where its text starts.
		if (!bHasPrependedAttribute || Node.GetChildCount() == 0)
		{
			OwnBegin = OwnBegin == INDEX_NONE ? Span.Begin : FMath::Min(OwnBegin, Span.Begin);
		}

		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
		{
			if (!FindOwnBegin(*Child))
			{
				return false;
			}
		}

		return true;
	};

	if (!FindOwnBegin(Declaration) || OwnBegin == INDEX_NONE)
	{
		return Fail(TEXT("a declaration's locus is not in the text"));
	}

	const int32 Line = Source.GetLineIndex(OwnBegin);
	const FStringView Indent = Source.GetLineIndent(Line);
	const FStringView LineBreak = Source.GetLineBreak(Line);
	if (Source.GetLineStart(Line) + Indent.Len() == OwnBegin)
	{
		Splicer.Insert(Source.GetLineStart(Line),
			WriteToString<256>(Indent, Reindent(AttributeText, Indent, GetIndentUnit(OwnBegin), LineBreak), LineBreak), GetLeadingRank(Declaration));
	}
	else
	{
		Splicer.Insert(OwnBegin, WriteToString<256>(AttributeText, TEXT(" ")), GetLeadingRank(Declaration));
	}

	return true;
}

bool FSnippetSplicer::MakeVar(const Verse::Vst::Node& Name, FStringView VarSpecifierText)
{
	EditedNodes.Add(&Name);

	FSourceSpan Span;
	if (!GetSpan(Name, Span))
	{
		return false;
	}

	if (VarSpecifierText.IsEmpty())
	{
		Splicer.Insert(Span.Begin, WriteToString<16>(VarKeyword, TEXT(" ")), GetLeadingRank(Name));
	}
	else
	{
		Splicer.Insert(Span.Begin, WriteToString<64>(VarKeyword, TEXT("<"), VarSpecifierText, TEXT("> ")), GetLeadingRank(Name));
	}
	return true;
}

bool FSnippetSplicer::MakeValue(const Verse::Vst::Node& Mutation)
{
	EditedNodes.Add(&Mutation);

	const FString& Text = Source.GetText();

	FSourceSpan MutationSpan;
	FSourceSpan NameSpan;
	if (Mutation.GetChildCount() == 0 || !GetSpan(Mutation, MutationSpan) || !GetSpan(*Mutation.GetChildren()[0], NameSpan))
	{
		return Fail(TEXT("a var has no name in the text"));
	}

	// `var`, the specifiers it carries and the blanks after them go; a comment before the name stays.
	const int32 KeywordEnd = MutationSpan.Begin + VarKeyword.Len();
	if (NameSpan.Begin < KeywordEnd || !Source.View(FSourceSpan{ MutationSpan.Begin, KeywordEnd }).Equals(VarKeyword, ESearchCase::CaseSensitive))
	{
		return Fail(TEXT("a var is not written as `var` and its name"));
	}

	int32 RemovedEnd = SkipSpecifiers(Text, KeywordEnd);
	while (RemovedEnd < NameSpan.Begin && IsBlankChar(Text[RemovedEnd]))
	{
		++RemovedEnd;
	}

	if (RemovedEnd > NameSpan.Begin || SkipBlanksAndBlockComments(Text, RemovedEnd, NameSpan.Begin) != NameSpan.Begin)
	{
		return Fail(TEXT("a var is not written as `var` and its name"));
	}

	Splicer.Remove(FSourceSpan{ MutationSpan.Begin, RemovedEnd });
	return true;
}

bool FSnippetSplicer::AppendInitializer(const Verse::Vst::Node& Declaration, FStringView ValueText)
{
	bChangesStructure = true;
	EditedNodes.Add(&Declaration);

	FSourceSpan Extent;
	if (!GetExtent(Declaration, Extent))
	{
		return false;
	}

	const int32 Line = Source.GetLineIndex(Extent.Begin);
	Splicer.Insert(Extent.End, WriteToString<256>(TEXT(" = "), Reindent(ValueText, Source.GetLineIndent(Line), GetIndentUnit(Extent.Begin), Source.GetLineBreak(Line))), GetTrailingRank(Declaration));
	return true;
}

FSnippetSplicer::FListEdit& FSnippetSplicer::FindOrAddListEdit(const Verse::Vst::Node& Container, bool bItemsAreLines)
{
	for (FListEdit& Edit : ListEdits)
	{
		if (Edit.Container == &Container)
		{
			Edit.bItemsAreLines |= bItemsAreLines;
			return Edit;
		}
	}

	FListEdit& Edit = ListEdits.AddDefaulted_GetRef();
	Edit.Container = &Container;
	Edit.bItemsAreLines = bItemsAreLines;
	return Edit;
}

bool FSnippetSplicer::AppendArgument(const Verse::Vst::Node& Macro, FStringView ArgumentText)
{
	bChangesStructure = true;
	EditedNodes.Add(&Macro);

	if (Macro.GetElementType() != Verse::Vst::NodeType::Macro
		|| Macro.GetChildCount() < 2
		|| Macro.GetChildren()[1]->GetElementType() != Verse::Vst::NodeType::Clause)
	{
		return Fail(TEXT("an archetype or an array is not written as a macro"));
	}

	// A parametric class's archetype, `name(t){...}`: its type arguments are the clause at 1, its members' the one after.
	if (Macro.GetChildCount() != 2)
	{
		return Fail(TEXT("an archetype is written with type arguments"));
	}

	FindOrAddListEdit(*Macro.GetChildren()[1], /*bItemsAreLines*/ false).Appended.Emplace(ArgumentText);
	return true;
}

bool FSnippetSplicer::AppendMember(const Verse::Vst::Node& ClassMacro, FStringView DeclarationText)
{
	bChangesStructure = true;
	EditedNodes.Add(&ClassMacro);

	if (ClassMacro.GetElementType() != Verse::Vst::NodeType::Macro
		|| ClassMacro.GetChildCount() < 2
		|| ClassMacro.GetChildren()[ClassMacro.GetChildCount() - 1]->GetElementType() != Verse::Vst::NodeType::Clause)
	{
		return Fail(TEXT("a class is not written as a macro with a body"));
	}

	FindOrAddListEdit(*ClassMacro.GetChildren()[ClassMacro.GetChildCount() - 1], /*bItemsAreLines*/ true).Appended.Emplace(DeclarationText);
	return true;
}

bool FSnippetSplicer::AppendSupertypes(const Verse::Vst::Node& ClassMacro, TConstArrayView<FString> Names)
{
	bChangesStructure = true;
	EditedNodes.Add(&ClassMacro);

	if (ClassMacro.GetElementType() != Verse::Vst::NodeType::Macro || ClassMacro.GetChildCount() < 2)
	{
		return Fail(TEXT("a class is not written as a macro with a body"));
	}

	if (Names.IsEmpty())
	{
		return true;
	}

	const Verse::Vst::Node& Second = *ClassMacro.GetChildren()[1];
	if (IsSuperClause(Second))
	{
		FListEdit& Edit = FindOrAddListEdit(Second, /*bItemsAreLines*/ false);
		for (const FString& Name : Names)
		{
			Edit.Appended.Add(Name);
		}

		return true;
	}

	FSourceSpan KeywordSpan;
	if (!GetSpan(*ClassMacro.GetChildren()[0], KeywordSpan))
	{
		return false;
	}

	Splicer.Insert(FindSpecifiersEnd(Source.GetText(), KeywordSpan.End), WriteToString<256>(TEXT("("), FString::Join(Names, TEXT(", ")), TEXT(")")), GetTrailingRank(ClassMacro));
	return true;
}

bool FSnippetSplicer::ReplaceNode(const Verse::Vst::Node& Node, FStringView NewText, bool bWithComments)
{
	bChangesStructure = true;
	EditedNodes.Add(&Node);

	const FSourceSpan Extent = FindExtent(Source, Node, bWithComments);
	if (!Extent.IsValid())
	{
		return Fail(TEXT("a node's locus is not in the text"));
	}

	const int32 Line = Source.GetLineIndex(Extent.Begin);
	const FString LaidOut = Reindent(NewText, Source.GetLineIndent(Line), GetIndentUnit(Extent.Begin), Source.GetLineBreak(Line));

	// What follows the node on its line would follow the last line of a text of several, inside its block if it
	// ends with one.
	if (ContainsLineBreak(LaidOut) && !EndsItsLine(Extent))
	{
		// What closes the node's list, or the member written after it on a line the node starts, goes on a line of
		// its own under the new text. Anything else is not for this to move.
		const FString& Text = Source.GetText();
		int32 Rest = Extent.End;
		while (Rest < Text.Len() && IsBlankChar(Text[Rest]))
		{
			++Rest;
		}

		const bool bIsFollowedBySemicolon = Rest < Text.Len() && Text[Rest] == TEXT(';');
		if (bIsFollowedBySemicolon)
		{
			++Rest;
			while (Rest < Text.Len() && IsBlankChar(Text[Rest]))
			{
				++Rest;
			}
		}

		const bool bIsFollowedByCloser = Rest < Text.Len() && Text[Rest] == TEXT('}');
		if (!bIsFollowedByCloser && !(bIsFollowedBySemicolon && StartsItsLine(Extent)))
		{
			return Fail(TEXT("writing a text of several lines over what is followed on its line"));
		}

		Splicer.Replace(FSourceSpan{ Extent.Begin, Rest }, WriteToString<512>(LaidOut, Source.GetLineBreak(Line), Source.GetLineIndent(Line)));
		return true;
	}

	Splicer.Replace(Extent, LaidOut);
	return true;
}

bool FSnippetSplicer::ReplaceNodeWith(const Verse::Vst::Node& Node, FStringView PrintedText)
{
	return ReplaceNode(Node, UnescapeNonAscii(FString(PrintedText)));
}

bool FSnippetSplicer::ReplaceNodeAndComments(const Verse::Vst::Node& Node, FStringView PrintedText)
{
	return ReplaceNode(Node, UnescapeNonAscii(FString(PrintedText)), /*bWithComments*/ true);
}

bool FSnippetSplicer::ReplaceSpecifier(const Verse::Vst::Node& Specifier, FStringView SpecifierText)
{
	bChangesStructure = true;
	EditedNodes.Add(&Specifier);

	FSourceSpan Extent;
	if (!GetExtent(Specifier, Extent))
	{
		return false;
	}

	// Read off the text from the specifier's `<` to its `>`: the loci under a specifier written with a module list
	// may or may not take in the brackets and the braces, so their union is not known to be what is to go.
	const FString& Text = Source.GetText();
	int32 Open = Extent.Begin;
	if (Open >= Text.Len() || Text[Open] != TEXT('<'))
	{
		do
		{
			--Open;
		}
		while (Open >= 0 && IsBlankChar(Text[Open]));
	}

	if (Open < 0 || Text[Open] != TEXT('<') || StartsBlockComment(Text, Open) || StartsIndentedComment(Text, Open))
	{
		return Fail(TEXT("a specifier is not written between angle brackets"));
	}

	int32 Close = Open + 1;
	int32 BraceDepth = 0;
	for (; Close < Text.Len(); ++Close)
	{
		const TCHAR Char = Text[Close];
		if (Char == TEXT('>') && BraceDepth == 0)
		{
			break;
		}

		if (Char == TEXT('<') || Char == TEXT('>') || Char == TEXT('#') || Char == TEXT('"') || IsLineBreakChar(Char))
		{
			return Fail(TEXT("a specifier is written over several lines, or with a comment or a string in it"));
		}

		BraceDepth += Char == TEXT('{') ? 1 : (Char == TEXT('}') ? -1 : 0);
		if (BraceDepth < 0)
		{
			break;
		}
	}

	if (Close >= Text.Len() || Text[Close] != TEXT('>') || Extent.End > Close + 1)
	{
		return Fail(TEXT("a specifier is not written between angle brackets"));
	}

	Splicer.Replace(FSourceSpan{ Open + 1, Close }, SpecifierText);
	return true;
}

bool FSnippetSplicer::RemoveSpecifier(const Verse::Vst::Node& Specifier)
{
	const FString& Text = Source.GetText();

	FSourceSpan Extent;
	if (!GetExtent(Specifier, Extent))
	{
		return false;
	}

	if (!(Extent.Len() >= 2 && Text[Extent.Begin] == TEXT('<') && Text[Extent.End - 1] == TEXT('>')))
	{
		if (Extent.Begin == 0 || Extent.End >= Text.Len() || Text[Extent.Begin - 1] != TEXT('<') || Text[Extent.End] != TEXT('>'))
		{
			return Fail(TEXT("a specifier is not written between angle brackets"));
		}

		--Extent.Begin;
		++Extent.End;
	}

	Splicer.Remove(Extent);
	return true;
}

bool FSnippetSplicer::RemoveNode(const Verse::Vst::Node& Node)
{
	bChangesStructure = true;
	EditedNodes.Add(&Node);

	const Verse::Vst::Node* Parent = Node.GetParent();
	if (Parent == nullptr)
	{
		return Fail(TEXT("a node to remove has no parent"));
	}

	if (IsAuxOfItsParent(*Parent))
	{
		if (!IsPrependAttributeHolder(Node))
		{
			return RemoveSpecifier(Node);
		}

		FSourceSpan Extent;
		if (!GetExtent(Node, Extent))
		{
			return false;
		}

		const FString& Text = Source.GetText();
		if (Extent.Begin >= Text.Len() || Text[Extent.Begin] != TEXT('@'))
		{
			if (Extent.Begin == 0 || Text[Extent.Begin - 1] != TEXT('@'))
			{
				return Fail(TEXT("an attribute is not written with a leading @"));
			}

			--Extent.Begin;
		}

		// An indented comment after the attribute holds the lines under it only while it starts on the attribute's
		// line: it goes with the attribute. A block comment stands without it, and stays.
		int32 AfterBlanks = Extent.End;
		while (AfterBlanks < Text.Len() && IsBlankChar(Text[AfterBlanks]))
		{
			++AfterBlanks;
		}

		if (StartsIndentedComment(Text, AfterBlanks))
		{
			Extent.End = SkipComment(Text, AfterBlanks);
		}

		RemovedAttributes.Add(Extent);
		return true;
	}

	if (Parent->GetElementType() != Verse::Vst::NodeType::Clause && Parent->GetElementType() != Verse::Vst::NodeType::Snippet)
	{
		return Fail(TEXT("a node to remove is not an item of a list"));
	}

	FindOrAddListEdit(*Parent, /*bItemsAreLines*/ false).Removed.Add(&Node);
	return true;
}

bool FSnippetSplicer::ResolveAttributeRemovals()
{
	const FString& Text = Source.GetText();

	RemovedAttributes.Sort([](const FSourceSpan& A, const FSourceSpan& B)
		{
			return A.Begin < B.Begin;
		});

	for (int32 Index = 0; Index < RemovedAttributes.Num(); ++Index)
	{
		// Attributes removed side by side go as one: together they may be all their line holds.
		FSourceSpan Run = RemovedAttributes[Index];
		while (Index + 1 < RemovedAttributes.Num() && RemovedAttributes[Index + 1].Begin >= Run.End)
		{
			const FStringView Between = Source.View(FSourceSpan{ Run.End, RemovedAttributes[Index + 1].Begin });
			if (!Between.TrimStartAndEnd().IsEmpty() || ContainsLineBreak(Between))
			{
				break;
			}

			Run.End = RemovedAttributes[++Index].End;
		}

		// With their line when nothing else is on it: a comment before them on it is something else.
		const int32 RunLine = Source.GetLineIndex(Run.Begin);
		if (Source.GetLineStart(RunLine) + Source.GetLineIndent(RunLine).Len() == Run.Begin && EndsItsLine(Run))
		{
			Splicer.Remove(FSourceSpan{ Source.GetLineStart(RunLine), Source.GetLineEnd(GetLastLine(Run)) });
			continue;
		}

		while (Run.End < Text.Len() && IsBlankChar(Text[Run.End]))
		{
			++Run.End;
		}

		// The last thing on its line takes the blanks before it instead, so that none is left at the line's end.
		if (Run.End == Source.GetLineContentEnd(Source.GetLineIndex(Run.End)))
		{
			while (Run.Begin > 0 && IsBlankChar(Text[Run.Begin - 1]))
			{
				--Run.Begin;
			}
		}

		Splicer.Remove(Run);
	}

	RemovedAttributes.Reset();
	return true;
}

bool FSnippetSplicer::AppendUsings(const Verse::Vst::Snippet& Root, TConstArrayView<FString> ModulePaths)
{
	if (ModulePaths.IsEmpty())
	{
		return true;
	}

	bChangesStructure = true;

	const Verse::Vst::Node* LastUsing = nullptr;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Root.GetChildren())
	{
		if (FWriter::IsUsingNode(*Child))
		{
			LastUsing = &*Child;
		}
	}

	if (LastUsing != nullptr)
	{
		EditedNodes.Add(LastUsing);
	}

	// After a byte order mark, which is to stay the first thing in the text.
	constexpr TCHAR ByteOrderMark = 0xFEFF;
	int32 Offset = Source.Len() > 0 && Source.GetText()[0] == ByteOrderMark ? 1 : 0;
	int32 Line = 0;
	bool bBreakBefore = false;

	if (LastUsing != nullptr)
	{
		FSourceSpan Extent;
		if (!GetExtent(*LastUsing, Extent))
		{
			return false;
		}

		Extent.End = SkipCommentsRunningPastLine(Source.GetText(), Extent.End);
		if (!OwnsItsLines(Extent))
		{
			return Fail(TEXT("a using is not written on a line of its own"));
		}

		Line = GetLastLine(Extent);
		Offset = Source.GetLineEnd(Line);
		bBreakBefore = Source.GetLineContentEnd(Line) == Offset;
	}

	const FStringView LineBreak = Source.GetLineBreak(Line);

	TStringBuilder<256> Lines;
	for (const FString& ModulePath : ModulePaths)
	{
		if (bBreakBefore)
		{
			Lines.Append(LineBreak);
		}

		Lines.Append(TEXT("using { "));
		Lines.Append(ModulePath);
		Lines.Append(TEXT(" }"));

		if (!bBreakBefore)
		{
			Lines.Append(LineBreak);
		}
	}

	if (LastUsing == nullptr && Source.Len() > Offset && !Source.IsLineBlank(0))
	{
		Lines.Append(LineBreak);
	}

	Splicer.Insert(Offset, Lines, GetLeadingRank(Root));
	return true;
}

bool FSnippetSplicer::AppendTopLevelDeclaration(const Verse::Vst::Snippet& Root, FStringView DeclarationText)
{
	bChangesStructure = true;

	const int32 Rank = GetTrailingRank(Root);

	if (Root.GetChildCount() == 0)
	{
		// A text that declares nothing may still hold comments, which the declaration goes under.
		const FStringView LineBreak = Source.GetLineBreak(Source.GetLineNum() - 1);
		Splicer.Insert(Source.Len(), WriteToString<512>(Reindent(DeclarationText, FStringView(), GetIndentUnit(Source.Len()), LineBreak), LineBreak), Rank);
		return true;
	}

	const Verse::Vst::Node& Last = *Root.GetChildren()[Root.GetChildCount() - 1];
	EditedNodes.Add(&Last);

	FSourceSpan LastExtent;
	if (!GetExtent(Last, LastExtent))
	{
		return false;
	}

	if (!OwnsItsLines(LastExtent))
	{
		return Fail(TEXT("the last declaration of a file to declare under is not written on lines of its own"));
	}

	// On the line under the last declaration, with no blank line between: as the whole file is printed.
	const int32 LastLine = GetLastLine(LastExtent);
	const FStringView LineBreak = Source.GetLineBreak(LastLine);
	const FString Declaration = Reindent(DeclarationText, FStringView(), GetIndentUnit(LastExtent.Begin), LineBreak);
	const int32 Offset = Source.GetLineEnd(LastLine);
	if (Source.GetLineContentEnd(LastLine) == Offset)
	{
		Splicer.Insert(Offset, WriteToString<512>(LineBreak, Declaration), Rank);
	}
	else
	{
		Splicer.Insert(Offset, WriteToString<512>(Declaration, LineBreak), Rank);
	}

	return true;
}

bool FSnippetSplicer::AppendToEmptyList(const FListEdit& Edit)
{
	if (Edit.Appended.IsEmpty())
	{
		return true;
	}

	FSourceSpan Span;
	FSourceSpan Bracketed;
	if (!GetSpan(*Edit.Container, Span))
	{
		return false;
	}

	if (const int32 ColonOffset = FindColon(Source.GetText(), *Edit.Container, Span); ColonOffset != INDEX_NONE && Edit.bItemsAreLines)
	{
		const int32 ColonLine = Source.GetLineIndex(ColonOffset);
		const int32 Offset = Source.GetLineEnd(ColonLine);
		const bool bBreakBefore = Source.GetLineContentEnd(ColonLine) == Offset;
		const FStringView LineBreak = Source.GetLineBreak(ColonLine);
		const FString IndentUnit = GetIndentUnit(ColonOffset);
		const FString MemberIndent = FString(Source.GetLineIndent(ColonLine)) + IndentUnit;

		TStringBuilder<512> Lines;
		for (const FString& Declaration : Edit.Appended)
		{
			if (bBreakBefore)
			{
				Lines.Append(LineBreak);
			}

			Lines.Append(MemberIndent);
			Lines.Append(Reindent(Declaration, MemberIndent, IndentUnit, LineBreak));

			if (!bBreakBefore)
			{
				Lines.Append(LineBreak);
			}
		}

		Splicer.Insert(Offset, Lines, GetTrailingRank(*Edit.Container));
		return true;
	}

	if (!FindBracketedSpan(Source.GetText(), Span, TEXT('{'), TEXT('}'), Bracketed))
	{
		return Fail(TEXT("an empty body or argument list is not written between braces"));
	}

	const FSourceSpan Inside{ Bracketed.Begin + 1, Bracketed.End - 1 };
	const bool bHoldsComments = !Source.View(Inside).TrimStartAndEnd().IsEmpty();
	if (bHoldsComments && !Edit.bItemsAreLines)
	{
		return Fail(TEXT("an empty argument list holds text"));
	}

	if (!Edit.bItemsAreLines)
	{
		Splicer.Replace(Inside, FString::Join(Edit.Appended, TEXT(", ")));
		return true;
	}

	const int32 HeaderLine = Source.GetLineIndex(Bracketed.Begin);
	const FStringView LineBreak = Source.GetLineBreak(HeaderLine);
	const FStringView HeaderIndent = Source.GetLineIndent(HeaderLine);
	const FString IndentUnit = GetIndentUnit(Bracketed.Begin);
	const FString MemberIndent = FString(HeaderIndent) + IndentUnit;

	if (bHoldsComments)
	{
		// The comments stay where they are, and the members go on lines above the closing brace.
		const int32 CloserLine = Source.GetLineIndex(Inside.End);
		const int32 CloserLineStart = Source.GetLineStart(CloserLine);
		if (CloserLine == HeaderLine || !Source.View(FSourceSpan{ CloserLineStart, Inside.End }).TrimStartAndEnd().IsEmpty())
		{
			return Fail(TEXT("an empty body holds a comment on the line of its closing brace"));
		}

		TStringBuilder<512> MemberLines;
		for (const FString& Declaration : Edit.Appended)
		{
			MemberLines.Append(MemberIndent);
			MemberLines.Append(Reindent(Declaration, MemberIndent, IndentUnit, LineBreak));
			MemberLines.Append(LineBreak);
		}

		Splicer.Insert(CloserLineStart, MemberLines, GetTrailingRank(*Edit.Container));
		return true;
	}

	TStringBuilder<512> Lines;
	Lines.Append(LineBreak);
	for (const FString& Declaration : Edit.Appended)
	{
		Lines.Append(MemberIndent);
		Lines.Append(Reindent(Declaration, MemberIndent, IndentUnit, LineBreak));
		Lines.Append(LineBreak);
	}
	Lines.Append(HeaderIndent);

	Splicer.Replace(Inside, Lines);
	return true;
}

bool FSnippetSplicer::ResolveListEdit(const FListEdit& Edit)
{
	const FString& Text = Source.GetText();

	TArray<const Verse::Vst::Node*> Items;
	TArray<FSourceSpan> Extents;
	TArray<bool> OwnsLines;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Edit.Container->GetChildren())
	{
		FSourceSpan Extent;
		if (!GetExtent(*Child, Extent))
		{
			return false;
		}

		Extent.End = SkipCommentsRunningPastLine(Text, Extent.End);

		// A comment standing where an item would is one only when it has lines of its own, where a new item can
		// follow it: one after the opening of the list is on the line of what opens it.
		const bool bOwnsItsLines = OwnsItsLines(Extent);
		if (Child->GetElementType() == Verse::Vst::NodeType::Comment && !bOwnsItsLines)
		{
			continue;
		}

		Items.Add(&*Child);
		Extents.Add(Extent);
		OwnsLines.Add(bOwnsItsLines);
	}

	if (Items.IsEmpty())
	{
		return AppendToEmptyList(Edit);
	}

	const int32 LastIndex = Items.Num() - 1;

	// A separator written after the last item separates it from nothing. When it ends the item's line it is the
	// item's, and goes where the item goes. When what closes the list follows it, it is written with that.
	bool bLastHasOwnSeparator = false;
	bool bCloserHasSeparator = false;
	const int32 AfterLast = SkipBlanksAndBlockComments(Text, Extents[LastIndex].End, Text.Len());
	if (AfterLast < Text.Len() && (Text[AfterLast] == TEXT(';') || Text[AfterLast] == TEXT(',')))
	{
		const int32 AfterSeparator = SkipBlanksAndBlockComments(Text, AfterLast + 1, Text.Len());
		if (AfterSeparator >= Text.Len() || IsLineBreakChar(Text[AfterSeparator]) || Text[AfterSeparator] == TEXT('#'))
		{
			bLastHasOwnSeparator = true;
			Extents[LastIndex].End = AfterLast + 1;
			OwnsLines[LastIndex] = OwnsItsLines(Extents[LastIndex]);
		}
		else
		{
			bCloserHasSeparator = true;
		}
	}

	// How the list separates its items, read between each two: a `,` or a `;`, or nothing but a line break.
	TArray<int32> SeparatorOffsets;
	SeparatorOffsets.Init(INDEX_NONE, Items.Num());
	TCHAR SeparatorChar = 0;
	FString Separator;
	for (int32 Index = 0; Index < LastIndex; ++Index)
	{
		if (Extents[Index].End > Extents[Index + 1].Begin)
		{
			return Fail(TEXT("two items of a list overlap in the text"));
		}

		const FStringView Between = Source.View(FSourceSpan{ Extents[Index].End, Extents[Index + 1].Begin });
		const int32 SeparatorIndex = FindSeparator(Between);
		if (SeparatorIndex == INDEX_NONE)
		{
			if (!ContainsLineBreak(Between))
			{
				return Fail(TEXT("two items of a list are separated by neither a separator nor a line break"));
			}

			continue;
		}

		SeparatorOffsets[Index] = Extents[Index].End + SeparatorIndex;
		if (SeparatorChar == 0)
		{
			// Whole, with the line break and the indentation of a list written one item a line; not with a comment.
			int32 CommentIndex = INDEX_NONE;
			SeparatorChar = Between[SeparatorIndex];
			Separator = Between.FindChar(TEXT('#'), CommentIndex) ? FString::Chr(SeparatorChar) + TEXT(" ") : FString(Between);
		}
	}

	const bool bHasSeparators = SeparatorChar != 0;

	const auto IsRemoved = [&Edit, &Items](int32 Index)
	{
		return Edit.Removed.Contains(Items[Index]);
	};

	int32 LastKept = INDEX_NONE;
	bool bAllOwnTheirLines = true;
	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		bAllOwnTheirLines &= OwnsLines[Index];
		if (!IsRemoved(Index))
		{
			LastKept = Index;
		}
	}

	// With no item left, the separator before what closes the list has nothing to follow: it goes with the last.
	if (LastKept == INDEX_NONE && bCloserHasSeparator)
	{
		Extents[LastIndex].End = AfterLast + 1;
		bCloserHasSeparator = false;
	}

	if (LastKept == INDEX_NONE && Edit.Appended.IsEmpty())
	{
		// The clause of supertypes goes with its last one: `class()` is not how a class with none is written.
		if (IsSuperClause(*Edit.Container))
		{
			FSourceSpan Bracketed;
			if (!FindBracketedSpan(Text, FSourceSpan{ Extents[0].Begin, Extents.Last().End }, TEXT('('), TEXT(')'), Bracketed))
			{
				return Fail(TEXT("the supertypes are not written between parentheses"));
			}

			Splicer.Remove(Bracketed);
			return true;
		}

		FSourceSpan ContainerSpan;
		if (!GetSpan(*Edit.Container, ContainerSpan))
		{
			return false;
		}

		if (const int32 ColonOffset = FindColon(Text, *Edit.Container, ContainerSpan); ColonOffset != INDEX_NONE)
		{
			ReplaceColonWithBraces(Splicer, Text, ColonOffset);
		}
	}

	// Whether the last kept item still has the separator written after it, when what followed it is removed.
	bool bLastKeptHasSeparator = false;

	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		if (!IsRemoved(Index))
		{
			continue;
		}

		// Items removed side by side go as one, unless a comment of its own stands between two of them: not on the
		// line of the one, not directly above the other. Each side is then removed apart and the comment stays.
		const auto HasOwnCommentBetween = [this, &Extents, &OwnsLines](int32 Before, int32 After)
		{
			if (!OwnsLines[Before] || !OwnsLines[After])
			{
				return false;
			}

			const int32 FloorLine = GetLastLine(Extents[Before]) + 1;
			const int32 AttachedLine = FindAttachedCommentLine(Source.GetLineIndex(Extents[After].Begin), FloorLine);
			for (int32 Line = FloorLine; Line < AttachedLine; ++Line)
			{
				if (!Source.IsLineBlank(Line))
				{
					return true;
				}
			}

			return false;
		};

		int32 RunEnd = Index;
		while (RunEnd + 1 < Items.Num() && IsRemoved(RunEnd + 1) && !HasOwnCommentBetween(RunEnd, RunEnd + 1))
		{
			++RunEnd;
		}

		// The run has its lines to itself when its first item starts one and its last ends one, though some of its
		// items share a line with one another.
		const bool bRunOwnsItsLines = StartsItsLine(Extents[Index]) && EndsItsLine(Extents[RunEnd]);

		int32 PreviousKept = Index - 1;
		while (PreviousKept >= 0 && IsRemoved(PreviousKept))
		{
			--PreviousKept;
		}

		const bool bIsKeptBefore = Index > 0;
		const bool bIsKeptAfter = RunEnd < LastKept;

		if (bRunOwnsItsLines)
		{
			const int32 ItemFirstLine = Source.GetLineIndex(Extents[Index].Begin);
			const int32 FloorLine = bIsKeptBefore ? GetLastLine(Extents[Index - 1]) + 1 : 0;

			// The comment lines directly above a declaration are about it, and go with it.
			int32 FirstLine = FindAttachedCommentLine(ItemFirstLine, FloorLine);
			int32 LastLine = GetLastLine(Extents[RunEnd]);

			// A removal between two blank lines, or between a blank line and the end of what holds it, would leave the
			// gap doubled: the blank lines above go with it. The first item of a body, which has none above, takes
			// those under it instead, so that the next one does not start with a gap.
			const int32 NextLine = LastLine + 1;
			const bool bIsFollowedByGap = NextLine >= Source.GetLineNum()
				|| Source.IsLineBlank(NextLine)
				|| Source.GetLineIndent(NextLine).Len() < Source.GetLineIndent(ItemFirstLine).Len();
			const bool bIsUnderBlankLine = FirstLine > FloorLine && Source.IsLineBlank(FirstLine - 1);
			if (bIsFollowedByGap && bIsUnderBlankLine)
			{
				while (FirstLine > FloorLine && Source.IsLineBlank(FirstLine - 1))
				{
					--FirstLine;
				}
			}
			else if (PreviousKept == INDEX_NONE && bIsKeptAfter)
			{
				while (LastLine + 1 < Source.GetLineNum() - 1 && Source.IsLineBlank(LastLine + 1))
				{
					++LastLine;
				}
			}

			Splicer.Remove(FSourceSpan{ Source.GetLineStart(FirstLine), Source.GetLineEnd(LastLine) });

			// In a list written with commas, the item now last gives up the one after it. A `;` may end a last line.
			if (PreviousKept != INDEX_NONE && RunEnd == LastIndex && SeparatorOffsets[PreviousKept] != INDEX_NONE)
			{
				if (SeparatorChar == TEXT(',') && Edit.Appended.IsEmpty())
				{
					Splicer.Remove(FSourceSpan{ SeparatorOffsets[PreviousKept], SeparatorOffsets[PreviousKept] + 1 });
				}
				else
				{
					bLastKeptHasSeparator = true;
				}
			}
		}
		else if (bHasSeparators)
		{
			if (bIsKeptAfter)
			{
				// With the separator after it. What is written between the separator before it and the item is about
				// the item and goes too; what follows its own separator is about the next.
				if (SeparatorOffsets[RunEnd] == INDEX_NONE)
				{
					// The last on its line, before a line break: it goes with the separator before it instead.
					if (!bIsKeptBefore || SeparatorOffsets[Index - 1] == INDEX_NONE)
					{
						return Fail(TEXT("an item of a list written with separators has none beside it"));
					}

					Splicer.Remove(FSourceSpan{ SeparatorOffsets[Index - 1], Extents[RunEnd].End });
					Index = RunEnd;
					continue;
				}

				int32 Begin = Extents[Index].Begin;
				if (bIsKeptBefore && SeparatorOffsets[Index - 1] != INDEX_NONE
					&& !ContainsLineBreak(Source.View(FSourceSpan{ SeparatorOffsets[Index - 1], Extents[Index].Begin })))
				{
					Begin = SeparatorOffsets[Index - 1] + 1;
					while (Begin < Extents[Index].Begin && IsBlankChar(Text[Begin]))
					{
						++Begin;
					}
				}

				int32 End = SeparatorOffsets[RunEnd] + 1;
				while (End < Text.Len() && IsBlankChar(Text[End]))
				{
					++End;
				}

				// The last on its line: the blanks before it would be left to end the line.
				if (End >= Text.Len() || IsLineBreakChar(Text[End]))
				{
					while (Begin > 0 && IsBlankChar(Text[Begin - 1]))
					{
						--Begin;
					}
				}

				Splicer.Remove(FSourceSpan{ Begin, End });
			}
			else if (bIsKeptBefore)
			{
				// With the separator before it, which the item before it no longer needs.
				if (SeparatorOffsets[Index - 1] == INDEX_NONE)
				{
					return Fail(TEXT("an item of a list written with separators has none before it"));
				}

				Splicer.Remove(FSourceSpan{ SeparatorOffsets[Index - 1], Extents[RunEnd].End });
			}
			else
			{
				Splicer.Remove(FSourceSpan{ Extents[Index].Begin, Extents[RunEnd].End });
			}
		}
		else if (StartsItsLine(Extents[Index]) && Source.GetLineIndex(Extents[Index].Begin) > 0)
		{
			// On lines of its own but for what closes the list after it: its lines go, and what closes the list
			// moves up to the end of the line before. Unless that line ends in a comment, which would take it in:
			// what closes the list then stays on the line it is on.
			// The comment lines directly above the item are about it and go with it.
			const int32 ItemLine = Source.GetLineIndex(Extents[Index].Begin);
			const int32 FloorLine = bIsKeptBefore ? GetLastLine(Extents[Index - 1]) + 1 : 0;
			const int32 FirstLine = FMath::Max(FindAttachedCommentLine(ItemLine, FloorLine), 1);
			if (IsLineEndInComment(FirstLine - 1) || Source.IsLineBlank(FirstLine - 1))
			{
				FSourceSpan ContainerSpan;
				if (!GetSpan(*Edit.Container, ContainerSpan))
				{
					return false;
				}

				int32 CloserBegin = Extents[RunEnd].End;
				while (CloserBegin < Text.Len() && IsBlankChar(Text[CloserBegin]))
				{
					++CloserBegin;
				}

				// A separator before what closes the list cannot start a line: it goes with the item.
				if (bCloserHasSeparator && RunEnd == LastIndex && CloserBegin < Text.Len() && (Text[CloserBegin] == TEXT(';') || Text[CloserBegin] == TEXT(',')))
				{
					++CloserBegin;
					while (CloserBegin < Text.Len() && IsBlankChar(Text[CloserBegin]))
					{
						++CloserBegin;
					}
				}

				Splicer.Replace(FSourceSpan{ Source.GetLineStart(FirstLine), CloserBegin }, Source.GetLineIndent(Source.GetLineIndex(ContainerSpan.Begin)));
			}
			else
			{
				Splicer.Remove(FSourceSpan{ Source.GetLineContentEnd(FirstLine - 1), Extents[RunEnd].End });
			}
		}
		else
		{
			Splicer.Remove(FSourceSpan{ Extents[Index].Begin, bIsKeptAfter ? Extents[RunEnd + 1].Begin : Extents[RunEnd].End });
		}

		Index = RunEnd;
	}

	if (Edit.Appended.IsEmpty())
	{
		return true;
	}

	// Items each on lines of their own take new ones as lines, and so does a body some members of which share a
	// line, under the last of them; any other list takes them after a separator.
	const bool bAppendsLines = bHasSeparators
		? (bAllOwnTheirLines || (Edit.bItemsAreLines && SeparatorChar == TEXT(';') && EndsItsLine(Extents.Last())))
		: (Items.Num() >= 2 || StartsItsLine(Extents[0]));
	if (bAppendsLines)
	{
		const FSourceSpan& LastExtent = Extents.Last();
		const int32 LastLine = GetLastLine(LastExtent);
		const FStringView LineBreak = Source.GetLineBreak(LastLine);

		// The indentation of an item that starts its line: the first may be on the line of what opens the list.
		int32 IndentIndex = LastIndex;
		while (IndentIndex > 0 && !StartsItsLine(Extents[IndentIndex]))
		{
			--IndentIndex;
		}

		if (!StartsItsLine(Extents[IndentIndex]))
		{
			return Fail(TEXT("no item of a list written on lines starts its line"));
		}

		const FStringView Indent = Source.GetLineIndent(Source.GetLineIndex(Extents[IndentIndex].Begin));
		const FString IndentUnit = GetIndentUnit(Extents[IndentIndex].Begin);

		// In a list written with commas, the item the new ones follow needs one when it was the last and had none.
		// Lines that end with `;` need none: the line break is enough.
		bool bWritesCommas = SeparatorChar == TEXT(',');
		if (bWritesCommas && LastKept == LastIndex)
		{
			if (HasIndentedBlock(*Items[LastKept]))
			{
				// No comma can follow an indented block, and a line break alone binds looser than the commas before
				// it: the items before would read as one tuple. The list's commas go, so that line breaks separate
				// all of its items.
				// The comma of a removed item is on its lines and goes with them.
				for (int32 Index = 0; Index < Items.Num(); ++Index)
				{
					if (SeparatorOffsets[Index] != INDEX_NONE && !IsRemoved(Index))
					{
						Splicer.Remove(FSourceSpan{ SeparatorOffsets[Index], SeparatorOffsets[Index] + 1 });
					}
				}

				bWritesCommas = false;
			}
			else if (!bLastHasOwnSeparator)
			{
				Splicer.Insert(Extents[LastKept].End, TEXTVIEW(","), GetTrailingRank(*Edit.Container));
			}
		}

		// Whole lines are added where whole lines are removed: at the start of the line after the last.
		const bool bEndsItsLine = EndsItsLine(LastExtent);
		const int32 Offset = bEndsItsLine ? Source.GetLineEnd(LastLine) : LastExtent.End;

		TStringBuilder<512> Lines;
		for (int32 Index = 0; Index < Edit.Appended.Num(); ++Index)
		{
			if (!bEndsItsLine)
			{
				Lines.Append(LineBreak);
			}

			Lines.Append(Indent);
			Lines.Append(Reindent(Edit.Appended[Index], Indent, IndentUnit, LineBreak));
			if (bWritesCommas && Index + 1 < Edit.Appended.Num())
			{
				Lines.AppendChar(TEXT(','));
			}

			if (bEndsItsLine)
			{
				Lines.Append(LineBreak);
			}
		}

		if (bEndsItsLine)
		{
			Splicer.Insert(Offset, Lines, GetTrailingRank(*Edit.Container));
			return true;
		}

		// A separator written before what closes the list stays with it, after the last of the new items. Not
		// after one of several lines, whose last line it cannot follow: it goes, and what closes the list takes a
		// line of its own.
		const bool bAppendsSeveralLines = Edit.Appended.ContainsByPredicate([](const FString& Appended)
			{
				return Appended.Contains(TEXT("\n"));
			});
		if (bCloserHasSeparator && !bAppendsSeveralLines)
		{
			Splicer.Insert(LastExtent.End, Lines, GetTrailingRank(*Edit.Container));
			return true;
		}

		// What closes the list is on the last item's line: it goes to a line of its own under the new ones, at the
		// indentation of the line the list starts on. A block cannot be followed by it on its last line.
		FSourceSpan ContainerSpan;
		if (!GetSpan(*Edit.Container, ContainerSpan))
		{
			return false;
		}

		int32 CloserBegin = LastExtent.End;
		while (CloserBegin < Text.Len() && IsBlankChar(Text[CloserBegin]))
		{
			++CloserBegin;
		}

		if (bCloserHasSeparator)
		{
			// The separator goes with the blanks. A comment between it and the item is not for this to move.
			if (Text[CloserBegin] != TEXT(';') && Text[CloserBegin] != TEXT(','))
			{
				return Fail(TEXT("adding an item of several lines before a comment and a separator"));
			}

			++CloserBegin;
			while (CloserBegin < Text.Len() && IsBlankChar(Text[CloserBegin]))
			{
				++CloserBegin;
			}
		}

		Lines.Append(LineBreak);
		Lines.Append(Source.GetLineIndent(Source.GetLineIndex(ContainerSpan.Begin)));
		Splicer.Replace(FSourceSpan{ LastExtent.End, CloserBegin }, Lines);
		return true;
	}

	const bool bAppendsSeveralLines = Edit.Appended.ContainsByPredicate([](const FString& Appended)
		{
			return Appended.Contains(TEXT("\n"));
		});
	if (bAppendsSeveralLines)
	{
		// A member of several lines added to a body written on one line, between braces: the members there stay on
		// that line, the new ones go on lines under it, and the closing brace on a line of its own under them.
		int32 CloserBegin = Extents.Last().End;
		while (CloserBegin < Text.Len() && IsBlankChar(Text[CloserBegin]))
		{
			++CloserBegin;
		}

		if (!Edit.bItemsAreLines || LastKept != LastIndex || CloserBegin >= Text.Len() || Text[CloserBegin] != TEXT('}')
			|| HasIndentedBlock(*Items[LastKept]))
		{
			return Fail(TEXT("adding an item of several lines to a list written on one"));
		}

		FSourceSpan ContainerSpan;
		if (!GetSpan(*Edit.Container, ContainerSpan))
		{
			return false;
		}

		const int32 HeaderLine = Source.GetLineIndex(ContainerSpan.Begin);
		const FStringView LineBreak = Source.GetLineBreak(HeaderLine);
		const FStringView HeaderIndent = Source.GetLineIndent(HeaderLine);
		const FString IndentUnit = GetIndentUnit(ContainerSpan.Begin);
		const FString MemberIndent = FString(HeaderIndent) + IndentUnit;

		TStringBuilder<512> Lines;
		for (const FString& Appended : Edit.Appended)
		{
			Lines.Append(LineBreak);
			Lines.Append(MemberIndent);
			Lines.Append(Reindent(Appended, MemberIndent, IndentUnit, LineBreak));
		}

		Lines.Append(LineBreak);
		Lines.Append(HeaderIndent);
		Splicer.Replace(FSourceSpan{ Extents.Last().End, CloserBegin }, Lines);
		return true;
	}

	if (!bHasSeparators)
	{
		Separator = Edit.bItemsAreLines ? TEXT("; ") : TEXT(", ");
	}

	const FString AppendedText = FString::Join(Edit.Appended, *Separator);
	if (LastKept == INDEX_NONE)
	{
		Splicer.Insert(Extents[0].Begin, AppendedText, GetTrailingRank(*Edit.Container));
		return true;
	}

	// Nothing can follow an indented block on its last line.
	if (HasIndentedBlock(*Items[LastKept]))
	{
		return Fail(TEXT("adding an item after one that ends with an indented block"));
	}

	// The separator the last kept item still has, from before what followed it was removed, is the one the new item
	// needs: the item goes after it, with what the list writes after a separator.
	int32 SeparatorCharIndex = INDEX_NONE;
	if (bLastKeptHasSeparator && Separator.FindChar(SeparatorChar, SeparatorCharIndex))
	{
		Splicer.Insert(SeparatorOffsets[LastKept] + 1, Separator.Mid(SeparatorCharIndex + 1) + AppendedText, GetTrailingRank(*Edit.Container));
		return true;
	}

	// The separator the last item is written with serves for the first of the new ones.
	if (bLastHasOwnSeparator && LastKept == LastIndex)
	{
		Splicer.Insert(Extents[LastKept].End, TEXT(" ") + AppendedText, GetTrailingRank(*Edit.Container));
		return true;
	}

	Splicer.Insert(Extents[LastKept].End, Separator + AppendedText, GetTrailingRank(*Edit.Container));
	return true;
}

bool FSnippetSplicer::IsParsedFromItsLines(const Verse::Vst::Node& Definition)
{
	const FSourceSpan Extent = FindExtent(Source, Definition, /*bWithComments*/ false);
	if (!Extent.IsValid() || !StartsItsLine(Extent))
	{
		return false;
	}

	const int32 FirstLine = Source.GetLineIndex(Extent.Begin);
	const FSourceSpan Lines{ Source.GetLineStart(FirstLine), Source.GetLineContentEnd(GetLastLine(Extent)) };
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Parsed = Private::ParseVerseText(FString(Source.View(Lines)));
	return Parsed.IsSet() && (*Parsed)->GetChildCount() == 1 && IsSameParse(Definition, *(*Parsed)->GetChildren()[0], FirstLine);
}

bool FSnippetSplicer::VerifyEditedText(const Verse::Vst::Snippet& Root, TSet<const Verse::Vst::Node*>& InOutVerified)
{
	if (InOutVerified.Contains(&Root))
	{
		return true;
	}

	// What the snippet holds directly and an edit is in. An attribute or a specifier may not
	// lead up to one; the whole text is then what the edit is in.
	TArray<const Verse::Vst::Node*> Definitions;
	bool bParsesWhole = false;
	for (const Verse::Vst::Node* Edited : EditedNodes)
	{
		const Verse::Vst::Node* Definition = Edited;
		while (Definition->GetParent() != nullptr && Definition->GetParent() != &Root)
		{
			Definition = Definition->GetParent();
		}

		if (Definition->GetParent() == nullptr)
		{
			bParsesWhole = true;
		}
		else if (!InOutVerified.Contains(Definition))
		{
			Definitions.AddUnique(Definition);
		}
	}

	// Parsing most of the text one definition at a time costs more than parsing it once.
	int32 DefinitionsLen = 0;
	for (const Verse::Vst::Node* Definition : Definitions)
	{
		const FSourceSpan Extent = FindExtent(Source, *Definition, /*bWithComments*/ false);
		DefinitionsLen += Extent.IsValid() ? Extent.Len() : Source.Len();
	}

	bParsesWhole |= DefinitionsLen > Source.Len() / 2;

	for (int32 Index = 0; Index < Definitions.Num() && !bParsesWhole; ++Index)
	{
		// Lines that do not parse alone as the definition, two definitions on one line say, settle nothing: the
		// whole text does.
		++Stats.ReparsedDefinitionNum;
		if (IsParsedFromItsLines(*Definitions[Index]))
		{
			InOutVerified.Add(Definitions[Index]);
		}
		else
		{
			bParsesWhole = true;
		}
	}

	if (bParsesWhole)
	{
		Stats.bReparsedWholeText = true;
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Parsed = Private::ParseVerseText(Source.GetText());
		if (!Parsed.IsSet() || !IsSameParse(Root, **Parsed, 0))
		{
			return Fail(TEXT("the text of what is edited is not the text its syntax tree was parsed from"));
		}

		InOutVerified.Add(&Root);
	}

	return true;
}

bool FSnippetSplicer::Apply(FString& OutText)
{
	if (!FailureReason.IsEmpty())
	{
		return false;
	}

	for (const FListEdit& Edit : ListEdits)
	{
		if (!ResolveListEdit(Edit))
		{
			return false;
		}
	}

	ListEdits.Reset();

	if (!ResolveAttributeRemovals())
	{
		return false;
	}

	if (!Splicer.Apply(OutText))
	{
		return Fail(TEXT("two edits cover the same text"));
	}

	// A text given with no line break at its end gets none, whatever its last lines were removed with.
	if (PaddedSource.IsSet())
	{
		int32 Len = OutText.Len();
		while (Len > 0 && IsLineBreakChar(OutText[Len - 1]))
		{
			--Len;
		}

		OutText.LeftInline(Len);
	}

	return true;
}

static bool IsAttributeHolderForm(Verse::Vst::Clause::EForm Form)
{
	return Form == Verse::Vst::Clause::EForm::IsPrependAttributeHolder || Form == Verse::Vst::Clause::EForm::IsAppendAttributeHolder;
}

using FCodeChildren = TArray<const Verse::Vst::Node*, TInlineAllocator<8>>;

static void GatherCodeChildren(const Verse::Vst::Node& Node, FCodeChildren& OutChildren)
{
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (Child->GetElementType() != Verse::Vst::NodeType::Comment)
		{
			OutChildren.Add(&*Child);
		}
	}
}

/** The comments written above a node, without what spells them as comments and lays them out. */
static FString GetPrefixCommentWords(const Verse::Vst::Node& Node)
{
	FString Words;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Comment : Node.GetPrefixComments())
	{
		if (Comment->GetElementType() != Verse::Vst::NodeType::Comment)
		{
			continue;
		}

		for (const TCHAR Char : Private::ToFString(Comment->As<Verse::Vst::Comment>().GetSourceText()))
		{
			if (!FChar::IsWhitespace(Char) && Char != TEXT('#') && Char != TEXT('<') && Char != TEXT('>'))
			{
				Words.AppendChar(Char);
			}
		}
		Words.AppendChar(TEXT('\n'));
	}
	return Words;
}

/** Whether Row is under the line Node's holder starts on and under what precedes Node in it: whether what starts on Row before Node, or Node itself, starts a line. */
static bool IsRowOfItsOwn(const Verse::Vst::Node& Node, uint32 Row)
{
	const Verse::Vst::Node* Parent = Node.GetParent();
	if (Parent == nullptr)
	{
		return false;
	}

	const Verse::Vst::Node* Previous = nullptr;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Parent->GetChildren())
	{
		if (&*Child == &Node)
		{
			break;
		}
		if (Child->GetElementType() != Verse::Vst::NodeType::Comment)
		{
			Previous = &*Child;
		}
	}
	if (Previous != nullptr)
	{
		return Row > Previous->Whence().EndRow();
	}

	const Verse::Vst::Node* Owner = Parent;
	while (Owner->GetElementType() == Verse::Vst::NodeType::Clause && Owner->GetParent() != nullptr)
	{
		Owner = Owner->GetParent();
	}
	return Row > Owner->Whence().BeginRow();
}

/** Whether Node starts a line of the text its tree was parsed from, as far as its tree's loci tell. */
static bool StartsItsLineByLocus(const Verse::Vst::Node& Node)
{
	return IsRowOfItsOwn(Node, Node.Whence().BeginRow());
}

/** Whether the comments Node is written with are on lines of their own above it, and not after what precedes it. */
static bool HasCommentLinesAbove(const Verse::Vst::Node& Node)
{
	return !Node.GetPrefixComments().IsEmpty() && IsRowOfItsOwn(Node, Node.GetPrefixComments()[0]->Whence().BeginRow());
}

/**
 * Whether New is written with the comment Old has above it. A tree made elsewhere holds the comments on the lines
 * above the nodes that start a line and may have lost the others, which then say nothing.
 */
static bool HasSameCommentAbove(const Verse::Vst::Node& Old, const Verse::Vst::Node& New)
{
	const FString NewWords = GetPrefixCommentWords(New);
	if (!NewWords.IsEmpty())
	{
		return GetPrefixCommentWords(Old) == NewWords;
	}

	return GetPrefixCommentWords(Old).IsEmpty() || !HasCommentLinesAbove(Old) || !StartsItsLineByLocus(New);
}

/** Whether two nodes are the same in what each holds of its own, their children left aside. */
static bool IsSameNode(const Verse::Vst::Node& Node, const Verse::Vst::Node& Other, bool bWithTag = true)
{
	if (Node.GetElementType() != Other.GetElementType()
		|| (bWithTag && Node.GetTag<uint8>() != Other.GetTag<uint8>())
		|| !HasSameKeyword(Node, Other))
	{
		return false;
	}

	if (const Verse::Vst::Clause* Clause = Node.AsNullable<Verse::Vst::Clause>())
	{
		const Verse::Vst::Clause::EForm Form = Clause->GetForm();
		const Verse::Vst::Clause::EForm OtherForm = Other.As<Verse::Vst::Clause>().GetForm();
		if (IsAttributeHolderForm(Form) ? Form != OtherForm : IsAttributeHolderForm(OtherForm))
		{
			return false;
		}
	}

	if (const Verse::Vst::CAtom* Atom = AsWrittenAtom(Node))
	{
		if (Atom->GetSourceText() != AsWrittenAtom(Other)->GetSourceText())
		{
			return false;
		}
	}

	return true;
}

static FString DescribeNode(const Verse::Vst::Node& Node)
{
	const Verse::Vst::CAtom* Atom = AsWrittenAtom(Node);
	return FString::Printf(TEXT("%s%s%s tagged %d at line %d"),
		ANSI_TO_TCHAR(reinterpret_cast<const ANSICHAR*>(Node.GetElementName())),
		Atom != nullptr ? TEXT(" ") : TEXT(""),
		Atom != nullptr ? *Private::ToFString(Atom->GetSourceText()) : TEXT(""),
		static_cast<int32>(Node.GetTag<uint8>()),
		static_cast<int32>(Node.Whence().BeginRow()) + 1);
}

/** Leaves out the empty clauses before a macro's last: `class():` is `class:`. */
static void RemoveEmptyLeadingClauses(FCodeChildren& MacroChildren)
{
	for (int32 Index = MacroChildren.Num() - 2; Index >= 0; --Index)
	{
		const Verse::Vst::Node& Child = *MacroChildren[Index];
		if (Child.IsA<Verse::Vst::Clause>() && Child.GetChildCount() == 0 && !Child.GetAux().IsValid())
		{
			MacroChildren.RemoveAt(Index);
		}
	}
}

/** The only node a clause without attributes holds, when Other is not a clause; null otherwise. */
static const Verse::Vst::Node* FindLoneValueHeldBy(const Verse::Vst::Node& Node, const Verse::Vst::Node& Other)
{
	const Verse::Vst::Clause* Clause = Node.AsNullable<Verse::Vst::Clause>();
	if (Clause == nullptr || Other.IsA<Verse::Vst::Clause>() || IsAttributeHolderForm(Clause->GetForm()) || Node.GetAux().IsValid())
	{
		return nullptr;
	}

	FCodeChildren Children;
	GatherCodeChildren(Node, Children);
	return Children.Num() == 1 ? Children[0] : nullptr;
}

/** The value parentheses hold when it is their only one; null otherwise. */
static const Verse::Vst::Node* FindLoneValueInParens(const Verse::Vst::Node& Node)
{
	if (!Node.IsA<Verse::Vst::Parens>() || Node.GetAux().IsValid())
	{
		return nullptr;
	}

	FCodeChildren Children;
	GatherCodeChildren(Node, Children);
	return Children.Num() == 1 && !Children[0]->IsA<Verse::Vst::Clause>() ? Children[0] : nullptr;
}

/** IsSameTree, with the tag each node is taken to have: the one of the parentheses a node stands for. */
static bool IsSameTreeTagged(const Verse::Vst::Node& Node, uint8 Tag, const Verse::Vst::Node& Other, uint8 OtherTag, bool bWithComments, FString* OutDifference);

/** IsSameSyntax, and with bWithComments also whether the second tree, made elsewhere, is written with the comments the first has: see HasSameCommentAbove. */
static bool IsSameTree(const Verse::Vst::Node& Node, const Verse::Vst::Node& Other, bool bWithComments, FString* OutDifference)
{
	return IsSameTreeTagged(Node, Node.GetTag<uint8>(), Other, Other.GetTag<uint8>(), bWithComments, OutDifference);
}

static bool IsSameTreeTagged(const Verse::Vst::Node& Node, uint8 Tag, const Verse::Vst::Node& Other, uint8 OtherTag, bool bWithComments, FString* OutDifference)
{
	// Parentheses around one value say how it is grouped, which the tree does too: the value stands where they do.
	if (const Verse::Vst::Node* Value = FindLoneValueInParens(Node))
	{
		return IsSameTreeTagged(*Value, Tag, Other, OtherTag, bWithComments, OutDifference);
	}
	if (const Verse::Vst::Node* Value = FindLoneValueInParens(Other))
	{
		return IsSameTreeTagged(Node, Tag, *Value, OtherTag, bWithComments, OutDifference);
	}

	// The parser holds a lone value in a clause where a tree made from a model may hold it bare.
	if (const Verse::Vst::Node* Held = FindLoneValueHeldBy(Node, Other))
	{
		return IsSameTree(*Held, Other, bWithComments, OutDifference);
	}
	if (const Verse::Vst::Node* Held = FindLoneValueHeldBy(Other, Node))
	{
		return IsSameTree(Node, *Held, bWithComments, OutDifference);
	}

	if (Tag != OtherTag || !IsSameNode(Node, Other, /*bWithTag*/ false) || (bWithComments && !HasSameCommentAbove(Node, Other)))
	{
		if (OutDifference != nullptr)
		{
			*OutDifference = FString::Printf(TEXT("%s is not %s"), *DescribeNode(Node), *DescribeNode(Other));
		}
		return false;
	}

	if (Node.GetAux().IsValid() != Other.GetAux().IsValid())
	{
		if (OutDifference != nullptr)
		{
			*OutDifference = FString::Printf(TEXT("%s and %s are not both written with attributes or specifiers"), *DescribeNode(Node), *DescribeNode(Other));
		}
		return false;
	}
	if (Node.GetAux().IsValid() && !IsSameTree(*Node.GetAux(), *Other.GetAux(), bWithComments, OutDifference))
	{
		return false;
	}

	FCodeChildren Children;
	GatherCodeChildren(Node, Children);
	FCodeChildren OtherChildren;
	GatherCodeChildren(Other, OtherChildren);
	if (Node.GetElementType() == Verse::Vst::NodeType::Macro)
	{
		RemoveEmptyLeadingClauses(Children);
		RemoveEmptyLeadingClauses(OtherChildren);
	}
	if (Children.Num() != OtherChildren.Num())
	{
		if (OutDifference != nullptr)
		{
			*OutDifference = FString::Printf(TEXT("%s holds %d nodes and %s holds %d"), *DescribeNode(Node), Children.Num(), *DescribeNode(Other), OtherChildren.Num());
		}
		return false;
	}

	for (int32 Index = 0; Index < Children.Num(); ++Index)
	{
		if (!IsSameTree(*Children[Index], *OtherChildren[Index], bWithComments, OutDifference))
		{
			return false;
		}
	}

	return true;
}

bool IsSameSyntax(const Verse::Vst::Node& Node, const Verse::Vst::Node& Other, FString* OutDifference)
{
	return IsSameTree(Node, Other, /*bWithComments*/ false, OutDifference);
}

struct FSnippetSplicer::FDiffEdit
{
	enum class EKind : uint8
	{
		Replace,
		ReplaceWithComments,
		Remove,
		Append,
		InsertBefore,
		ReplaceWithText,
		RemoveCommentsAbove
	};

	EKind Kind = EKind::Replace;

	/** The node replaced or removed, the list appended to, or the item written before. */
	const Verse::Vst::Node* Old = nullptr;

	const Verse::Vst::Node* New = nullptr;

	/** For ReplaceWithText, and for an item added that is written as an item removed was. */
	FString Text;
};

bool FSnippetSplicer::PlanDiff(const Verse::Vst::Node& Old, const Verse::Vst::Node& New, bool bIsRoot, FPrintNode Print, TArray<FDiffEdit>& OutEdits) const
{
	// The comment above the root is not the root's to write: what replaces a declaration is printed without it.
	bool bHasSameComment = bIsRoot || HasSameCommentAbove(Old, New);

	// A comment New has no more goes with its lines, which leaves the node under them to be written by what it differs by.
	if (!bHasSameComment && GetPrefixCommentWords(New).IsEmpty())
	{
		const FSourceSpan Extent = FindExtent(Source, Old, /*bWithComments*/ false);
		const FSourceSpan CommentSpan = Source.ToSpan(Old.GetPrefixComments()[0]->Whence());
		if (Extent.IsValid() && CommentSpan.IsValid() && StartsItsLine(Extent) && StartsItsLine(CommentSpan) && CommentSpan.Begin < Extent.Begin)
		{
			OutEdits.Add(FDiffEdit{ FDiffEdit::EKind::RemoveCommentsAbove, &Old, nullptr });
			bHasSameComment = true;
		}
	}

	const int32 EditNumBefore = OutEdits.Num();

	// A tag may say how the node is written in what holds it, the operator before an operand for one: outside a list, that is its holder's to write.
	const Verse::Vst::Node* Holder = Old.GetParent();
	if (!bIsRoot
		&& Old.GetTag<uint8>() != New.GetTag<uint8>()
		&& Holder != nullptr && Holder->GetElementType() != Verse::Vst::NodeType::Clause && Holder->GetElementType() != Verse::Vst::NodeType::Snippet)
	{
		return false;
	}

	bool bIsWrittenBelow = bHasSameComment
		&& IsSameNode(Old, New)
		&& Old.GetAux().IsValid() == New.GetAux().IsValid()
		&& (!Old.GetAux().IsValid() || IsSameTree(*Old.GetAux(), *New.GetAux(), /*bWithComments*/ false, nullptr));
	if (bIsWrittenBelow)
	{
		FCodeChildren OldChildren;
		GatherCodeChildren(Old, OldChildren);
		FCodeChildren NewChildren;
		GatherCodeChildren(New, NewChildren);
		if (Old.GetElementType() == Verse::Vst::NodeType::Clause)
		{
			bIsWrittenBelow = PlanListDiff(Old, New, Print, OutEdits);
		}
		else if (OldChildren.Num() != NewChildren.Num())
		{
			bIsWrittenBelow = false;
		}
		// `:=` or `=` is the definition's to write, by whether what it defines is written with a type.
		else if (Old.GetElementType() == Verse::Vst::NodeType::Definition && OldChildren.Num() > 0 && OldChildren[0]->GetElementType() != NewChildren[0]->GetElementType())
		{
			bIsWrittenBelow = false;
		}
		else
		{
			for (int32 Index = 0; bIsWrittenBelow && Index < OldChildren.Num(); ++Index)
			{
				bIsWrittenBelow = PlanDiff(*OldChildren[Index], *NewChildren[Index], /*bIsRoot*/ false, Print, OutEdits);
			}
		}
	}
	if (bIsWrittenBelow)
	{
		return true;
	}

	OutEdits.SetNum(EditNumBefore, EAllowShrinking::No);

	const Verse::Vst::NodeType Type = Old.GetElementType();
	if (Type == Verse::Vst::NodeType::Operator && New.GetElementType() == Type && bHasSameComment)
	{
		OutEdits.Add(FDiffEdit{ FDiffEdit::EKind::ReplaceWithText, &Old, &New, Private::ToFString(New.As<Verse::Vst::Operator>().GetSourceText()) });
		return true;
	}

	// A clause is written between what its holder opens and closes it with, and an operator between its operands: neither prints alone.
	if (Type == Verse::Vst::NodeType::Clause || Type == Verse::Vst::NodeType::Operator || IsAuxOfItsParent(Old))
	{
		return false;
	}

	// Trap: a name's extent does not hold the specifiers written after it.
	if (Old.GetAux().IsValid() || New.GetAux().IsValid())
	{
		return false;
	}

	OutEdits.Add(FDiffEdit{ bHasSameComment ? FDiffEdit::EKind::Replace : FDiffEdit::EKind::ReplaceWithComments, &Old, &New });
	return true;
}

bool FSnippetSplicer::PlanListDiff(const Verse::Vst::Node& Old, const Verse::Vst::Node& New, FPrintNode Print, TArray<FDiffEdit>& OutEdits) const
{
	FCodeChildren OldItems;
	GatherCodeChildren(Old, OldItems);
	FCodeChildren NewItems;
	GatherCodeChildren(New, NewItems);

	const int32 OldNum = OldItems.Num();
	const int32 NewNum = NewItems.Num();
	const int32 Stride = NewNum + 1;

	// The longest run of items both lists hold in the same order: Lengths[O * Stride + N] is its length from O and N on.
	TArray<int32> Lengths;
	Lengths.SetNumZeroed((OldNum + 1) * Stride);
	TBitArray<> Same(false, OldNum * NewNum);
	for (int32 OldIndex = OldNum - 1; OldIndex >= 0; --OldIndex)
	{
		for (int32 NewIndex = NewNum - 1; NewIndex >= 0; --NewIndex)
		{
			const bool bSame = IsSameTree(*OldItems[OldIndex], *NewItems[NewIndex], /*bWithComments*/ true, nullptr);
			Same[OldIndex * NewNum + NewIndex] = bSame;
			Lengths[OldIndex * Stride + NewIndex] = bSame
				? Lengths[(OldIndex + 1) * Stride + NewIndex + 1] + 1
				: FMath::Max(Lengths[(OldIndex + 1) * Stride + NewIndex], Lengths[OldIndex * Stride + NewIndex + 1]);
		}
	}

	FCodeChildren Removed;
	TArray<int32, TInlineAllocator<8>> AddedEditIndices;

	int32 OldIndex = 0;
	int32 NewIndex = 0;
	while (OldIndex < OldNum || NewIndex < NewNum)
	{
		if (OldIndex < OldNum && NewIndex < NewNum && Same[OldIndex * NewNum + NewIndex])
		{
			++OldIndex;
			++NewIndex;
			continue;
		}

		// The items between two kept ones: what was there and what is there now.
		int32 OldEnd = OldIndex;
		int32 NewEnd = NewIndex;
		while (OldEnd < OldNum || NewEnd < NewNum)
		{
			if (OldEnd < OldNum && NewEnd < NewNum && Same[OldEnd * NewNum + NewEnd])
			{
				break;
			}
			if (NewEnd >= NewNum || (OldEnd < OldNum && Lengths[(OldEnd + 1) * Stride + NewEnd] >= Lengths[OldEnd * Stride + NewEnd + 1]))
			{
				++OldEnd;
			}
			else
			{
				++NewEnd;
			}
		}

		// As many items as there were: each is in the place of the one at its rank. One of another kind there is written
		// as an item of its kind that was among them is, when there is one: it moved.
		if (OldEnd - OldIndex == NewEnd - NewIndex)
		{
			const int32 GapOldBegin = OldIndex;
			for (; OldIndex < OldEnd; ++OldIndex, ++NewIndex)
			{
				const Verse::Vst::Node& OldItem = *OldItems[OldIndex];
				const Verse::Vst::Node& NewItem = *NewItems[NewIndex];
				if (OldItem.GetElementType() == NewItem.GetElementType())
				{
					if (!PlanDiff(OldItem, NewItem, /*bIsRoot*/ false, Print, OutEdits))
					{
						return false;
					}
					continue;
				}

				TOptional<FString> Spelled;
				for (int32 MovedIndex = GapOldBegin; MovedIndex < OldEnd && !Spelled.IsSet(); ++MovedIndex)
				{
					if (MovedIndex != OldIndex && OldItems[MovedIndex]->GetElementType() == NewItem.GetElementType())
					{
						Spelled = SpellAs(*OldItems[MovedIndex], NewItem, Print);
					}
				}

				if (Spelled.IsSet())
				{
					OutEdits.Add(FDiffEdit{ FDiffEdit::EKind::ReplaceWithText, &OldItem, &NewItem, MoveTemp(*Spelled) });
				}
				else if (!PlanDiff(OldItem, NewItem, /*bIsRoot*/ false, Print, OutEdits))
				{
					return false;
				}
			}
			continue;
		}

		// An item of one kind in the place of another of that kind is the same item changed, and what is left over was removed or added.
		while (OldIndex < OldEnd && NewIndex < NewEnd && OldItems[OldIndex]->GetElementType() == NewItems[NewIndex]->GetElementType())
		{
			if (!PlanDiff(*OldItems[OldIndex], *NewItems[NewIndex], /*bIsRoot*/ false, Print, OutEdits))
			{
				return false;
			}
			++OldIndex;
			++NewIndex;
		}

		int32 OldLeftEnd = OldEnd;
		int32 NewLeftEnd = NewEnd;
		while (OldLeftEnd > OldIndex && NewLeftEnd > NewIndex && OldItems[OldLeftEnd - 1]->GetElementType() == NewItems[NewLeftEnd - 1]->GetElementType())
		{
			--OldLeftEnd;
			--NewLeftEnd;
			if (!PlanDiff(*OldItems[OldLeftEnd], *NewItems[NewLeftEnd], /*bIsRoot*/ false, Print, OutEdits))
			{
				return false;
			}
		}

		for (; OldIndex < OldLeftEnd; ++OldIndex)
		{
			Removed.Add(OldItems[OldIndex]);
			OutEdits.Add(FDiffEdit{ FDiffEdit::EKind::Remove, OldItems[OldIndex], nullptr });
		}

		for (; NewIndex < NewLeftEnd; ++NewIndex)
		{
			FDiffEdit Edit{ FDiffEdit::EKind::Append, &Old, NewItems[NewIndex] };
			AddedEditIndices.Add(OutEdits.Num());
			if (OldLeftEnd < OldNum)
			{
				// Among the items kept, only a line of its own can be written without knowing how the list separates its items.
				const FSourceSpan NextExtent = FindExtent(Source, *OldItems[OldLeftEnd], /*bWithComments*/ true);
				if (!NextExtent.IsValid() || !OwnsItsLines(NextExtent) || !StartsItsLineByLocus(*NewItems[NewIndex]))
				{
					return false;
				}
				Edit.Kind = FDiffEdit::EKind::InsertBefore;
				Edit.Old = OldItems[OldLeftEnd];
			}
			OutEdits.Add(MoveTemp(Edit));
		}

		OldIndex = OldEnd;
		NewIndex = NewEnd;
	}

	// An item added that is of the kind of one removed is taken for that one, moved: it keeps the text that one has, with what it differs by.
	for (const int32 EditIndex : AddedEditIndices)
	{
		const Verse::Vst::Node& Added = *OutEdits[EditIndex].New;
		for (int32 RemovedIndex = 0; RemovedIndex < Removed.Num(); ++RemovedIndex)
		{
			if (Removed[RemovedIndex]->GetElementType() != Added.GetElementType())
			{
				continue;
			}
			if (TOptional<FString> Spelled = SpellAs(*Removed[RemovedIndex], Added, Print))
			{
				OutEdits[EditIndex].Text = MoveTemp(*Spelled);
				Removed.RemoveAt(RemovedIndex);
				break;
			}
		}
	}

	return true;
}

TOptional<FString> FSnippetSplicer::SpellAs(const Verse::Vst::Node& Old, const Verse::Vst::Node& New, FPrintNode Print) const
{
	const FSourceSpan Extent = FindExtent(Source, Old, /*bWithComments*/ false);
	if (!Extent.IsValid() || ContainsLineBreak(Source.View(Extent)))
	{
		return TOptional<FString>();
	}

	// Written in a copy of the text, from which the item is then read: nothing before it changes.
	FSnippetSplicer Copy(Source);
	TArray<FDiffEdit> Edits;
	bool bIsPrintedWhole = false;
	FString Text;
	if (!Copy.PlanDiff(Old, New, /*bIsRoot*/ true, Print, Edits)
		|| !Copy.MakeDiffEdits(Edits, &Old, Print, bIsPrintedWhole)
		|| bIsPrintedWhole
		|| !Copy.Apply(Text))
	{
		return TOptional<FString>();
	}

	const FSourceSplicer::FStats Splices = Copy.Splicer.GetStats();
	FString Spelled = Text.Mid(Extent.Begin, Extent.Len() + Splices.WrittenLen - Splices.RemovedLen);
	return ContainsLineBreak(Spelled) ? TOptional<FString>() : TOptional<FString>(MoveTemp(Spelled));
}

bool FSnippetSplicer::SpliceDiff(const Verse::Vst::Node& Old, const Verse::Vst::Node& New, FPrintNode Print, bool& bOutIsPrintedWhole, FString& OutReason)
{
	bOutIsPrintedWhole = false;

	TArray<FDiffEdit> Edits;
	if (!PlanDiff(Old, New, /*bIsRoot*/ true, Print, Edits))
	{
		OutReason = TEXT("a node that differs can be written neither by its difference nor whole");
		return false;
	}

	// Made in a copy of the text first: an edit made here cannot be withdrawn.
	FSnippetSplicer Trial(Source);
	bool bIsTrialPrintedWhole = false;
	FString Text;
	if (!Trial.MakeDiffEdits(Edits, &Old, Print, bIsTrialPrintedWhole) || !Trial.Apply(Text))
	{
		OutReason = Trial.GetFailureReason();
		return false;
	}

	const FSourceSpan Extent = FindExtent(Source, Old, /*bWithComments*/ false);
	if (!bIsTrialPrintedWhole && Extent.IsValid())
	{
		// Parsed with the indentation of its first line, which the lines under it are written against.
		const FSourceSplicer::FStats Splices = Trial.Splicer.GetStats();
		const FStringView Indent = StartsItsLine(Extent) ? Source.GetLineIndent(Source.GetLineIndex(Extent.Begin)) : FStringView();
		const FString Written = FString(Indent) + Text.Mid(Extent.Begin, Extent.Len() + Splices.WrittenLen - Splices.RemovedLen);
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Parsed = Private::ParseVerseText(Written);
		if (!Parsed.IsSet() || (*Parsed)->GetChildCount() != 1)
		{
			OutReason = TEXT("its text with its differences written does not parse as one declaration");
			return false;
		}

		// As the printer spells a node as another in places, the declaration's printed text parsed is its syntax too.
		const Verse::Vst::Node& WrittenNode = *(*Parsed)->GetChildren()[0];
		FString Difference;
		if (!IsSameSyntax(WrittenNode, New, &Difference))
		{
			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Printed = Private::ParseVerseText(UnescapeNonAscii(Print(New, /*bWithComments*/ false)));
			if (!Printed.IsSet() || (*Printed)->GetChildCount() != 1 || !IsSameSyntax(WrittenNode, *(*Printed)->GetChildren()[0]))
			{
				OutReason = FString::Printf(TEXT("its text with its differences written is not its syntax (%s)"), *Difference);
				return false;
			}
		}
	}

	return MakeDiffEdits(Edits, &Old, Print, bOutIsPrintedWhole);
}

bool FSnippetSplicer::MakeDiffEdits(TConstArrayView<FDiffEdit> Edits, const Verse::Vst::Node* Root, FPrintNode Print, bool& bOutIsPrintedWhole)
{
	const auto PrintAdded = [&Print](const FDiffEdit& Edit)
	{
		return Edit.Text.IsEmpty() ? UnescapeNonAscii(Print(*Edit.New, HasCommentLinesAbove(*Edit.New))) : Edit.Text;
	};

	for (const FDiffEdit& Edit : Edits)
	{
		switch (Edit.Kind)
		{
		case FDiffEdit::EKind::Replace:
			bOutIsPrintedWhole |= Edit.Old == Root;
			if (!ReplaceNodeWith(*Edit.Old, Print(*Edit.New, /*bWithComments*/ false)))
			{
				return false;
			}
			break;

		case FDiffEdit::EKind::ReplaceWithComments:
			if (!ReplaceNodeAndComments(*Edit.Old, Print(*Edit.New, /*bWithComments*/ true)))
			{
				return false;
			}
			break;

		case FDiffEdit::EKind::Remove:
			if (!RemoveNode(*Edit.Old))
			{
				return false;
			}
			break;

		case FDiffEdit::EKind::Append:
			bChangesStructure = true;
			EditedNodes.Add(Edit.Old);
			FindOrAddListEdit(*Edit.Old, StartsItsLineByLocus(*Edit.New)).Appended.Emplace(PrintAdded(Edit));
			break;

		case FDiffEdit::EKind::InsertBefore:
		{
			bChangesStructure = true;
			EditedNodes.Add(Edit.Old);

			const FSourceSpan NextExtent = FindExtent(Source, *Edit.Old, /*bWithComments*/ true);
			const int32 Line = Source.GetLineIndex(NextExtent.Begin);
			const FStringView Indent = Source.GetLineIndent(Line);
			const FStringView LineBreak = Source.GetLineBreak(Line);
			const FString LaidOut = Reindent(PrintAdded(Edit), Indent, GetIndentUnit(NextExtent.Begin), LineBreak);
			Splicer.Insert(Source.GetLineStart(Line), WriteToString<512>(Indent, LaidOut, LineBreak));
			break;
		}

		case FDiffEdit::EKind::RemoveCommentsAbove:
		{
			bChangesStructure = true;
			EditedNodes.Add(Edit.Old);

			const FSourceSpan Extent = FindExtent(Source, *Edit.Old, /*bWithComments*/ false);
			const FSourceSpan CommentSpan = Source.ToSpan(Edit.Old->GetPrefixComments()[0]->Whence());
			Splicer.Remove(FSourceSpan{ Source.GetLineStart(Source.GetLineIndex(CommentSpan.Begin)), Source.GetLineStart(Source.GetLineIndex(Extent.Begin)) });
			break;
		}

		case FDiffEdit::EKind::ReplaceWithText:
			if (!ReplaceNode(*Edit.Old, Edit.Text))
			{
				return false;
			}
			break;
		}
	}

	return true;
}

} // namespace UE::VerseCodeModel
