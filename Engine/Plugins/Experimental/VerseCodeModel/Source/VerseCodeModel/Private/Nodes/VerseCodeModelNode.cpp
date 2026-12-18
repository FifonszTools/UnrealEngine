// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelNode.h"

#include "Algo/Reverse.h"
#include "Misc/AssertionMacros.h"
#include "Misc/StringBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelScope.h"
#include "VerseCodeModel.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseCodeModelNode)

const TCHAR* LexToString(EVerseCodeModelNodeKind Kind)
{
	static_assert(static_cast<uint8>(EVerseCodeModelNodeKind::Count) == 36, "A node kind was added or removed: name it here.");

	switch (Kind)
	{
	case EVerseCodeModelNodeKind::Module: return TEXT("Module");
	case EVerseCodeModelNodeKind::Class: return TEXT("Class");
	case EVerseCodeModelNodeKind::Field: return TEXT("Field");
	case EVerseCodeModelNodeKind::Function: return TEXT("Function");
	case EVerseCodeModelNodeKind::BlockClause: return TEXT("BlockClause");
	case EVerseCodeModelNodeKind::Logic: return TEXT("Logic");
	case EVerseCodeModelNodeKind::Int: return TEXT("Int");
	case EVerseCodeModelNodeKind::Float: return TEXT("Float");
	case EVerseCodeModelNodeKind::Rational: return TEXT("Rational");
	case EVerseCodeModelNodeKind::String: return TEXT("String");
	case EVerseCodeModelNodeKind::Char8: return TEXT("Char8");
	case EVerseCodeModelNodeKind::Char32: return TEXT("Char32");
	case EVerseCodeModelNodeKind::Archetype: return TEXT("Archetype");
	case EVerseCodeModelNodeKind::Array: return TEXT("Array");
	case EVerseCodeModelNodeKind::Asset: return TEXT("Asset");
	case EVerseCodeModelNodeKind::Option: return TEXT("Option");
	case EVerseCodeModelNodeKind::Tuple: return TEXT("Tuple");
	case EVerseCodeModelNodeKind::Map: return TEXT("Map");
	case EVerseCodeModelNodeKind::Reference: return TEXT("Reference");
	case EVerseCodeModelNodeKind::Expression: return TEXT("Expression");
	case EVerseCodeModelNodeKind::Unsupported: return TEXT("Unsupported");
	case EVerseCodeModelNodeKind::UnknownDefault: return TEXT("UnknownDefault");
	case EVerseCodeModelNodeKind::Block: return TEXT("Block");
	case EVerseCodeModelNodeKind::If: return TEXT("If");
	case EVerseCodeModelNodeKind::Loop: return TEXT("Loop");
	case EVerseCodeModelNodeKind::Return: return TEXT("Return");
	case EVerseCodeModelNodeKind::Definition: return TEXT("Definition");
	case EVerseCodeModelNodeKind::Assignment: return TEXT("Assignment");
	case EVerseCodeModelNodeKind::Invocation: return TEXT("Invocation");
	case EVerseCodeModelNodeKind::ArchetypeExpr: return TEXT("ArchetypeExpr");
	case EVerseCodeModelNodeKind::Identifier: return TEXT("Identifier");
	case EVerseCodeModelNodeKind::Cast: return TEXT("Cast");
	case EVerseCodeModelNodeKind::Literal: return TEXT("Literal");
	case EVerseCodeModelNodeKind::ArrayExpr: return TEXT("ArrayExpr");
	case EVerseCodeModelNodeKind::Operator: return TEXT("Operator");
	case EVerseCodeModelNodeKind::Opaque: return TEXT("Opaque");
	default: return TEXT("Unknown");
	}
}

FString FVerseCodeModelNodeStep::ToString() const
{
	if (IsIndex())
	{
		return FString::FromInt(Index);
	}

	if (BlockClauseIndex != INDEX_NONE)
	{
		return FString::Printf(TEXT("%s[%d]"), *Slot.ToString(), BlockClauseIndex);
	}

	return Signature.IsEmpty() ? Slot.ToString() : Slot.ToString() + Signature;
}

