// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/AstSerializer.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ParseQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringView.h"

struct FDefinition;
struct FDesugaredMember;
struct FType;

namespace VerseLegacy::Verse::Vst
{
struct Node;
} // namespace VerseLegacy::Verse::Vst

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// What the analysis of one expression decided: the tree the legacy analyzer leaves in place of the desugared one, as an
// output of its own. The desugared Ast is not changed. One per root, a root being what one definition owns: the value
// of a data definition, the body of a function.
// A pointer of the legacy tree is a handle here, and one to a node of the same tree is an index into Nodes.

// One node, as a CExpressionBase after analysis
struct FAnalyzedNode
{
	static constexpr bool bUsesPackedSerializer = true;

	// A VerseInc::EAstNodeType, as CAstNode::GetNodeType
	uint8 Type = 0;

	// As the mapped Vst node: the desugared node, in the root's member, that has it
	VerseInc::SAstNodeId Source;

	// False of a node with no mapping, and of one whose mapping VstNodes has: Source is then that of what it wraps
	bool bMapped = false;

	// As GetResultType. Null of an error.
	TQueryHandle<FType> ResultType;

	// As CExpressionBase::Effects
	FEffectSet Effects;

	// FAnalyzedExpression::Children[FirstChild .. FirstChild + NumChildren): the nodes VisitChildren visits, in its order
	int32 FirstChild = 0;
	int32 NumChildren = 0;

	// Index into the array of the node's class, -1 of a class that adds nothing
	int32 Data = -1;

	VerseInc::EAstNodeType GetNodeType() const
	{
		return static_cast<VerseInc::EAstNodeType>(Type);
	}
};
NESS_REFLECT_STRUCT(, FAnalyzedNode, void, Type, Source, bMapped, ResultType, Effects, FirstChild, NumChildren, Data);

// As CExprNumber: the literal with the `-` that was folded into it
struct FAnalyzedNumber
{
	static constexpr bool bUsesPackedSerializer = true;

	bool bFloat = false;
	int64 IntValue = 0;
	double FloatValue = 0.0;
};
NESS_REFLECT_STRUCT(, FAnalyzedNumber, void, bFloat, IntValue, FloatValue);

// As CExprInvokeType
struct FAnalyzedInvokeType
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FType> NegativeType;
	bool bIsFallible = false;

	// Nodes of the tree, which repeat the node's children: Argument the last, TypeAst the one before it.
	// TypeAst is -1 where the type is applied by the analyzer and not written, and Argument is then the only child.
	int32 TypeAst = -1;
	int32 Argument = -1;
};
NESS_REFLECT_STRUCT(, FAnalyzedInvokeType, void, NegativeType, bIsFallible, TypeAst, Argument);

// As CExprLogic
struct FAnalyzedLogic
{
	static constexpr bool bUsesPackedSerializer = true;

	bool Value = false;
};
NESS_REFLECT_STRUCT(, FAnalyzedLogic, void, Value);

// As CExprTupleElement
struct FAnalyzedTupleElement
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _ElemIdx: -1 where the index is no integer literal
	int64 ElemIdx = -1;
};
NESS_REFLECT_STRUCT(, FAnalyzedTupleElement, void, ElemIdx);

// As a mapped Vst node that no node of the desugarer has: the analyzer maps a node it makes to it
struct FAnalyzedVstNode
{
	static constexpr bool bUsesPackedSerializer = true;

	// A node of the tree
	int32 Node = -1;

	SVstNodeRef VstNode;
};
NESS_REFLECT_STRUCT(, FAnalyzedVstNode, void, Node, VstNode);

// As SInstantiatedTypeVariable: the two flow types a call has for a type variable of the function it calls
struct FInstantiatedTypeVariable
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
};
NESS_REFLECT_STRUCT(, FInstantiatedTypeVariable, void, NegativeType, PositiveType);

