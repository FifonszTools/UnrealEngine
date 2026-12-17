// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/AnalyzedExpression.h"

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/TypeQueries.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

const VerseInc::CExpressionBase* FAnalyzedExpression::GetSource(int32 Node) const
{
	return SAstNodeRef{Member, Nodes[Node].Source}.Get();
}

uint32 FAnalyzedExpression::GetCodePoint(int32 Node) const
{
	check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Literal_Char);
	return static_cast<const VerseInc::CExprChar&>(*GetSource(Node))._CodePoint;
}

uLang::CUTF8String FAnalyzedExpression::GetString(int32 Node) const
{
	check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Literal_String);
	return Nodes[Node].Data != -1 ? uLang::CUTF8String(Strings[Nodes[Node].Data]) : static_cast<const VerseInc::CExprString&>(*GetSource(Node))._String;
}

int32 FAnalyzedExpression::AddString(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const uLang::CUTF8String& String)
{
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Literal_String, Source, bMapped, ResultType);
	Nodes[Node].Data = Strings.Add(String);
	return Node;
}

const uLang::CUTF8String& FAnalyzedExpression::GetPath(int32 Node) const
{
	check(Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Literal_Path);
	return static_cast<const VerseInc::CExprPath&>(*GetSource(Node))._Path;
}

const SVstNodeRef* FAnalyzedExpression::FindVstNode(int32 Node) const
{
	const FAnalyzedVstNode* Found = VstNodes.FindByPredicate([Node](const FAnalyzedVstNode& Candidate) { return Candidate.Node == Node; });
	return Found != nullptr ? &Found->VstNode : nullptr;
}

const VerseLegacy::Verse::Vst::Node* FAnalyzedExpression::GetMappedVstNode(int32 Node) const
{
	if (!Nodes[Node].bMapped)
	{
		return nullptr;
	}
	const SVstNodeRef* VstNode = FindVstNode(Node);
	return VstNode != nullptr ? VstNode->Get() : GetSource(Node)->GetMappedVstNode().Get();
}

void FAnalyzedExpression::SetMappedVstNode(int32 Node, const SVstNodeRef& VstNode)
{
	check(FindVstNode(Node) == nullptr);
	Nodes[Node].bMapped = true;
	VstNodes.Add(FAnalyzedVstNode{Node, VstNode});
}

int32 FAnalyzedExpression::AddAnalyzedNode(VerseInc::EAstNodeType Type, const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
	TConstArrayView<int32> ChildNodes)
{
	FAnalyzedNode Node;
	Node.Type = static_cast<uint8>(Type);
	Node.Source = Source;
	Node.bMapped = bMapped;
	Node.ResultType = ResultType;
	Node.FirstChild = Children.Num();
	Node.NumChildren = ChildNodes.Num();
	Children.Append(ChildNodes);
	return Nodes.Add(MoveTemp(Node));
}

int32 FAnalyzedExpression::AddReplacingNode(VerseInc::EAstNodeType Type, const TQueryHandle<FType>& ResultType, int32 Operand)
{
	const VerseInc::SAstNodeId Source = Nodes[Operand].Source;
	const bool bMapped = Nodes[Operand].bMapped;
	const FEffectSet Effects = Nodes[Operand].Effects;
	const int32 Node = AddAnalyzedNode(Type, Source, bMapped, ResultType, MakeArrayView(&Operand, 1));
	Nodes[Node].Effects = Effects;
	return Node;
}

int32 FAnalyzedExpression::AddNumber(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedNumber& Number)
{
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Number, Source, bMapped, ResultType);
	Nodes[Node].Data = Numbers.Add(Number);
	return Node;
}

int32 FAnalyzedExpression::AddInvokeType(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedInvokeType& InvokeType)
{
	const int32 ChildNodes[] = {InvokeType.TypeAst, InvokeType.Argument};
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_Type, Source, bMapped, ResultType, MakeArrayView(ChildNodes).RightChop(InvokeType.TypeAst == -1 ? 1 : 0));
	Nodes[Node].Data = InvokeTypes.Add(InvokeType);
	return Node;
}

int32 FAnalyzedExpression::AddLogic(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedLogic& Logic)
{
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Literal_Logic, Source, bMapped, ResultType);
	Nodes[Node].Data = Logics.Add(Logic);
	return Node;
}

int32 FAnalyzedExpression::AddTupleElement(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedTupleElement& TupleElement,
	TConstArrayView<int32> ChildNodes)
{
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_TupleElement, Source, bMapped, ResultType, ChildNodes);
	Nodes[Node].Data = TupleElements.Add(TupleElement);
	return Node;
}