bool FVerseCodeModelNodeStep::Matches(const FVerseCodeModelNodeStep& Query) const
{
	if (IsIndex() || Query.IsIndex())
	{
		return Index == Query.Index;
	}

	// A member spelled like an implied slot (`Value`) is a different step: the dotted string reaches the implied child
	// only through FindDescendant's descent, never by name.
	return bImplied == Query.bImplied
		&& BlockClauseIndex == Query.BlockClauseIndex
		&& Slot.IsEqual(Query.Slot, ENameCase::CaseSensitive)
		&& (!Query.OwnerTypeVersePath.IsValid() || OwnerTypeVersePath == Query.OwnerTypeVersePath)
		&& (Query.Signature.IsEmpty() || Signature == Query.Signature);
}

FString FVerseCodeModelNodePath::ToString() const
{
	TStringBuilder<128> Text;
	for (const FVerseCodeModelNodeStep& Step : Steps)
	{
		if (Step.bImplied)
		{
			continue;
		}

		if (Text.Len() > 0)
		{
			Text << TEXT('.');
		}

		Text << Step.ToString();
	}

	return Text.ToString();
}

TOptional<FVerseCodeModelNodePath> FVerseCodeModelNodePath::Parse(const UE::Core::FVersePath& RootVersePath, const FString& Text)
{
	if (!RootVersePath.IsValid())
	{
		return TOptional<FVerseCodeModelNodePath>();
	}

	FVerseCodeModelNodePath Path;
	Path.RootVersePath = RootVersePath;
	if (Text.IsEmpty())
	{
		return Path;
	}

	// Split on the dots outside brackets: a signature such as "(:(/Verse.org/Simulation:)agent)" has dots of its own.
	TArray<FString> Tokens;
	int32 Depth = 0;
	FString Token;
	for (const TCHAR Char : Text)
	{
		if (Char == TEXT('(') || Char == TEXT('[') || Char == TEXT('{'))
		{
			++Depth;
		}
		else if (Char == TEXT(')') || Char == TEXT(']') || Char == TEXT('}'))
		{
			--Depth;
		}

		if (Char == TEXT('.') && Depth == 0)
		{
			Tokens.Add(Token);
			Token.Reset();
		}
		else
		{
			Token.AppendChar(Char);
		}
	}
	if (Depth != 0)
	{
		return TOptional<FVerseCodeModelNodePath>();
	}
	Tokens.Add(Token);

	for (const FString& Step : Tokens)
	{
		if (Step.IsEmpty())
		{
			return TOptional<FVerseCodeModelNodePath>();
		}

		FVerseCodeModelNodeStep& Parsed = Path.Steps.AddDefaulted_GetRef();
		// A step led by a digit is an index, in the one spelling FVerseCodeModelArrayValue::GetElementIndex reads: "01"
		// names nothing, and no identifier starts with a digit to fall back on.
		if (FChar::IsDigit(Step[0]))
		{
			int32 Index = INDEX_NONE;
			if (!LexTryParseString(Index, *Step) || Index < 0 || FString::FromInt(Index) != Step)
			{
				return TOptional<FVerseCodeModelNodePath>();
			}
			Parsed.Index = Index;
			continue;
		}

		int32 OrdinalStart = INDEX_NONE;
		if (Step.FindChar(TEXT('['), OrdinalStart) && OrdinalStart > 0 && Step.EndsWith(TEXT("]")))
		{
			const FString OrdinalText = Step.Mid(OrdinalStart + 1, Step.Len() - OrdinalStart - 2);
			int32 Ordinal = INDEX_NONE;
			if (!Step.Left(OrdinalStart).Equals(UE::VerseCodeModel::Slots::BlockClause.Resolve().ToString(), ESearchCase::CaseSensitive)
				|| !LexTryParseString(Ordinal, *OrdinalText) || Ordinal < 0 || FString::FromInt(Ordinal) != OrdinalText)
			{
				return TOptional<FVerseCodeModelNodePath>();
			}
			Parsed.Slot = UE::VerseCodeModel::Slots::BlockClause;
			Parsed.BlockClauseIndex = Ordinal;
			continue;
		}

		int32 SignatureStart = INDEX_NONE;
		if (Step.FindChar(TEXT('('), SignatureStart) && SignatureStart > 0 && Step.EndsWith(TEXT(")")))
		{
			Parsed.Slot = FName(*Step.Left(SignatureStart));
			Parsed.Signature = Step.Mid(SignatureStart);
		}
		else
		{
			Parsed.Slot = FName(*Step);
		}
	}

	return Path;
}