// As CExprIdentifierBase and the definition its class adds: the class, module, module alias, type alias, data definition
// or type variable of an identifier, the enumeration of a CExprEnumerationType, the enumerator of a CExprEnumLiteral
struct FAnalyzedIdentifier
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDefinition> Definition;

	// A node of the tree, which repeats the node's one child: what is on the left of the dot. -1 if nothing is.
	int32 Context = -1;

	// As CExprIdentifierFunction::_bSuperQualified. False of any other class.
	bool bSuperQualified = false;

	// As CExprIdentifierFunction::_InstantiatedTypeVariables: FAnalyzedExpression::InstantiatedTypeVariables[First .. First + Num)
	int32 FirstInstantiatedTypeVariable = 0;
	int32 NumInstantiatedTypeVariables = 0;

	// As CExprIdentifierFunction::_ConstructorNegativeReturnType: of a function identifier with `<constructor>` the
	// negative return type of the function. Null of any other.
	TQueryHandle<FType> ConstructorNegativeReturnType;

	// As CExprIdentifierFunction::_ConstructorCaptureScope: the scope of the tree such an identifier is in, -1 of the
	// scope the root is analyzed in and of any other identifier
	int32 ConstructorCaptureScope = -1;

	// TODO: _Qualifier, which VisitChildren does not visit: with the first reader of an analyzed qualifier
};
NESS_REFLECT_STRUCT(, FAnalyzedIdentifier, void, Definition, Context, bSuperQualified, FirstInstantiatedTypeVariable, NumInstantiatedTypeVariables, ConstructorNegativeReturnType,
	ConstructorCaptureScope);

// As CExprIdentifierOverloadedFunction: an identifier that means several functions and is not called, which stays in the
// tree where an accessor attribute takes it
struct FAnalyzedOverloadedFunction
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _FunctionOverloads: FAnalyzedExpression::FunctionOverloads[First .. First + Num), in the lookup's order
	int32 FirstFunctionOverload = 0;
	int32 NumFunctionOverloads = 0;

	// A node of the tree, which repeats the node's one child: what is on the left of the dot. -1 if nothing is.
	int32 Context = -1;

	// TODO: _TypeOverload and _Qualifier: with their first reader
};
NESS_REFLECT_STRUCT(, FAnalyzedOverloadedFunction, void, FirstFunctionOverload, NumFunctionOverloads, Context);

// As CExprInvocation, and CExprUnaryArithmetic, CExprBinaryArithmetic and CExprComparison, which are invocations
struct FAnalyzedInvocation
{
	static constexpr bool bUsesPackedSerializer = true;

	// A VerseInc::CExprInvocation::EBracketingStyle
	uint8 CallsiteBracketStyle = 0;

	// As _Op of an operator's class: its EOp. 0 of a CExprInvocation.
	uint8 Op = 0;

	// As _ResolvedCalleeType: the normal type of the callee, a function type. Null until the callee is known to be a function.
	TQueryHandle<FType> ResolvedCalleeType;

	// Nodes of the tree, which repeat the node's children. Under an error alone: Argument -1, not analyzed; Callee -1, none chosen
	int32 Callee = -1;
	int32 Argument = -1;
};
NESS_REFLECT_STRUCT(, FAnalyzedInvocation, void, CallsiteBracketStyle, Op, ResolvedCalleeType, Callee, Argument);

// As CControlScope: a nested control scope of the root, of a code block or of a default initializer. Collected from the
// syntax of the root before it is analyzed.
struct FAnalyzedScope
{
	static constexpr bool bUsesPackedSerializer = true;

	// A scope of the tree, -1 of the scope the root is analyzed in
	int32 Parent = -1;

	// The desugared node that makes it: a code block, a `block` macro call, or the definition whose default it is the scope of
	VerseInc::SAstNodeId Source;

	// As a CFunction: the function written in the root whose scope this is, null of a control scope
	TQueryHandle<FDefinition> Function;

	// As CScope::EKind::Type: the scope of a `type{..}` that is a value, which is no control scope
	bool bType = false;
};
NESS_REFLECT_STRUCT(, FAnalyzedScope, void, Parent, Source, Function, bType);

// As a CDataDefinition of a scope of the root: a local. Collected from the syntax of the root before it is analyzed, in the
// order they are written: a name is looked up in these, whatever the analysis has reached.
struct FCollectedLocal
{
	static constexpr bool bUsesPackedSerializer = true;

	// Its identity: DefinitionQuery of its node with the site Local
	TQueryHandle<FDefinition> Definition;

	// A scope of the tree, -1 of the scope the root is analyzed in: the function's, of a body that is one definition
	int32 Scope = -1;