int32 FAnalyzedExpression::AddMakeOption(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, int32 Operand)
{
	return AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_MakeOption, Source, bMapped, ResultType, MakeArrayView(&Operand, Operand == -1 ? 0 : 1));
}

int32 FAnalyzedExpression::AddIdentifier(VerseInc::EAstNodeType Type, const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
	const FAnalyzedIdentifier& Identifier, TConstArrayView<FInstantiatedTypeVariable> TypeVariables)
{
	check(IsIdentifierNode(Type));
	const int32 Node = AddAnalyzedNode(Type, Source, bMapped, ResultType, MakeArrayView(&Identifier.Context, Identifier.Context == -1 ? 0 : 1));
	Nodes[Node].Data = Identifiers.Add(Identifier);
	Identifiers.Last().FirstInstantiatedTypeVariable = InstantiatedTypeVariables.Num();
	Identifiers.Last().NumInstantiatedTypeVariables = TypeVariables.Num();
	InstantiatedTypeVariables.Append(TypeVariables);
	return Node;
}

int32 FAnalyzedExpression::AddOverloadedFunction(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, int32 Context, TConstArrayView<TQueryHandle<FDefinition>> Overloads)
{
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_OverloadedFunction, Source, bMapped, ResultType, MakeArrayView(&Context, Context == -1 ? 0 : 1));
	Nodes[Node].Data = OverloadedFunctions.Add(FAnalyzedOverloadedFunction{FunctionOverloads.Num(), Overloads.Num(), Context});
	FunctionOverloads.Append(Overloads);
	return Node;
}

int32 FAnalyzedExpression::FindLocal(const TQueryHandle<FDefinition>& Definition) const
{
	const int32 Row = Locals.IndexOfByPredicate([&Definition](const FCollectedLocal& Local) { return Local.Definition == Definition; });
	return Row != -1 && AnalyzedLocals[Row].bNotMade ? -1 : Row;
}

void FAnalyzedExpression::SetLocalsNotMade(int32 FirstPosition, int32 LastPosition)
{
	for (int32 Row = 0; Row < Locals.Num(); ++Row)
	{
		if (Locals[Row].Position >= FirstPosition && Locals[Row].Position <= LastPosition)
		{
			check(AnalyzedLocals[Row].Node == -1);
			AnalyzedLocals[Row].bNotMade = true;
		}
	}
}

void FAnalyzedExpression::DissolveScope(int32 Scope)
{
	const int32 Parent = Scopes[Scope].Parent;
	for (FCollectedLocal& Local : Locals)
	{
		if (Local.Scope == Scope)
		{
			Local.Scope = Parent;
		}
	}
	for (FCollectedUsing& Using : Usings)
	{
		if (Using.Scope == Scope)
		{
			Using.Scope = Parent;
		}
	}
	for (FAnalyzedScope& Child : Scopes)
	{
		if (Child.Parent == Scope)
		{
			Child.Parent = Parent;
		}
	}
}

int32 FAnalyzedExpression::AddScope(int32 Parent, const VerseInc::SAstNodeId& Source)
{
	return Scopes.Add(FAnalyzedScope{Parent, Source});
}

int32 FAnalyzedExpression::AddFunctionScope(int32 Parent, const VerseInc::SAstNodeId& Source, const TQueryHandle<FDefinition>& Function)
{
	return Scopes.Add(FAnalyzedScope{Parent, Source, Function});
}

int32 FAnalyzedExpression::AddTypeScope(int32 Parent, const VerseInc::SAstNodeId& Source)
{
	FAnalyzedScope Scope{Parent, Source};
	Scope.bType = true;
	return Scopes.Add(Scope);
}

TQueryHandle<FDefinition> FAnalyzedExpression::FindEnclosingFunction(int32 Scope) const
{
	for (; Scope != -1; Scope = Scopes[Scope].Parent)
	{
		if (!Scopes[Scope].Function.Identity.IsZero())
		{
			return Scopes[Scope].Function;
		}
	}
	return TQueryHandle<FDefinition>();
}

int32 FAnalyzedExpression::FindFunctionScope(const TQueryHandle<FDefinition>& Function) const
{
	return Scopes.IndexOfByPredicate([&Function](const FAnalyzedScope& Scope) { return Scope.Function == Function; });
}