const FVerseCodeModelNode* FVerseCodeModelNode::GetParentNode() const
{
	return Parent;
}

void FVerseCodeModelNode::GetChildNodes(TArray<FVerseCodeModelNode*>& OutChildren)
{
	// The children of a mutable node are mutable: the const overload is the one place a node lists them.
	TArray<const FVerseCodeModelNode*> Children;
	static_cast<const FVerseCodeModelNode*>(this)->GetChildNodes(Children);
	OutChildren.Reserve(OutChildren.Num() + Children.Num());
	for (const FVerseCodeModelNode* Child : Children)
	{
		OutChildren.Add(const_cast<FVerseCodeModelNode*>(Child));
	}
}

const FVerseCodeModelNode* FVerseCodeModelNode::FindChild(const FVerseCodeModelNodeStep& Step) const
{
	TArray<const FVerseCodeModelNode*> Children;
	GetChildNodes(Children);
	for (const FVerseCodeModelNode* Child : Children)
	{
		const TOptional<FVerseCodeModelNodeStep> ChildStep = GetStepTo(*Child);
		if (ChildStep.IsSet() && ChildStep->Matches(Step))
		{
			return Child;
		}
	}

	return nullptr;
}

FVerseCodeModelNode* FVerseCodeModelNode::FindMutableChild(const FVerseCodeModelNodeStep& Step)
{
	return const_cast<FVerseCodeModelNode*>(FindChild(Step));
}

const FVerseCodeModelScope* FVerseCodeModelNode::GetOwningScope() const
{
	for (const FVerseCodeModelNode* Node = this; Node != nullptr; Node = Node->GetParentNode())
	{
		if (const FVerseCodeModelScope* Scope = CastNode<FVerseCodeModelScope>(Node))
		{
			return Scope;
		}
	}

	return nullptr;
}

const FVerseCodeModelClass* FVerseCodeModelNode::GetOwningClass() const
{
	return CastNode<FVerseCodeModelClass>(GetOwningScope());
}

const FVerseCodeModel* FVerseCodeModelNode::GetCodeModel() const
{
	for (const FVerseCodeModelNode* Node = this; Node != nullptr; Node = Node->GetParentNode())
	{
		if (const FVerseCodeModel* CodeModel = Node->GetRootCodeModel())
		{
			return CodeModel;
		}
	}

	return nullptr;
}

FVerseCodeModel* FVerseCodeModelNode::GetMutableCodeModel()
{
	return const_cast<FVerseCodeModel*>(static_cast<const FVerseCodeModelNode*>(this)->GetCodeModel());
}

TOptional<FVerseCodeModelNodePath> FVerseCodeModelNode::GetNodePath() const
{
	FVerseCodeModelNodePath Path;
	for (const FVerseCodeModelNode* Node = this;;)
	{
		if (const UE::Core::FVersePath* Root = Node->GetRootVersePath())
		{
			Path.RootVersePath = *Root;
			Algo::Reverse(Path.Steps);
			return Path;
		}

		const FVerseCodeModelNode* ParentNode = Node->GetParentNode();
		if (ParentNode == nullptr)
		{
			return TOptional<FVerseCodeModelNodePath>();
		}

		TOptional<FVerseCodeModelNodeStep> Step = ParentNode->GetStepTo(*Node);
		if (!Step.IsSet())
		{
			// A parent may not answer for a child it still links: a function withholds a body tree its text moved on
			// from until the next read. Such a node has no path.
			return TOptional<FVerseCodeModelNodePath>();
		}

		Path.Steps.Add(MoveTemp(Step.GetValue()));
		Node = ParentNode;
	}
}