	// Where its definition is written: its node's place in pre-order among the nodes under the owner of the root. Of the
	// variable of an iteration that of the last node under its definition, after what it goes over.
	int32 Position = 0;
};
NESS_REFLECT_STRUCT(, FCollectedLocal, void, Definition, Scope, Position);

// What the analysis writes of a local where it reaches its definition
struct FAnalyzedLocal
{
	static constexpr bool bUsesPackedSerializer = true;

	// Its CExprDataDefinition or CExprIterationPairDefinition, a node of the tree. -1 until the definition is analyzed.
	int32 Node = -1;

	// As GetType and _NegativeType, of a `var` and of a live local pointer types. Null of a value with the unknown type.
	TQueryHandle<FType> Type;
	TQueryHandle<FType> NegativeType;

	// The analysis found it under a node that is not analyzed, where the legacy analyzer makes no definition: no name means it
	bool bNotMade = false;

	// As CDataDefinition::ValueDomainEffects: those of a function that is the value domain, else none
	FEffectSet ValueDomainEffects;
};
NESS_REFLECT_STRUCT(, FAnalyzedLocal, void, Node, Type, NegativeType, bNotMade, ValueDomainEffects);

// A `using` in a scope of the root, collected with the locals
struct FCollectedUsing
{
	static constexpr bool bUsesPackedSerializer = true;

	int32 Scope = -1;
	int32 Position = 0;

	// As an entry of CScope::_UsingInstances of the scope: the identifier of the data the `using` names, a node of the
	// tree. -1 until the `using` is analyzed, and of one that adds no instance.
	int32 Context = -1;
};
NESS_REFLECT_STRUCT(, FCollectedUsing, void, Scope, Position, Context);

// A use that found, beside another definition of its name, a local that is written after it. The legacy analyzer has not
// made the local where it analyzes the use, and means what it finds without it.
struct FUseBeforeLocal
{
	static constexpr bool bUsesPackedSerializer = true;

	// The desugared node of the use
	VerseInc::SAstNodeId Source;

	// A local of Locals
	int32 Local = -1;
};
NESS_REFLECT_STRUCT(, FUseBeforeLocal, void, Source, Local);

// As CExprDataDefinition
struct FAnalyzedDataDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _DataMember: a definition of Locals
	TQueryHandle<FDefinition> Definition;

	// Nodes of the tree, which repeat the node's children. Value is -1 of a definition with none, Element of the value of a
	// `case`, which has no name.
	// ValueDomain is what an iteration goes over, `X : Domain`, and the type of a local that is analyzed as an expression.
	// TODO: of any other definition it is -1, and no child: the analyzed value domain comes with types as expressions
	int32 Element = -1;
	int32 ValueDomain = -1;
	int32 Value = -1;
};
NESS_REFLECT_STRUCT(, FAnalyzedDataDefinition, void, Definition, Element, ValueDomain, Value);

// As CExprIterationPairDefinition: `Key -> Value : Domain` among the filters of an iteration
struct FAnalyzedIterationPairDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _KeyDefinition and _ValueDefinition: definitions of Locals
	TQueryHandle<FDefinition> KeyDefinition;
	TQueryHandle<FDefinition> ValueDefinition;

	// Nodes of the tree, which repeat the node's children: the CExprArrow, and what the iteration goes over. Each of the two
	// last is -1 of a definition with none.
	int32 Element = -1;
	int32 ValueDomain = -1;
	int32 Value = -1;
};
NESS_REFLECT_STRUCT(, FAnalyzedIterationPairDefinition, void, KeyDefinition, ValueDefinition, Element, ValueDomain, Value);

// As CExprFunctionDefinition: a function written in a scope of the root
struct FAnalyzedFunctionDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _Function: a definition of Locals
	TQueryHandle<FDefinition> Function;

	// The CExprInvocation of the name and the parameters, a child of the node
	int32 Element = -1;

	// TODO: -1, and no child: the analyzed return type comes with types as expressions
	int32 ValueDomain = -1;

	// The body, a child of the node, -1 of a function with none
	int32 Value = -1;
};
NESS_REFLECT_STRUCT(, FAnalyzedFunctionDefinition, void, Function, Element, ValueDomain, Value);

// As CExprAssignment
struct FAnalyzedAssignment
{
	static constexpr bool bUsesPackedSerializer = true;