int32 FAnalyzedExpression::FindScope(int32 Parent, const VerseInc::SAstNodeId& Source) const
{
	return Scopes.IndexOfByPredicate([Parent, &Source](const FAnalyzedScope& Scope) { return Scope.Parent == Parent && Scope.Source.Hash == Source.Hash; });
}

TArray<int32> FAnalyzedExpression::FindVisibleLocals(int32 Scope, const uLang::CUTF8StringView& Name, bool bGenerated) const
{
	TArray<int32> Rows;
	for (int32 Step = Scope;; Step = Scopes[Step].Parent)
	{
		for (int32 Row = 0; Row < Locals.Num(); ++Row)
		{
			const FCollectedLocal& Local = Locals[Row];
			if (Local.Scope == Step && !AnalyzedLocals[Row].bNotMade && Local.Definition.Get()->Name.ToStringView() == Name && IsGeneratedLocal(*Local.Definition.Get()) == bGenerated)
			{
				Rows.Add(Row);
			}
		}
		if (Step == -1)
		{
			break;
		}
	}
	return Rows;
}

int32 FAnalyzedExpression::AddLocal(const TQueryHandle<FDefinition>& Definition, int32 Scope, int32 Position)
{
	FCollectedLocal Local;
	Local.Definition = Definition;
	Local.Scope = Scope;
	Local.Position = Position;
	AnalyzedLocals.AddDefaulted();
	return Locals.Add(MoveTemp(Local));
}

int32 FAnalyzedExpression::AddDataDefinition(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedDataDefinition& DataDefinition)
{
	TArray<int32, TInlineAllocator<3>> ChildNodes;
	if (DataDefinition.Element != -1)
	{
		ChildNodes.Add(DataDefinition.Element);
	}
	if (DataDefinition.ValueDomain != -1)
	{
		ChildNodes.Add(DataDefinition.ValueDomain);
	}
	if (DataDefinition.Value != -1)
	{
		ChildNodes.Add(DataDefinition.Value);
	}
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Definition_Data, Source, bMapped, ResultType, ChildNodes);
	Nodes[Node].Data = DataDefinitions.Add(DataDefinition);
	AnalyzedLocals[FindLocal(DataDefinition.Definition)].Node = Node;
	return Node;
}

int32 FAnalyzedExpression::AddFunctionDefinition(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
	const FAnalyzedFunctionDefinition& FunctionDefinition)
{
	TArray<int32, TInlineAllocator<2>> ChildNodes;
	ChildNodes.Add(FunctionDefinition.Element);
	if (FunctionDefinition.Value != -1)
	{
		ChildNodes.Add(FunctionDefinition.Value);
	}
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Definition_Function, Source, bMapped, ResultType, ChildNodes);
	Nodes[Node].Data = FunctionDefinitions.Add(FunctionDefinition);
	AnalyzedLocals[FindLocal(FunctionDefinition.Function)].Node = Node;
	return Node;
}

int32 FAnalyzedExpression::AddIterationPairDefinition(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
	const FAnalyzedIterationPairDefinition& PairDefinition)
{
	TArray<int32, TInlineAllocator<3>> ChildNodes;
	ChildNodes.Add(PairDefinition.Element);
	if (PairDefinition.ValueDomain != -1)
	{
		ChildNodes.Add(PairDefinition.ValueDomain);
	}
	if (PairDefinition.Value != -1)
	{
		ChildNodes.Add(PairDefinition.Value);
	}
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Definition_IterationPair, Source, bMapped, ResultType, ChildNodes);
	Nodes[Node].Data = IterationPairDefinitions.Add(PairDefinition);
	AnalyzedLocals[FindLocal(PairDefinition.KeyDefinition)].Node = Node;
	AnalyzedLocals[FindLocal(PairDefinition.ValueDefinition)].Node = Node;
	return Node;
}

int32 FAnalyzedExpression::GetValueDomain(int32 Node) const
{
	const VerseInc::EAstNodeType Type = Nodes[Node].GetNodeType();
	if (Type == VerseInc::EAstNodeType::Definition_Data)
	{
		return DataDefinitions[Nodes[Node].Data].ValueDomain;
	}
	if (Type == VerseInc::EAstNodeType::Definition_IterationPair)
	{
		return IterationPairDefinitions[Nodes[Node].Data].ValueDomain;
	}
	if (Type == VerseInc::EAstNodeType::Definition)
	{
		return Definitions[Nodes[Node].Data].ValueDomain;
	}
	return -1;
}

