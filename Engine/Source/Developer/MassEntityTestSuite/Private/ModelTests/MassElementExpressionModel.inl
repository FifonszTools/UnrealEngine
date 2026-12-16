// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Compiled into the MassTests program and into MassEntityTestSuite, after the header that declares the test element types.

#pragma once

#include "Containers/BitArray.h"
#include "MassElementExpression.h"
#include "MassElementExpressionMatcher.h"
#include "MassElementExpressionSerializer.h"
#include "Math/RandomStream.h"
#include "Misc/MemStack.h"
#include "Misc/Optional.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

#if WITH_MASS_EXPRESSION_SERIALIZATION

//-----------------------------------------------------------------------------
// Model-based test of the element expressions of Mass: the builder operators of TMassExpressionDomain::FCollector, the compiled
// FExpression, the matchers of MassElementExpressionMatcher.h and TMassElementExpressionSerializer.
// FFormulaModel states an expression as a tree of element leaves, negations, conjunctions and disjunctions, and answers every
// question by recursion over that tree. It never reads a token stream, a scope table or an engine expression.
// FElementExpressionDriver generates a seeded random sequence of formulas, builds each one with the C++ operators the formula
// names, and reports the first answer of the engine that differs from the model's.
// The model is a set of functions of the formula alone, so a run of a known-bad variant generates the sequence Reference does,
// and every random draw is made from the formula, never from an answer of the engine.
// Each known-bad variant is compared at one observable, and a run of Reference counts, per variant, the comparisons of
// that observable in which the variant expects something else.
//
// The rules the model states:
// - an expression is empty or a formula over elements; an empty operand of && or || leaves the other operand as it is, and the
//   negation of an empty expression is empty
// - a typed or runtime element matches a set of types that holds its type; the test's per-instance element matches every set and
//   matches an instance when the bit it names is set in the index of the instance's handle
// - !X matches where X does not, X && Y where both do, X || Y where either does, and the empty expression matches everything
// - MatchExpression and TMassElementExpressionMatcher::Match answer for the set alone, with every per-instance element passing
// - TraverseExpression calls back once per element, in the order the elements were written, and combines what the callbacks say
// - MatchExpressionWithMask: Inclusive calls back for every element, Greedy stops at the first side that decides a conjunction
//   or a disjunction, and the masks the callback reports combine as FFormulaModel::EvaluateMask states
// - ComputeExpressionMinPositive: an element needs 1 to be true and 0 to be false, a negation swaps the two, a conjunction adds
//   what its sides need to be true, a disjunction takes the smaller
// - TMassInstanceExpressionMatcher: narrowing is required when evaluating left to right, stopping at the first side that decides
//   a conjunction or a disjunction and taking every per-instance element for passing, reaches a per-instance element;
//   Match answers what the formula evaluates to for the instance, whether narrowing is required or not;
//   the member BatchMatchInstances answers per instance when narrowing is required and passes every instance otherwise;
//   the free BatchMatchInstances answers MatchExpression for every instance when narrowing is not required
// - the text of an expression: an element by its own text, "!" in front of a negated operand, " && " and " || " between operands,
//   and "( " and " )" around an operand of more than one element, except the left operand of operator&&(collector, element)
// - the text grammar the importer takes: value = {"!"} ("(" expression ")" | element), expression = value {("&&" | "||") value},
//   whitespace anywhere between tokens; && and || have the same precedence and associate to the left
// - an imported expression is the one built from the parsed tree with the collector operators alone, so it exports with a scope
//   around every operand of more than one element
// - FromString returns false and leaves the target expression as it was for anything outside the grammar, for a nesting of more
//   than 32 scopes, for more than 64 elements and for more than 255 tokens; a text of whitespace alone gives the empty expression
//
// Behaviour the model pins is stated where it does so:
// see FFormulaModel::EvaluateMask, FFormulaModel::IsOperandGrouped, FTextParser and IsSpellingAccepted.
//
// Not reached, the collector operators cannot build them: a negation directly in front of a scope that is skipped as a right operand,
// && followed by || at one scope level, a scope without an entry in the scope table.
// Not covered: other domains than the default one, compile arguments, elements that override BatchEvaluate, expressions past
// the limits of Compile (it asserts where DO_CHECK is enabled), expressions of more than 64 scopes, moved-from expressions,
// the positions in the scope table,
// TMassElement<T>(const UScriptStruct*) built directly, two structs of one name in different packages, text outside ASCII,
// element types that are garbage collected, use from several threads.
//-----------------------------------------------------------------------------
namespace UE::Mass::ModelTests::ElementExpressionModel
{

constexpr int32 Seeds[] = { 1, 2, 3, 5, 8, 13, 21, 1337, 4242, 65537, 271828, 3141592 };
/**
 * Set to the seed named by a reported mismatch to make every test run that seed alone.
 * 0 runs all of Seeds.
 */
constexpr int32 SingleSeedToRun = 0;
constexpr int32 NumStepsPerSeed = 400;

/** The most elements an expression holds: Compile asserts above it where DO_CHECK is enabled, and FromString returns false. */
constexpr int32 MaxElementCount = 64;
/**
 * The most operator, negation and scope tokens an expression holds.
 * Compile asserts above it where DO_CHECK is enabled, and FromString returns false.
 */
constexpr int32 MaxTokenCount = 255;
/**
 * The most scopes the driver gives an expression.
 * Compile asserts, where DO_CHECK is enabled, on a scope past this many that has no per-instance element, FromString included.
 */
constexpr int32 MaxScopeCount = 64;
/** The deepest nesting of "(" FromString takes. */
constexpr int32 MaxImportDepth = 32;
/** The elements a collector holds before its array leaves its inline storage. */
constexpr int32 NumInlineElements = 32;
/** The tokens a collector holds before its array leaves its inline storage. */
constexpr int32 NumInlineTokens = 64;

/** The struct types the typed and runtime elements of the driver name. */
enum class ETypeVariable : uint8
{
	Float,
	Int,
	Bool,
	Large,
	TagA,
	TagB,
	MAX
};
constexpr int32 NumTypeVariables = static_cast<int32>(ETypeVariable::MAX);
/** The C++ names of the struct types, which a typed element exports. */
constexpr const TCHAR* TypeCppNames[] = {
	TEXT("FTestFragment_Float"),
	TEXT("FTestFragment_Int"),
	TEXT("FTestFragment_Bool"),
	TEXT("FTestFragment_Large"),
	TEXT("FTestTag_A"),
	TEXT("FTestTag_B"),
};
static_assert(UE_ARRAY_COUNT(TypeCppNames) == NumTypeVariables, "Every type variable has a name, in the order of the enum.");

/** The bits of an entity handle's index the per-instance elements of the driver test. */
constexpr int32 NumInstanceBits = 4;
constexpr int32 NumVariables = NumTypeVariables + NumInstanceBits;

/**
 * What one evaluation is given: bit N below NumTypeVariables says the set of types holds type variable N,
 * and bit NumTypeVariables + K says bit K of the instance's handle index is set.
 */
using FAssignment = uint32;
constexpr FAssignment AllTypeVariables = (FAssignment(1) << NumTypeVariables) - 1;
constexpr FAssignment AllVariables = (FAssignment(1) << NumVariables) - 1;

/** One value per element of a formula: bit N is the value of the element written N-th. */
using FLeafValues = uint64;

enum class ENodeKind : uint8
{
	/** A collector without elements. */
	Empty,
	Leaf,
	Not,
	And,
	Or,
	MAX
};

enum class ELeafKind : uint8
{
	/** TMassElement<T>(). */
	Typed,
	/** TMassElement<void>(const UScriptStruct*). */
	Runtime,
	/** The per-instance element of this test. */
	Instance,
	MAX
};
constexpr int32 NumLeafKinds = static_cast<int32>(ELeafKind::MAX);

/** What an operand is when the C++ operator takes it: a collector, or an element that is not in a collector yet. */
enum class EOperandForm : uint8
{
	Collector,
	Element,
	MAX
};

struct FNode
{
	ENodeKind Kind = ENodeKind::Empty;
	ELeafKind LeafKind = ELeafKind::Typed;
	/** The ETypeVariable of a typed or runtime leaf, the bit of a per-instance leaf. */
	int32 Variable = 0;
	/** The operand of a negation, the left operand of a conjunction or a disjunction. */
	int32 Left = INDEX_NONE;
	int32 Right = INDEX_NONE;
	/** Element only for a leaf operand. */
	EOperandForm LeftForm = EOperandForm::Collector;
	/** Element only for a leaf operand. */
	EOperandForm RightForm = EOperandForm::Collector;
};

/** A formula as written: every node names the C++ operator it is built with. */
struct FFormula
{
	TArray<FNode> Nodes;
	int32 Root = INDEX_NONE;

	int32 AddEmpty()
	{
		return Nodes.AddDefaulted();
	}

	int32 AddLeaf(const ELeafKind LeafKind, const int32 Variable)
	{
		FNode Node;
		Node.Kind = ENodeKind::Leaf;
		Node.LeafKind = LeafKind;
		Node.Variable = Variable;
		return Nodes.Add(Node);
	}

	int32 AddNot(const int32 Operand, const EOperandForm Form)
	{
		FNode Node;
		Node.Kind = ENodeKind::Not;
		Node.Left = Operand;
		Node.LeftForm = Form;
		return Nodes.Add(Node);
	}

	int32 AddBinary(const ENodeKind Kind, const int32 Left, const int32 Right, const EOperandForm LeftForm, const EOperandForm RightForm)
	{
		FNode Node;
		Node.Kind = Kind;
		Node.Left = Left;
		Node.Right = Right;
		Node.LeftForm = LeftForm;
		Node.RightForm = RightForm;
		return Nodes.Add(Node);
	}

	/** @return the root of a copy of the tree under NodeIndex. */
	int32 AddCopy(const int32 NodeIndex)
	{
		FNode Copy = Nodes[NodeIndex];
		if (Copy.Left != INDEX_NONE)
		{
			Copy.Left = AddCopy(Copy.Left);
		}
		if (Copy.Right != INDEX_NONE)
		{
			Copy.Right = AddCopy(Copy.Right);
		}
		return Nodes.Add(Copy);
	}

	bool IsLeaf(const int32 NodeIndex) const
	{
		return Nodes[NodeIndex].Kind == ENodeKind::Leaf;
	}

	bool IsBinary(const int32 NodeIndex) const
	{
		return Nodes[NodeIndex].Kind == ENodeKind::And || Nodes[NodeIndex].Kind == ENodeKind::Or;
	}
};

/** What the driver compares between the engine and the model. Each is compared in one place. */
enum class EObservable : uint8
{
	Builder,
	Structure,
	MinPositive,
	ExportedText,
	Copy,
	Match,
	TraverseResult,
	TraverseCallbacks,
	InclusiveMask,
	InclusiveCallbacks,
	GreedyMask,
	GreedyCallbacks,
	NarrowingRequired,
	InstanceMatch,
	MemberBatch,
	FrameBatch,
	FreeBatch,
	ImportAcceptance,
	FailedImportTarget,
	ImportedText,
	ImportedMatch,
	MAX
};
constexpr int32 NumObservables = static_cast<int32>(EObservable::MAX);
/** What a mismatch of each observable names. No label is part of another. */
constexpr const TCHAR* ObservableLabels[] = {
	TEXT("collector counts:"),
	TEXT("expression structure:"),
	TEXT("min positive:"),
	TEXT("exported text:"),
	TEXT("copied expression:"),
	TEXT("match expression:"),
	TEXT("traverse result:"),
	TEXT("traverse callbacks:"),
	TEXT("inclusive mask:"),
	TEXT("inclusive callbacks:"),
	TEXT("greedy mask:"),
	TEXT("greedy callbacks:"),
	TEXT("narrowing required:"),
	TEXT("instance match:"),
	TEXT("member batch:"),
	TEXT("frame batch:"),
	TEXT("free batch:"),
	TEXT("import acceptance:"),
	TEXT("target of a failed import:"),
	TEXT("imported text:"),
	TEXT("imported match:"),
};
static_assert(UE_ARRAY_COUNT(ObservableLabels) == NumObservables, "Every observable has a label, in the order of the enum.");

enum class EModelVariant : uint8
{
	Reference,
	/** Known-bad: a conjunction matches when either side does. */
	AndActsAsOr,
	/** Known-bad: a disjunction matches when both sides do. */
	OrActsAsAnd,
	/** Known-bad: a negation matches where its operand does. */
	NegationIgnored,
	/** Known-bad: the empty expression matches nothing. */
	EmptyMatchesNothing,
	/** Known-bad: an empty operand counts as an operand that does not match. */
	EmptyOperandIsFalse,
	/** Known-bad: TraverseExpression stops calling back once the answer is decided. */
	TraverseStopsWhenDecided,
	/** Known-bad: Inclusive leaves out the right side of a disjunction whose left side matched. */
	InclusiveStopsAtFirstBranch,
	/** Known-bad: an element under an even number of negations contributes no bit. */
	NegationPairDropsBit,
	/** Known-bad: Greedy adds every matching side of a disjunction. */
	GreedyUnionsBranches,
	/** Known-bad: Greedy calls back for the right side of a conjunction whose left side failed. */
	GreedyAndCallsBothSides,
	/** Known-bad: a negation needs what its operand needs. */
	MinPositiveIgnoresNegation,
	/** Known-bad: a disjunction needs what its left side needs. */
	MinPositiveOrTakesLeft,
	/** Known-bad: narrowing is required whenever the expression has a per-instance element. */
	NarrowingRequiredByAnyInstanceElement,
	/** Known-bad: the instance matcher takes every per-instance element for passing. */
	InstanceMatchIgnoresInstance,
	/**
	 * Known-bad: the instance matcher takes a scope without per-instance elements for failing
	 * when an evaluation that passes every per-instance element and stops at the first deciding side leaves the scope out.
	 */
	InstanceMatchFailsSkippedPureScope,
	/** Known-bad: without narrowing the member BatchMatchInstances answers what MatchExpression does. */
	MemberBatchFollowsMatch,
	/** Known-bad: without narrowing the free BatchMatchInstances passes every instance. */
	FreeBatchPassesAll,
	/** Known-bad: operator&&(collector, element) puts a collector of several elements in a scope. */
	BuilderScopesLeftOfElementAnd,
	/** Known-bad: every scope counts as one without per-instance elements. */
	EveryScopeIsPure,
	/** Known-bad: the text has a scope around the left operand of operator&&(collector, element). */
	TextScopesLeftOfElementAnd,
	/** Known-bad: the text has no scope around a right operand of several elements. */
	TextLeavesRightOperandBare,
	/** Known-bad: FromString takes a nesting of 33 scopes. */
	ImportDepthLimitOneMore,
	/** Known-bad: FromString takes 65 elements. */
	ImportElementLimitOneMore,
	/** Known-bad: FromString takes 256 tokens. */
	ImportTokenLimitOneMore,
	/** Known-bad: FromString wants the F in front of a struct name. */
	ImportRequiresTypePrefix,
	/** Known-bad: FromString wants the keyword of an element spelled exactly. */
	ImportRejectsKeywordSuffix,
	/** Known-bad: && binds tighter than || in a text, as it does in C++. */
	ImportAndBindsTighter,
	/** Known-bad: && and || associate to the right in a text. */
	ImportAssociatesRight,
	/** Known-bad: a failed FromString leaves the target expression empty. */
	FailedImportEmptiesTarget,
	/** Known-bad: a copy of an expression takes no reference to its elements. */
	CopySharesNothing,
	/** Known-bad: TraverseExpression answers as if every per-instance element passed. */
	TraverseTakesInstanceElementsForPassing,
	/** Known-bad: Inclusive stops calling back once the answer is decided. */
	InclusiveStopsWhenDecided,
	/** Known-bad: without narrowing the BatchMatchInstances for a mask on the memory stack answers what MatchExpression does. */
	FrameBatchFollowsMatch,
	/** Known-bad: an imported expression matches as if it had no negations. */
	ImportedMatchIgnoresNegation,
	/** Known-bad: the exported text is in upper case. */
	TextInUpperCase,
	/** Known-bad: an Inclusive disjunction adds what the callback reported for a side that failed. */
	InclusiveUnionsFailingSides,
	/** Known-bad: a Greedy disjunction whose left side failed keeps what the callback reported for that side. */
	GreedyKeepsFailedLeftMask,
	/** Known-bad: a Greedy conjunction whose left side failed contributes nothing. */
	GreedyStoppedConjunctionDropsMask,
	MAX
};
constexpr int32 NumVariants = static_cast<int32>(EModelVariant::MAX);

struct FKnownBadVariant
{
	constexpr FKnownBadVariant(const EModelVariant InVariant, const TCHAR* InDescription, const EObservable InObservable)
		: Variant(InVariant)
		, Description(InDescription)
		, Observable(InObservable)
		, ExpectedMismatch(ObservableLabels[static_cast<int32>(InObservable)])
	{
	}

	EModelVariant Variant;
	const TCHAR* Description;
	/** The one observable a run of the variant is compared at. */
	EObservable Observable;
	/** Part of the mismatch only the comparison of Observable produces. */
	const TCHAR* ExpectedMismatch;
};
constexpr FKnownBadVariant KnownBadVariants[] = {
	{ EModelVariant::AndActsAsOr, TEXT("whose conjunctions match when either side does"), EObservable::Match },
	{ EModelVariant::OrActsAsAnd, TEXT("whose disjunctions match when both sides do"), EObservable::Match },
	{ EModelVariant::NegationIgnored, TEXT("ignoring negations"), EObservable::Match },
	{ EModelVariant::EmptyMatchesNothing, TEXT("whose empty expression matches nothing"), EObservable::Match },
	{ EModelVariant::EmptyOperandIsFalse, TEXT("whose empty operands do not match"), EObservable::Match },
	{ EModelVariant::TraverseStopsWhenDecided, TEXT("whose traversal stops calling back once the answer is decided")
		, EObservable::TraverseCallbacks },
	{ EModelVariant::InclusiveStopsAtFirstBranch, TEXT("whose Inclusive mask stops at the first matching side"), EObservable::InclusiveMask },
	{ EModelVariant::NegationPairDropsBit, TEXT("whose doubly negated elements contribute no bit"), EObservable::InclusiveMask },
	{ EModelVariant::GreedyUnionsBranches, TEXT("whose Greedy mask adds every matching side"), EObservable::GreedyMask },
	{ EModelVariant::GreedyAndCallsBothSides, TEXT("whose Greedy conjunctions call back for both sides"), EObservable::GreedyCallbacks },
	{ EModelVariant::MinPositiveIgnoresNegation, TEXT("whose min positive ignores negations"), EObservable::MinPositive },
	{ EModelVariant::MinPositiveOrTakesLeft, TEXT("whose min positive of a disjunction is that of its left side"), EObservable::MinPositive },
	{ EModelVariant::NarrowingRequiredByAnyInstanceElement, TEXT("requiring narrowing for any per-instance element")
		, EObservable::NarrowingRequired },
	{ EModelVariant::InstanceMatchIgnoresInstance, TEXT("whose instance matcher ignores the instance"), EObservable::InstanceMatch },
	{ EModelVariant::InstanceMatchFailsSkippedPureScope, TEXT("whose instance matcher fails the scopes a deciding per-instance element hides")
		, EObservable::InstanceMatch },
	{ EModelVariant::MemberBatchFollowsMatch, TEXT("whose member batch answers the match without narrowing"), EObservable::MemberBatch },
	{ EModelVariant::FreeBatchPassesAll, TEXT("whose free batch passes every instance without narrowing"), EObservable::FreeBatch },
	{ EModelVariant::BuilderScopesLeftOfElementAnd, TEXT("whose collectors scope the left side of an element conjunction")
		, EObservable::Builder },
	{ EModelVariant::EveryScopeIsPure, TEXT("taking every scope for one without per-instance elements"), EObservable::Structure },
	{ EModelVariant::TextScopesLeftOfElementAnd, TEXT("whose text scopes the left side of an element conjunction"), EObservable::ExportedText },
	{ EModelVariant::TextLeavesRightOperandBare, TEXT("whose text leaves right operands without a scope"), EObservable::ExportedText },
	{ EModelVariant::ImportDepthLimitOneMore, TEXT("importing a nesting of 33 scopes"), EObservable::ImportAcceptance },
	{ EModelVariant::ImportElementLimitOneMore, TEXT("importing 65 elements"), EObservable::ImportAcceptance },
	{ EModelVariant::ImportTokenLimitOneMore, TEXT("importing 256 tokens"), EObservable::ImportAcceptance },
	{ EModelVariant::ImportRequiresTypePrefix, TEXT("importing struct names with their prefix only"), EObservable::ImportAcceptance },
	{ EModelVariant::ImportRejectsKeywordSuffix, TEXT("importing exact element keywords only"), EObservable::ImportAcceptance },
	{ EModelVariant::ImportAndBindsTighter, TEXT("whose && binds tighter than || in a text"), EObservable::ImportedText },
	{ EModelVariant::ImportAssociatesRight, TEXT("whose text operators associate to the right"), EObservable::ImportedText },
	{ EModelVariant::FailedImportEmptiesTarget, TEXT("whose failed imports empty the target"), EObservable::FailedImportTarget },
	{ EModelVariant::CopySharesNothing, TEXT("whose copies take no reference"), EObservable::Copy },
	{ EModelVariant::TraverseTakesInstanceElementsForPassing, TEXT("whose traversal takes per-instance elements for passing")
		, EObservable::TraverseResult },
	{ EModelVariant::InclusiveStopsWhenDecided, TEXT("whose Inclusive mask stops calling back once the answer is decided")
		, EObservable::InclusiveCallbacks },
	{ EModelVariant::FrameBatchFollowsMatch, TEXT("whose frame batch answers the match without narrowing"), EObservable::FrameBatch },
	{ EModelVariant::ImportedMatchIgnoresNegation, TEXT("whose imported expressions ignore negations"), EObservable::ImportedMatch },
	{ EModelVariant::TextInUpperCase, TEXT("whose text is in upper case"), EObservable::ExportedText },
	{ EModelVariant::InclusiveUnionsFailingSides, TEXT("whose Inclusive mask adds the sides that failed"), EObservable::InclusiveMask },
	{ EModelVariant::GreedyKeepsFailedLeftMask, TEXT("whose Greedy mask keeps a left side that failed"), EObservable::GreedyMask },
	{ EModelVariant::GreedyStoppedConjunctionDropsMask, TEXT("whose Greedy conjunctions that stopped contribute nothing")
		, EObservable::GreedyMask },
};
constexpr bool AreKnownBadVariantsInEnumOrder()
{
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(KnownBadVariants); ++Index)
	{
		if (static_cast<int32>(KnownBadVariants[Index].Variant) != Index + 1)
		{
			return false;
		}
	}
	return true;
}
static_assert(UE_ARRAY_COUNT(KnownBadVariants) == NumVariants - 1 && AreKnownBadVariantsInEnumOrder()
	, "Every known-bad variant has a row, in the order of the enum.");