EVerseCodeModelVisit FVerseCodeModelNode::Visit(TFunctionRef<EVerseCodeModelVisit(const FVerseCodeModelNode&)> Visitor) const
{
	const EVerseCodeModelVisit Verdict = Visitor(*this);
	if (Verdict != EVerseCodeModelVisit::Continue)
	{
		return Verdict == EVerseCodeModelVisit::Stop ? EVerseCodeModelVisit::Stop : EVerseCodeModelVisit::Continue;
	}

	TArray<const FVerseCodeModelNode*> Children;
	GetChildNodes(Children);
	for (const FVerseCodeModelNode* Child : Children)
	{
		if (Child->Visit(Visitor) == EVerseCodeModelVisit::Stop)
		{
			return EVerseCodeModelVisit::Stop;
		}
	}

	return EVerseCodeModelVisit::Continue;
}

EVerseCodeModelVisit FVerseCodeModelNode::Visit(TFunctionRef<EVerseCodeModelVisit(FVerseCodeModelNode&)> Visitor)
{
	const EVerseCodeModelVisit Verdict = Visitor(*this);
	if (Verdict != EVerseCodeModelVisit::Continue)
	{
		return Verdict == EVerseCodeModelVisit::Stop ? EVerseCodeModelVisit::Stop : EVerseCodeModelVisit::Continue;
	}

	TArray<FVerseCodeModelNode*> Children;
	GetChildNodes(Children);
	for (FVerseCodeModelNode* Child : Children)
	{
		if (Child->Visit(Visitor) == EVerseCodeModelVisit::Stop)
		{
			return EVerseCodeModelVisit::Stop;
		}
	}

	return EVerseCodeModelVisit::Continue;
}

void FVerseCodeModelNode::SetParentNode(FVerseCodeModelNode& Child, const FVerseCodeModelNode* InParent)
{
	// A node held twice would answer to two paths; the second parent wins, loudly.
	ensureMsgf(InParent == nullptr || Child.Parent == nullptr || Child.Parent == InParent,
		TEXT("A '%s' node is already held by a '%s' node."), LexToString(Child.GetNodeKind()), LexToString(Child.Parent->GetNodeKind()));

	Child.Parent = InParent;
}

const FVerseCodeModelNode* FVerseCodeModelNode::FindDescendant(const FVerseCodeModelNodePath& Path) const
{
	// Resolved from the path's own root rather than from this node, so that a path need not start here: only the model
	// resolves a Verse path, and the node found is then checked to be under this one.
	const FVerseCodeModel* CodeModel = GetCodeModel();
	if (CodeModel == nullptr)
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelNode> Root = CodeModel->FindDefinition(Path.RootVersePath).Pin();
	const FVerseCodeModelNode* Node = Root.Get();

	// A walk through this node counts as well as being under it: a step from a class reaches an inherited member, whose
	// node is the supertype's, so the class the path starts at is never among that node's ancestors.
	bool bWalkedThroughThis = Node == this;
	for (const FVerseCodeModelNodeStep& Step : Path.Steps)
	{
		if (Node == nullptr)
		{
			return nullptr;
		}

		const FVerseCodeModelNode* Next = Node->FindChild(Step);
		if (Next == nullptr)
		{
			// The string form leaves an implied slot out, so the step may name a child of the implied child.
			TArray<const FVerseCodeModelNode*> Children;
			Node->GetChildNodes(Children);
			for (const FVerseCodeModelNode* Child : Children)
			{
				const TOptional<FVerseCodeModelNodeStep> ChildStep = Node->GetStepTo(*Child);
				if (ChildStep.IsSet() && ChildStep->bImplied)
				{
					bWalkedThroughThis |= Child == this;
					Next = Child->FindChild(Step);
					break;
				}
			}
		}

		Node = Next;
		bWalkedThroughThis |= Node == this;
	}

	if (Node == nullptr)
	{
		return nullptr;
	}

	if (bWalkedThroughThis)
	{
		return Node;
	}

	for (const FVerseCodeModelNode* Ancestor = Node; Ancestor != nullptr; Ancestor = Ancestor->GetParentNode())
	{
		if (Ancestor == this)
		{
			return Node;
		}
	}

	return nullptr;
}

FVerseCodeModelNode* FVerseCodeModelNode::FindMutableDescendant(const FVerseCodeModelNodePath& Path)
{
	return const_cast<FVerseCodeModelNode*>(FindDescendant(Path));
}