int32 FAnalyzedExpression::AddInvocation(VerseInc::EAstNodeType Type, const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
	const FAnalyzedInvocation& Invocation)
{
	check(IsInvocationNode(Type));
	const int32 ChildNodes[] = {Invocation.Callee, Invocation.Argument};
	const int32 Node = AddAnalyzedNode(Type, Source, bMapped, ResultType,
		MakeArrayView(ChildNodes).LeftChop(Invocation.Argument == -1 ? 1 : 0).RightChop(Invocation.Callee == -1 ? 1 : 0));
	Nodes[Node].Data = Invocations.Add(Invocation);
	return Node;
}

int32 FAnalyzedExpression::AddAssignment(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedAssignment& Assignment)
{
	const int32 ChildNodes[] = {Assignment.Lhs, Assignment.Rhs};
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Assignment, Source, bMapped, ResultType, MakeArrayView(ChildNodes).LeftChop(Assignment.Rhs == -1 ? 1 : 0));
	Nodes[Node].Data = Assignments.Add(Assignment);
	return Node;
}

int32 FAnalyzedExpression::AddDefinition(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedDefinition& Definition)
{
	TArray<int32, TInlineAllocator<3>> ChildNodes;
	for (const int32 Child : {Definition.Element, Definition.ValueDomain, Definition.Value})
	{
		if (Child != -1)
		{
			ChildNodes.Add(Child);
		}
	}
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Definition, Source, bMapped, ResultType, ChildNodes);
	Nodes[Node].Data = Definitions.Add(Definition);
	return Node;
}

int32 FAnalyzedExpression::AddArchetypeInstantiation(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, int32 ClassAst,
	TConstArrayView<int32> Arguments, const FAnalyzedArchetypeInstantiation& ArchetypeInstantiation)
{
	TArray<int32, TInlineAllocator<8>> ChildNodes;
	ChildNodes.Add(ClassAst);
	ChildNodes.Append(Arguments);
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation, Source, bMapped, ResultType, ChildNodes);
	Nodes[Node].Data = ArchetypeInstantiations.Add(ArchetypeInstantiation);
	return Node;
}

int32 FAnalyzedExpression::AddIf(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedIf& If)
{
	TArray<int32, TInlineAllocator<3>> ChildNodes;
	ChildNodes.Add(If.Condition);
	if (If.ThenClause != -1)
	{
		ChildNodes.Add(If.ThenClause);
	}
	if (If.ElseClause != -1)
	{
		ChildNodes.Add(If.ElseClause);
	}
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Flow_If, Source, bMapped, ResultType, ChildNodes);
	Nodes[Node].Data = Ifs.Add(If);
	return Node;
}

int32 FAnalyzedExpression::AddBreak(const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType, const FAnalyzedBreak& Break)
{
	const int32 Node = AddAnalyzedNode(VerseInc::EAstNodeType::Flow_Break, Source, bMapped, ResultType);
	Nodes[Node].Data = Breaks.Add(Break);
	return Node;
}

int32 FAnalyzedExpression::AddBinaryAwait(VerseInc::EAstNodeType Type, const VerseInc::SAstNodeId& Source, bool bMapped, const TQueryHandle<FType>& ResultType,
	TConstArrayView<int32> DomainExprs, TConstArrayView<int32> RangeExprs)
{
	TArray<int32, TInlineAllocator<8>> ChildNodes;
	ChildNodes.Append(DomainExprs);
	ChildNodes.Append(RangeExprs);
	const int32 Node = AddAnalyzedNode(Type, Source, bMapped, ResultType, ChildNodes);
	Nodes[Node].Data = BinaryAwaits.Add(FAnalyzedBinaryAwait{DomainExprs.Num()});
	return Node;
}

bool FAnalyzedExpression::HasAttributes(int32 Node) const
{
	return Attributes.ContainsByPredicate([Node](const FAnalyzedAttribute& Attribute) { return Attribute.Node == Node; });
}

bool FAnalyzedExpression::HasAttributeClass(int32 Node, const TQueryHandle<FDefinition>& Class) const
{
	return Attributes.ContainsByPredicate([Node, &Class](const FAnalyzedAttribute& Attribute) { return Attribute.Node == Node && Attribute.Class == Class; });
}

void FAnalyzedExpression::AddAttribute(int32 Node, const TQueryHandle<FDefinition>& Class)
{
	Attributes.Add(FAnalyzedAttribute{Node, Class});
}