	// A VerseInc::CExprAssignment::EOp
	uint8 Op = 0;

	// Nodes of the tree, which repeat the node's children. Rhs is -1 where it is not analyzed: no reference on the left.
	int32 Lhs = -1;
	int32 Rhs = -1;
};
NESS_REFLECT_STRUCT(, FAnalyzedAssignment, void, Op, Lhs, Rhs);

// As CExprDefinition where the analysis leaves one: `Member := Value`, an argument of an archetype
struct FAnalyzedDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	// Of an argument the member's CExprIdentifierData, with no mapping; of a filter of an iteration its arrow. -1 if none.
	int32 Element = -1;

	// A node of the tree, -1 where it is not analyzed: every definition but the filter of an iteration that defines nothing
	int32 ValueDomain = -1;

	// A node of the tree, -1 where it is not analyzed: an argument that names no member, or that has no value
	int32 Value = -1;
};
NESS_REFLECT_STRUCT(, FAnalyzedDefinition, void, Element, ValueDomain, Value);

// As CExprIf
struct FAnalyzedIf
{
	static constexpr bool bUsesPackedSerializer = true;

	// Nodes of the tree, which repeat the node's children. A clause is -1 of an `if` with none.
	int32 Condition = -1;
	int32 ThenClause = -1;
	int32 ElseClause = -1;

	// TODO: _bIsFilter, of the `if` a filter is made into, which no analysis sets: with the code that is generated of a `for`
};
NESS_REFLECT_STRUCT(, FAnalyzedIf, void, Condition, ThenClause, ElseClause);

// As CExprBreak
struct FAnalyzedBreak
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _AssociatedControlFlow, by the desugared node of what the `break` leaves; false as a null pointer
	bool bHasAssociatedControlFlow = false;
	VerseInc::SAstNodeId AssociatedControlFlow;
};
NESS_REFLECT_STRUCT(, FAnalyzedBreak, void, bHasAssociatedControlFlow, AssociatedControlFlow);

// As CExprBinaryAwaitOp: a CExprUpon or a CExprWhen
struct FAnalyzedBinaryAwait
{
	static constexpr bool bUsesPackedSerializer = true;

	// How many of the node's children are _DomainExprs, which are first; the rest are _RangeExprs
	int32 NumDomainExprs = 0;

	// TODO: _DomainScope: with the code that is generated of the node
};
NESS_REFLECT_STRUCT(, FAnalyzedBinaryAwait, void, NumDomainExprs);

// Whether a node of Type has an FAnalyzedIdentifier: the classes of CExprIdentifierBase that mean one definition
inline bool IsIdentifierNode(VerseInc::EAstNodeType Type)
{
	return Type == VerseInc::EAstNodeType::Identifier_Class || Type == VerseInc::EAstNodeType::Identifier_Module || Type == VerseInc::EAstNodeType::Identifier_ModuleAlias
		|| Type == VerseInc::EAstNodeType::Identifier_Enum || Type == VerseInc::EAstNodeType::Identifier_Data || Type == VerseInc::EAstNodeType::Identifier_TypeAlias
		|| Type == VerseInc::EAstNodeType::Identifier_TypeVariable || Type == VerseInc::EAstNodeType::Identifier_Function || Type == VerseInc::EAstNodeType::Literal_Enum
		|| Type == VerseInc::EAstNodeType::Identifier_Union || Type == VerseInc::EAstNodeType::Literal_UnionVariant;
}

// As CExprArchetypeInstantiation
struct FAnalyzedArchetypeInstantiation
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _bIsDynamicConcreteType: the archetype of a `concrete_subtype`, whose class is looked up at runtime
	bool bIsDynamicConcreteType = false;
};
NESS_REFLECT_STRUCT(, FAnalyzedArchetypeInstantiation, void, bIsDynamicConcreteType);

// As SAttribute of CAttributable::_Attributes of a node, once AnalyzeAttributes has analyzed it
struct FAnalyzedAttribute
{
	static constexpr bool bUsesPackedSerializer = true;

	// The node it is written on
	int32 Node = -1;

	// The class it is
	TQueryHandle<FDefinition> Class;
};
NESS_REFLECT_STRUCT(, FAnalyzedAttribute, void, Node, Class);