constexpr EObservable GetObservable(const EModelVariant Variant)
{
	return KnownBadVariants[static_cast<int32>(Variant) - 1].Observable;
}

/** How a text spells an element. */
enum class EElementSpelling : uint8
{
	/** As the element exports itself. */
	Canonical,
	/** A typed element with the struct name less its F. */
	NoTypePrefix,
	/** A typed element with the struct name in upper case. */
	UpperCaseName,
	/** A runtime element as TMassElement<void>("path"). */
	VoidPath,
	/** A runtime element with the struct's object name for a path. */
	ObjectNameForPath,
	/** The keyword with letters appended. */
	KeywordSuffix,
	/** A space between all the parts of the element. */
	SpacedParts,
	/** The keyword in upper case. */
	UpperCaseKeyword,
	MAX
};
constexpr int32 NumElementSpellings = static_cast<int32>(EElementSpelling::MAX);

constexpr bool IsSpellingOf(const ELeafKind LeafKind, const EElementSpelling Spelling)
{
	switch (Spelling)
	{
	case EElementSpelling::NoTypePrefix:
	case EElementSpelling::UpperCaseName:
		return LeafKind == ELeafKind::Typed;
	case EElementSpelling::VoidPath:
	case EElementSpelling::ObjectNameForPath:
		return LeafKind == ELeafKind::Runtime;
	default:
		return true;
	}
}

/**
 * Whether FromString takes the spelling for the element.
 * Pinned: it takes all of them.
 * The typed importer strips a leading F from the name and resolves what is left, ignoring case.
 * The runtime importer resolves the quoted text as it is, which finds a struct by its object name alone.
 * An importer is offered every word that starts with its keyword, ignoring case.
 */
constexpr bool IsSpellingAccepted(const EElementSpelling Spelling, const EModelVariant Variant)
{
	return !(Variant == EModelVariant::ImportRequiresTypePrefix && Spelling == EElementSpelling::NoTypePrefix)
		&& !(Variant == EModelVariant::ImportRejectsKeywordSuffix && Spelling == EElementSpelling::KeywordSuffix);
}

/** Text no importer takes, wherever it stands. */
enum class EJunk : uint8
{
	UnknownTypeName,
	UnknownPath,
	UnterminatedQuote,
	MissingTypeArgument,
	BareKeyword,
	TruncatedKeyword,
	LowerCaseTypeName,
	EmptyTypeName,
	VoidWithoutPath,
	SingleAmpersand,
	SinglePipe,
	Comma,
	ColonColon,
	Colon,
	StrayWord,
	StrayQuotedString,
	MAX
};
constexpr int32 NumJunkKinds = static_cast<int32>(EJunk::MAX);
constexpr const TCHAR* JunkTexts[] = {
	TEXT("TMassElement<FElementExpressionModelNoSuchType>()"),
	TEXT("TMassElement(\"/Script/ElementExpressionModelNoSuchPackage.ElementExpressionModelNoSuchType\")"),
	TEXT("TMassElement(\"/Script/ElementExpressionModelNoSuchPackage.Unterminated"),
	TEXT("TMassElement()"),
	TEXT("TMassElement"),
	TEXT("TMassElemen<FTestFragment_Int>()"),
	TEXT("TMassElement<ftestfragment_int>()"),
	TEXT("TMassElement<>()"),
	TEXT("TMassElement<void>()"),
	TEXT("&"),
	TEXT("|"),
	TEXT(","),
	TEXT("::"),
	TEXT(":"),
	TEXT("ElementExpressionModelStrayWord"),
	TEXT("\"ElementExpressionModelStrayWord\""),
};
static_assert(UE_ARRAY_COUNT(JunkTexts) == NumJunkKinds, "Every kind of junk has a text, in the order of the enum.");
/** The names the junk texts rely on no struct having. */
constexpr const TCHAR* UnresolvableNames[] = {
	TEXT("ElementExpressionModelNoSuchType"),
	TEXT("/Script/ElementExpressionModelNoSuchPackage.ElementExpressionModelNoSuchType"),
	TEXT("/Script/ElementExpressionModelNoSuchPackage.Unterminated"),
	TEXT("ftestfragment_int"),
	TEXT("ElementExpressionModelStrayWord"),
};

enum class ETextTokenKind : uint8
{
	Not,
	And,
	Or,
	Open,
	Close,
	Element,
	Junk,
	MAX
};
/** The kinds of token the grammar has a place for, which are the ones before Junk. */
constexpr int32 NumGrammarTokenKinds = static_cast<int32>(ETextTokenKind::Junk);

/** One token of a text, as the model sees a text. */
struct FTextToken
{
	ETextTokenKind Kind = ETextTokenKind::Junk;
	ELeafKind LeafKind = ELeafKind::Typed;
	int32 Variable = 0;
	EElementSpelling Spelling = EElementSpelling::Canonical;
	EJunk Junk = EJunk::StrayWord;
};

static FTextToken MakeToken(const ETextTokenKind Kind)
{
	FTextToken Token;
	Token.Kind = Kind;
	return Token;
}

static FTextToken MakeElementToken(const ELeafKind LeafKind, const int32 Variable, const EElementSpelling Spelling)
{
	FTextToken Token;
	Token.Kind = ETextTokenKind::Element;
	Token.LeafKind = LeafKind;
	Token.Variable = Variable;
	Token.Spelling = Spelling;
	return Token;
}

static FTextToken MakeJunkToken(const EJunk Junk)
{
	FTextToken Token;
	Token.Kind = ETextTokenKind::Junk;
	Token.Junk = Junk;
	return Token;
}

/** What the model is given about the struct types, by the driver. */
struct FTextFacts
{
	/** Per type variable, what a runtime element exports between its quotes: the struct's package, a dot and the struct's object name. */
	FString Paths[NumTypeVariables];
};

constexpr const TCHAR* ElementKeyword = TEXT("TMassElement");
constexpr const TCHAR* InstanceElementKeyword = TEXT("TModelInstanceBit");
constexpr const TCHAR* KeywordSuffixText = TEXT("Alias");

static FString RenderElement(const FTextToken& Token, const FTextFacts& TextFacts)
{
	const TCHAR* Gap = Token.Spelling == EElementSpelling::SpacedParts ? TEXT(" ") : TEXT("");
	FString Keyword = Token.LeafKind == ELeafKind::Instance ? InstanceElementKeyword : ElementKeyword;
	if (Token.Spelling == EElementSpelling::KeywordSuffix)
	{
		Keyword += KeywordSuffixText;
	}
	else if (Token.Spelling == EElementSpelling::UpperCaseKeyword)
	{
		Keyword = Keyword.ToUpper();
	}
	if (Token.LeafKind == ELeafKind::Runtime)
	{
		// the object name is the C++ name less its prefix
		const FString Quoted = Token.Spelling == EElementSpelling::ObjectNameForPath
			? FString(TypeCppNames[Token.Variable] + 1) : TextFacts.Paths[Token.Variable];
		const TCHAR* TypeArgument = Token.Spelling == EElementSpelling::VoidPath ? TEXT("<void>") : TEXT("");
		return FString::Printf(TEXT("%s%s%s(%s\"%s\"%s)"), *Keyword, TypeArgument, Gap, Gap, *Quoted, Gap);
	}

	FString Argument;
	if (Token.LeafKind == ELeafKind::Instance)
	{
		Argument = FString::FromInt(Token.Variable);
	}
	else
	{
		Argument = TypeCppNames[Token.Variable];
		if (Token.Spelling == EElementSpelling::NoTypePrefix)
		{
			Argument.RightChopInline(1);
		}
		else if (Token.Spelling == EElementSpelling::UpperCaseName)
		{
			Argument = Argument.ToUpper();
		}
	}
	return FString::Printf(TEXT("%s%s<%s%s%s>%s(%s)"), *Keyword, Gap, Gap, *Argument, Gap, Gap, Gap);
}

/** @return the token as a text has it, without anything around it. */
static FString RenderToken(const FTextToken& Token, const FTextFacts& TextFacts)
{
	switch (Token.Kind)
	{
	case ETextTokenKind::Not:
		return TEXT("!");
	case ETextTokenKind::And:
		return TEXT("&&");
	case ETextTokenKind::Or:
		return TEXT("||");
	case ETextTokenKind::Open:
		return TEXT("(");
	case ETextTokenKind::Close:
		return TEXT(")");
	case ETextTokenKind::Element:
		return RenderElement(Token, TextFacts);
	default:
		return JunkTexts[static_cast<int32>(Token.Junk)];
	}
}

/** @return the tokens as ToString writes them: nothing after "!", a space inside each scope bracket and around each operator. */
static FString RenderExported(const TArray<FTextToken>& Tokens, const FTextFacts& TextFacts)
{
	FString Text;
	for (const FTextToken& Token : Tokens)
	{
		switch (Token.Kind)
		{
		case ETextTokenKind::And:
			Text += TEXT(" && ");
			break;
		case ETextTokenKind::Or:
			Text += TEXT(" || ");
			break;
		case ETextTokenKind::Open:
			Text += TEXT("( ");
			break;
		case ETextTokenKind::Close:
			Text += TEXT(" )");
			break;
		default:
			Text += RenderToken(Token, TextFacts);
			break;
		}
	}
	return Text;
}

/** What MatchExpressionWithMask answers. */
struct FMaskAnswer
{
	uint64 Mask = 0;
	bool bMatched = false;

	bool operator==(const FMaskAnswer& Other) const
	{
		return Mask == Other.Mask && bMatched == Other.bMatched;
	}
};

/** The elements a callback was called for, by the position they were written at, in call order. */
using FVisits = TArray<int32>;

/** What MatchExpressionWithMask answers and the elements it calls back for. */
struct FMaskExpectation
{
	FMaskAnswer Answer;
	FVisits Visits;
};

/** What a collector reports before it is compiled. */
struct FBuilderFacts
{
	int32 NumElements = 0;
	int32 NumTokens = 0;

	bool operator==(const FBuilderFacts& Other) const
	{
		return NumElements == Other.NumElements && NumTokens == Other.NumTokens;
	}
};

/** What a compiled expression reports about itself. */
struct FStructure
{
	int32 NumElements = 0;
	int32 NumTokens = 0;
	int32 NumScopes = 0;
	/** Bit N is set when the element written N-th is a per-instance one. */
	uint64 NarrowingMask = 0;
	/** Bit N is set when the scope opened N-th has no per-instance element. */
	uint64 PureScopeMask = 0;
	bool bEmpty = true;
	bool bHasNarrowing = false;

	bool operator==(const FStructure& Other) const
	{
		return NumElements == Other.NumElements && NumTokens == Other.NumTokens && NumScopes == Other.NumScopes
			&& NarrowingMask == Other.NarrowingMask && PureScopeMask == Other.PureScopeMask
			&& bEmpty == Other.bEmpty && bHasNarrowing == Other.bHasNarrowing;
	}
};

/** What copying an expression shows. */
struct FCopyFacts
{
	/** With a copy made by the copy constructor and one made by the copy assignment alive. */
	int32 RefCountWhileCopied = 0;
	int32 RefCountAfterCopy = 0;
	/** Both copies export the text and report the masks and the scopes of the expression. */
	bool bCopiesAreTheSame = false;

	bool operator==(const FCopyFacts& Other) const
	{
		return RefCountWhileCopied == Other.RefCountWhileCopied && RefCountAfterCopy == Other.RefCountAfterCopy
			&& bCopiesAreTheSame == Other.bCopiesAreTheSame;
	}
};

/** Which limit of Compile a formula is past, the first that applies. */
enum class ECompileLimit : uint8
{
	Within,
	Elements,
	Tokens,
	Scopes,
	MAX
};
constexpr int32 NumCompileLimits = static_cast<int32>(ECompileLimit::MAX);

/** What an evaluation that stops at the first deciding side went through. */
struct FWalkRecord
{
	/** Per node, whether the walk evaluated it to its end. */
	TArray<bool> Evaluated;
	/** Per node, what it evaluated to. */
	TArray<bool> Values;
	bool bReachedInstanceElement = false;
	/** Right operands the walk did not evaluate that are one element. */
	int32 NumSkippedElements = 0;
	/** Right operands the walk did not evaluate that are a scope. */
	int32 NumSkippedScopes = 0;
	/** Those of NumSkippedScopes that have a scope inside. */
	int32 NumSkippedNestingScopes = 0;
};

/**
 * The reference model of one formula.
 * Every Expect function answers one observable, by the rules of the variant it is given.
 */
struct FFormulaModel
{
	explicit FFormulaModel(const FFormula& InWritten)
		: Written(InWritten)
	{
		Formula.Root = Normalize(Written.Root);
		Facts.SetNum(Formula.Nodes.Num());
		if (Formula.Root != INDEX_NONE)
		{
			Analyze(Formula.Root);
		}
		Grouped = ComputeGroups(EModelVariant::Reference);
		NumGroupsInside.SetNumZeroed(Formula.Nodes.Num());
		if (Formula.Root != INDEX_NONE)
		{
			CountGroupsInside(Formula.Root);
		}
	}

	struct FNodeFacts
	{
		/** The position, among the elements as written, of the first element under the node. */
		int32 FirstLeaf = 0;
		int32 NumLeaves = 0;
		bool bHasInstanceLeaf = false;
	};

	int32 GetNumLeaves() const
	{
		return LeafNodes.Num();
	}

	bool IsEmpty() const
	{
		return Formula.Root == INDEX_NONE;
	}

	/** @return whether an operand of a conjunction or a disjunction of the formula as written has no element. */
	bool HasEmptyOperands() const
	{
		for (const FNode& Node : Written.Nodes)
		{
			if ((Node.Kind == ENodeKind::And || Node.Kind == ENodeKind::Or) && (!HasWrittenLeaves(Node.Left) || !HasWrittenLeaves(Node.Right)))
			{
				return true;
			}
		}
		return false;
	}

	/** @return the variables the elements of the formula name, as an assignment with their bits set. */
	FAssignment GetUsedVariables() const
	{
		FAssignment Used = 0;
		for (const int32 LeafNode : LeafNodes)
		{
			const FNode& Leaf = Formula.Nodes[LeafNode];
			Used |= FAssignment(1) << (Leaf.LeafKind == ELeafKind::Instance ? NumTypeVariables + Leaf.Variable : Leaf.Variable);
		}
		return Used;
	}

	bool HasInstanceElements() const
	{
		return !IsEmpty() && Facts[Formula.Root].bHasInstanceLeaf;
	}

	/** @return whether a scope of the expression has no per-instance element. */
	bool HasPureScope() const
	{
		for (int32 NodeIndex = 0; NodeIndex < Formula.Nodes.Num(); ++NodeIndex)
		{
			if (Grouped[NodeIndex] && !Facts[NodeIndex].bHasInstanceLeaf)
			{
				return true;
			}
		}
		return false;
	}

	/** @return the value of every element under the assignment. */
	FLeafValues GetLeafValues(const FAssignment Assignment, const bool bInstanceElementsPass) const
	{
		FLeafValues Values = 0;
		for (int32 LeafIndex = 0; LeafIndex < LeafNodes.Num(); ++LeafIndex)
		{
			const FNode& Leaf = Formula.Nodes[LeafNodes[LeafIndex]];
			const bool bValue = Leaf.LeafKind == ELeafKind::Instance
				? bInstanceElementsPass || ((Assignment >> (NumTypeVariables + Leaf.Variable)) & 1) != 0
				: ((Assignment >> Leaf.Variable) & 1) != 0;
			Values |= bValue ? FLeafValues(1) << LeafIndex : 0;
		}
		return Values;
	}

	/** @return what the formula evaluates to with the given value for each element. */
	bool Evaluate(const FLeafValues Values) const
	{
		return IsEmpty() || EvaluateNode(EModelVariant::Reference, Formula.Root, Values);
	}

	/** @return what the formula evaluates to for one instance and one set of types. */
	bool EvaluateInstance(const FAssignment Assignment) const
	{
		return Evaluate(GetLeafValues(Assignment, /*bInstanceElementsPass=*/false));
	}

	ECompileLimit GetCompileLimit() const
	{
		const FStructure Structure = ExpectStructure(EModelVariant::Reference);
		if (Structure.NumElements > MaxElementCount)
		{
			return ECompileLimit::Elements;
		}
		if (Structure.NumTokens > MaxTokenCount)
		{
			return ECompileLimit::Tokens;
		}
		return Structure.NumScopes > MaxScopeCount ? ECompileLimit::Scopes : ECompileLimit::Within;
	}

	FBuilderFacts ExpectBuilder(const EModelVariant Variant) const
	{
		FBuilderFacts Builder;
		Builder.NumElements = GetNumLeaves();
		Builder.NumTokens = MakeTokens(Variant).Num() - GetNumLeaves();
		return Builder;
	}