bool FAnalyzedExpression::CanFail(int32 Node, uint32 UploadedAtFNVersion) const
{
	const auto AnyChildCanFail = [this, Node, UploadedAtFNVersion]()
	{
		for (const int32 Child : GetChildren(Node))
		{
			if (CanFail(Child, UploadedAtFNVersion))
			{
				return true;
			}
		}
		return false;
	};

	const VerseInc::EAstNodeType Type = Nodes[Node].GetNodeType();
	if (Type == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		// As CExprUnaryArithmetic::CanFail
		return false;
	}
	if (IsInvocationNode(Type))
	{
		// The call may fail if the invocation itself, the callee or the argument may fail
		const TQueryHandle<FType>& CalleeType = GetInvocation(Node).ResolvedCalleeType;
		return (!CalleeType.IsNullOrEmpty() && GetNormalType(CalleeType).Get()->As<FFunctionType>()->Effects[EVerseEffect::Decides]) || AnyChildCanFail();
	}
	if (Type == VerseInc::EAstNodeType::Definition_Data)
	{
		const int32 Value = GetDataDefinition(Node).Value;
		return Value != -1 && CanFail(Value, UploadedAtFNVersion);
	}
	if (Type == VerseInc::EAstNodeType::Definition_Function)
	{
		// As CExprDefinition::CanFail, which a CExprFunctionDefinition is: the value
		const int32 Value = GetFunctionDefinition(Node).Value;
		return Value != -1 && CanFail(Value, UploadedAtFNVersion);
	}
	if (Type == VerseInc::EAstNodeType::Definition_IterationPair)
	{
		// As CExprDefinition::CanFail: the value, and not what is iterated
		const int32 Value = GetIterationPairDefinition(Node).Value;
		return Value != -1 && CanFail(Value, UploadedAtFNVersion);
	}
	if (Type == VerseInc::EAstNodeType::Flow_Iteration)
	{
		// As CExprIteration::CanFail: the body, and no filter
		return CanFail(GetChildren(Node)[1], UploadedAtFNVersion);
	}
	if (Type == VerseInc::EAstNodeType::Flow_First)
	{
		// As CExprFirst::CanFail: first fails when its domain turns out to be empty, no matter what its clauses do. Below
		// that upload version, where its filters or its body can.
		return VerseLegacy::VerseFN::UploadedAtFNVersion::FirstIsAlwaysFallible(UploadedAtFNVersion) || AnyChildCanFail();
	}
	if (Type == VerseInc::EAstNodeType::Invoke_Type)
	{
		const FAnalyzedInvokeType& InvokeType = GetInvokeType(Node);
		return InvokeType.bIsFallible || CanFail(InvokeType.Argument, UploadedAtFNVersion);
	}
	if (Type == VerseInc::EAstNodeType::Invoke_ShortCircuitAnd || Type == VerseInc::EAstNodeType::Invoke_LogicalNot)
	{
		// As CExprShortCircuitAnd::CanFail and CExprLogicalNot::CanFail
		return true;
	}
	if (Type == VerseInc::EAstNodeType::Invoke_ShortCircuitOr)
	{
		// As CExprShortCircuitOr::CanFail: its right side
		return CanFail(GetChildren(Node)[1], UploadedAtFNVersion);
	}
	if (Type == VerseInc::EAstNodeType::Definition)
	{
		const int32 Value = GetDefinition(Node).Value;
		return Value != -1 && CanFail(Value, UploadedAtFNVersion);
	}
	if (Type == VerseInc::EAstNodeType::Invoke_TupleElement)
	{
		// As CExprTupleElement::CanFail (LegacyExpression.cpp:551-558): the tuple or the index
		return VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceTupleElementExprFallibility(UploadedAtFNVersion) && AnyChildCanFail();
	}
	if (Type == VerseInc::EAstNodeType::Invoke_MakeMap)
	{
		// As CExprMakeMap::CanFail: the key or the value of a pair, which the CExprFunctionLiteral does not say
		for (const int32 Pair : GetChildren(Node))
		{
			for (const int32 KeyOrValue : GetChildren(Pair))
			{
				if (CanFail(KeyOrValue, UploadedAtFNVersion))
				{
					return true;
				}
			}
		}
		return false;
	}
	if (Type == VerseInc::EAstNodeType::Flow_If)
	{
		// As CExprIf::CanFail: either clause, and not the condition
		const FAnalyzedIf& If = GetIf(Node);
		return (If.ThenClause != -1 && CanFail(If.ThenClause, UploadedAtFNVersion)) || (If.ElseClause != -1 && CanFail(If.ElseClause, UploadedAtFNVersion));
	}
	if (Type == VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation)
	{
		// Its arguments, and not the name of the class
		for (const int32 Argument : GetArchetypeArguments(Node))
		{
			if (CanFail(Argument, UploadedAtFNVersion))
			{
				return true;
			}
		}
		return false;
	}

	// A tuple, an array, a code block, a `let` and a `batch`: a sub-expression. An identifier: its context. A read, a reference, a
	// pointer, `var`, `live` and `set`: its operand. An assignment and a range: either side. A `return`: its result. A
	// `loop`: its body. A named value: its value. A `sync`, a `rush` and a `race`: a sub-expression. A union value: its tag
	// or its payload. The payload and the tag of a union value: the value. Each has no other child. A `defer`, a `break`,
	// a `spawn`, a `branch`, a `profile`, a CExprMakeOption and a CExprArrow cannot fail.
	return Type == VerseInc::EAstNodeType::Concurrent_Sync || Type == VerseInc::EAstNodeType::Concurrent_Rush || Type == VerseInc::EAstNodeType::Concurrent_Race
		|| Type == VerseInc::EAstNodeType::Invoke_MakeTuple || Type == VerseInc::EAstNodeType::Invoke_MakeArray || Type == VerseInc::EAstNodeType::Flow_CodeBlock || IsIdentifierNode(Type)
		|| Type == VerseInc::EAstNodeType::Identifier_OverloadedFunction
		|| Type == VerseInc::EAstNodeType::Invoke_MakeNamed || Type == VerseInc::EAstNodeType::Invoke_MakeUnion
		|| Type == VerseInc::EAstNodeType::Invoke_UnionPayload || Type == VerseInc::EAstNodeType::Invoke_UnionTag
		|| Type == VerseInc::EAstNodeType::Flow_Return || Type == VerseInc::EAstNodeType::Flow_Loop || Type == VerseInc::EAstNodeType::Invoke_MakeRange
		|| Type == VerseInc::EAstNodeType::Invoke_PointerToReference || Type == VerseInc::EAstNodeType::Invoke_ReferenceToValue || Type == VerseInc::EAstNodeType::Invoke_NewPointer
		|| Type == VerseInc::EAstNodeType::Definition_Var || Type == VerseInc::EAstNodeType::Invoke_Set || Type == VerseInc::EAstNodeType::Assignment
		|| Type == VerseInc::EAstNodeType::Definition_Live || Type == VerseInc::EAstNodeType::Concurrent_Batch || Type == VerseInc::EAstNodeType::Flow_Let
		? AnyChildCanFail()
		: false;
}