// Whether a node of Type has an FAnalyzedInvocation: CExprInvocation and its classes that a tree has
inline bool IsInvocationNode(VerseInc::EAstNodeType Type)
{
	return Type == VerseInc::EAstNodeType::Invoke_Invocation || Type == VerseInc::EAstNodeType::Invoke_UnaryArithmetic || Type == VerseInc::EAstNodeType::Invoke_BinaryArithmetic
		|| Type == VerseInc::EAstNodeType::Invoke_Comparison || Type == VerseInc::EAstNodeType::Invoke_QueryValue;
}

struct FAnalyzedExpression
{
	static constexpr bool bUsesPackedSerializer = true;

	// The member the Source ids are of
	TQueryHandle<FDesugaredMember> Member;

	// Children before their parent
	TOffsetArray<FAnalyzedNode> Nodes;

	// -1 of no tree. A node that is not reached from it is not in the tree: what an analysis made and then replaced.
	int32 Root = -1;

	TOffsetArray<int32> Children;

	// One array per class that adds fields, named as the members of the legacy class
	TOffsetArray<FAnalyzedNumber> Numbers;
	TOffsetArray<FAnalyzedInvokeType> InvokeTypes;
	TOffsetArray<FAnalyzedLogic> Logics;
	TOffsetArray<FAnalyzedTupleElement> TupleElements;
	TOffsetArray<FAnalyzedIdentifier> Identifiers;
	TOffsetArray<FInstantiatedTypeVariable> InstantiatedTypeVariables;
	TOffsetArray<FAnalyzedInvocation> Invocations;
	TOffsetArray<FAnalyzedAssignment> Assignments;

	// The nodes whose mapping is not that of their Source
	TOffsetArray<FAnalyzedVstNode> VstNodes;

	// The control scopes of the root, and the locals and the `using`s written in them and in the scope of the root
	TOffsetArray<FAnalyzedScope> Scopes;
	TOffsetArray<FCollectedLocal> Locals;
	TOffsetArray<FCollectedUsing> Usings;

	// One per local, as Locals
	TOffsetArray<FAnalyzedLocal> AnalyzedLocals;

	TOffsetArray<FUseBeforeLocal> UsesBeforeLocal;

	TOffsetArray<FAnalyzedDataDefinition> DataDefinitions;
	TOffsetArray<FAnalyzedDefinition> Definitions;
	TOffsetArray<FAnalyzedIf> Ifs;
	TOffsetArray<FAnalyzedBreak> Breaks;
	TOffsetArray<FAnalyzedIterationPairDefinition> IterationPairDefinitions;
	TOffsetArray<FAnalyzedArchetypeInstantiation> ArchetypeInstantiations;
	TOffsetArray<FAnalyzedBinaryAwait> BinaryAwaits;
	TOffsetArray<FAnalyzedOverloadedFunction> OverloadedFunctions;
	TOffsetArray<TQueryHandle<FDefinition>> FunctionOverloads;
	TOffsetArray<FAnalyzedFunctionDefinition> FunctionDefinitions;

	// The text of each string the analysis made, which no literal of the desugarer has
	TOffsetArray<FOffsetString> Strings;

	// The attributes of the nodes that have some
	TOffsetArray<FAnalyzedAttribute> Attributes;

	// TODO: the scope a node makes (_AssociatedScope of CExprCodeBlock and of the other nodes with one, LSA:11749-11753),
	// an index into Scopes on the node: with its first reader. CExprNewPointer::_LiveScope with it.
	// TODO: CExprPointerToReference::_bWritable, which the node's type has: the negative value type of one that is not
	// writable is `false`. With its first reader.

	// What a reader and the analysis go through, so that the arrays can change form: a getter for the fields of each class
	// that adds some, and beside it the adder that makes a node of the class. The analysis writes no array itself.

	TConstArrayView<int32> GetChildren(int32 Node) const
	{
		return MakeArrayView(Children).Mid(Nodes[Node].FirstChild, Nodes[Node].NumChildren);
	}

	// The desugared node Node is of. Opens the member.
	const VerseInc::CExpressionBase* GetSource(int32 Node) const;

	// The Vst node Node is mapped to where no node of the desugarer has it, null of any other node
	const SVstNodeRef* FindVstNode(int32 Node) const;