	FStructure ExpectStructure(const EModelVariant Variant) const
	{
		FStructure Structure;
		Structure.NumElements = GetNumLeaves();
		Structure.bEmpty = IsEmpty();
		for (int32 LeafIndex = 0; LeafIndex < LeafNodes.Num() && LeafIndex < MaxElementCount; ++LeafIndex)
		{
			Structure.NarrowingMask |= Formula.Nodes[LeafNodes[LeafIndex]].LeafKind == ELeafKind::Instance ? uint64(1) << LeafIndex : 0;
		}
		Structure.bHasNarrowing = Structure.NarrowingMask != 0;

		TArray<int32> GroupNodes;
		TArray<FTextToken> Tokens;
		if (!IsEmpty())
		{
			AppendTokens(Formula.Root, Grouped, Tokens, &GroupNodes);
		}
		Structure.NumTokens = Tokens.Num() - GetNumLeaves();
		Structure.NumScopes = GroupNodes.Num();
		for (int32 ScopeIndex = 0; ScopeIndex < GroupNodes.Num() && ScopeIndex < MaxScopeCount; ++ScopeIndex)
		{
			const bool bPure = !Facts[GroupNodes[ScopeIndex]].bHasInstanceLeaf || Variant == EModelVariant::EveryScopeIsPure;
			Structure.PureScopeMask |= bPure ? uint64(1) << ScopeIndex : 0;
		}
		return Structure;
	}

	int32 ExpectMinPositive(const EModelVariant Variant) const
	{
		return IsEmpty() ? 0 : EvaluateMinPositive(Variant, Formula.Root).WhenTrue;
	}

	/** @return the tokens of the text the expression exports. */
	TArray<FTextToken> MakeTokens(const EModelVariant Variant) const
	{
		TArray<FTextToken> Tokens;
		if (!IsEmpty())
		{
			AppendTokens(Formula.Root, Variant == EModelVariant::Reference ? Grouped : ComputeGroups(Variant), Tokens, nullptr);
		}
		return Tokens;
	}

	FString ExpectText(const EModelVariant Variant, const FTextFacts& TextFacts) const
	{
		const FString Text = RenderExported(MakeTokens(Variant), TextFacts);
		return Variant == EModelVariant::TextInUpperCase ? Text.ToUpper() : Text;
	}

	/** @return what MatchExpression answers for the set of types of the assignment. */
	bool ExpectMatch(const EModelVariant Variant, const FAssignment Assignment) const
	{
		if (IsEmpty())
		{
			return Variant != EModelVariant::EmptyMatchesNothing;
		}
		if (Variant == EModelVariant::EmptyOperandIsFalse)
		{
			return EvaluateWritten(Written.Root, Assignment);
		}
		return EvaluateNode(Variant, Formula.Root, GetLeafValues(Assignment, /*bInstanceElementsPass=*/true));
	}

	/** @return the elements TraverseExpression calls back for. */
	FVisits ExpectTraverseCallbacks(const EModelVariant Variant, const FLeafValues Values) const
	{
		FVisits Visits;
		if (Variant == EModelVariant::TraverseStopsWhenDecided)
		{
			if (!IsEmpty())
			{
				EvaluateMask(EModelVariant::Reference, Formula.Root, Values, /*Reported=*/0, /*bStopsWhenDecided=*/true, Visits);
			}
			return Visits;
		}
		for (int32 LeafIndex = 0; LeafIndex < LeafNodes.Num(); ++LeafIndex)
		{
			Visits.Add(LeafIndex);
		}
		return Visits;
	}

	/**
	 * @param bGreedy Whether the contribution mode is Greedy and not Inclusive.
	 * @param Reported The elements the callback reports the bit of their position for although they fail.
	 * @return what MatchExpressionWithMask does when the callback gives each element its value in Values,
	 *	and the bit of its position when the element matches or is in Reported.
	 */
	FMaskExpectation ExpectMask(const EModelVariant Variant, const FLeafValues Values, const FLeafValues Reported, const bool bGreedy) const
	{
		FMaskExpectation Expectation;
		const bool bStopsWhenDecided = bGreedy || Variant == EModelVariant::InclusiveStopsWhenDecided;
		Expectation.Answer = IsEmpty() ? FMaskAnswer{ 0, true }
			: EvaluateMask(Variant, Formula.Root, Values, Reported, bStopsWhenDecided, Expectation.Visits);
		return Expectation;
	}

	/** @return what an evaluation of the formula that stops at the first deciding side goes through. */
	FWalkRecord Walk(const FLeafValues Values) const
	{
		FWalkRecord Record;
		Record.Evaluated.SetNumZeroed(Formula.Nodes.Num());
		Record.Values.SetNumZeroed(Formula.Nodes.Num());
		if (!IsEmpty())
		{
			WalkNode(Formula.Root, Values, Record);
		}
		return Record;
	}

	/** @return what IsNarrowingRequired answers once the matcher is bound to the set of types of the assignment. */
	bool ExpectNarrowingRequired(const EModelVariant Variant, const FAssignment Assignment) const
	{
		if (Variant == EModelVariant::NarrowingRequiredByAnyInstanceElement)
		{
			return HasInstanceElements();
		}
		return Walk(GetLeafValues(Assignment, /*bInstanceElementsPass=*/true)).bReachedInstanceElement;
	}

	/** @return what TMassInstanceExpressionMatcher::Match answers for the instance and the set of types of the assignment. */
	bool ExpectInstanceMatch(const EModelVariant Variant, const FAssignment Assignment) const
	{
		if (IsEmpty())
		{
			return true;
		}
		if (Variant == EModelVariant::InstanceMatchIgnoresInstance)
		{
			return Evaluate(GetLeafValues(Assignment, /*bInstanceElementsPass=*/true));
		}
		const FLeafValues Values = GetLeafValues(Assignment, /*bInstanceElementsPass=*/false);
		if (Variant == EModelVariant::InstanceMatchFailsSkippedPureScope)
		{
			const FWalkRecord CacheWalk = Walk(GetLeafValues(Assignment, /*bInstanceElementsPass=*/true));
			return EvaluateWithScopeCache(Formula.Root, Values, CacheWalk);
		}
		return Evaluate(Values);
	}

	/**
	 * @param InstanceBits Per instance, the low bits of its handle's index.
	 * @return what the member BatchMatchInstances writes for the instances, the matcher bound to the set of types of the assignment.
	 */
	TArray<bool> ExpectMemberBatch(const EModelVariant Variant, const FAssignment Assignment, const TArray<int32>& InstanceBits) const
	{
		return ExpectBatch(Assignment, InstanceBits
			, Variant == EModelVariant::MemberBatchFollowsMatch ? ExpectMatch(EModelVariant::Reference, Assignment) : true);
	}

	/** Like ExpectMemberBatch, for the free BatchMatchInstances. */
	TArray<bool> ExpectFreeBatch(const EModelVariant Variant, const FAssignment Assignment, const TArray<int32>& InstanceBits) const
	{
		return ExpectBatch(Assignment, InstanceBits
			, Variant == EModelVariant::FreeBatchPassesAll ? true : ExpectMatch(EModelVariant::Reference, Assignment));
	}

	/** The formula as the driver wrote it. */
	FFormula Written;
	/** Written less its empty operands. The root is INDEX_NONE when nothing is left. */
	FFormula Formula;
	/** Per node of Formula. */
	TArray<FNodeFacts> Facts;
	/** The leaves of Formula in the order they are written in. */
	TArray<int32> LeafNodes;
	/** Per node of Formula, whether the text has a scope around it. */
	TArray<bool> Grouped;
	/** Per node of Formula, the scopes the text has inside the node, its own not counted. */
	TArray<int32> NumGroupsInside;

private:
	struct FMinPair
	{
		int32 WhenTrue = 0;
		int32 WhenFalse = 0;
	};

	/** An empty operand leaves the other one as it is, and the negation of nothing is nothing. */
	int32 Normalize(const int32 WrittenIndex)
	{
		const FNode& Node = Written.Nodes[WrittenIndex];
		switch (Node.Kind)
		{
		case ENodeKind::Leaf:
			return Formula.AddLeaf(Node.LeafKind, Node.Variable);
		case ENodeKind::Not:
		{
			const int32 Operand = Normalize(Node.Left);
			return Operand == INDEX_NONE ? INDEX_NONE : Formula.AddNot(Operand, Node.LeftForm);
		}
		case ENodeKind::And:
		case ENodeKind::Or:
		{
			const int32 Left = Normalize(Node.Left);
			const int32 Right = Normalize(Node.Right);
			if (Left == INDEX_NONE || Right == INDEX_NONE)
			{
				return Left == INDEX_NONE ? Right : Left;
			}
			return Formula.AddBinary(Node.Kind, Left, Right, Node.LeftForm, Node.RightForm);
		}
		default:
			return INDEX_NONE;
		}
	}

	void Analyze(const int32 NodeIndex)
	{
		const FNode& Node = Formula.Nodes[NodeIndex];
		FNodeFacts& NodeFacts = Facts[NodeIndex];
		NodeFacts.FirstLeaf = LeafNodes.Num();
		if (Node.Kind == ENodeKind::Leaf)
		{
			LeafNodes.Add(NodeIndex);
			NodeFacts.bHasInstanceLeaf = Node.LeafKind == ELeafKind::Instance;
		}
		else
		{
			Analyze(Node.Left);
			NodeFacts.bHasInstanceLeaf = Facts[Node.Left].bHasInstanceLeaf;
			if (Node.Right != INDEX_NONE)
			{
				Analyze(Node.Right);
				NodeFacts.bHasInstanceLeaf = NodeFacts.bHasInstanceLeaf || Facts[Node.Right].bHasInstanceLeaf;
			}
		}
		NodeFacts.NumLeaves = LeafNodes.Num() - NodeFacts.FirstLeaf;
	}

	int32 CountGroupsInside(const int32 NodeIndex)
	{
		const FNode& Node = Formula.Nodes[NodeIndex];
		int32 NumInside = 0;
		if (Node.Left != INDEX_NONE)
		{
			NumInside += CountGroupsInside(Node.Left);
		}
		if (Node.Right != INDEX_NONE)
		{
			NumInside += CountGroupsInside(Node.Right);
		}
		NumGroupsInside[NodeIndex] = NumInside;
		return NumInside + (Grouped[NodeIndex] ? 1 : 0);
	}

	/**
	 * @return whether an operand is in a scope of its own.
	 * Pinned: operator&&(collector, element) appends to the collector as it is, so its left operand gets no scope.
	 * (A || B) && C built that way exports as "A || B && C".
	 */
	static bool IsOperandGrouped(const FNode& Parent, const bool bLeftOperand, const int32 NumOperandLeaves, const EModelVariant Variant)
	{
		if (NumOperandLeaves < 2)
		{
			// one element is never in a scope, however many negations it has
			return false;
		}
		if (Parent.Kind == ENodeKind::And && bLeftOperand && Parent.RightForm == EOperandForm::Element)
		{
			return Variant == EModelVariant::BuilderScopesLeftOfElementAnd || Variant == EModelVariant::TextScopesLeftOfElementAnd;
		}
		if (Parent.Kind != ENodeKind::Not && !bLeftOperand && Variant == EModelVariant::TextLeavesRightOperandBare)
		{
			return false;
		}
		return true;
	}

	TArray<bool> ComputeGroups(const EModelVariant Variant) const
	{
		TArray<bool> Groups;
		Groups.SetNumZeroed(Formula.Nodes.Num());
		for (const FNode& Node : Formula.Nodes)
		{
			if (Node.Left != INDEX_NONE)
			{
				Groups[Node.Left] = IsOperandGrouped(Node, /*bLeftOperand=*/true, Facts[Node.Left].NumLeaves, Variant);
			}
			if (Node.Right != INDEX_NONE)
			{
				Groups[Node.Right] = IsOperandGrouped(Node, /*bLeftOperand=*/false, Facts[Node.Right].NumLeaves, Variant);
			}
		}
		return Groups;
	}

	/** @param OutGroupNodes When set, receives the nodes that have a scope, in the order their scopes open in. */
	void AppendTokens(const int32 NodeIndex, const TArray<bool>& Groups, TArray<FTextToken>& OutTokens, TArray<int32>* OutGroupNodes) const
	{
		const FNode& Node = Formula.Nodes[NodeIndex];
		if (Groups[NodeIndex])
		{
			OutTokens.Add(MakeToken(ETextTokenKind::Open));
			if (OutGroupNodes)
			{
				OutGroupNodes->Add(NodeIndex);
			}
		}
		if (Node.Kind == ENodeKind::Leaf)
		{
			OutTokens.Add(MakeElementToken(Node.LeafKind, Node.Variable, EElementSpelling::Canonical));
		}
		else if (Node.Kind == ENodeKind::Not)
		{
			OutTokens.Add(MakeToken(ETextTokenKind::Not));
			AppendTokens(Node.Left, Groups, OutTokens, OutGroupNodes);
		}
		else
		{
			AppendTokens(Node.Left, Groups, OutTokens, OutGroupNodes);
			OutTokens.Add(MakeToken(Node.Kind == ENodeKind::And ? ETextTokenKind::And : ETextTokenKind::Or));
			AppendTokens(Node.Right, Groups, OutTokens, OutGroupNodes);
		}
		if (Groups[NodeIndex])
		{
			OutTokens.Add(MakeToken(ETextTokenKind::Close));
		}
	}

	bool EvaluateNode(const EModelVariant Variant, const int32 NodeIndex, const FLeafValues Values) const
	{
		const FNode& Node = Formula.Nodes[NodeIndex];
		switch (Node.Kind)
		{
		case ENodeKind::Leaf:
			return ((Values >> Facts[NodeIndex].FirstLeaf) & 1) != 0;
		case ENodeKind::Not:
		{
			const bool bOperand = EvaluateNode(Variant, Node.Left, Values);
			return Variant == EModelVariant::NegationIgnored ? bOperand : !bOperand;
		}
		default:
		{
			const bool bLeft = EvaluateNode(Variant, Node.Left, Values);
			const bool bRight = EvaluateNode(Variant, Node.Right, Values);
			const bool bBoth = Node.Kind == ENodeKind::And ? Variant != EModelVariant::AndActsAsOr : Variant == EModelVariant::OrActsAsAnd;
			return bBoth ? bLeft && bRight : bLeft || bRight;
		}
		}
	}

	bool HasWrittenLeaves(const int32 WrittenIndex) const
	{
		const FNode& Node = Written.Nodes[WrittenIndex];
		return Node.Kind == ENodeKind::Leaf || (Node.Left != INDEX_NONE && HasWrittenLeaves(Node.Left))
			|| (Node.Right != INDEX_NONE && HasWrittenLeaves(Node.Right));
	}

	/** The formula as written, with an operand that has no element for one that does not match. */
	bool EvaluateWritten(const int32 WrittenIndex, const FAssignment Assignment) const
	{
		if (!HasWrittenLeaves(WrittenIndex))
		{
			return false;
		}
		const FNode& Node = Written.Nodes[WrittenIndex];
		switch (Node.Kind)
		{
		case ENodeKind::Leaf:
			return Node.LeafKind == ELeafKind::Instance || ((Assignment >> Node.Variable) & 1) != 0;
		case ENodeKind::Not:
			return !EvaluateWritten(Node.Left, Assignment);
		case ENodeKind::And:
		{
			const bool bLeft = EvaluateWritten(Node.Left, Assignment);
			const bool bRight = EvaluateWritten(Node.Right, Assignment);
			return bLeft && bRight;
		}
		default:
		{
			const bool bLeft = EvaluateWritten(Node.Left, Assignment);
			const bool bRight = EvaluateWritten(Node.Right, Assignment);
			return bLeft || bRight;
		}
		}
	}

	/**
	 * @param bStopsWhenDecided Whether the right side of a conjunction or a disjunction the left side decides is left out.
	 * Pinned: negations written on one element cancel in pairs before the mask is taken, so !!A contributes what A does.
	 * The negation of several elements contributes nothing however many negations there are:
	 * the collector puts every such negation in a scope of its own, so no two negations stand in front of one scope.
	 * Pinned: where the right side is left out or stands alone the answer is one side as it is,
	 * with what the callback reported for it, also when that side failed.
	 */
	FMaskAnswer EvaluateMask(const EModelVariant Variant, const int32 NodeIndex, const FLeafValues Values, const FLeafValues Reported
		, const bool bStopsWhenDecided, FVisits& OutVisits) const
	{
		const FNode& Node = Formula.Nodes[NodeIndex];
		if (Node.Kind == ENodeKind::Leaf)
		{
			const int32 LeafIndex = Facts[NodeIndex].FirstLeaf;
			OutVisits.Add(LeafIndex);
			const bool bValue = ((Values >> LeafIndex) & 1) != 0;
			const bool bReported = bValue || ((Reported >> LeafIndex) & 1) != 0;
			return FMaskAnswer{ bReported ? uint64(1) << LeafIndex : 0, bValue };
		}
		if (Node.Kind == ENodeKind::Not)
		{
			int32 NumNegations = 1;
			int32 Operand = Node.Left;
			while (Formula.Nodes[Operand].Kind == ENodeKind::Not)
			{
				++NumNegations;
				Operand = Formula.Nodes[Operand].Left;
			}
			if (Formula.IsLeaf(Operand) && Variant != EModelVariant::NegationPairDropsBit)
			{
				const FMaskAnswer Element = EvaluateMask(Variant, Operand, Values, Reported, bStopsWhenDecided, OutVisits);
				return NumNegations % 2 == 0 ? Element : FMaskAnswer{ 0, !Element.bMatched };
			}
			const FMaskAnswer Negated = EvaluateMask(Variant, Node.Left, Values, Reported, bStopsWhenDecided, OutVisits);
			return FMaskAnswer{ 0, !Negated.bMatched };
		}

		const FMaskAnswer Left = EvaluateMask(Variant, Node.Left, Values, Reported, bStopsWhenDecided, OutVisits);
		if (Node.Kind == ENodeKind::And)
		{
			if (bStopsWhenDecided && !Left.bMatched)
			{
				if (Variant == EModelVariant::GreedyAndCallsBothSides)
				{
					EvaluateMask(Variant, Node.Right, Values, Reported, bStopsWhenDecided, OutVisits);
				}
				return Variant == EModelVariant::GreedyStoppedConjunctionDropsMask ? FMaskAnswer{ 0, false } : Left;
			}
			const FMaskAnswer Right = EvaluateMask(Variant, Node.Right, Values, Reported, bStopsWhenDecided, OutVisits);
			const bool bMatched = Left.bMatched && Right.bMatched;
			return FMaskAnswer{ bMatched ? Left.Mask | Right.Mask : 0, bMatched };
		}

		if (bStopsWhenDecided)
		{
			if (Left.bMatched)
			{
				if (Variant != EModelVariant::GreedyUnionsBranches)
				{
					return Left;
				}
				const FMaskAnswer Added = EvaluateMask(Variant, Node.Right, Values, Reported, bStopsWhenDecided, OutVisits);
				return FMaskAnswer{ Left.Mask | (Added.bMatched ? Added.Mask : 0), true };
			}
			const FMaskAnswer Right = EvaluateMask(Variant, Node.Right, Values, Reported, bStopsWhenDecided, OutVisits);
			return Variant == EModelVariant::GreedyKeepsFailedLeftMask ? FMaskAnswer{ Left.Mask | Right.Mask, Right.bMatched } : Right;
		}
		const FMaskAnswer Right = EvaluateMask(Variant, Node.Right, Values, Reported, bStopsWhenDecided, OutVisits);
		if (!bStopsWhenDecided && Left.bMatched && Variant == EModelVariant::InclusiveStopsAtFirstBranch)
		{
			return Left;
		}
		if (Variant == EModelVariant::InclusiveUnionsFailingSides)
		{
			return FMaskAnswer{ Left.Mask | Right.Mask, Left.bMatched || Right.bMatched };
		}
		return FMaskAnswer{ (Left.bMatched ? Left.Mask : 0) | (Right.bMatched ? Right.Mask : 0), Left.bMatched || Right.bMatched };
	}

	FMinPair EvaluateMinPositive(const EModelVariant Variant, const int32 NodeIndex) const
	{
		const FNode& Node = Formula.Nodes[NodeIndex];
		if (Node.Kind == ENodeKind::Leaf)
		{
			return FMinPair{ 1, 0 };
		}
		const FMinPair Left = EvaluateMinPositive(Variant, Node.Left);
		if (Node.Kind == ENodeKind::Not)
		{
			return Variant == EModelVariant::MinPositiveIgnoresNegation ? Left : FMinPair{ Left.WhenFalse, Left.WhenTrue };
		}
		const FMinPair Right = EvaluateMinPositive(Variant, Node.Right);
		if (Node.Kind == ENodeKind::And)
		{
			return FMinPair{ Left.WhenTrue + Right.WhenTrue, FMath::Min(Left.WhenFalse, Right.WhenFalse) };
		}
		return FMinPair{ Variant == EModelVariant::MinPositiveOrTakesLeft ? Left.WhenTrue : FMath::Min(Left.WhenTrue, Right.WhenTrue)
			, Left.WhenFalse + Right.WhenFalse };
	}