bool FAnalyzedExpression::IsAsync(int32 Node, bool& bOutAsync) const
{
	const auto AnyChildIsAsync = [this, &bOutAsync](TConstArrayView<int32> ChildNodes)
	{
		for (const int32 Child : ChildNodes)
		{
			if (!IsAsync(Child, bOutAsync))
			{
				return false;
			}
			if (bOutAsync)
			{
				break;
			}
		}
		return true;
	};

	bOutAsync = false;
	const VerseInc::EAstNodeType Type = Nodes[Node].GetNodeType();
	switch (Type)
	{
	case VerseInc::EAstNodeType::Error_:
	case VerseInc::EAstNodeType::External:
	case VerseInc::EAstNodeType::Literal_Logic:
	case VerseInc::EAstNodeType::Literal_Number:
	case VerseInc::EAstNodeType::Literal_Char:
	case VerseInc::EAstNodeType::Literal_String:
	case VerseInc::EAstNodeType::Literal_Path:
	case VerseInc::EAstNodeType::MacroCall:
	case VerseInc::EAstNodeType::Definition_ScopedAccessLevel:
	case VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation:
	case VerseInc::EAstNodeType::Flow_Break:
	case VerseInc::EAstNodeType::Invoke_MakeRange:
	case VerseInc::EAstNodeType::Invoke_Arrow:
	case VerseInc::EAstNodeType::Invoke_MakeUnion:
	case VerseInc::EAstNodeType::Invoke_UnionPayload:
	case VerseInc::EAstNodeType::Invoke_UnionTag:
	case VerseInc::EAstNodeType::Invoke_TupleType:
	case VerseInc::EAstNodeType::Concurrent_Branch:
	case VerseInc::EAstNodeType::Concurrent_Spawn:
	case VerseInc::EAstNodeType::Literal_Function:
	case VerseInc::EAstNodeType::Definition_Using:
	case VerseInc::EAstNodeType::Placeholder_:
	case VerseInc::EAstNodeType::Literal_Type:
		// As CExpressionBase::FindFirstAsyncSubExpr, CExprTypeFormer's and CExprSubBlockBase's: none, whatever is under
		// the node. A CExprFunctionLiteral, the pair of a `map{..}`, has the first of them.
		return true;
	case VerseInc::EAstNodeType::Concurrent_Sync:
	case VerseInc::EAstNodeType::Concurrent_Rush:
	case VerseInc::EAstNodeType::Concurrent_Race:
		// As CExprConcurrentBlockBase::FindFirstAsyncSubExpr: the node itself
		bOutAsync = true;
		return true;
	case VerseInc::EAstNodeType::Flow_ProfileBlock:
		// As CExprProfileBlock::FindFirstAsyncSubExpr: its body, the last child, and not its tag
		return IsAsync(GetChildren(Node).Last(), bOutAsync);
	case VerseInc::EAstNodeType::Concurrent_Batch:
		// As CExprBatch::FindFirstAsyncSubExpr: none, whatever is under the node
		return true;
	case VerseInc::EAstNodeType::Concurrent_Await:
		// As CExprAwait::FindFirstAsyncSubExpr: the node itself
		bOutAsync = true;
		return true;
	case VerseInc::EAstNodeType::Concurrent_Upon:
	case VerseInc::EAstNodeType::Concurrent_When:
		// As CExprBinaryAwaitOp::FindFirstAsyncSubExpr: the first of its range expressions that has one
		return AnyChildIsAsync(GetChildren(Node).RightChop(GetBinaryAwait(Node).NumDomainExprs));
	case VerseInc::EAstNodeType::Invoke_MakeTuple:
	case VerseInc::EAstNodeType::Flow_CodeBlock:
	case VerseInc::EAstNodeType::Invoke_ShortCircuitAnd:
	case VerseInc::EAstNodeType::Invoke_ShortCircuitOr:
	case VerseInc::EAstNodeType::Invoke_LogicalNot:
	case VerseInc::EAstNodeType::Invoke_MakeOption:
	case VerseInc::EAstNodeType::Invoke_PointerToReference:
	case VerseInc::EAstNodeType::Invoke_ReferenceToValue:
	case VerseInc::EAstNodeType::Invoke_Set:
	case VerseInc::EAstNodeType::Definition_Var:
	case VerseInc::EAstNodeType::Invoke_NewPointer:
	case VerseInc::EAstNodeType::Invoke_MakeNamed:
	case VerseInc::EAstNodeType::Invoke_Type:
	case VerseInc::EAstNodeType::Assignment:
	case VerseInc::EAstNodeType::Flow_Return:
	case VerseInc::EAstNodeType::Flow_If:
	case VerseInc::EAstNodeType::Flow_Loop:
	case VerseInc::EAstNodeType::Flow_Defer:
	case VerseInc::EAstNodeType::Flow_Iteration:
	case VerseInc::EAstNodeType::Invoke_ArrayFormer:
	case VerseInc::EAstNodeType::Invoke_GeneratorFormer:
	case VerseInc::EAstNodeType::Invoke_MapFormer:
	case VerseInc::EAstNodeType::Invoke_OptionFormer:
	case VerseInc::EAstNodeType::Invoke_Subtype:
	case VerseInc::EAstNodeType::Flow_First:
	case VerseInc::EAstNodeType::Invoke_MakeArray:
	case VerseInc::EAstNodeType::Invoke_MakeMap:
	case VerseInc::EAstNodeType::Invoke_TupleElement:
	case VerseInc::EAstNodeType::Definition_Live:
	case VerseInc::EAstNodeType::Flow_Let:
		// The first of the node's children that has one, in their order. As CExprCompoundBase::FindFirstAsyncSubExpr, of
		// an array, of a map and of a `let`; as CExprTupleElement's: the tuple, then the index. As CExprIteration::FindFirstAsyncSubExpr
		// (LegacyExpression.cpp:808-823): the filters, the statements of its first child, and then the body. As
		// CExprUnaryTypeFormer's and CExprMapTypeFormer's: the type it is made of, the key before the value.
		return AnyChildIsAsync(GetChildren(Node));
	case VerseInc::EAstNodeType::Identifier_Unresolved:
	case VerseInc::EAstNodeType::Identifier_Class:
	case VerseInc::EAstNodeType::Identifier_Module:
	case VerseInc::EAstNodeType::Identifier_ModuleAlias:
	case VerseInc::EAstNodeType::Identifier_Enum:
	case VerseInc::EAstNodeType::Identifier_Data:
	case VerseInc::EAstNodeType::Identifier_TypeAlias:
	case VerseInc::EAstNodeType::Identifier_TypeVariable:
	case VerseInc::EAstNodeType::Identifier_Function:
	case VerseInc::EAstNodeType::Identifier_OverloadedFunction:
	case VerseInc::EAstNodeType::Identifier_Self:
	case VerseInc::EAstNodeType::Literal_Enum:
	case VerseInc::EAstNodeType::Identifier_Union:
	case VerseInc::EAstNodeType::Literal_UnionVariant:
		// As CExprIdentifierBase::FindFirstAsyncSubExpr: the context, the one child, and then the qualifier, which no tree
		// has. A qualifier that is analyzed is a path or names with no call among them, so it has none.
		return AnyChildIsAsync(GetChildren(Node));
	case VerseInc::EAstNodeType::Definition:
	{
		// As CExprDefinition::FindFirstAsyncSubExpr: the value alone
		const int32 Value = GetDefinition(Node).Value;
		return Value == -1 || IsAsync(Value, bOutAsync);
	}
	case VerseInc::EAstNodeType::Definition_Data:
	{
		const int32 Value = GetDataDefinition(Node).Value;
		return Value == -1 || IsAsync(Value, bOutAsync);
	}
	case VerseInc::EAstNodeType::Definition_IterationPair:
	{
		const int32 Value = GetIterationPairDefinition(Node).Value;
		return Value == -1 || IsAsync(Value, bOutAsync);
	}
	case VerseInc::EAstNodeType::Definition_Function:
	{
		const int32 Value = GetFunctionDefinition(Node).Value;
		return Value == -1 || IsAsync(Value, bOutAsync);
	}
	case VerseInc::EAstNodeType::Invoke_Invocation:
	case VerseInc::EAstNodeType::Invoke_UnaryArithmetic:
	case VerseInc::EAstNodeType::Invoke_BinaryArithmetic:
	case VerseInc::EAstNodeType::Invoke_Comparison:
	case VerseInc::EAstNodeType::Invoke_QueryValue:
	{
		// As CExprInvocation::FindFirstAsyncSubExpr: the callee, the argument, and then the call itself where what it calls
		// has `suspends`
		if (!AnyChildIsAsync(GetChildren(Node)))
		{
			return false;
		}
		const TQueryHandle<FType>& CalleeType = GetInvocation(Node).ResolvedCalleeType;
		bOutAsync = bOutAsync || (!CalleeType.IsNullOrEmpty() && GetNormalType(CalleeType).Get()->As<FFunctionType>()->Effects[EVerseEffect::Suspends]);
		return true;
	}
	case VerseInc::EAstNodeType::Noop_:
	case VerseInc::EAstNodeType::PathPlusSymbol:
	case VerseInc::EAstNodeType::Identifier_Local:
	case VerseInc::EAstNodeType::Identifier_BuiltInMacro:
	case VerseInc::EAstNodeType::Invoke_TypeTypeFormer:
	case VerseInc::EAstNodeType::Ir_AllOne:
	case VerseInc::EAstNodeType::Ir_For:
	case VerseInc::EAstNodeType::Ir_IteratedBody:
	case VerseInc::EAstNodeType::Ir_ArrayAdd:
	case VerseInc::EAstNodeType::Ir_MapAdd:
	case VerseInc::EAstNodeType::Ir_ArrayUnsafeCall:
	case VerseInc::EAstNodeType::Ir_ConvertToDynamic:
	case VerseInc::EAstNodeType::Ir_ConvertFromDynamic:
	case VerseInc::EAstNodeType::Ir_DataOfDynamic:
	case VerseInc::EAstNodeType::Concurrent_SyncIterated:
	case VerseInc::EAstNodeType::Concurrent_RushIterated:
	case VerseInc::EAstNodeType::Concurrent_RaceIterated:
	case VerseInc::EAstNodeType::Definition_Module:
	case VerseInc::EAstNodeType::Definition_Enum:
	case VerseInc::EAstNodeType::Definition_Union:
	case VerseInc::EAstNodeType::Definition_UnionVariant:
	case VerseInc::EAstNodeType::Definition_Class:
	case VerseInc::EAstNodeType::Definition_TypeAlias:
	case VerseInc::EAstNodeType::Definition_Import:
	case VerseInc::EAstNodeType::Definition_Where:
	case VerseInc::EAstNodeType::Context_Project:
	case VerseInc::EAstNodeType::Context_CompilationUnit:
	case VerseInc::EAstNodeType::Context_Package:
	default:
		// TODO: not handled
		return false;
	}
}