	// As GetMappedVstNode: null of a node with no mapping. Opens the member, or the Vst.
	const VerseLegacy::Verse::Vst::Node* GetMappedVstNode(int32 Node) const;

	// As SetNonReciprocalMappedVstNode with a Vst node that no node of the desugarer has
	void SetMappedVstNode(int32 Node, const SVstNodeRef& VstNode);

	// A node of a class that adds nothing, with the children given, which are in the tree already. Its effects are none.
	int32 AddAnalyzedNode(VerseInc::EAstNodeType Type, const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
		TConstArrayView<int32> ChildNodes = TConstArrayView<int32>());

	// As ReplaceMapping(Operand, New) of a node of Type around Operand, a node of the tree and the new node's one child: it
	// takes the place of Operand, so it has Operand's mapping and its effects
	int32 AddReplacingNode(VerseInc::EAstNodeType Type, const TQueryHandle<FType>& ResultType, int32 Operand);

	const FAnalyzedNumber& GetNumber(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Literal_Number);
		return Numbers[Nodes[Node].Data];
	}

	int32 AddNumber(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedNumber& Number);

	// What a literal says is what the desugarer made of it: the analysis sets its type alone, so the tree has no copy

	// As CExprChar::_CodePoint
	uint32 GetCodePoint(int32 Node) const;

	// As CExprString::_String
	uLang::CUTF8String GetString(int32 Node) const;

	// A string the analysis made, of String
	int32 AddString(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const uLang::CUTF8String& String);

	// As CExprPath::_Path
	const uLang::CUTF8String& GetPath(int32 Node) const;

	const FAnalyzedInvokeType& GetInvokeType(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Invoke_Type);
		return InvokeTypes[Nodes[Node].Data];
	}

	// The children are InvokeType's TypeAst, if it has one, and its Argument
	int32 AddInvokeType(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedInvokeType& InvokeType);

	const FAnalyzedLogic& GetLogic(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Literal_Logic);
		return Logics[Nodes[Node].Data];
	}

	int32 AddLogic(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedLogic& Logic);

	const FAnalyzedTupleElement& GetTupleElement(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Invoke_TupleElement);
		return TupleElements[Nodes[Node].Data];
	}

	// ChildNodes: the tuple, and then the index where one is written
	int32 AddTupleElement(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedTupleElement& TupleElement, TConstArrayView<int32> ChildNodes);

	// As CExprMakeOption. Operand: a node of the tree, the node's one child, -1 of the empty option.
	int32 AddMakeOption(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, int32 Operand);

	const FAnalyzedIdentifier& GetIdentifier(int32 Node) const
	{
		check(IsIdentifierNode(Nodes[Node].GetNodeType()));
		return Identifiers[Nodes[Node].Data];
	}
	FAnalyzedIdentifier& GetIdentifier(int32 Node)
	{
		check(IsIdentifierNode(Nodes[Node].GetNodeType()));
		return Identifiers[Nodes[Node].Data];
	}

	// A node of Type, a class IsIdentifierNode answers for. The child is Identifier's Context, if it has one.
	// TypeVariables: those of the identifier of a function, which Identifier does not say.
	int32 AddIdentifier(VerseInc::EAstNodeType Type, const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
		const FAnalyzedIdentifier& Identifier, TConstArrayView<FInstantiatedTypeVariable> TypeVariables = TConstArrayView<FInstantiatedTypeVariable>());

	TConstArrayView<FInstantiatedTypeVariable> GetInstantiatedTypeVariables(int32 Node) const
	{
		const FAnalyzedIdentifier& Identifier = GetIdentifier(Node);
		return MakeArrayView(InstantiatedTypeVariables).Mid(Identifier.FirstInstantiatedTypeVariable, Identifier.NumInstantiatedTypeVariables);
	}

	const FAnalyzedOverloadedFunction& GetOverloadedFunction(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Identifier_OverloadedFunction);
		return OverloadedFunctions[Nodes[Node].Data];
	}

	TConstArrayView<TQueryHandle<FDefinition>> GetFunctionOverloads(int32 Node) const
	{
		const FAnalyzedOverloadedFunction& Overloaded = GetOverloadedFunction(Node);
		return MakeArrayView(FunctionOverloads).Mid(Overloaded.FirstFunctionOverload, Overloaded.NumFunctionOverloads);
	}

	// As CExprIdentifierOverloadedFunction. Context: a node of the tree, the node's one child, or -1.
	int32 AddOverloadedFunction(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, int32 Context, TConstArrayView<TQueryHandle<FDefinition>> Overloads);

	// The row of Locals that Definition is, -1 if it is no local of the tree or one that is not made
	int32 FindLocal(const TQueryHandle<FDefinition>& Definition) const;

	// The locals written from FirstPosition to LastPosition are not made
	void SetLocalsNotMade(int32 FirstPosition, int32 LastPosition);

	// Scope, a scope of the tree, is none: what is written in it is of its parent
	void DissolveScope(int32 Scope);

	// As CreateNestedControlScope: a scope in Parent, a scope of the tree or -1, that the node Source makes
	int32 AddScope(int32 Parent, const VerseInc::SAstNodeId& Source);

	// As CreateFunction: the scope in Parent of Function, a local whose definition is the node Source
	int32 AddFunctionScope(int32 Parent, const VerseInc::SAstNodeId& Source, const TQueryHandle<FDefinition>& Function);

	// As CreateNestedTypeScope: the scope in Parent of the `type{..}` Source
	int32 AddTypeScope(int32 Parent, const VerseInc::SAstNodeId& Source);

	// The function whose scope Scope is or is in, the nearest: null of a scope that is in no function of the tree, and of -1
	TQueryHandle<FDefinition> FindEnclosingFunction(int32 Scope) const;

	// The scope of Function, a function written in the root, -1 if the tree has none
	int32 FindFunctionScope(const TQueryHandle<FDefinition>& Function) const;

	// The scope in Parent that the node Source makes, -1 if the tree has none
	int32 FindScope(int32 Parent, const VerseInc::SAstNodeId& Source) const;

	// As what CScope::ResolveDefinition finds of Name in the control scopes from Scope, a scope of the tree or -1, out to the
	// scope of the root: the rows of the locals of the name that are written in Scope or in a scope around it, the nearest
	// scope first, whatever the analysis has reached. bGenerated: Name is a generated symbol, which no other local has.
	TArray<int32> FindVisibleLocals(int32 Scope, const uLang::CUTF8StringView& Name, bool bGenerated = false) const;

	// As CreateDataDefinition in Scope, a scope of the tree or -1: the row of the local, which is written at Position
	int32 AddLocal(const TQueryHandle<FDefinition>& Definition, int32 Scope, int32 Position);

	// As SetType and SetNegativeType of the local's definition
	void SetLocalType(int32 Local, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& Type)
	{
		AnalyzedLocals[Local].NegativeType = NegativeType;
		AnalyzedLocals[Local].Type = Type;
	}

	// As SetResultType, of a node whose type is known after it is made
	void SetResultType(int32 Node, const TQueryHandle<FType>& ResultType)
	{
		Nodes[Node].ResultType = ResultType;
	}

	const FAnalyzedDataDefinition& GetDataDefinition(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Definition_Data);
		return DataDefinitions[Nodes[Node].Data];
	}

	// The children are DataDefinition's Element, its ValueDomain and its Value, each if it has one. The local of
	// DataDefinition has the node.
	int32 AddDataDefinition(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedDataDefinition& DataDefinition);

	const FAnalyzedIterationPairDefinition& GetIterationPairDefinition(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Definition_IterationPair);
		return IterationPairDefinitions[Nodes[Node].Data];
	}

	// The children are PairDefinition's Element, and its ValueDomain and its Value, each if it has one. The two locals of
	// PairDefinition have the node.
	int32 AddIterationPairDefinition(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
		const FAnalyzedIterationPairDefinition& PairDefinition);

	// As the ValueDomain of a CExprDefinition: the child of Node that is in type position, -1 of a node that has none
	int32 GetValueDomain(int32 Node) const;

	const FAnalyzedInvocation& GetInvocation(int32 Node) const
	{
		check(IsInvocationNode(Nodes[Node].GetNodeType()));
		return Invocations[Nodes[Node].Data];
	}

	// A node of Type, a class IsInvocationNode answers for. The children are Invocation's Callee and its Argument, each if it has one.
	int32 AddInvocation(VerseInc::EAstNodeType Type, const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
		const FAnalyzedInvocation& Invocation);

	const FAnalyzedAssignment& GetAssignment(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Assignment);
		return Assignments[Nodes[Node].Data];
	}

	// The children are Assignment's Lhs and its Rhs, if it has one
	int32 AddAssignment(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedAssignment& Assignment);

	const FAnalyzedDefinition& GetDefinition(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Definition);
		return Definitions[Nodes[Node].Data];
	}

	// The children are Definition's Element, its ValueDomain and its Value, each if it has one
	int32 AddDefinition(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedDefinition& Definition);

	// As CExprArchetypeInstantiation: the children are ClassAst, the name of the class, and then Arguments. The clause it is
	// made of has no expression left once it is analyzed (_BodyAst), and its tag and form are those of the macro call.
	// TODO: _AssociatedScope, with the first reader of it
	int32 AddArchetypeInstantiation(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, int32 ClassAst,
		TConstArrayView<int32> Arguments, const FAnalyzedArchetypeInstantiation& ArchetypeInstantiation);

	const FAnalyzedArchetypeInstantiation& GetArchetypeInstantiation(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation);
		return ArchetypeInstantiations[Nodes[Node].Data];
	}

	// As CExprArchetypeInstantiation::Arguments
	TConstArrayView<int32> GetArchetypeArguments(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation);
		return GetChildren(Node).RightChop(1);
	}

	const FAnalyzedIf& GetIf(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Flow_If);
		return Ifs[Nodes[Node].Data];
	}

	// The children are If's Condition, and its ThenClause and its ElseClause, each if it has one
	int32 AddIf(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedIf& If);

	const FAnalyzedBreak& GetBreak(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Flow_Break);
		return Breaks[Nodes[Node].Data];
	}

	int32 AddBreak(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedBreak& Break);

	bool IsBinaryAwait(int32 Node) const
	{
		return Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Concurrent_Upon || Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Concurrent_When;
	}

	const FAnalyzedBinaryAwait& GetBinaryAwait(int32 Node) const
	{
		check(IsBinaryAwait(Node));
		return BinaryAwaits[Nodes[Node].Data];
	}

	// A node of Type, Concurrent_Upon or Concurrent_When. The children are DomainExprs and then RangeExprs.
	int32 AddBinaryAwait(VerseInc::EAstNodeType Type, const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, TConstArrayView<int32> DomainExprs,
		TConstArrayView<int32> RangeExprs);

	const FAnalyzedFunctionDefinition& GetFunctionDefinition(int32 Node) const
	{
		check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Definition_Function);
		return FunctionDefinitions[Nodes[Node].Data];
	}

	// The children are FunctionDefinition's Element and its Value, if it has one. The local of FunctionDefinition has the node.
	int32 AddFunctionDefinition(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedFunctionDefinition& FunctionDefinition);

	// As CAttributable::HasAttributes and HasAttributeClass of Node
	bool HasAttributes(int32 Node) const;
	bool HasAttributeClass(int32 Node, const TQueryHandle<FDefinition>& Class) const;

	// An attribute of Node that is Class
	void AddAttribute(int32 Node, const TQueryHandle<FDefinition>& Class);

	// As CExpressionBase::CanFail, of the classes a tree has. UploadedAtFNVersion: as Package->_UploadedAtFNVersion.
	bool CanFail(int32 Node, uint32 UploadedAtFNVersion) const;

	// As CExpressionBase::DetermineInvokeTime, of the classes a tree has: bOutAsync is whether Node or a node under it is
	// async, as FindFirstAsyncSubExpr finds one. False if not handled: a node of a class that has no case here.
	[[nodiscard]] bool IsAsync(int32 Node, bool& bOutAsync) const;
};
NESS_REFLECT_STRUCT(, FAnalyzedExpression, void, Member, Nodes, Root, Children, Numbers, InvokeTypes, Logics, TupleElements, Identifiers, InstantiatedTypeVariables, Invocations, Assignments, VstNodes,
	Scopes, Locals, Usings, AnalyzedLocals, UsesBeforeLocal, DataDefinitions, Definitions, Ifs, Breaks, IterationPairDefinitions,
	ArchetypeInstantiations, BinaryAwaits, OverloadedFunctions, FunctionOverloads, Attributes, FunctionDefinitions, Strings);