	void NoteSkipped(const int32 NodeIndex, FWalkRecord& Record) const
	{
		if (Grouped[NodeIndex])
		{
			++Record.NumSkippedScopes;
			Record.NumSkippedNestingScopes += NumGroupsInside[NodeIndex] > 0 ? 1 : 0;
		}
		else
		{
			++Record.NumSkippedElements;
		}
	}

	bool WalkNode(const int32 NodeIndex, const FLeafValues Values, FWalkRecord& Record) const
	{
		const FNode& Node = Formula.Nodes[NodeIndex];
		bool bValue = false;
		if (Node.Kind == ENodeKind::Leaf)
		{
			Record.bReachedInstanceElement = Record.bReachedInstanceElement || Node.LeafKind == ELeafKind::Instance;
			bValue = ((Values >> Facts[NodeIndex].FirstLeaf) & 1) != 0;
		}
		else if (Node.Kind == ENodeKind::Not)
		{
			bValue = !WalkNode(Node.Left, Values, Record);
		}
		else
		{
			bValue = WalkNode(Node.Left, Values, Record);
			// a conjunction goes on while it holds, a disjunction while it does not
			if (bValue == (Node.Kind == ENodeKind::And))
			{
				bValue = WalkNode(Node.Right, Values, Record);
			}
			else
			{
				NoteSkipped(Node.Right, Record);
			}
		}
		Record.Evaluated[NodeIndex] = true;
		Record.Values[NodeIndex] = bValue;
		return bValue;
	}

	bool EvaluateWithScopeCache(const int32 NodeIndex, const FLeafValues Values, const FWalkRecord& CacheWalk) const
	{
		const FNode& Node = Formula.Nodes[NodeIndex];
		if (Grouped[NodeIndex] && !Facts[NodeIndex].bHasInstanceLeaf)
		{
			return CacheWalk.Evaluated[NodeIndex] && CacheWalk.Values[NodeIndex];
		}
		switch (Node.Kind)
		{
		case ENodeKind::Leaf:
			return ((Values >> Facts[NodeIndex].FirstLeaf) & 1) != 0;
		case ENodeKind::Not:
			return !EvaluateWithScopeCache(Node.Left, Values, CacheWalk);
		default:
		{
			const bool bLeft = EvaluateWithScopeCache(Node.Left, Values, CacheWalk);
			const bool bRight = EvaluateWithScopeCache(Node.Right, Values, CacheWalk);
			return Node.Kind == ENodeKind::And ? bLeft && bRight : bLeft || bRight;
		}
		}
	}

	/** @param bWithoutNarrowing What every instance gets when narrowing is not required. */
	TArray<bool> ExpectBatch(const FAssignment Assignment, const TArray<int32>& InstanceBits, const bool bWithoutNarrowing) const
	{
		const bool bNarrowingRequired = ExpectNarrowingRequired(EModelVariant::Reference, Assignment);
		TArray<bool> Passes;
		Passes.Reserve(InstanceBits.Num());
		for (const int32 Bits : InstanceBits)
		{
			const FAssignment OfInstance = (Assignment & AllTypeVariables) | (static_cast<FAssignment>(Bits) << NumTypeVariables);
			Passes.Add(bNarrowingRequired ? EvaluateInstance(OfInstance) : bWithoutNarrowing);
		}
		return Passes;
	}
};

/** Why the model says FromString returns false, the first reason a reader of the text from left to right meets. */
enum class EImportOutcome : uint8
{
	Accepted,
	/** A token no importer takes. */
	JunkToken,
	/** An operator, a ")" or the end where a value has to be. */
	MissingValue,
	/** A scope that is not closed where its expression ends. */
	MissingClose,
	/** Anything after the expression. */
	TrailingToken,
	TooDeep,
	TooManyElements,
	TooManyTokens,
	MAX
};
constexpr int32 NumImportOutcomes = static_cast<int32>(EImportOutcome::MAX);

struct FParsedText
{
	EImportOutcome Outcome = EImportOutcome::Accepted;
	/** The expression the text stands for when it is accepted, every operand a collector. */
	FFormula Formula;
	/** The text is accepted and stands for an expression of more scopes than the driver gives one. */
	bool bBeyondScopeLimit = false;
	/** What the expression of an accepted text has. */
	int32 NumElements = 0;
	int32 NumTokens = 0;
	/** The deepest nesting of "(" the reader went into. */
	int32 MaxDepth = 0;
};

/**
 * The text grammar, as the model states it.
 * Pinned: && and || have one precedence and associate to the left, so "A || B && C" is (A || B) && C.
 */
struct FTextParser
{
	FTextParser(const TArray<FTextToken>& InTokens, const EModelVariant InVariant)
		: Tokens(InTokens)
		, Variant(InVariant)
	{
	}

	FParsedText Parse()
	{
		FParsedText Parsed;
		if (Tokens.Num() == 0)
		{
			Formula.Root = Formula.AddEmpty();
		}
		else
		{
			Formula.Root = ParseExpression(0);
			if (Formula.Root != INDEX_NONE && Position < Tokens.Num())
			{
				Reject(EImportOutcome::TrailingToken);
			}
		}
		Parsed.Outcome = Outcome;
		if (Outcome != EImportOutcome::Accepted)
		{
			return Parsed;
		}

		Parsed.Formula = Formula;
		Parsed.MaxDepth = MaxDepth;
		const FStructure Structure = FFormulaModel(Formula).ExpectStructure(EModelVariant::Reference);
		Parsed.NumElements = Structure.NumElements;
		Parsed.NumTokens = Structure.NumTokens;
		if (Structure.NumElements > MaxElementCount + (Variant == EModelVariant::ImportElementLimitOneMore ? 1 : 0))
		{
			Parsed.Outcome = EImportOutcome::TooManyElements;
		}
		else if (Structure.NumTokens > MaxTokenCount + (Variant == EModelVariant::ImportTokenLimitOneMore ? 1 : 0))
		{
			Parsed.Outcome = EImportOutcome::TooManyTokens;
		}
		else
		{
			Parsed.bBeyondScopeLimit = Structure.NumScopes > MaxScopeCount;
		}
		return Parsed;
	}

private:
	bool IsAt(const ETextTokenKind Kind) const
	{
		return Position < Tokens.Num() && Tokens[Position].Kind == Kind;
	}

	int32 Reject(const EImportOutcome Reason)
	{
		if (Outcome == EImportOutcome::Accepted)
		{
			Outcome = Reason;
		}
		return INDEX_NONE;
	}

	/** value = {"!"} ("(" expression ")" | element) */
	int32 ParseValue(const int32 Depth)
	{
		int32 NumNegations = 0;
		while (IsAt(ETextTokenKind::Not))
		{
			++NumNegations;
			++Position;
		}

		int32 Value = INDEX_NONE;
		if (IsAt(ETextTokenKind::Open))
		{
			if (Depth >= MaxImportDepth + (Variant == EModelVariant::ImportDepthLimitOneMore ? 1 : 0))
			{
				return Reject(EImportOutcome::TooDeep);
			}
			++Position;
			MaxDepth = FMath::Max(MaxDepth, Depth + 1);
			Value = ParseExpression(Depth + 1);
			if (Value == INDEX_NONE)
			{
				return INDEX_NONE;
			}
			if (!IsAt(ETextTokenKind::Close))
			{
				return Reject(EImportOutcome::MissingClose);
			}
			++Position;
		}
		else if (IsAt(ETextTokenKind::Element))
		{
			const FTextToken& Token = Tokens[Position];
			if (!IsSpellingAccepted(Token.Spelling, Variant))
			{
				return Reject(EImportOutcome::JunkToken);
			}
			Value = Formula.AddLeaf(Token.LeafKind, Token.Variable);
			++Position;
		}
		else
		{
			return Reject(IsAt(ETextTokenKind::Junk) ? EImportOutcome::JunkToken : EImportOutcome::MissingValue);
		}

		for (int32 NegationIndex = 0; NegationIndex < NumNegations; ++NegationIndex)
		{
			Value = Formula.AddNot(Value, EOperandForm::Collector);
		}
		return Value;
	}

	int32 AddOperation(const ENodeKind Kind, const int32 Left, const int32 Right)
	{
		return Formula.AddBinary(Kind, Left, Right, EOperandForm::Collector, EOperandForm::Collector);
	}

	/** expression = value {("&&" | "||") value} */
	int32 ParseExpression(const int32 Depth)
	{
		TArray<int32> Values;
		TArray<ENodeKind> Operators;
		Values.Add(ParseValue(Depth));
		while (Values.Last() != INDEX_NONE && (IsAt(ETextTokenKind::And) || IsAt(ETextTokenKind::Or)))
		{
			Operators.Add(IsAt(ETextTokenKind::And) ? ENodeKind::And : ENodeKind::Or);
			++Position;
			Values.Add(ParseValue(Depth));
		}
		if (Values.Last() == INDEX_NONE)
		{
			return INDEX_NONE;
		}

		if (Variant == EModelVariant::ImportAssociatesRight)
		{
			int32 Result = Values.Last();
			for (int32 OperatorIndex = Operators.Num() - 1; OperatorIndex >= 0; --OperatorIndex)
			{
				Result = AddOperation(Operators[OperatorIndex], Values[OperatorIndex], Result);
			}
			return Result;
		}
		if (Variant == EModelVariant::ImportAndBindsTighter)
		{
			int32 Result = INDEX_NONE;
			int32 Term = Values[0];
			for (int32 OperatorIndex = 0; OperatorIndex < Operators.Num(); ++OperatorIndex)
			{
				if (Operators[OperatorIndex] == ENodeKind::And)
				{
					Term = AddOperation(ENodeKind::And, Term, Values[OperatorIndex + 1]);
				}
				else
				{
					Result = Result == INDEX_NONE ? Term : AddOperation(ENodeKind::Or, Result, Term);
					Term = Values[OperatorIndex + 1];
				}
			}
			return Result == INDEX_NONE ? Term : AddOperation(ENodeKind::Or, Result, Term);
		}

		int32 Result = Values[0];
		for (int32 OperatorIndex = 0; OperatorIndex < Operators.Num(); ++OperatorIndex)
		{
			Result = AddOperation(Operators[OperatorIndex], Result, Values[OperatorIndex + 1]);
		}
		return Result;
	}

	const TArray<FTextToken>& Tokens;
	const EModelVariant Variant;
	FFormula Formula;
	int32 Position = 0;
	int32 MaxDepth = 0;
	EImportOutcome Outcome = EImportOutcome::Accepted;
};

static FParsedText ParseText(const EModelVariant Variant, const TArray<FTextToken>& Tokens)
{
	return FTextParser(Tokens, Variant).Parse();
}

/** The shapes a step picks a formula from. */
enum class EShape : uint8
{
	/** A random tree of up to MaxRandomLeaves + MaxRandomDepth elements. */
	Random,
	SingleElement,
	/** ((A op B) op C) op D. */
	LeftChain,
	/** A op (B op (C op D)). */
	RightChain,
	/** Two or more negations on one operand. */
	NegationRun,
	/** A random tree whose elements are all the same one. */
	RepeatedElement,
	/** X || !X. */
	Tautology,
	/** X && !X. */
	Contradiction,
	/** The empty expression, or its negation. */
	Empty,
	/** A random tree with empty collectors among its operands. */
	EmptyOperands,
	/** A left chain of one of WidePresets. */
	Wide,
	/** One of ManyNegationCounts negations on one element. */
	ManyNegations,
	/** A right chain of one of DeepNestingLengths elements. */
	DeepNesting,
	/** One of ManyScopeCounts negations on a pair of elements, each one a scope. */
	ManyScopes,
	/** A per-instance element beside a scope without one. */
	InstanceBesideScope,
	MAX
};
constexpr int32 NumShapes = static_cast<int32>(EShape::MAX);
constexpr const TCHAR* ShapeNames[] = {
	TEXT("Random"),
	TEXT("SingleElement"),
	TEXT("LeftChain"),
	TEXT("RightChain"),
	TEXT("NegationRun"),
	TEXT("RepeatedElement"),
	TEXT("Tautology"),
	TEXT("Contradiction"),
	TEXT("Empty"),
	TEXT("EmptyOperands"),
	TEXT("Wide"),
	TEXT("ManyNegations"),
	TEXT("DeepNesting"),
	TEXT("ManyScopes"),
	TEXT("InstanceBesideScope"),
};
static_assert(UE_ARRAY_COUNT(ShapeNames) == NumShapes, "Every shape has a name, in the order of the enum.");
/**
 * The chance, in percent, that a step picks each shape.
 * The coverage every seed has to reach depends on these shares.
 */
constexpr int32 ShapeShares[] = { 25, 4, 8, 6, 6, 4, 4, 4, 2, 5, 12, 5, 5, 4, 6 };
static_assert(UE_ARRAY_COUNT(ShapeShares) == NumShapes, "Every shape has a share, in the order of the enum.");
constexpr int32 SumShapeShares()
{
	int32 Sum = 0;
	for (const int32 Share : ShapeShares)
	{
		Sum += Share;
	}
	return Sum;
}
static_assert(SumShapeShares() == 100, "The shares are percentages.");

constexpr int32 MaxRandomLeaves = 12;
constexpr int32 MaxRandomDepth = 5;
constexpr int32 MaxChainLength = 12;
/** The chance, in percent, that a node of a random tree is an element, and that it is a negation. */
constexpr int32 RandomLeafShare = 30;
constexpr int32 RandomNotShare = 20;
/** The chance, in percent, that an element is a per-instance one, and that it is a runtime one. */
constexpr int32 InstanceLeafShare = 30;
constexpr int32 RuntimeLeafShare = 25;
/** The chance, in percent, that an operand that is one element is handed to the operator as an element and not as a collector. */
constexpr int32 ElementFormShare = 50;
/** The chance, in percent, that an operand of a tree of EShape::EmptyOperands is an empty collector. */
constexpr int32 EmptyOperandShare = 25;

struct FWidePreset
{
	int32 NumElements;
	/** Every link of the chain is operator(collector, element). Otherwise it is operator(collector, collector). */
	bool bElementLinks;
	/** Every link is a conjunction. Otherwise each link is one or the other. */
	bool bConjunctionsOnly;
	/** Negations of the whole chain, each one a scope around what it negates. */
	int32 NumNegations;
};
/**
 * In order: past the inline elements, at the element limit, at the element limit with a scope per link, one past the element
 * limit, and at the element limit with an export of 153 tokens that imports as 277, a scope around every left operand.
 */
constexpr FWidePreset WidePresets[] = {
	{ 40, true, false, 0 },
	{ 64, true, true, 0 },
	{ 64, false, false, 0 },
	{ 65, true, true, 0 },
	{ 64, true, true, 30 },
};
/** In order: past the inline tokens, at the token limit, one past it. */
constexpr int32 ManyNegationCounts[] = { 100, 255, 256 };
/** In order: a nesting of 32 scopes, of 33, and of more. */
constexpr int32 DeepNestingLengths[] = { 34, 35, 38 };
/** In order: at the scope limit, one past it. */
constexpr int32 ManyScopeCounts[] = { 64, 65 };

constexpr int32 NumBaseAssignmentsPerStep = 3;
/** The chance, in percent, that the set of types has a type no element names. */
constexpr int32 UnrelatedTypeShare = 30;
/** The instances of the batches, taken in turn: none, a few, and the sizes around one and two words of a bit mask. */
constexpr int32 BatchSizes[] = { 0, 1, 2, 7, 31, 32, 33, 63, 64, 65, 70 };
/** The most assignments an imported expression is matched under. */
constexpr int32 MaxImportedMatches = 8;

enum class EWhitespace : uint8
{
	None,
	Space,
	Tab,
	LineFeed,
	CarriageReturnLineFeed,
	Several,
	MAX
};
constexpr int32 NumWhitespaces = static_cast<int32>(EWhitespace::MAX);
constexpr const TCHAR* WhitespaceTexts[] = { TEXT(""), TEXT(" "), TEXT("\t"), TEXT("\n"), TEXT("\r\n"), TEXT(" \t  ") };
static_assert(UE_ARRAY_COUNT(WhitespaceTexts) == NumWhitespaces, "Every whitespace has a text, in the order of the enum.");
/** The chance, in percent, that a text has no whitespace but what keeps junk apart from its neighbours. */
constexpr int32 CompactTextShare = 15;
/** The chance, in percent, of each whitespace between two tokens of a text that has whitespace. */
constexpr int32 WhitespaceShares[] = { 30, 40, 8, 8, 4, 10 };
static_assert(UE_ARRAY_COUNT(WhitespaceShares) == NumWhitespaces, "Every whitespace has a share, in the order of the enum.");

/** Where a text handed to FromString comes from. */
enum class EImportSource : uint8
{
	/** What ToString gave for an expression the driver built. */
	Exported,
	/** The driver's own spelling of a formula. */
	Spelled,
	/** A spelling with tokens removed, repeated, swapped, inserted or replaced, or with junk in the place of an element. */
	Mutated,
	/** What ToString gave for an expression FromString built. */
	Reexported,
	MAX
};
constexpr int32 NumImportSources = static_cast<int32>(EImportSource::MAX);
constexpr const TCHAR* ImportSourceNames[] = { TEXT("exported"), TEXT("spelled"), TEXT("mutated"), TEXT("exported again") };
static_assert(UE_ARRAY_COUNT(ImportSourceNames) == NumImportSources, "Every source has a name, in the order of the enum.");

enum class ETokenEdit : uint8
{
	Remove,
	Repeat,
	SwapWithNext,
	Insert,
	Replace,
	MAX
};
constexpr int32 NumTokenEdits = static_cast<int32>(ETokenEdit::MAX);
constexpr int32 MaxTokenEdits = 3;
/** The chance, in percent, that an inserted token is junk. */
constexpr int32 JunkTokenShare = 35;

/**
 * What the generated sequence exercised.
 * NumFormulas and NumFormulasByCompileLimit count what the driver generated.
 * Every other count is of comparisons that agreed with the model.
 */
struct FCoverage
{
	/** Per variant, the comparisons of its observable in which a model of the variant expects something else than Reference. */
	int32 NumToldApart[NumVariants] = {};
	int32 NumFormulas[NumShapes] = {};
	/** Formulas by the limit of Compile they are past. Those within every limit are the ones that are compiled. */
	int32 NumFormulasByCompileLimit[NumCompileLimits] = {};
	/** Collectors of formulas past a limit of Compile, which are compared and not compiled. */
	int32 NumCollectorsPastCompileLimits = 0;
	int32 NumEmptyExpressions = 0;
	/** Expressions of one element and no token. */
	int32 NumBareElementExpressions = 0;
	/** Those of NumBareElementExpressions whose element is a per-instance one. */
	int32 NumBareInstanceElementExpressions = 0;
	int32 NumExpressionsPastInlineElements = 0;
	int32 NumExpressionsPastInlineTokens = 0;
	int32 NumExpressionsAtElementLimit = 0;
	int32 NumExpressionsAtTokenLimit = 0;
	int32 NumExpressionsAtScopeLimit = 0;
	int32 NumExpressionsWithEmptyOperands = 0;
	int32 NumMatchesPassed = 0;
	int32 NumMatchesFailed = 0;
	/** Sets of types that differ from another in one type an element names, by whether the match differs too. */
	int32 NumTypeFlipsChangingMatch = 0;
	int32 NumTypeFlipsKeepingMatch = 0;
	/** Instances that differ from another in one bit a per-instance element names, and in what the formula evaluates to. */
	int32 NumInstanceFlipsChangingAnswer = 0;
	/** Matches whose evaluation leaves out a right operand that is one element, a scope, a scope with a scope inside. */
	int32 NumMatchesSkippingElement = 0;
	int32 NumMatchesSkippingScope = 0;
	int32 NumMatchesSkippingNestingScope = 0;
	/** Assignments under which the expression matches and its Greedy mask is not the Inclusive one. */
	int32 NumGreedyMasksOtherThanInclusive = 0;
	int32 NumNarrowingRequired = 0;
	int32 NumNarrowingNotRequiredWithInstanceElements = 0;
	int32 NumInstanceMatchesPassed = 0;
	int32 NumInstanceMatchesFailed = 0;
	/** Instance matches that a model of InstanceMatchFailsSkippedPureScope answers otherwise. */
	int32 NumInstanceMatchesOnSkippedPureScope = 0;
	/** Instance matches with narrowing required of an expression that has a scope without per-instance elements. */
	int32 NumInstanceMatchesWithPureScope = 0;
	int32 NumEmptyBatches = 0;
	/** Batches with narrowing required of more than 32 instances. */
	int32 NumNarrowedBatchesPastOneWord = 0;
	/** Batches with narrowing required in which some instances pass and some fail. */
	int32 NumNarrowedBatchesMixed = 0;
	int32 NumBatchesWithoutNarrowing = 0;
	/** Batches with narrowing required of 32 or 64 instances. */
	int32 NumNarrowedBatchesOfWholeWords = 0;
	/** Batches with narrowing required and an instance that a model of InstanceMatchFailsSkippedPureScope answers otherwise for. */
	int32 NumNarrowedBatchesOnSkippedPureScope = 0;
	int32 NumImports[NumImportSources][NumImportOutcomes] = {};
	/** Elements of accepted texts, by their spelling. */
	int32 NumAcceptedSpellings[NumElementSpellings] = {};
	/** Texts rejected at the one junk token they have, by its kind. */
	int32 NumRejectedJunk[NumJunkKinds] = {};
	/** Accepted texts of 64 elements, of 255 tokens, and of a nesting of 32 scopes. */
	int32 NumAcceptedAtElementLimit = 0;
	int32 NumAcceptedAtTokenLimit = 0;
	int32 NumAcceptedAtDepthLimit = 0;
	int32 NumAcceptedWithRedundantScopes = 0;
	/** Accepted texts of several tokens without any whitespace. */
	int32 NumAcceptedWithoutWhitespace = 0;
	int32 NumAcceptedWithLineBreaks = 0;
	/** Accepted texts without a token. */
	int32 NumAcceptedEmptyTexts = 0;
	/** Exports of built expressions that import, by whether the imported expression exports the same text. */
	int32 NumExportsKeptByImport = 0;
	int32 NumExportsRewrittenByImport = 0;
	/** Exports of built expressions that C++ reads as another expression, && binding tighter than ||. */
	int32 NumExportsCppReadsOtherwise = 0;
	/** Failed imports into a target that held an expression. */
	int32 NumFailedImportsOverExpression = 0;
};

struct FElementExpressionRunResult
{
	/** Empty when the engine agreed with the model throughout. */
	FString Mismatch;
	FCoverage Coverage;
};

/** Something the formula sequence of every seed has to reach, so that the tests cannot pass without exercising what they are there for. */
struct FPerSeedCoverageCheck
{
	/** Completes "Seed <N> ...". */
	const TCHAR* Description;
	bool (*IsReached)(const FElementExpressionRunResult&);
};
constexpr FPerSeedCoverageCheck PerSeedCoverageChecks[] = {
	{ TEXT("has every known-bad variant expect something else than the model does")
		, [](const FElementExpressionRunResult& Result)
		{
			for (const FKnownBadVariant& KnownBadVariant : KnownBadVariants)
			{
				if (Result.Coverage.NumToldApart[static_cast<int32>(KnownBadVariant.Variant)] == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("generates a formula of every shape")
		, [](const FElementExpressionRunResult& Result)
		{
			for (const int32 NumFormulas : Result.Coverage.NumFormulas)
			{
				if (NumFormulas == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("generates formulas past each limit of Compile, and 300 within them")
		, [](const FElementExpressionRunResult& Result)
		{
			const int32* NumFormulas = Result.Coverage.NumFormulasByCompileLimit;
			return NumFormulas[static_cast<int32>(ECompileLimit::Within)] >= 300 && NumFormulas[static_cast<int32>(ECompileLimit::Elements)] > 0
				&& NumFormulas[static_cast<int32>(ECompileLimit::Tokens)] > 0 && NumFormulas[static_cast<int32>(ECompileLimit::Scopes)] > 0;
		} },
	{ TEXT("builds collectors past the limits of Compile")
		, [](const FElementExpressionRunResult& Result) { return Result.Coverage.NumCollectorsPastCompileLimits > 0; } },
	{ TEXT("compiles an empty expression, and expressions of one element and no token, the element per-instance and not")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumEmptyExpressions > 0 && Result.Coverage.NumBareInstanceElementExpressions > 0
				&& Result.Coverage.NumBareElementExpressions > Result.Coverage.NumBareInstanceElementExpressions;
		} },
	{ TEXT("compiles an expression with empty collectors among its operands")
		, [](const FElementExpressionRunResult& Result) { return Result.Coverage.NumExpressionsWithEmptyOperands > 0; } },
	{ TEXT("compiles expressions past the inline elements and past the inline tokens of a collector")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumExpressionsPastInlineElements > 0 && Result.Coverage.NumExpressionsPastInlineTokens > 0;
		} },
	{ TEXT("compiles expressions of 64 elements, of 255 tokens and of 64 scopes")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumExpressionsAtElementLimit > 0 && Result.Coverage.NumExpressionsAtTokenLimit > 0
				&& Result.Coverage.NumExpressionsAtScopeLimit > 0;
		} },
	{ TEXT("has 1000 matches pass and 1000 fail")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumMatchesPassed >= 1000 && Result.Coverage.NumMatchesFailed >= 1000;
		} },
	{ TEXT("has one type more or less in the set change 500 matches and keep 500")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumTypeFlipsChangingMatch >= 500 && Result.Coverage.NumTypeFlipsKeepingMatch >= 500;
		} },
	{ TEXT("has one bit of an instance change what a formula evaluates to 200 times")
		, [](const FElementExpressionRunResult& Result) { return Result.Coverage.NumInstanceFlipsChangingAnswer >= 200; } },
	{ TEXT("has matches leave out an element, a scope and a scope with a scope inside")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumMatchesSkippingElement > 0 && Result.Coverage.NumMatchesSkippingScope > 0
				&& Result.Coverage.NumMatchesSkippingNestingScope > 0;
		} },
	{ TEXT("has the Greedy mask of an expression that matches differ from the Inclusive one")
		, [](const FElementExpressionRunResult& Result) { return Result.Coverage.NumGreedyMasksOtherThanInclusive > 0; } },
	{ TEXT("binds instance matchers that require narrowing, and ones that do not although the expression has per-instance elements")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumNarrowingRequired > 0 && Result.Coverage.NumNarrowingNotRequiredWithInstanceElements > 0;
		} },
	{ TEXT("has instance matches pass and fail")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumInstanceMatchesPassed > 0 && Result.Coverage.NumInstanceMatchesFailed > 0;
		} },
	{ TEXT("matches instances with narrowing required against an expression that has a scope without per-instance elements")
		, [](const FElementExpressionRunResult& Result) { return Result.Coverage.NumInstanceMatchesWithPureScope > 0; } },
	{ TEXT("matches instances whose answer hangs on a scope without per-instance elements that a deciding per-instance element hides")
		, [](const FElementExpressionRunResult& Result) { return Result.Coverage.NumInstanceMatchesOnSkippedPureScope > 0; } },
	{ TEXT("matches batches of no instance, batches without narrowing, and narrowed batches past one word, of whole words and of mixed answers")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumEmptyBatches > 0 && Result.Coverage.NumBatchesWithoutNarrowing > 0
				&& Result.Coverage.NumNarrowedBatchesPastOneWord > 0 && Result.Coverage.NumNarrowedBatchesOfWholeWords > 0
				&& Result.Coverage.NumNarrowedBatchesMixed > 0;
		} },
	{ TEXT("has a narrowed batch hold an instance whose answer hangs on such a scope")
		, [](const FElementExpressionRunResult& Result) { return Result.Coverage.NumNarrowedBatchesOnSkippedPureScope > 0; } },
	{ TEXT("has texts of every source accepted and rejected")
		, [](const FElementExpressionRunResult& Result)
		{
			for (const int32* NumImports : Result.Coverage.NumImports)
			{
				int32 NumRejected = 0;
				for (int32 OutcomeIndex = 1; OutcomeIndex < NumImportOutcomes; ++OutcomeIndex)
				{
					NumRejected += NumImports[OutcomeIndex];
				}
				if (NumImports[static_cast<int32>(EImportOutcome::Accepted)] == 0 || NumRejected == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("has texts rejected for every reason the model names")
		, [](const FElementExpressionRunResult& Result)
		{
			for (int32 OutcomeIndex = 1; OutcomeIndex < NumImportOutcomes; ++OutcomeIndex)
			{
				int32 NumRejected = 0;
				for (const int32* NumImports : Result.Coverage.NumImports)
				{
					NumRejected += NumImports[OutcomeIndex];
				}
				if (NumRejected == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("has exports of built expressions rejected for their nesting and for the tokens they import as")
		, [](const FElementExpressionRunResult& Result)
		{
			const int32* NumImports = Result.Coverage.NumImports[static_cast<int32>(EImportSource::Exported)];
			return NumImports[static_cast<int32>(EImportOutcome::TooDeep)] > 0 && NumImports[static_cast<int32>(EImportOutcome::TooManyTokens)] > 0;
		} },
	{ TEXT("has the export of an imported expression rejected for its nesting")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumImports[static_cast<int32>(EImportSource::Reexported)][static_cast<int32>(EImportOutcome::TooDeep)] > 0;
		} },
	{ TEXT("has an element of every spelling accepted")
		, [](const FElementExpressionRunResult& Result)
		{
			for (const int32 NumAccepted : Result.Coverage.NumAcceptedSpellings)
			{
				if (NumAccepted == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("has texts accepted at 64 elements, at 255 tokens and at a nesting of 32 scopes")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumAcceptedAtElementLimit > 0 && Result.Coverage.NumAcceptedAtTokenLimit > 0
				&& Result.Coverage.NumAcceptedAtDepthLimit > 0;
		} },
	{ TEXT("has a text rejected at every kind of junk, the only junk it has")
		, [](const FElementExpressionRunResult& Result)
		{
			for (const int32 NumRejected : Result.Coverage.NumRejectedJunk)
			{
				if (NumRejected == 0)
				{
					return false;
				}
			}
			return true;
		} },
	{ TEXT("has texts accepted with redundant scopes, without any whitespace, with line breaks and without a token")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumAcceptedWithRedundantScopes > 0 && Result.Coverage.NumAcceptedWithoutWhitespace > 0
				&& Result.Coverage.NumAcceptedWithLineBreaks > 0 && Result.Coverage.NumAcceptedEmptyTexts > 0;
		} },
	{ TEXT("has imports keep the exported text of a built expression, and imports give it more scopes")
		, [](const FElementExpressionRunResult& Result)
		{
			return Result.Coverage.NumExportsKeptByImport > 0 && Result.Coverage.NumExportsRewrittenByImport > 0;
		} },
	{ TEXT("exports a built expression as a text C++ reads as another expression")
		, [](const FElementExpressionRunResult& Result) { return Result.Coverage.NumExportsCppReadsOtherwise > 0; } },
	{ TEXT("has an import fail into a target that holds an expression")
		, [](const FElementExpressionRunResult& Result) { return Result.Coverage.NumFailedImportsOverExpression > 0; } },
};

/**
 * The per-instance element of this test.
 * It matches every set of types, and an instance when bit Bit of the index of its handle is set.
 */
struct FInstanceBitElement final : public TMassDefaultExpressionDomain::FElementBase
{
	explicit FInstanceBitElement(const int32 InBit)
		: Bit(InBit)
	{
	}

	virtual bool Match(FMassMatchContext& /*Context*/) const override
	{
		return true;
	}

	virtual bool MatchInstance(FMassMatchContext& /*Context*/, const FMassEntityHandle& Handle) const override
	{
		return ((Handle.Index >> Bit) & 1) != 0;
	}

	virtual void Export(FMassExpressionStream& Stream) const override
	{
		Stream.Append(FString::Printf(TEXT("%s<%d>()"), InstanceElementKeyword, Bit));
	}

	static inline const FStringView ExportKeyword = InstanceElementKeyword;

	static EImportResult Import(FMassExpressionBuilder& Builder, FTokenIterator& Iterator, const FMassNoCompileArguments& Arguments);

	int32 Bit = 0;
};

struct FInstanceBitElementBuilder final : public TMassDefaultExpressionDomain::FElement
{
	explicit FInstanceBitElementBuilder(const int32 Bit)
		: TMassDefaultExpressionDomain::FElement(sizeof(FInstanceBitElement), alignof(FInstanceBitElement), EPerInstanceNarrowing::Enabled
			, [Bit](void* Address, const FMassNoCompileArguments&)
			{
				new(Address) FInstanceBitElement(Bit);
			})
	{
	}
};

inline EImportResult FInstanceBitElement::Import(FMassExpressionBuilder& Builder, FTokenIterator& Iterator
	, const FMassNoCompileArguments& /*Arguments*/)
{
	if (Iterator.Next() != EToken::AngleOpen)
	{
		return EImportResult::MatchFailure;
	}
	if (Iterator.Next() != EToken::Word)
	{
		return EImportResult::ImportFailure;
	}
	const FString BitText(Iterator.TokenValue);
	const int32 Bit = BitText.IsNumeric() ? FCString::Atoi(*BitText) : INDEX_NONE;
	if (Bit < 0 || Bit >= NumInstanceBits)
	{
		return EImportResult::ImportFailure;
	}
	if (Iterator.Next() != EToken::AngleClose)
	{
		return EImportResult::ImportFailure;
	}
	if (Iterator.Next() != EToken::ParenOpen)
	{
		return EImportResult::ImportFailure;
	}
	if (Iterator.Next() != EToken::ParenClose)
	{
		return EImportResult::ImportFailure;
	}
	Builder = FMassExpressionBuilder(FInstanceBitElementBuilder(Bit));
	Iterator.Next();
	return EImportResult::Success;
}

/** What a mismatch names when the driver finds its own preconditions or the model's grammar wrong. */
constexpr const TCHAR* DriverLabel = TEXT("driver:");
constexpr const TCHAR* ModelSelfCheckLabel = TEXT("model self-check:");
/** What the model says a rejected text exports as, which no expression does. */
constexpr const TCHAR* RejectedText = TEXT("(rejected)");

/** The default serializer with the per-instance element of this test added to what it imports. */
using FInstanceElementSerializer = TMassElementExpressionSerializer<
	TMassDefaultExpressionDomain, FMassTypedElement, FMassRuntimeElement, FInstanceBitElement>;

static FString DescribeValue(const bool bValue)
{
	return bValue ? TEXT("true") : TEXT("false");
}

static FString DescribeValue(const int32 Value)
{
	return FString::FromInt(Value);
}

static FString DescribeValue(const FString& Value)
{
	constexpr int32 MaxDescribedLength = 400;
	return FString::Printf(TEXT("\"%s\"%s"), *Value.Left(MaxDescribedLength), Value.Len() > MaxDescribedLength ? TEXT("...") : TEXT(""));
}

static FString DescribeValue(const FMaskAnswer& Value)
{
	return FString::Printf(TEXT("{mask 0x%llx, matched %d}"), Value.Mask, Value.bMatched ? 1 : 0);
}

static FString DescribeValue(const TArray<int32>& Value)
{
	return FString::Printf(TEXT("[%s]"), *FString::JoinBy(Value, TEXT(","), [](const int32 Item) { return FString::FromInt(Item); }));
}

static FString DescribeValue(const TArray<bool>& Value)
{
	FString Description;
	for (const bool bItem : Value)
	{
		Description += bItem ? TEXT("1") : TEXT("0");
	}
	return FString::Printf(TEXT("[%s]"), *Description);
}

static FString DescribeValue(const FBuilderFacts& Value)
{
	return FString::Printf(TEXT("{%d elements, %d tokens}"), Value.NumElements, Value.NumTokens);
}

static FString DescribeValue(const FStructure& Value)
{
	return FString::Printf(TEXT("{%d elements, %d tokens, %d scopes, narrowing 0x%llx, pure scopes 0x%llx, empty %d, has narrowing %d}")
		, Value.NumElements, Value.NumTokens, Value.NumScopes, Value.NarrowingMask, Value.PureScopeMask, Value.bEmpty ? 1 : 0
		, Value.bHasNarrowing ? 1 : 0);
}

static FString DescribeValue(const FCopyFacts& Value)
{
	return FString::Printf(TEXT("{ref count %d while copied, %d after, same copies %d}"), Value.RefCountWhileCopied, Value.RefCountAfterCopy
		, Value.bCopiesAreTheSame ? 1 : 0);
}

/** @return whether two values of an observable are the same. */
template<typename ValueType>
static bool ValuesAgree(const ValueType& A, const ValueType& B)
{
	return A == B;
}

/** Texts are the same when their case is too, which operator== of FString does not ask for. */
static bool ValuesAgree(const FString& A, const FString& B)
{
	return A.Equals(B, ESearchCase::CaseSensitive);
}

/** Builds one seeded sequence of formulas as expressions, and compares what the engine and the model say of each. */
struct FElementExpressionDriver
{
	FElementExpressionDriver(const int32 InSeed, const EModelVariant InVariant)
		: RandomStream(InSeed)
		, Seed(InSeed)
		, Variant(InVariant)
	{
		const UScriptStruct* Structs[] = {
			FTestFragment_Float::StaticStruct(),
			FTestFragment_Int::StaticStruct(),
			FTestFragment_Bool::StaticStruct(),
			FTestFragment_Large::StaticStruct(),
			FTestTag_A::StaticStruct(),
			FTestTag_B::StaticStruct(),
		};
		static_assert(UE_ARRAY_COUNT(Structs) == NumTypeVariables, "Every type variable has a struct, in the order of the enum.");
		for (int32 VariableIndex = 0; VariableIndex < NumTypeVariables; ++VariableIndex)
		{
			TypeStructs[VariableIndex] = Structs[VariableIndex];
			TextFacts.Paths[VariableIndex] = FString::Printf(TEXT("%s.%s"), *Structs[VariableIndex]->GetPackage()->GetName()
				, TypeCppNames[VariableIndex] + 1);
		}
		UnrelatedStruct = FTestFragment_EntityHandle::StaticStruct();
	}

	// the match context points at AvailableTypes
	UE_NONCOPYABLE(FElementExpressionDriver);

	FElementExpressionRunResult Run()
	{
		StepIndex = INDEX_NONE;
		CheckNames();
		ImportTarget = FMassExpressionBuilder(TMassElement<FTestFragment_Float>()).Compile(FMassNoCompileArguments{});
		OtherExpression = FMassExpressionBuilder(TMassElement<FTestFragment_Int>()).Compile(FMassNoCompileArguments{});
		ExpectedTargetText = RenderExported({ MakeElementToken(ELeafKind::Typed, static_cast<int32>(ETypeVariable::Float)
			, EElementSpelling::Canonical) }, TextFacts);

		for (StepIndex = 0; StepIndex < NumStepsPerSeed && !HasFailed(); ++StepIndex)
		{
			Step();
		}
		Result.Coverage = Coverage;
		return Result;
	}

private:
	using FInstanceMatcher = TMassInstanceExpressionMatcher<FMassNoCompileArguments, FMassMatchContext>;
	using FElementBase = TMassDefaultExpressionDomain::FElementBase;

	/** One set of types and one instance a formula is evaluated under. */
	struct FStepAssignment
	{
		FAssignment Bits = 0;
		/** The elements the mask callback reports a bit for although they fail. */
		FLeafValues ReportedWhenFailing = 0;
		bool bUnrelatedType = false;
		/** The assignment this one differs from in FlippedVariable, or INDEX_NONE for one drawn at random. */
		int32 BaseIndex = INDEX_NONE;
		int32 FlippedVariable = INDEX_NONE;
		/** For an assignment drawn at random, the low bits of the handle index of each instance of its batch. */
		TArray<int32> BatchInstanceBits;
	};

	/** What Spell and Render did, for the coverage of the texts that are accepted. */
	struct FSpellingFacts
	{
		int32 NumRedundantScopes = 0;
		int32 NumWhitespaceCharacters = 0;
		int32 NumLineBreaks = 0;
	};

	bool HasFailed() const
	{
		return !Result.Mismatch.IsEmpty();
	}

	void Fail(const TCHAR* Label, const FString& Description)
	{
		if (HasFailed())
		{
			return;
		}
		if (StepIndex == INDEX_NONE)
		{
			Result.Mismatch = FString::Printf(TEXT("seed %d, before the first step, %s %s"), Seed, Label, *Description);
		}
		else
		{
			constexpr int32 MaxDescribedLength = 600;
			Result.Mismatch = FString::Printf(TEXT("seed %d, step %d, %s %s; shape %s, formula %s"), Seed, StepIndex, Label, *Description
				, ShapeNames[static_cast<int32>(StepShape)], *StepFormulaText.Left(MaxDescribedLength));
		}
	}

	/**
	 * Compares one observable, and in a run of Reference counts the known-bad variants that expect something else for it.
	 * @param Expect Gives what the model of a variant expects.
	 * @return whether the engine agreed with the model.
	 */
	template<typename ValueType, typename ExpectType>
	bool Compare(const EObservable Observable, const ValueType& EngineValue, ExpectType&& Expect, const FString& Context = FString())
	{
		if (HasFailed())
		{
			return false;
		}
		const ValueType Reference = Expect(EModelVariant::Reference);
		const bool bVariantApplies = Variant != EModelVariant::Reference && GetObservable(Variant) == Observable;
		const ValueType Expected = bVariantApplies ? Expect(Variant) : Reference;
		if (!ValuesAgree(EngineValue, Expected))
		{
			Fail(ObservableLabels[static_cast<int32>(Observable)], FString::Printf(TEXT("expected %s, got %s%s%s"), *DescribeValue(Expected)
				, *DescribeValue(EngineValue), Context.IsEmpty() ? TEXT("") : TEXT(", "), *Context));
			return false;
		}
		if (Variant == EModelVariant::Reference)
		{
			for (const FKnownBadVariant& KnownBadVariant : KnownBadVariants)
			{
				if (KnownBadVariant.Observable == Observable && !ValuesAgree(Expect(KnownBadVariant.Variant), Reference))
				{
					++Coverage.NumToldApart[static_cast<int32>(KnownBadVariant.Variant)];
				}
			}
		}
		return true;
	}

	bool Roll(const int32 Percent)
	{
		return RandomStream.RandRange(0, 99) < Percent;
	}

	int32 Pick(const int32 Num)
	{
		return RandomStream.RandRange(0, Num - 1);
	}

	/** @return an index into Shares, each with the chance its share is of the sum of 100. */
	int32 PickByShare(const TConstArrayView<int32> Shares)
	{
		int32 Remaining = RandomStream.RandRange(0, 99);
		for (int32 Index = 0; Index < Shares.Num(); ++Index)
		{
			if (Remaining < Shares[Index])
			{
				return Index;
			}
			Remaining -= Shares[Index];
		}
		return Shares.Num() - 1;
	}

	/**
	 * The texts the driver writes resolve to its structs by name, and its junk does not resolve.
	 * Another struct of the same name in the process would make an import mean something else than the model takes it for.
	 */
	void CheckNames()
	{
		for (int32 VariableIndex = 0; VariableIndex < NumTypeVariables; ++VariableIndex)
		{
			const UScriptStruct* Struct = TypeStructs[VariableIndex];
			const TCHAR* ObjectName = TypeCppNames[VariableIndex] + 1;
			if (Struct->GetName() != ObjectName || Struct->GetStructCPPName() != TypeCppNames[VariableIndex])
			{
				Fail(DriverLabel, FString::Printf(TEXT("the struct of type variable %d is %s, the model was given %s"), VariableIndex
					, *Struct->GetStructCPPName(), TypeCppNames[VariableIndex]));
			}
			if (FindFirstObject<UScriptStruct>(ObjectName, EFindFirstObjectOptions::NativeFirst) != Struct
				|| FindFirstObject<UScriptStruct>(*TextFacts.Paths[VariableIndex], EFindFirstObjectOptions::NativeFirst) != Struct)
			{
				Fail(DriverLabel, FString::Printf(TEXT("%s does not resolve to the struct of type variable %d"), ObjectName, VariableIndex));
			}
		}
		for (const TCHAR* Name : UnresolvableNames)
		{
			if (FindFirstObject<UScriptStruct>(Name, EFindFirstObjectOptions::NativeFirst) != nullptr)
			{
				Fail(DriverLabel, FString::Printf(TEXT("%s resolves to a struct, the junk texts rely on it not doing so"), Name));
			}
		}
	}

	int32 MakeRandomLeaf(FFormula& Formula)
	{
		const int32 KindRoll = Pick(100);
		if (KindRoll < InstanceLeafShare)
		{
			const int32 Bit = Pick(NumInstanceBits);
			return Formula.AddLeaf(ELeafKind::Instance, Bit);
		}
		const int32 TypeVariable = Pick(NumTypeVariables);
		return Formula.AddLeaf(KindRoll < InstanceLeafShare + RuntimeLeafShare ? ELeafKind::Runtime : ELeafKind::Typed, TypeVariable);
	}

	/** @return a typed or a runtime element. */
	int32 MakeRandomTypeLeaf(FFormula& Formula)
	{
		const bool bRuntime = Roll(RuntimeLeafShare);
		const int32 TypeVariable = Pick(NumTypeVariables);
		return Formula.AddLeaf(bRuntime ? ELeafKind::Runtime : ELeafKind::Typed, TypeVariable);
	}

	/** @return the form to hand the operand to an operator in: the element form is for an operand that is one element. */
	EOperandForm PickForm(const FFormula& Formula, const int32 Operand)
	{
		const bool bElement = Roll(ElementFormShare);
		return bElement && Formula.IsLeaf(Operand) ? EOperandForm::Element : EOperandForm::Collector;
	}

	ENodeKind PickOperator()
	{
		return Roll(50) ? ENodeKind::And : ENodeKind::Or;
	}

	int32 AddRandomOperation(FFormula& Formula, const int32 Left, const int32 Right)
	{
		const ENodeKind Kind = PickOperator();
		const EOperandForm LeftForm = PickForm(Formula, Left);
		const EOperandForm RightForm = PickForm(Formula, Right);
		return Formula.AddBinary(Kind, Left, Right, LeftForm, RightForm);
	}

	/**
	 * @param InOutLeafBudget The elements the tree aims for, which it can exceed by its depth.
	 * @param EmptyShare The chance, in percent, that an operand is an empty collector.
	 */
	int32 MakeRandomTree(FFormula& Formula, const int32 Depth, int32& InOutLeafBudget, const int32 EmptyShare)
	{
		const int32 KindRoll = Pick(100);
		const bool bEmpty = Roll(EmptyShare);
		if (bEmpty)
		{
			return Formula.AddEmpty();
		}
		if (Depth == 0 || InOutLeafBudget < 2 || KindRoll < RandomLeafShare)
		{
			--InOutLeafBudget;
			return MakeRandomLeaf(Formula);
		}
		if (KindRoll < RandomLeafShare + RandomNotShare)
		{
			const int32 Operand = MakeRandomTree(Formula, Depth - 1, InOutLeafBudget, EmptyShare);
			const EOperandForm Form = PickForm(Formula, Operand);
			return Formula.AddNot(Operand, Form);
		}
		const int32 Left = MakeRandomTree(Formula, Depth - 1, InOutLeafBudget, EmptyShare);
		const int32 Right = MakeRandomTree(Formula, Depth - 1, InOutLeafBudget, EmptyShare);
		return AddRandomOperation(Formula, Left, Right);
	}

	int32 MakeSmallTree(FFormula& Formula)
	{
		int32 LeafBudget = 4;
		return MakeRandomTree(Formula, 2, LeafBudget, 0);
	}

	int32 MakeLeftChain(FFormula& Formula, const int32 NumElements)
	{
		int32 Chain = MakeRandomLeaf(Formula);
		for (int32 ElementIndex = 1; ElementIndex < NumElements; ++ElementIndex)
		{
			const int32 Next = MakeRandomLeaf(Formula);
			Chain = AddRandomOperation(Formula, Chain, Next);
		}
		return Chain;
	}

	/** @param bRandomForms Whether an element is handed to its operator in either form. Otherwise every operand is a collector. */
	int32 MakeRightChain(FFormula& Formula, const int32 NumElements, const bool bRandomForms)
	{
		TArray<int32> Leaves;
		for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
		{
			Leaves.Add(MakeRandomLeaf(Formula));
		}
		int32 Chain = Leaves.Last();
		for (int32 ElementIndex = NumElements - 2; ElementIndex >= 0; --ElementIndex)
		{
			if (bRandomForms)
			{
				Chain = AddRandomOperation(Formula, Leaves[ElementIndex], Chain);
			}
			else
			{
				const ENodeKind Kind = PickOperator();
				Chain = Formula.AddBinary(Kind, Leaves[ElementIndex], Chain, EOperandForm::Collector, EOperandForm::Collector);
			}
		}
		return Chain;
	}

	int32 AddNegations(FFormula& Formula, int32 Operand, const int32 NumNegations)
	{
		for (int32 NegationIndex = 0; NegationIndex < NumNegations; ++NegationIndex)
		{
			Operand = Formula.AddNot(Operand, EOperandForm::Collector);
		}
		return Operand;
	}

	int32 MakeWide(FFormula& Formula, const FWidePreset& Preset)
	{
		int32 Chain = INDEX_NONE;
		for (int32 ElementIndex = 0; ElementIndex < Preset.NumElements; ++ElementIndex)
		{
			const int32 Leaf = MakeRandomLeaf(Formula);
			const ENodeKind Kind = Preset.bConjunctionsOnly ? ENodeKind::And : PickOperator();
			Chain = Chain == INDEX_NONE ? Leaf : Formula.AddBinary(Kind, Chain, Leaf, EOperandForm::Collector
				, Preset.bElementLinks ? EOperandForm::Element : EOperandForm::Collector);
		}
		return AddNegations(Formula, Chain, Preset.NumNegations);
	}

	int32 MakeInstanceBesideScope(FFormula& Formula)
	{
		const int32 Bit = Pick(NumInstanceBits);
		int32 InstanceSide = Formula.AddLeaf(ELeafKind::Instance, Bit);
		const bool bNegated = Roll(40);
		if (bNegated)
		{
			InstanceSide = Formula.AddNot(InstanceSide, EOperandForm::Collector);
		}

		const int32 FirstType = MakeRandomTypeLeaf(Formula);
		const int32 SecondType = MakeRandomTypeLeaf(Formula);
		const ENodeKind ScopeKind = PickOperator();
		const int32 Scope = Formula.AddBinary(ScopeKind, FirstType, SecondType, EOperandForm::Collector, EOperandForm::Collector);

		const ENodeKind Kind = PickOperator();
		const bool bInstanceFirst = Roll(70);
		int32 Root = Formula.AddBinary(Kind, bInstanceFirst ? InstanceSide : Scope, bInstanceFirst ? Scope : InstanceSide
			, EOperandForm::Collector, EOperandForm::Collector);
		const bool bHasMore = Roll(30);
		if (bHasMore)
		{
			const int32 More = MakeRandomLeaf(Formula);
			Root = AddRandomOperation(Formula, Root, More);
		}
		return Root;
	}

	FFormula MakeFormula(const EShape Shape)
	{
		FFormula Formula;
		switch (Shape)
		{
		case EShape::Random:
		{
			int32 LeafBudget = RandomStream.RandRange(2, MaxRandomLeaves);
			Formula.Root = MakeRandomTree(Formula, MaxRandomDepth, LeafBudget, 0);
			break;
		}
		case EShape::SingleElement:
			Formula.Root = MakeRandomLeaf(Formula);
			break;
		case EShape::LeftChain:
		{
			const int32 NumElements = RandomStream.RandRange(3, MaxChainLength);
			Formula.Root = MakeLeftChain(Formula, NumElements);
			break;
		}
		case EShape::RightChain:
		{
			const int32 NumElements = RandomStream.RandRange(3, MaxChainLength);
			Formula.Root = MakeRightChain(Formula, NumElements, /*bRandomForms=*/true);
			break;
		}
		case EShape::NegationRun:
		{
			const bool bOnElement = Roll(50);
			const int32 Operand = bOnElement ? MakeRandomLeaf(Formula) : MakeSmallTree(Formula);
			const int32 NumNegations = RandomStream.RandRange(2, 6);
			const EOperandForm Form = PickForm(Formula, Operand);
			Formula.Root = AddNegations(Formula, Formula.AddNot(Operand, Form), NumNegations - 1);
			break;
		}
		case EShape::RepeatedElement:
		{
			int32 LeafBudget = RandomStream.RandRange(2, MaxRandomLeaves);
			Formula.Root = MakeRandomTree(Formula, MaxRandomDepth, LeafBudget, 0);
			FFormula OneElement;
			const FNode Element = OneElement.Nodes[MakeRandomLeaf(OneElement)];
			for (FNode& Node : Formula.Nodes)
			{
				if (Node.Kind == ENodeKind::Leaf)
				{
					Node.LeafKind = Element.LeafKind;
					Node.Variable = Element.Variable;
				}
			}
			break;
		}
		case EShape::Tautology:
		case EShape::Contradiction:
		{
			const int32 Operand = MakeSmallTree(Formula);
			const int32 Negated = Formula.AddNot(Formula.AddCopy(Operand), EOperandForm::Collector);
			Formula.Root = Formula.AddBinary(Shape == EShape::Tautology ? ENodeKind::Or : ENodeKind::And, Operand, Negated
				, EOperandForm::Collector, EOperandForm::Collector);
			break;
		}
		case EShape::Empty:
		{
			const int32 NumNegations = RandomStream.RandRange(0, 2);
			Formula.Root = AddNegations(Formula, Formula.AddEmpty(), NumNegations);
			break;
		}
		case EShape::EmptyOperands:
		{
			int32 LeafBudget = RandomStream.RandRange(2, MaxRandomLeaves);
			Formula.Root = MakeRandomTree(Formula, MaxRandomDepth, LeafBudget, EmptyOperandShare);
			break;
		}
		case EShape::Wide:
		{
			const int32 PresetIndex = Pick(UE_ARRAY_COUNT(WidePresets));
			Formula.Root = MakeWide(Formula, WidePresets[PresetIndex]);
			break;
		}
		case EShape::ManyNegations:
		{
			const int32 CountIndex = Pick(UE_ARRAY_COUNT(ManyNegationCounts));
			Formula.Root = AddNegations(Formula, MakeRandomLeaf(Formula), ManyNegationCounts[CountIndex]);
			break;
		}
		case EShape::DeepNesting:
		{
			const int32 LengthIndex = Pick(UE_ARRAY_COUNT(DeepNestingLengths));
			Formula.Root = MakeRightChain(Formula, DeepNestingLengths[LengthIndex], /*bRandomForms=*/false);
			break;
		}
		case EShape::ManyScopes:
		{
			const int32 CountIndex = Pick(UE_ARRAY_COUNT(ManyScopeCounts));
			const int32 First = MakeRandomLeaf(Formula);
			const int32 Second = MakeRandomLeaf(Formula);
			const ENodeKind Kind = PickOperator();
			const int32 Pair = Formula.AddBinary(Kind, First, Second, EOperandForm::Collector, EOperandForm::Collector);
			Formula.Root = AddNegations(Formula, Pair, ManyScopeCounts[CountIndex]);
			break;
		}
		default:
			Formula.Root = MakeInstanceBesideScope(Formula);
			break;
		}
		return Formula;
	}

	/** @return whether a formula of the shape is spelled without redundant scopes, which would take it past the limit it is made for. */
	static bool IsSpelledPlainly(const EShape Shape)
	{
		return Shape == EShape::Wide || Shape == EShape::ManyNegations || Shape == EShape::DeepNesting || Shape == EShape::ManyScopes;
	}

	template<typename VisitorType>
	FMassExpressionBuilder VisitElement(const FNode& Leaf, VisitorType&& Visitor) const
	{
		if (Leaf.LeafKind == ELeafKind::Instance)
		{
			return Visitor(FInstanceBitElementBuilder(Leaf.Variable));
		}
		if (Leaf.LeafKind == ELeafKind::Runtime)
		{
			return Visitor(TMassElement<void>(TypeStructs[Leaf.Variable]));
		}
		static_assert(NumTypeVariables == 6, "VisitElement names every type variable.");
		switch (static_cast<ETypeVariable>(Leaf.Variable))
		{
		case ETypeVariable::Float:
			return Visitor(TMassElement<FTestFragment_Float>());
		case ETypeVariable::Int:
			return Visitor(TMassElement<FTestFragment_Int>());
		case ETypeVariable::Bool:
			return Visitor(TMassElement<FTestFragment_Bool>());
		case ETypeVariable::Large:
			return Visitor(TMassElement<FTestFragment_Large>());
		case ETypeVariable::TagA:
			return Visitor(TMassElement<FTestTag_A>());
		default:
			return Visitor(TMassElement<FTestTag_B>());
		}
	}

	/**
	 * Builds one node with the C++ operator it names.
	 * An operand in the collector form is taken off the stack, the right one first.
	 * @param InOutBuilt The collectors built so far, the most recently built last. The collector of the node replaces its collector operands.
	 */
	void BuildNode(const FFormula& Formula, const FNode& Node, TArray<FMassExpressionBuilder>& InOutBuilt) const
	{
		if (Node.Kind == ENodeKind::Empty)
		{
			InOutBuilt.Add(FMassExpressionBuilder());
			return;
		}
		if (Node.Kind == ENodeKind::Leaf)
		{
			InOutBuilt.Add(VisitElement(Node, [](auto Element) { return FMassExpressionBuilder(MoveTemp(Element)); }));
			return;
		}
		if (Node.Kind == ENodeKind::Not)
		{
			if (Node.LeftForm == EOperandForm::Element)
			{
				InOutBuilt.Add(VisitElement(Formula.Nodes[Node.Left], [](auto Element) { return !MoveTemp(Element); }));
				return;
			}
			FMassExpressionBuilder Operand = InOutBuilt.Pop(EAllowShrinking::No);
			InOutBuilt.Add(!MoveTemp(Operand));
			return;
		}

		const bool bConjunction = Node.Kind == ENodeKind::And;
		const FNode& LeftNode = Formula.Nodes[Node.Left];
		const FNode& RightNode = Formula.Nodes[Node.Right];
		if (Node.LeftForm == EOperandForm::Element && Node.RightForm == EOperandForm::Element)
		{
			InOutBuilt.Add(VisitElement(LeftNode, [this, bConjunction, &RightNode](auto Left)
				{
					return VisitElement(RightNode, [bConjunction, &Left](auto Right)
						{
							return bConjunction ? MoveTemp(Left) && MoveTemp(Right) : MoveTemp(Left) || MoveTemp(Right);
						});
				}));
			return;
		}
		if (Node.RightForm == EOperandForm::Element)
		{
			FMassExpressionBuilder Left = InOutBuilt.Pop(EAllowShrinking::No);
			InOutBuilt.Add(VisitElement(RightNode, [bConjunction, &Left](auto Right)
				{
					return bConjunction ? MoveTemp(Left) && MoveTemp(Right) : MoveTemp(Left) || MoveTemp(Right);
				}));
			return;
		}
		if (Node.LeftForm == EOperandForm::Element)
		{
			FMassExpressionBuilder Right = InOutBuilt.Pop(EAllowShrinking::No);
			InOutBuilt.Add(VisitElement(LeftNode, [bConjunction, &Right](auto Left)
				{
					return bConjunction ? MoveTemp(Left) && MoveTemp(Right) : MoveTemp(Left) || MoveTemp(Right);
				}));
			return;
		}
		FMassExpressionBuilder Right = InOutBuilt.Pop(EAllowShrinking::No);
		FMassExpressionBuilder Left = InOutBuilt.Pop(EAllowShrinking::No);
		InOutBuilt.Add(bConjunction ? MoveTemp(Left) && MoveTemp(Right) : MoveTemp(Left) || MoveTemp(Right));
	}

	/**
	 * Builds the formula with the C++ operator each node names, the left operand of a node before its right one.
	 * The walk keeps its state on the heap, so the thread stack it takes does not grow with the nesting of the formula.
	 */
	FMassExpressionBuilder Build(const FFormula& Formula, const int32 RootIndex) const
	{
		struct FPendingNode
		{
			int32 NodeIndex = INDEX_NONE;
			/** Whether the operands the node takes in the collector form are built already. */
			bool bOperandsBuilt = false;
		};
		TArray<FPendingNode> Pending;
		TArray<FMassExpressionBuilder> Built;
		Pending.Add({ RootIndex, false });
		while (!Pending.IsEmpty())
		{
			const FPendingNode Current = Pending.Pop(EAllowShrinking::No);
			const FNode& Node = Formula.Nodes[Current.NodeIndex];
			if (!Current.bOperandsBuilt)
			{
				const bool bBinary = Node.Kind == ENodeKind::And || Node.Kind == ENodeKind::Or;
				const bool bLeftCollector = (bBinary || Node.Kind == ENodeKind::Not) && Node.LeftForm == EOperandForm::Collector;
				const bool bRightCollector = bBinary && Node.RightForm == EOperandForm::Collector;
				if (bLeftCollector || bRightCollector)
				{
					Pending.Add({ Current.NodeIndex, true });
					// the left operand goes on last: it and everything under it is built before the right operand is started
					if (bRightCollector)
					{
						Pending.Add({ Node.Right, false });
					}
					if (bLeftCollector)
					{
						Pending.Add({ Node.Left, false });
					}
					continue;
				}
			}
			BuildNode(Formula, Node, Built);
		}
		return Built.Pop(EAllowShrinking::No);
	}

	/**
	 * Draws the sets of types and the instances the formula of the step is evaluated under.
	 * A few are drawn at random, and each of them comes again with one variable the formula names the other way.
	 */
	void MakeStepAssignments(const FFormulaModel& Model)
	{
		StepAssignments.Reset();
		const FAssignment UsedVariables = Model.GetUsedVariables();
		for (int32 BaseIndex = 0; BaseIndex < NumBaseAssignmentsPerStep; ++BaseIndex)
		{
			FStepAssignment Base;
			Base.Bits = static_cast<FAssignment>(RandomStream.RandRange(0, static_cast<int32>(AllVariables)));
			Base.bUnrelatedType = Roll(UnrelatedTypeShare);
			// sixteen bits a draw, the high ones: the low bits of consecutive draws of the stream depend on each other
			for (int32 PartIndex = 0; PartIndex < 4; ++PartIndex)
			{
				const uint64 Part = RandomStream.GetUnsignedInt() >> 16;
				Base.ReportedWhenFailing |= Part << (PartIndex * 16);
			}
			const int32 NumInstances = BatchSizes[(StepIndex * NumBaseAssignmentsPerStep + BaseIndex) % UE_ARRAY_COUNT(BatchSizes)];
			for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
			{
				Base.BatchInstanceBits.Add(Pick(1 << NumInstanceBits));
			}
			const int32 BaseSlot = StepAssignments.Add(Base);

			for (int32 VariableIndex = 0; VariableIndex < NumVariables; ++VariableIndex)
			{
				if ((UsedVariables & (FAssignment(1) << VariableIndex)) != 0)
				{
					FStepAssignment Flipped;
					Flipped.Bits = StepAssignments[BaseSlot].Bits ^ (FAssignment(1) << VariableIndex);
					Flipped.bUnrelatedType = StepAssignments[BaseSlot].bUnrelatedType;
					Flipped.ReportedWhenFailing = StepAssignments[BaseSlot].ReportedWhenFailing;
					Flipped.BaseIndex = BaseSlot;
					Flipped.FlippedVariable = VariableIndex;
					StepAssignments.Add(Flipped);
				}
			}
		}
	}

	void SetContext(const FStepAssignment& Assignment)
	{
		AvailableTypes.Reset();
		if (Assignment.bUnrelatedType)
		{
			AvailableTypes.Add(UnrelatedStruct);
		}
		for (int32 VariableIndex = 0; VariableIndex < NumTypeVariables; ++VariableIndex)
		{
			if ((Assignment.Bits & (FAssignment(1) << VariableIndex)) != 0)
			{
				AvailableTypes.Add(TypeStructs[VariableIndex]);
			}
		}
		MatchContext.AvailableTypes = AvailableTypes;
	}

	static FMassEntityHandle MakeHandle(const int32 InstanceBits, const int32 SerialNumber)
	{
		return FMassEntityHandle(InstanceBits, SerialNumber);
	}

	template<typename AllocatorType>
	static TArray<bool> ToArray(const TBitArray<AllocatorType>& Mask)
	{
		TArray<bool> Bits;
		Bits.Reserve(Mask.Num());
		for (int32 BitIndex = 0; BitIndex < Mask.Num(); ++BitIndex)
		{
			Bits.Add(static_cast<bool>(Mask[BitIndex]));
		}
		return Bits;
	}

	/** Notes a callback: the position it was called for, or a negative number when it was not handed the element of that position. */
	static void NoteVisit(const FMassExpression& Expression, const FElementBase& Element, const int32 ElementIndex, FVisits& InOutVisits)
	{
		const bool bIsElementOfIndex = ElementIndex >= 0 && ElementIndex < Expression.NumElements()
			&& &Expression.GetElement(ElementIndex) == &Element;
		InOutVisits.Add(bIsElementOfIndex ? ElementIndex : -1 - ElementIndex);
	}

	static bool IsSameExpression(const FMassExpression& Copy, const FMassExpression& Expression)
	{
		return ValuesAgree(FInstanceElementSerializer::ToString(Copy), FInstanceElementSerializer::ToString(Expression))
			&& Copy.GetPerInstanceNarrowingMask() == Expression.GetPerInstanceNarrowingMask()
			&& Copy.GetPureArchetypeScopeMask() == Expression.GetPureArchetypeScopeMask()
			&& Copy.GetScopeTable().Num() == Expression.GetScopeTable().Num();
	}

	static bool GetLeafValue(const FLeafValues Values, const int32 ElementIndex)
	{
		return ElementIndex >= 0 && ElementIndex < MaxElementCount && ((Values >> ElementIndex) & 1) != 0;
	}

	/**
	 * Builds the formula and compares the collector, then compiles it and compares everything the expression answers.
	 * @param bWithinCompileLimits Whether to go past the collector.
	 */
	void CheckExpression(const FFormulaModel& Model, const bool bWithinCompileLimits)
	{
		FMassExpressionBuilder Builder = Build(Model.Written, Model.Written.Root);
		const FBuilderFacts EngineBuilder{ Builder.NumElements(), Builder.NumTokens() };
		if (!Compare(EObservable::Builder, EngineBuilder, [&Model](const EModelVariant OfVariant) { return Model.ExpectBuilder(OfVariant); }))
		{
			// compiling what the model has other counts for could run into the asserts Compile has where DO_CHECK is enabled
			return;
		}
		if (!bWithinCompileLimits)
		{
			++Coverage.NumCollectorsPastCompileLimits;
			return;
		}
		const FMassExpression Expression = Builder.Compile(FMassNoCompileArguments{});

		FStructure EngineStructure;
		EngineStructure.NumElements = Expression.NumElements();
		EngineStructure.NumTokens = Expression.GetTokens().Num();
		EngineStructure.NumScopes = Expression.GetScopeTable().Num();
		EngineStructure.NarrowingMask = Expression.GetPerInstanceNarrowingMask();
		EngineStructure.PureScopeMask = Expression.GetPureArchetypeScopeMask();
		EngineStructure.bEmpty = Expression.IsEmpty();
		EngineStructure.bHasNarrowing = Expression.HasPerInstanceNarrowing();
		if (Compare(EObservable::Structure, EngineStructure, [&Model](const EModelVariant OfVariant) { return Model.ExpectStructure(OfVariant); }))
		{
			Coverage.NumEmptyExpressions += EngineStructure.bEmpty ? 1 : 0;
			const bool bBareElement = EngineStructure.NumElements == 1 && EngineStructure.NumTokens == 0;
			Coverage.NumBareElementExpressions += bBareElement ? 1 : 0;
			Coverage.NumBareInstanceElementExpressions += bBareElement && EngineStructure.bHasNarrowing ? 1 : 0;
			Coverage.NumExpressionsPastInlineElements += EngineStructure.NumElements > NumInlineElements ? 1 : 0;
			Coverage.NumExpressionsPastInlineTokens += EngineStructure.NumTokens > NumInlineTokens ? 1 : 0;
			Coverage.NumExpressionsAtElementLimit += EngineStructure.NumElements == MaxElementCount ? 1 : 0;
			Coverage.NumExpressionsAtTokenLimit += EngineStructure.NumTokens == MaxTokenCount ? 1 : 0;
			Coverage.NumExpressionsAtScopeLimit += EngineStructure.NumScopes == MaxScopeCount ? 1 : 0;
			Coverage.NumExpressionsWithEmptyOperands += Model.HasEmptyOperands() ? 1 : 0;
		}

		Compare(EObservable::MinPositive, static_cast<int32>(ComputeExpressionMinPositive(Expression))
			, [&Model](const EModelVariant OfVariant) { return Model.ExpectMinPositive(OfVariant); });

		const FString Exported = FInstanceElementSerializer::ToString(Expression);
		Compare(EObservable::ExportedText, Exported
			, [this, &Model](const EModelVariant OfVariant) { return Model.ExpectText(OfVariant, TextFacts); });

		FCopyFacts EngineCopy;
		{
			const FMassExpression Copy = Expression;
			// the target of the assignment holds another expression before
			FMassExpression Assigned = OtherExpression;
			Assigned = Expression;
			EngineCopy.RefCountWhileCopied = static_cast<int32>(Expression.GetRefCount());
			EngineCopy.bCopiesAreTheSame = IsSameExpression(Copy, Expression) && IsSameExpression(Assigned, Expression);
		}
		EngineCopy.RefCountAfterCopy = static_cast<int32>(Expression.GetRefCount());
		Compare(EObservable::Copy, EngineCopy, [&Model](const EModelVariant OfVariant)
			{
				// the copies of an expression share its elements, and the empty expression has none to share
				if (Model.IsEmpty())
				{
					return FCopyFacts{ 0, 0, true };
				}
				return OfVariant == EModelVariant::CopySharesNothing ? FCopyFacts{ 1, 1, true } : FCopyFacts{ 3, 1, true };
			});

		TOptional<FInstanceMatcher> Matcher;
		for (int32 AssignmentIndex = 0; AssignmentIndex < StepAssignments.Num() && !HasFailed(); ++AssignmentIndex)
		{
			CheckAssignment(Model, Expression, Matcher, StepAssignments[AssignmentIndex]);
		}

		CheckImport(Model.MakeTokens(EModelVariant::Reference), Exported, EImportSource::Exported, FSpellingFacts());
	}

	void CheckAssignment(const FFormulaModel& Model, const FMassExpression& Expression, TOptional<FInstanceMatcher>& InOutMatcher
		, const FStepAssignment& Assignment)
	{
		const FAssignment Bits = Assignment.Bits;
		const FString Context = FString::Printf(TEXT("with the types and instance bits 0x%x"), Bits);
		SetContext(Assignment);

		const bool bEngineMatch = MatchExpression(Expression, MatchContext);
		if (Compare(EObservable::Match, bEngineMatch, [&Model, Bits](const EModelVariant OfVariant) { return Model.ExpectMatch(OfVariant, Bits); }
			, Context))
		{
			Coverage.NumMatchesPassed += bEngineMatch ? 1 : 0;
			Coverage.NumMatchesFailed += bEngineMatch ? 0 : 1;
			const FWalkRecord MatchWalk = Model.Walk(Model.GetLeafValues(Bits, /*bInstanceElementsPass=*/true));
			Coverage.NumMatchesSkippingElement += MatchWalk.NumSkippedElements > 0 ? 1 : 0;
			Coverage.NumMatchesSkippingScope += MatchWalk.NumSkippedScopes > 0 ? 1 : 0;
			Coverage.NumMatchesSkippingNestingScope += MatchWalk.NumSkippedNestingScopes > 0 ? 1 : 0;
			if (Assignment.BaseIndex != INDEX_NONE && Assignment.FlippedVariable < NumTypeVariables)
			{
				const bool bBaseMatch = Model.ExpectMatch(EModelVariant::Reference, StepAssignments[Assignment.BaseIndex].Bits);
				Coverage.NumTypeFlipsChangingMatch += bBaseMatch != bEngineMatch ? 1 : 0;
				Coverage.NumTypeFlipsKeepingMatch += bBaseMatch == bEngineMatch ? 1 : 0;
			}
		}

		const FLeafValues Values = Model.GetLeafValues(Bits, /*bInstanceElementsPass=*/false);
		FVisits EngineVisits;
		const bool bEngineTraversed = TraverseExpression(Expression
			, [&Expression, &EngineVisits, Values](const FElementBase& Element, const int32 ElementIndex)
			{
				NoteVisit(Expression, Element, ElementIndex, EngineVisits);
				return GetLeafValue(Values, ElementIndex);
			});
		if (Compare(EObservable::TraverseResult, bEngineTraversed, [&Model, Bits](const EModelVariant OfVariant)
			{
				return Model.Evaluate(Model.GetLeafValues(Bits, OfVariant == EModelVariant::TraverseTakesInstanceElementsForPassing));
			}
			, Context)
			&& Assignment.BaseIndex != INDEX_NONE && Assignment.FlippedVariable >= NumTypeVariables)
		{
			Coverage.NumInstanceFlipsChangingAnswer += Model.EvaluateInstance(StepAssignments[Assignment.BaseIndex].Bits) != bEngineTraversed ? 1 : 0;
		}
		Compare(EObservable::TraverseCallbacks, EngineVisits
			, [&Model, Values](const EModelVariant OfVariant) { return Model.ExpectTraverseCallbacks(OfVariant, Values); }, Context);

		const FLeafValues Reported = Assignment.ReportedWhenFailing;
		FMaskAnswer EngineMasks[2];
		for (int32 ModeIndex = 0; ModeIndex < 2; ++ModeIndex)
		{
			const bool bGreedy = ModeIndex == 1;
			EngineVisits.Reset();
			const FMassExpressionBitmaskResult EngineResult = MatchExpressionWithMask(Expression
				, [&Expression, &EngineVisits, Values, Reported](const FElementBase& Element, const int32 ElementIndex)
				{
					NoteVisit(Expression, Element, ElementIndex, EngineVisits);
					const bool bValue = GetLeafValue(Values, ElementIndex);
					const bool bReported = bValue || GetLeafValue(Reported, ElementIndex);
					return FMassExpressionBitmaskResult{ bReported ? uint64(1) << ElementIndex : 0, bValue };
				}
				, bGreedy ? EMassExpressionContributionMode::Greedy : EMassExpressionContributionMode::Inclusive);
			EngineMasks[ModeIndex] = FMaskAnswer{ EngineResult.ContributingMask, EngineResult.bMatched };
			Compare(bGreedy ? EObservable::GreedyMask : EObservable::InclusiveMask, EngineMasks[ModeIndex]
				, [&Model, Values, Reported, bGreedy](const EModelVariant OfVariant)
				{
					return Model.ExpectMask(OfVariant, Values, Reported, bGreedy).Answer;
				}
				, Context);
			Compare(bGreedy ? EObservable::GreedyCallbacks : EObservable::InclusiveCallbacks, EngineVisits
				, [&Model, Values, Reported, bGreedy](const EModelVariant OfVariant)
				{
					return Model.ExpectMask(OfVariant, Values, Reported, bGreedy).Visits;
				}
				, Context);
		}
		// both modes agree on whether the expression matches, so one flag says it for both
		Coverage.NumGreedyMasksOtherThanInclusive += !HasFailed() && EngineMasks[0].bMatched && !(EngineMasks[0] == EngineMasks[1]) ? 1 : 0;

		// the first assignment of a step binds the matcher by its constructor, in every other step to a context that is replaced at once
		if (InOutMatcher.IsSet())
		{
			InOutMatcher->ResetMatchArguments(MatchContext);
		}
		else if (StepIndex % 2 == 0)
		{
			InOutMatcher.Emplace(Expression, MatchContext);
		}
		else
		{
			InOutMatcher.Emplace(Expression, OtherMatchContext);
			InOutMatcher->ResetMatchArguments(MatchContext);
		}
		const bool bEngineNarrowingRequired = InOutMatcher->IsNarrowingRequired();
		if (Compare(EObservable::NarrowingRequired, bEngineNarrowingRequired
			, [&Model, Bits](const EModelVariant OfVariant) { return Model.ExpectNarrowingRequired(OfVariant, Bits); }, Context))
		{
			Coverage.NumNarrowingRequired += bEngineNarrowingRequired ? 1 : 0;
			Coverage.NumNarrowingNotRequiredWithInstanceElements += !bEngineNarrowingRequired && Model.HasInstanceElements() ? 1 : 0;
		}

		const bool bEngineInstanceMatch = InOutMatcher->Match(MakeHandle(static_cast<int32>(Bits >> NumTypeVariables), 1));
		if (Compare(EObservable::InstanceMatch, bEngineInstanceMatch
			, [&Model, Bits](const EModelVariant OfVariant) { return Model.ExpectInstanceMatch(OfVariant, Bits); }, Context))
		{
			Coverage.NumInstanceMatchesPassed += bEngineInstanceMatch ? 1 : 0;
			Coverage.NumInstanceMatchesFailed += bEngineInstanceMatch ? 0 : 1;
			Coverage.NumInstanceMatchesOnSkippedPureScope
				+= bEngineInstanceMatch != Model.ExpectInstanceMatch(EModelVariant::InstanceMatchFailsSkippedPureScope, Bits) ? 1 : 0;
			Coverage.NumInstanceMatchesWithPureScope += bEngineNarrowingRequired && Model.HasPureScope() ? 1 : 0;
		}

		if (Assignment.BaseIndex == INDEX_NONE)
		{
			CheckBatches(Model, Expression, *InOutMatcher, Assignment, Context);
		}
	}

	void CheckBatches(const FFormulaModel& Model, const FMassExpression& Expression, FInstanceMatcher& Matcher, const FStepAssignment& Assignment
		, const FString& Context)
	{
		const FAssignment Bits = Assignment.Bits;
		const TArray<int32>& InstanceBits = Assignment.BatchInstanceBits;
		TArray<FMassEntityHandle> Handles;
		for (int32 InstanceIndex = 0; InstanceIndex < InstanceBits.Num(); ++InstanceIndex)
		{
			Handles.Add(MakeHandle(InstanceBits[InstanceIndex], InstanceIndex + 1));
		}

		FMassExpressionMask MemberMask;
		Matcher.BatchMatchInstances(MemberMask, Handles);
		const TArray<bool> EngineMember = ToArray(MemberMask);
		if (Compare(EObservable::MemberBatch, EngineMember
			, [&Model, Bits, &InstanceBits](const EModelVariant OfVariant) { return Model.ExpectMemberBatch(OfVariant, Bits, InstanceBits); }
			, Context))
		{
			const bool bNarrowed = Model.ExpectNarrowingRequired(EModelVariant::Reference, Bits);
			Coverage.NumEmptyBatches += Handles.Num() == 0 ? 1 : 0;
			Coverage.NumBatchesWithoutNarrowing += !bNarrowed && Handles.Num() > 0 ? 1 : 0;
			Coverage.NumNarrowedBatchesPastOneWord += bNarrowed && Handles.Num() > NumBitsPerDWORD ? 1 : 0;
			Coverage.NumNarrowedBatchesOfWholeWords += bNarrowed && Handles.Num() > 0 && Handles.Num() % NumBitsPerDWORD == 0 ? 1 : 0;
			bool bOnSkippedPureScope = false;
			for (int32 InstanceIndex = 0; InstanceIndex < InstanceBits.Num(); ++InstanceIndex)
			{
				const FAssignment OfInstance = (Bits & AllTypeVariables)
					| (static_cast<FAssignment>(InstanceBits[InstanceIndex]) << NumTypeVariables);
				bOnSkippedPureScope = bOnSkippedPureScope
					|| EngineMember[InstanceIndex] != Model.ExpectInstanceMatch(EModelVariant::InstanceMatchFailsSkippedPureScope, OfInstance);
			}
			// without narrowing every instance passes the batch, whatever the instance matcher says
			Coverage.NumNarrowedBatchesOnSkippedPureScope += bNarrowed && bOnSkippedPureScope ? 1 : 0;
			Coverage.NumNarrowedBatchesMixed += bNarrowed && EngineMember.Contains(true) && EngineMember.Contains(false) ? 1 : 0;
		}

		// the overload for a mask on the memory stack takes one that is allocated, which a mask of no bits is not
		// what the mask holds before is not part of the answer
		for (int32 FillIndex = 0; FillIndex < 2 && Handles.Num() > 0; ++FillIndex)
		{
			TArray<bool> EngineFrame;
			{
				FMemMark Mark(FMemStack::Get());
				FMassExpressionFrameMask FrameMask;
				FrameMask.Init(FillIndex == 1, Handles.Num());
				Matcher.BatchMatchInstances(FrameMask, Handles);
				EngineFrame = ToArray(FrameMask);
			}
			Compare(EObservable::FrameBatch, EngineFrame, [&Model, Bits, &InstanceBits](const EModelVariant OfVariant)
				{
					return Model.ExpectMemberBatch(OfVariant == EModelVariant::FrameBatchFollowsMatch ? EModelVariant::MemberBatchFollowsMatch
						: EModelVariant::Reference, Bits, InstanceBits);
				}
				, Context);
		}

		FMassExpressionMask FreeMask;
		UE::Mass::BatchMatchInstances(FreeMask, Expression, MatchContext, MakeArrayView(Handles));
		Compare(EObservable::FreeBatch, ToArray(FreeMask)
			, [&Model, Bits, &InstanceBits](const EModelVariant OfVariant) { return Model.ExpectFreeBatch(OfVariant, Bits, InstanceBits); }, Context);
	}

	/** @return what an expression FromString builds from the tokens exports, by the model of a variant. */
	FString ExpectImportedText(const EModelVariant OfVariant, const TArray<FTextToken>& Tokens) const
	{
		const FParsedText Parsed = ParseText(OfVariant, Tokens);
		return Parsed.Outcome == EImportOutcome::Accepted ? FFormulaModel(Parsed.Formula).ExpectText(EModelVariant::Reference, TextFacts)
			: FString(RejectedText);
	}

	/**
	 * Hands the text to FromString, and compares whether it is taken, what the target expression exports afterwards
	 * and what an imported expression matches.
	 * @param Tokens The text as the model sees it.
	 */
	void CheckImport(const TArray<FTextToken>& Tokens, const FString& Text, const EImportSource Source, const FSpellingFacts& SpellingFacts)
	{
		if (HasFailed())
		{
			return;
		}
		const FParsedText Parsed = ParseText(EModelVariant::Reference, Tokens);
		if (Parsed.bBeyondScopeLimit)
		{
			return;
		}

		const FString Context = FString::Printf(TEXT("importing the %s text %s"), ImportSourceNames[static_cast<int32>(Source)]
			, *DescribeValue(Text));
		// the serializer Mass ships takes every text that has no per-instance element of this test
		const bool bHasInstanceElement = Tokens.ContainsByPredicate([](const FTextToken& Token)
			{
				return Token.Kind == ETextTokenKind::Element && Token.LeafKind == ELeafKind::Instance;
			});
		const bool bAccepted = bHasInstanceElement ? FInstanceElementSerializer::FromString(ImportTarget, Text)
			: TMassDefaultExpressionSerializer::FromString(ImportTarget, Text);
		if (!Compare(EObservable::ImportAcceptance, bAccepted
			, [&Tokens](const EModelVariant OfVariant) { return ParseText(OfVariant, Tokens).Outcome == EImportOutcome::Accepted; }, Context))
		{
			return;
		}

		const FString TargetAfter = FInstanceElementSerializer::ToString(ImportTarget);
		if (!bAccepted)
		{
			if (Compare(EObservable::FailedImportTarget, TargetAfter, [this](const EModelVariant OfVariant)
				{
					return OfVariant == EModelVariant::FailedImportEmptiesTarget ? FString() : ExpectedTargetText;
				}
				, Context))
			{
				++Coverage.NumImports[static_cast<int32>(Source)][static_cast<int32>(Parsed.Outcome)];
				Coverage.NumFailedImportsOverExpression += ExpectedTargetText.IsEmpty() ? 0 : 1;
				int32 NumJunkTokens = 0;
				EJunk Junk = EJunk::MAX;
				for (const FTextToken& Token : Tokens)
				{
					if (Token.Kind == ETextTokenKind::Junk)
					{
						++NumJunkTokens;
						Junk = Token.Junk;
					}
				}
				if (Parsed.Outcome == EImportOutcome::JunkToken && NumJunkTokens == 1)
				{
					++Coverage.NumRejectedJunk[static_cast<int32>(Junk)];
				}
			}
			return;
		}

		ExpectedTargetText = ExpectImportedText(EModelVariant::Reference, Tokens);
		if (!Compare(EObservable::ImportedText, TargetAfter
			, [this, &Tokens](const EModelVariant OfVariant) { return ExpectImportedText(OfVariant, Tokens); }, Context))
		{
			return;
		}

		const FFormulaModel ParsedModel(Parsed.Formula);
		for (int32 AssignmentIndex = 0; AssignmentIndex < StepAssignments.Num() && AssignmentIndex < MaxImportedMatches; ++AssignmentIndex)
		{
			const FAssignment Bits = StepAssignments[AssignmentIndex].Bits;
			SetContext(StepAssignments[AssignmentIndex]);
			Compare(EObservable::ImportedMatch, MatchExpression(ImportTarget, MatchContext), [&ParsedModel, Bits](const EModelVariant OfVariant)
				{
					return ParsedModel.ExpectMatch(OfVariant == EModelVariant::ImportedMatchIgnoresNegation ? EModelVariant::NegationIgnored
						: EModelVariant::Reference, Bits);
				}
				, Context);
		}
		if (HasFailed())
		{
			return;
		}

		++Coverage.NumImports[static_cast<int32>(Source)][static_cast<int32>(Parsed.Outcome)];
		Coverage.NumAcceptedAtElementLimit += Parsed.NumElements == MaxElementCount ? 1 : 0;
		Coverage.NumAcceptedAtTokenLimit += Parsed.NumTokens == MaxTokenCount ? 1 : 0;
		Coverage.NumAcceptedAtDepthLimit += Parsed.MaxDepth == MaxImportDepth ? 1 : 0;
		for (const FTextToken& Token : Tokens)
		{
			Coverage.NumAcceptedSpellings[static_cast<int32>(Token.Spelling)] += Token.Kind == ETextTokenKind::Element ? 1 : 0;
		}
		Coverage.NumAcceptedEmptyTexts += Tokens.Num() == 0 ? 1 : 0;
		if (Source == EImportSource::Spelled)
		{
			Coverage.NumAcceptedWithRedundantScopes += SpellingFacts.NumRedundantScopes > 0 ? 1 : 0;
			Coverage.NumAcceptedWithoutWhitespace += SpellingFacts.NumWhitespaceCharacters == 0 && Tokens.Num() > 1 ? 1 : 0;
			Coverage.NumAcceptedWithLineBreaks += SpellingFacts.NumLineBreaks > 0 ? 1 : 0;
		}
		if (Source == EImportSource::Exported)
		{
			Coverage.NumExportsKeptByImport += ValuesAgree(TargetAfter, Text) ? 1 : 0;
			Coverage.NumExportsRewrittenByImport += ValuesAgree(TargetAfter, Text) ? 0 : 1;
			const FString ReadAsCpp = ExpectImportedText(EModelVariant::ImportAndBindsTighter, Tokens);
			Coverage.NumExportsCppReadsOtherwise += ValuesAgree(ReadAsCpp, TargetAfter) ? 0 : 1;
		}
		if (Source != EImportSource::Reexported)
		{
			CheckImport(ParsedModel.MakeTokens(EModelVariant::Reference), TargetAfter, EImportSource::Reexported, FSpellingFacts());
		}
	}

	FTextToken MakeRandomElementToken(const ELeafKind LeafKind, const int32 Variable)
	{
		TArray<EElementSpelling, TInlineAllocator<NumElementSpellings>> Spellings;
		for (int32 SpellingIndex = 0; SpellingIndex < NumElementSpellings; ++SpellingIndex)
		{
			if (IsSpellingOf(LeafKind, static_cast<EElementSpelling>(SpellingIndex)))
			{
				Spellings.Add(static_cast<EElementSpelling>(SpellingIndex));
			}
		}
		const bool bCanonical = Roll(50);
		const int32 SpellingIndex = Pick(Spellings.Num());
		return MakeElementToken(LeafKind, Variable, bCanonical ? EElementSpelling::Canonical : Spellings[SpellingIndex]);
	}

	/**
	 * Writes the node as tokens the grammar reads back as the same formula.
	 * @param bNeedsScope Whether the grammar would read the node otherwise without a scope around it.
	 * @param bPlainly Whether to leave redundant scopes out.
	 */
	void SpellNode(const FFormula& Formula, const int32 NodeIndex, const bool bNeedsScope, const bool bPlainly, TArray<FTextToken>& OutTokens
		, FSpellingFacts& OutFacts)
	{
		const FNode& Node = Formula.Nodes[NodeIndex];
		const int32 ScopeRoll = Pick(100);
		const int32 NumRedundantScopes = bPlainly || ScopeRoll < 75 ? 0 : (ScopeRoll < 95 ? 1 : 2);
		const int32 NumScopes = NumRedundantScopes + (bNeedsScope ? 1 : 0);
		OutFacts.NumRedundantScopes += NumRedundantScopes;
		for (int32 ScopeIndex = 0; ScopeIndex < NumScopes; ++ScopeIndex)
		{
			OutTokens.Add(MakeToken(ETextTokenKind::Open));
		}

		if (Node.Kind == ENodeKind::Leaf)
		{
			OutTokens.Add(MakeRandomElementToken(Node.LeafKind, Node.Variable));
		}
		else if (Node.Kind == ENodeKind::Not)
		{
			OutTokens.Add(MakeToken(ETextTokenKind::Not));
			SpellNode(Formula, Node.Left, Formula.IsBinary(Node.Left), bPlainly, OutTokens, OutFacts);
		}
		else
		{
			// the grammar associates to the left, so a left operand reads the same with and without a scope
			SpellNode(Formula, Node.Left, /*bNeedsScope=*/false, bPlainly, OutTokens, OutFacts);
			OutTokens.Add(MakeToken(Node.Kind == ENodeKind::And ? ETextTokenKind::And : ETextTokenKind::Or));
			SpellNode(Formula, Node.Right, Formula.IsBinary(Node.Right), bPlainly, OutTokens, OutFacts);
		}

		for (int32 ScopeIndex = 0; ScopeIndex < NumScopes; ++ScopeIndex)
		{
			OutTokens.Add(MakeToken(ETextTokenKind::Close));
		}
	}

	FTextToken MakeRandomToken()
	{
		const bool bJunk = Roll(JunkTokenShare);
		const int32 JunkIndex = Pick(NumJunkKinds);
		const int32 KindIndex = Pick(NumGrammarTokenKinds);
		const ELeafKind LeafKind = static_cast<ELeafKind>(Pick(NumLeafKinds));
		const int32 Variable = Pick(LeafKind == ELeafKind::Instance ? NumInstanceBits : NumTypeVariables);
		const FTextToken Element = MakeRandomElementToken(LeafKind, Variable);
		if (bJunk)
		{
			return MakeJunkToken(static_cast<EJunk>(JunkIndex));
		}
		return static_cast<ETextTokenKind>(KindIndex) == ETextTokenKind::Element ? Element : MakeToken(static_cast<ETextTokenKind>(KindIndex));
	}

	TArray<FTextToken> Mutate(const TArray<FTextToken>& Tokens)
	{
		TArray<FTextToken> Mutated = Tokens;
		const int32 NumEdits = RandomStream.RandRange(1, MaxTokenEdits);
		for (int32 EditIndex = 0; EditIndex < NumEdits; ++EditIndex)
		{
			const ETokenEdit Edit = static_cast<ETokenEdit>(Pick(NumTokenEdits));
			const FTextToken Token = MakeRandomToken();
			const int32 Position = Pick(Mutated.Num() + 1);
			if (Edit == ETokenEdit::Insert || Position == Mutated.Num())
			{
				Mutated.Insert(Token, Position);
			}
			else if (Edit == ETokenEdit::Remove)
			{
				Mutated.RemoveAt(Position);
			}
			else if (Edit == ETokenEdit::Repeat)
			{
				const FTextToken Repeated = Mutated[Position];
				Mutated.Insert(Repeated, Position);
			}
			else if (Edit == ETokenEdit::Replace || Position + 1 == Mutated.Num())
			{
				Mutated[Position] = Token;
			}
			else
			{
				Mutated.Swap(Position, Position + 1);
			}
		}
		return Mutated;
	}

	/** @return the tokens with whitespace of the driver's choice before, between and after them. */
	FString Render(const TArray<FTextToken>& Tokens, FSpellingFacts& InOutFacts)
	{
		FString Text;
		const bool bCompact = Roll(CompactTextShare);
		for (int32 GapIndex = 0; GapIndex <= Tokens.Num(); ++GapIndex)
		{
			const EWhitespace Drawn = static_cast<EWhitespace>(PickByShare(WhitespaceShares));
			EWhitespace Whitespace = bCompact ? EWhitespace::None : Drawn;
			// junk next to another token could read as part of that token
			const bool bBesideJunk = (GapIndex > 0 && Tokens[GapIndex - 1].Kind == ETextTokenKind::Junk)
				|| (GapIndex < Tokens.Num() && Tokens[GapIndex].Kind == ETextTokenKind::Junk);
			if (bBesideJunk && Whitespace == EWhitespace::None)
			{
				Whitespace = EWhitespace::Space;
			}
			const TCHAR* WhitespaceText = WhitespaceTexts[static_cast<int32>(Whitespace)];
			Text += WhitespaceText;
			InOutFacts.NumWhitespaceCharacters += FCString::Strlen(WhitespaceText);
			InOutFacts.NumLineBreaks += Whitespace == EWhitespace::LineFeed || Whitespace == EWhitespace::CarriageReturnLineFeed ? 1 : 0;
			if (GapIndex < Tokens.Num())
			{
				const FTextToken& Token = Tokens[GapIndex];
				Text += RenderToken(Token, TextFacts);
				const bool bSpacedParts = Token.Kind == ETextTokenKind::Element && Token.Spelling == EElementSpelling::SpacedParts;
				InOutFacts.NumWhitespaceCharacters += bSpacedParts ? 1 : 0;
			}
		}
		return Text;
	}

	/** The driver's spelling of a formula has to stand, by the grammar of the model, for that formula. */
	void CheckSpelling(const FFormulaModel& Model, const TArray<FTextToken>& Spelled)
	{
		const FParsedText Parsed = ParseText(EModelVariant::Reference, Spelled);
		const bool bRejectedForALimit = Parsed.Outcome == EImportOutcome::TooDeep || Parsed.Outcome == EImportOutcome::TooManyElements
			|| Parsed.Outcome == EImportOutcome::TooManyTokens;
		if (Parsed.Outcome != EImportOutcome::Accepted && !bRejectedForALimit)
		{
			Fail(ModelSelfCheckLabel, TEXT("the grammar of the model does not take the driver's spelling of the formula"));
		}
		else if (Parsed.Outcome == EImportOutcome::Accepted)
		{
			// the parsed formula has collector operands alone, which the element form of the written one does not change the meaning of
			const FFormulaModel ParsedModel(Parsed.Formula);
			for (const FStepAssignment& Assignment : StepAssignments)
			{
				if (ParsedModel.EvaluateInstance(Assignment.Bits) != Model.EvaluateInstance(Assignment.Bits)
					|| ParsedModel.GetNumLeaves() != Model.GetNumLeaves())
				{
					Fail(ModelSelfCheckLabel, TEXT("the grammar of the model reads the driver's spelling as another formula"));
				}
			}
		}
	}

	void Step()
	{
		StepShape = static_cast<EShape>(PickByShare(ShapeShares));
		const FFormulaModel Model(MakeFormula(StepShape));
		StepFormulaText = Model.ExpectText(EModelVariant::Reference, TextFacts);
		MakeStepAssignments(Model);

		const ECompileLimit CompileLimit = Model.GetCompileLimit();
		++Coverage.NumFormulas[static_cast<int32>(StepShape)];
		++Coverage.NumFormulasByCompileLimit[static_cast<int32>(CompileLimit)];
		CheckExpression(Model, CompileLimit == ECompileLimit::Within);

		FSpellingFacts SpellingFacts;
		TArray<FTextToken> Spelled;
		if (!Model.IsEmpty())
		{
			SpellNode(Model.Formula, Model.Formula.Root, /*bNeedsScope=*/false, IsSpelledPlainly(StepShape), Spelled, SpellingFacts);
		}
		CheckSpelling(Model, Spelled);
		const FString SpelledText = Render(Spelled, SpellingFacts);
		CheckImport(Spelled, SpelledText, EImportSource::Spelled, SpellingFacts);

		const TArray<FTextToken> Mutated = Mutate(Spelled);
		FSpellingFacts MutatedFacts;
		const FString MutatedText = Render(Mutated, MutatedFacts);
		CheckImport(Mutated, MutatedText, EImportSource::Mutated, MutatedFacts);

		// one junk token in the place of one element, the kinds of junk in turn
		TArray<FTextToken> WithJunk = Spelled;
		TArray<int32> ElementPositions;
		for (int32 TokenIndex = 0; TokenIndex < Spelled.Num(); ++TokenIndex)
		{
			if (Spelled[TokenIndex].Kind == ETextTokenKind::Element)
			{
				ElementPositions.Add(TokenIndex);
			}
		}
		const int32 PositionIndex = Pick(FMath::Max(ElementPositions.Num(), 1));
		const FTextToken Junk = MakeJunkToken(static_cast<EJunk>(StepIndex % NumJunkKinds));
		if (ElementPositions.Num() > 0)
		{
			WithJunk[ElementPositions[PositionIndex]] = Junk;
		}
		else
		{
			WithJunk.Add(Junk);
		}
		FSpellingFacts WithJunkFacts;
		const FString WithJunkText = Render(WithJunk, WithJunkFacts);
		CheckImport(WithJunk, WithJunkText, EImportSource::Mutated, WithJunkFacts);
	}

	const UScriptStruct* TypeStructs[NumTypeVariables];
	/** A struct no element of the driver names. */
	const UScriptStruct* UnrelatedStruct = nullptr;
	FTextFacts TextFacts;
	FRandomStream RandomStream;
	/** The types of the set the expressions are matched against. */
	TArray<TWeakObjectPtr<const UScriptStruct>> AvailableTypes;
	FMassMatchContext MatchContext;
	/** A context without types, which an instance matcher is bound to before it is bound to MatchContext. */
	FMassMatchContext OtherMatchContext;
	/** The expression every FromString of the run writes to. */
	FMassExpression ImportTarget;
	/** An expression of one element, which a copy assignment replaces. */
	FMassExpression OtherExpression;
	/** What the model says ImportTarget exports. */
	FString ExpectedTargetText;
	TArray<FStepAssignment> StepAssignments;
	FString StepFormulaText;
	FCoverage Coverage;
	FElementExpressionRunResult Result;
	const int32 Seed = 0;
	const EModelVariant Variant = EModelVariant::Reference;
	int32 StepIndex = 0;
	EShape StepShape = EShape::Random;
};

static TConstArrayView<int32> GetSeedsToRun()
{
	return SingleSeedToRun != 0 ? MakeArrayView(&SingleSeedToRun, 1) : MakeArrayView(Seeds);
}

} // namespace UE::Mass::ModelTests::ElementExpressionModel

#endif // WITH_MASS_EXPRESSION_SERIALIZATION
