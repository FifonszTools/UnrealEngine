// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Shapes/VerseShapeEdits.h"

#include "Internationalization/Internationalization.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Shapes/VerseCodeModelShapes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseEditScope.h"

#define LOCTEXT_NAMESPACE "VerseShapeEdits"

const FName FVerseShapeEditHooks::OverrideOnCreate(TEXT("OverrideOnCreate"));
const FName FVerseShapeEditHooks::ClearBareOverride(TEXT("ClearBareOverride"));
const FName FVerseShapeEditHooks::BlockClauseOnCreate(TEXT("BlockClauseOnCreate"));

namespace VerseShapeEditsPrivate
{

/** The function whose body the container is in: what parses the texts an edit writes. */
static const FVerseCodeModelFunction* FindOwningFunction(const FVerseCodeModelNode* Node)
{
	while (Node != nullptr && !Node->IsA<FVerseCodeModelFunction>())
	{
		Node = Node->GetParentNode();
	}
	return static_cast<const FVerseCodeModelFunction*>(Node);
}

/** The single function name Within spells, or NAME_None for a block under a body. */
static FName GetWithinFunctionName(const FVerseShape& Shape)
{
	FString Within = Shape.Within.TrimStartAndEnd();
	int32 Paren = INDEX_NONE;
	if (Within.FindChar(TEXT('('), Paren))
	{
		Within.LeftInline(Paren);
	}
	return Within.Contains(TEXT(".")) ? NAME_None : FName(Within);
}

static bool IsSuperCallOf(const FVerseCodeModelExpr* Statement, FName FunctionName)
{
	const FVerseCodeModelInvocationExpr* Call = CastNode<FVerseCodeModelInvocationExpr>(Statement);
	const FVerseCodeModelIdentifierExpr* Callee = Call != nullptr ? CastNode<FVerseCodeModelIdentifierExpr>(Call->GetCallee().Pin().Get()) : nullptr;
	return Callee != nullptr && Callee->GetName() == FunctionName && Callee->GetQualifier() == TEXT("super");
}

static FVerseShapeEditHook MakeOverrideOnCreate()
{
	FVerseShapeEditHook Hook;
	Hook.Description = TEXT("Create in a class that inherits the function Within names overrides the function first.");
	Hook.EnsureContainer = [](FVerseEditScope& Edit, const FVerseShapeEditContext& Context)
	{
		FVerseCodeModelClass* Class = Edit.GetMutableClass(Context.ClassVersePath);
		const FName FunctionName = GetWithinFunctionName(Context.Shape);
		return Class != nullptr && !FunctionName.IsNone() && Class->RequestFunctionOverride(FunctionName).IsValid();
	};
	return Hook;
}

static FVerseShapeEditHook MakeBlockClauseOnCreate()
{
	FVerseShapeEditHook Hook;
	Hook.Description = TEXT("Create in a class that lacks the block clause Within names adds it first, when it is the class's next one.");
	Hook.EnsureContainer = [](FVerseEditScope& Edit, const FVerseShapeEditContext& Context)
	{
		FVerseCodeModelClass* Class = Edit.GetMutableClass(Context.ClassVersePath);
		const TOptional<FVerseCodeModelNodePath> Path = Class != nullptr ? FVerseShapes::GetContainerPath(*Class, Context.Shape) : TOptional<FVerseCodeModelNodePath>();
		// Only the clause itself: a block under it is a statement's, which the hook has no text for.
		const bool bNextClause = Class != nullptr && Path.IsSet()
			&& Path->Steps.Num() == 1
			&& Path->Steps[0].Slot == UE::VerseCodeModel::Slots::BlockClause
			&& Path->Steps[0].BlockClauseIndex == Class->GetBlockClauses().Num();
		return bNextClause && Class->AddBlockClause(FString()).IsValid();
	};
	return Hook;
}

static FVerseShapeEditHook MakeClearBareOverride()
{
	FVerseShapeEditHook Hook;
	Hook.Description = TEXT("A removal that leaves an override with its super call alone clears the override.");
	Hook.AfterRemove = [](FVerseEditScope& Edit, const FVerseShapeEditContext& Context)
	{
		FVerseCodeModelClass* Class = Edit.GetMutableClass(Context.ClassVersePath);
		const FName FunctionName = GetWithinFunctionName(Context.Shape);
		const TSharedPtr<const FVerseCodeModelExpr> Container = Class != nullptr ? FVerseShapes::FindContainer(*Class, Context.Shape) : nullptr;
		const FVerseCodeModelFunction* Function = FindOwningFunction(Container.Get());
		if (Function == nullptr || !Function->GetOverriddenVersePath().IsValid() || Function->GetName() != FunctionName)
		{
			return;
		}

		// An override that only defers says nothing the inherited function does not.
		const TArray<TWeakPtr<const FVerseCodeModelExpr>> Rest = FVerseShapes::GetContainerItems(*Container);
		if (Rest.Num() == 1 && IsSuperCallOf(Rest[0].Pin().Get(), FunctionName))
		{
			Edit.Check(Class->ClearFunctionOverride(FunctionName).IsValid(), FText::Format(LOCTEXT("OverrideNotCleared", "'{0}' kept its bare override of {1}."), Context.ClassVersePath.AsText(), FText::FromName(FunctionName)));
		}
	};
	return Hook;
}

static TMap<FName, TSharedRef<const FVerseShapeEditHook>>& GetHookRegistry()
{
	static TMap<FName, TSharedRef<const FVerseShapeEditHook>> Registry = []
	{
		TMap<FName, TSharedRef<const FVerseShapeEditHook>> BuiltIn;
		BuiltIn.Add(FVerseShapeEditHooks::OverrideOnCreate, MakeShared<const FVerseShapeEditHook>(MakeOverrideOnCreate()));
		BuiltIn.Add(FVerseShapeEditHooks::BlockClauseOnCreate, MakeShared<const FVerseShapeEditHook>(MakeBlockClauseOnCreate()));
		BuiltIn.Add(FVerseShapeEditHooks::ClearBareOverride, MakeShared<const FVerseShapeEditHook>(MakeClearBareOverride()));
		return BuiltIn;
	}();
	return Registry;
}

enum class EHookPoint : uint8
{
	AfterWrite,
	AfterRemove
};

/** Runs the shape's hooks at Point, in the shape's order, until one fails the scope. */
static void RunHooks(FVerseEditScope& Edit, const FVerseShapeEditContext& Context, EHookPoint Point)
{
	for (const FName Id : Context.Shape.Hooks)
	{
		const TSharedPtr<const FVerseShapeEditHook> Hook = FVerseShapeEditHooks::Find(Id);
		if (!Hook.IsValid())
		{
			Edit.Fail(FText::Format(LOCTEXT("UnknownHook", "'{0}' names the hook '{1}', which nothing registered."), FText::FromName(Context.Shape.Name), FText::FromName(Id)));
			return;
		}
		const TFunction<void(FVerseEditScope&, const FVerseShapeEditContext&)>& Run = Point == EHookPoint::AfterWrite ? Hook->AfterWrite : Hook->AfterRemove;
		if (Run)
		{
			Run(Edit, Context);
		}
		if (Edit.HasFailed())
		{
			return;
		}
	}
}

/** Gives the container to a hook that can make it, for a class that has none. */
static bool EnsureContainer(FVerseEditScope& Edit, const FVerseShapeEditContext& Context)
{
	for (const FName Id : Context.Shape.Hooks)
	{
		const TSharedPtr<const FVerseShapeEditHook> Hook = FVerseShapeEditHooks::Find(Id);
		if (Hook.IsValid() && Hook->EnsureContainer && Hook->EnsureContainer(Edit, Context))
		{
			return true;
		}
	}
	return false;
}

static FVerseShapeEditResult Finish(const FVerseEditScope& Edit, FVerseShapeEditResult Result)
{
	Result.bOk = !Edit.HasFailed();
	if (!Result.bOk)
	{
		Result = FVerseShapeEditResult();
		Result.Refusal = Edit.GetRefusal();
	}
	return Result;
}

/** The class, read; null with the edit failed when the model holds no such class. */
static FVerseCodeModelClass* ReadClass(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, FVerseShapeRead& OutRead)
{
	FVerseCodeModelClass* Class = Edit.GetMutableClass(ClassVersePath);
	if (Class == nullptr)
	{
		Edit.Fail(FText::Format(LOCTEXT("NoClass", "'{0}' is not a class of the code model."), ClassVersePath.AsText()));
		return nullptr;
	}
	OutRead = FVerseShapes::Read(*Class, Shape);
	return Class;
}

/** The matched row at RowIndex; null with the edit failed for an opaque row or an index out of range. */
static const FVerseShapeRow* FindMatchedRow(FVerseEditScope& Edit, const FVerseShapeRead& Read, const FVerseShape& Shape, const UE::Core::FVersePath& ClassVersePath, int32 RowIndex)
{
	const FVerseShapeRow* Row = Read.Rows.IsValidIndex(RowIndex) ? &Read.Rows[RowIndex] : nullptr;
	if (Row == nullptr || Row->IsOpaque())
	{
		Edit.Fail(Row == nullptr
			? FText::Format(LOCTEXT("NoRow", "'{0}' has no statement {1} in {2} (it has {3})."), ClassVersePath.AsText(), RowIndex, FText::FromString(Shape.Within), Read.Rows.Num())
			: FText::Format(LOCTEXT("OpaqueRow", "Statement {0} of {1} in '{2}' is not a {3}: a shape edits only its own rows."), RowIndex, FText::FromString(Shape.Within), ClassVersePath.AsText(), FText::FromName(Shape.Name)));
		return nullptr;
	}
	return Row;
}

/** The list a container holds, edited alike: a block's statements, an array's elements or a call's arguments. */
struct FListAccess
{
	FVerseCodeModelBlockExpr* Block;
	FVerseCodeModelArrayExpr* Array;
	FVerseCodeModelInvocationExpr* Call;

	explicit FListAccess(FVerseCodeModelExpr* List)
		: Block(CastNode<FVerseCodeModelBlockExpr>(List))
		, Array(CastNode<FVerseCodeModelArrayExpr>(List))
		, Call(CastNode<FVerseCodeModelInvocationExpr>(List))
	{
	}

	bool IsValid() const { return Block != nullptr || Array != nullptr || Call != nullptr; }

	bool Insert(int32 Index, TSharedRef<FVerseCodeModelExpr> Item) const
	{
		return Block != nullptr ? Block->InsertStatement(Index, MoveTemp(Item))
			: Array != nullptr ? Array->InsertElement(Index, MoveTemp(Item))
			: Call != nullptr && Call->InsertArgument(Index, MoveTemp(Item));
	}

	bool Remove(int32 Index) const
	{
		return Block != nullptr ? Block->RemoveStatement(Index).IsValid()
			: Array != nullptr ? Array->RemoveElement(Index).IsValid()
			: Call != nullptr && Call->RemoveArgument(Index).IsValid();
	}

	bool Move(int32 From, int32 To) const
	{
		if (Block != nullptr)
		{
			return Block->MoveStatement(From, To);
		}
		if (Array != nullptr)
		{
			return Array->MoveElement(From, To);
		}
		// A call moves no argument of itself: the argument is taken out and put back where it goes.
		const TSharedPtr<FVerseCodeModelExpr> Argument = Call != nullptr ? Call->RemoveArgument(From) : nullptr;
		return Argument.IsValid() && Call->InsertArgument(To, Argument.ToSharedRef());
	}
};

/** The item at Index of the class's container, a statement or a member, or null. */
static TSharedPtr<const FVerseCodeModelNode> FindItem(const FVerseCodeModelClass& Class, const FVerseShape& Shape, int32 Index)
{
	const TArray<TWeakPtr<const FVerseCodeModelNode>> Items = FVerseShapes::GetItems(Class, Shape);
	return Items.IsValidIndex(Index) ? Items[Index].Pin() : nullptr;
}

/** The index of Item among the class's rows, or INDEX_NONE. */
static int32 IndexOfItem(const FVerseCodeModelClass& Class, const FVerseShape& Shape, const FVerseCodeModelNode& Item)
{
	const TArray<TWeakPtr<const FVerseCodeModelNode>> Items = FVerseShapes::GetItems(Class, Shape);
	return Items.IndexOfByPredicate([&Item](const TWeakPtr<const FVerseCodeModelNode>& Candidate) { return Candidate.Pin().Get() == &Item; });
}

/**
 * A member pattern's attribute written on the function: its name or its return type. The access level is read off
 * the declaration text, which SetAccess does not respell until a save, so it is not written here.
 */
static bool SetMemberAttribute(FVerseCodeModelClass& Class, FVerseCodeModelFunction& Function, FName Attribute, const FString& Value)
{
	using namespace UE::VerseCodeModel;

	if (Attribute == ShapeAttributes::Name)
	{
		return Class.RenameFunction(Function, FName(*Value)).bOk;
	}
	return ShapeAttributes::IsTypeAttribute(Attribute) && Function.SetReturnType(Value);
}

static FVerseCodeModelNodePath ParentOf(FVerseCodeModelNodePath Path)
{
	if (!Path.Steps.IsEmpty())
	{
		Path.Steps.Pop();
	}
	return Path;
}

static bool SetAttribute(FVerseCodeModelNode& Carrier, FName Attribute, const FString& Value)
{
	using namespace UE::VerseCodeModel;

	// A hole bound in several places carries its first use's attribute name, so a type is written as whichever type attribute the carrier has.
	if (FVerseCodeModelDefinitionExpr* Definition = CastNode<FVerseCodeModelDefinitionExpr>(&Carrier))
	{
		return Attribute == ShapeAttributes::Name ? Definition->SetName(FName(Value))
			: ShapeAttributes::IsTypeAttribute(Attribute) ? Definition->SetDeclaredTypeText(Value)
			: false;
	}
	if (FVerseCodeModelIdentifierExpr* Identifier = CastNode<FVerseCodeModelIdentifierExpr>(&Carrier))
	{
		return Attribute == ShapeAttributes::Name ? Identifier->SetName(FName(Value))
			: Attribute == ShapeAttributes::Qualifier ? Identifier->SetQualifier(Value)
			: false;
	}
	if (FVerseCodeModelOperatorExpr* Operator = CastNode<FVerseCodeModelOperatorExpr>(&Carrier))
	{
		return Attribute == ShapeAttributes::Operator && Operator->SetOperator(Value);
	}
	if (FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(&Carrier))
	{
		if (ShapeAttributes::IsTypeAttribute(Attribute))
		{
			return Archetype->SetTypeText(Value.TrimStartAndEnd());
		}
		const int32 Index = ShapeAttributes::ParseArgumentNameIndex(Attribute);
		return Index != INDEX_NONE && Index < Archetype->GetArgumentNum() && Archetype->SetArgumentName(Archetype->GetArgumentName(Index), FName(*Value.TrimStartAndEnd()));
	}
	if (FVerseCodeModelAssignmentExpr* Assignment = CastNode<FVerseCodeModelAssignmentExpr>(&Carrier))
	{
		return Attribute == ShapeAttributes::Operator && Assignment->SetOperator(Value);
	}
	return false;
}

/** Replaces the run of Count statements from Start with Replacement: the new ones go in before the old come out, last first. */
static bool ReplaceRun(FVerseCodeModelBlockExpr& Block, int32 Start, int32 Count, TArray<TSharedRef<FVerseCodeModelExpr>> Replacement)
{
	const int32 Added = Replacement.Num();
	if (Added > 0 && !Block.InsertStatements(Start, MoveTemp(Replacement)))
	{
		return false;
	}
	for (int32 Removed = 0; Removed < Count; ++Removed)
	{
		if (!Block.RemoveStatement(Start + Added + Count - 1 - Removed).IsValid())
		{
			return false;
		}
	}
	return true;
}

/** Replaces the run of Count items of an array literal or a call's arguments from Start with Replacement, as ReplaceRun does statements. */
static bool ReplaceListRun(FVerseCodeModelExpr& List, int32 Start, int32 Count, TArray<TSharedRef<FVerseCodeModelExpr>> Replacement)
{
	FVerseCodeModelArrayExpr* Array = CastNode<FVerseCodeModelArrayExpr>(&List);
	FVerseCodeModelInvocationExpr* Call = CastNode<FVerseCodeModelInvocationExpr>(&List);
	for (int32 Added = 0; Added < Replacement.Num(); ++Added)
	{
		const bool bInserted = Array != nullptr ? Array->InsertElement(Start + Added, Replacement[Added])
			: Call != nullptr && Call->InsertArgument(Start + Added, Replacement[Added]);
		if (!bInserted)
		{
			return false;
		}
	}
	for (int32 Removed = 0; Removed < Count; ++Removed)
	{
		const int32 Index = Start + Replacement.Num() + Count - 1 - Removed;
		const bool bRemoved = Array != nullptr ? Array->RemoveElement(Index).IsValid() : Call != nullptr && Call->RemoveArgument(Index).IsValid();
		if (!bRemoved)
		{
			return false;
		}
	}
	return Array != nullptr || Call != nullptr;
}

/** Writes Text where Binding is: every place a node or attribute hole bound, or the run a sequence hole bound. */
static void WriteBinding(FVerseEditScope& Edit, FVerseCodeModelClass& Class, const FVerseShapeBinding& Binding, const FVerseShapeHole& Hole, const FString& Text)
{
	const FText Refused = FText::Format(LOCTEXT("HoleRefused", "${0} did not take '{1}'."), FText::FromName(Binding.Hole), FText::FromString(Text));
	if (Hole.bSequence)
	{
		// One item per line, in a body or in a list alike.
		TArray<TSharedRef<FVerseCodeModelExpr>> Items;
		if (!Edit.Check(FVerseCodeModelExpr::ParseStatementsText(Text, Items), Refused))
		{
			return;
		}
		if (FVerseCodeModelBlockExpr* Block = Edit.FindMutableAs<FVerseCodeModelBlockExpr>(Binding.ListPath))
		{
			Edit.Check(ReplaceRun(*Block, Binding.ListStart, Binding.NodePaths.Num(), MoveTemp(Items)), Refused);
			return;
		}
		FVerseCodeModelExpr* List = Edit.FindMutableAs<FVerseCodeModelExpr>(Binding.ListPath);
		if (Edit.Check(List != nullptr && (List->IsA<FVerseCodeModelArrayExpr>() || List->IsA<FVerseCodeModelInvocationExpr>()),
			LOCTEXT("SequenceList", "A sequence hole is written in statements, array elements or call arguments; this one is in another list.")) && List != nullptr)
		{
			Edit.Check(ReplaceListRun(*List, Binding.ListStart, Binding.NodePaths.Num(), MoveTemp(Items)), Refused);
		}
		return;
	}

	// A hole the pattern uses more than once is written at each place, so the row still binds one text.
	for (const FVerseCodeModelNodePath& Path : Binding.NodePaths)
	{
		// The first use carries the attribute; a later use of the same name is an identifier, whose Name is the same text.
		if (!Binding.Attribute.IsNone())
		{
			FVerseCodeModelNode* Carrier = Edit.FindMutable(Path);
			FVerseCodeModelFunction* Member = CastNode<FVerseCodeModelFunction>(Carrier);
			const bool bWritten = Member != nullptr
				? SetMemberAttribute(Class, *Member, Binding.Attribute, Text.TrimStartAndEnd())
				: Carrier != nullptr && SetAttribute(*Carrier, Binding.Attribute, Text.TrimStartAndEnd());
			if (!Edit.Check(bWritten, Refused))
			{
				return;
			}
			continue;
		}

		const TSharedPtr<FVerseCodeModelExpr> Replacement = FVerseCodeModelExpr::ParseExprText(Text.TrimStartAndEnd());
		FVerseCodeModelExpr* Parent = Replacement.IsValid() ? Edit.FindMutableAs<FVerseCodeModelExpr>(ParentOf(Path)) : nullptr;
		const FVerseCodeModelExpr* Target = Parent != nullptr && !Path.Steps.IsEmpty() ? CastNode<FVerseCodeModelExpr>(Parent->FindChild(Path.Steps.Last())) : nullptr;
		if (!Edit.Check(Target != nullptr && Parent->ReplaceChildExpression(*Target, Replacement.ToSharedRef()), Refused))
		{
			return;
		}
	}
}

/** Whether Row holds each of Expected's texts, whitespace aside. */
static bool ReadsAs(const FVerseShapeRow& Row, const TMap<FName, FString>& Expected)
{
	for (const TPair<FName, FString>& Entry : Expected)
	{
		const FVerseShapeBinding* Binding = Row.FindBinding(Entry.Key);
		if (Binding == nullptr || FVerseShapes::NormalizeText(Binding->Text) != FVerseShapes::NormalizeText(Entry.Value))
		{
			return false;
		}
	}
	return true;
}

/** After a write: the row at RowIndex matched again, or the edit failed when it does not read with Expected. */
static const FVerseShapeRow* Rematch(FVerseEditScope& Edit, const FVerseCodeModelClass& Class, const FVerseShape& Shape, int32 RowIndex, const TMap<FName, FString>& Expected, FVerseShapeRead& OutRead)
{
	OutRead = FVerseShapes::Read(Class, Shape);
	const FVerseShapeRow* Row = OutRead.Rows.IsValidIndex(RowIndex) ? &OutRead.Rows[RowIndex] : nullptr;
	if (Row == nullptr || Row->IsOpaque() || !ReadsAs(*Row, Expected))
	{
		const TSharedPtr<const FVerseCodeModelNode> Statement = FindItem(Class, Shape, RowIndex);
		const FString Why = Row != nullptr && !Row->IsOpaque() ? FString(TEXT("a hole does not read back as written"))
			: Statement.IsValid() ? FVerseShapes::ExplainMismatch(Shape, Class, *Statement) : FString(TEXT("the statement is gone"));
		Edit.Fail(FText::Format(LOCTEXT("NoLongerReads", "After the edit, statement {0} of {1} no longer reads as a {2} ({3}), so the edit was put back."),
			RowIndex, FText::FromString(Shape.Within), FText::FromName(Shape.Name), FText::FromString(Why)));
		return nullptr;
	}
	return Row;
}

/** A key without the `#2` that tells equal keys apart, which a move may change. */
static FString StripOrdinal(const FString& Key)
{
	int32 Hash = INDEX_NONE;
	return Key.FindLastChar(TEXT('#'), Hash) ? Key.Left(Hash) : Key;
}

static TArray<int32> MakeIdentityRemap(int32 Num)
{
	TArray<int32> Remap;
	for (int32 Index = 0; Index < Num; ++Index)
	{
		Remap.Add(Index);
	}
	return Remap;
}

static FText DescribeOr(const FText& Description, const FText& Fallback)
{
	return Description.IsEmpty() ? Fallback : Description;
}

/**
 * The after-write hooks on the item just written, matched by structure alone: one may bring about what a constraint
 * asks for (declare what a name refers to) before the full match decides whether the write stands.
 */
static void RunAfterWrite(FVerseEditScope& Edit, const FVerseCodeModelClass& Class, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 RowIndex, FName Hole)
{
	const TSharedPtr<const FVerseCodeModelNode> Written = FindItem(Class, Shape, RowIndex);
	TOptional<FVerseShapeRow> Provisional = Written.IsValid() ? FVerseShapes::MatchStructure(Shape, Class, *Written) : TOptional<FVerseShapeRow>();
	if (Provisional.IsSet())
	{
		Provisional->Index = RowIndex;
		RunHooks(Edit, FVerseShapeEditContext{Shape, ClassVersePath, &*Provisional, Hole}, EHookPoint::AfterWrite);
	}
}

} // namespace VerseShapeEditsPrivate

void FVerseShapeEditHooks::Register(FName Id, FVerseShapeEditHook Hook)
{
	check(IsInGameThread());
	VerseShapeEditsPrivate::GetHookRegistry().Add(Id, MakeShared<const FVerseShapeEditHook>(MoveTemp(Hook)));
}

void FVerseShapeEditHooks::Unregister(FName Id)
{
	check(IsInGameThread());
	VerseShapeEditsPrivate::GetHookRegistry().Remove(Id);
}

TSharedPtr<const FVerseShapeEditHook> FVerseShapeEditHooks::Find(FName Id)
{
	const TSharedRef<const FVerseShapeEditHook>* Found = VerseShapeEditsPrivate::GetHookRegistry().Find(Id);
	return Found != nullptr ? Found->ToSharedPtr() : nullptr;
}

TArray<FName> FVerseShapeEditHooks::GetIds()
{
	TArray<FName> Ids;
	VerseShapeEditsPrivate::GetHookRegistry().GetKeys(Ids);
	Ids.Sort(FNameLexicalLess());
	return Ids;
}

FVerseShapeEditResult FVerseShapeEdits::SetHole(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 RowIndex, FName HoleName, const FString& Text)
{
	using namespace VerseShapeEditsPrivate;

	FVerseShapeRead Read;
	FVerseCodeModelClass* Class = ReadClass(Edit, ClassVersePath, Shape, Read);
	const FVerseShapeRow* Row = Class != nullptr ? FindMatchedRow(Edit, Read, Shape, ClassVersePath, RowIndex) : nullptr;
	const FVerseShapeBinding* Binding = Row != nullptr ? Row->FindBinding(HoleName) : nullptr;
	const FVerseShapeHole* Hole = Shape.FindHole(HoleName);
	if (Row != nullptr && (Binding == nullptr || Hole == nullptr))
	{
		Edit.Fail(FText::Format(LOCTEXT("NoSuchHole", "A {0} row has no ${1}."), FText::FromName(Shape.Name), FText::FromName(HoleName)));
	}

	const TSharedPtr<const FVerseCodeModelExpr> Container = Class != nullptr ? FVerseShapes::FindContainer(*Class, Shape) : nullptr;
	if (Edit.HasFailed() || Class == nullptr || Row == nullptr || Binding == nullptr || Hole == nullptr || !Edit.Check(Container.IsValid() || FVerseShapes::IsMemberShape(Shape), LOCTEXT("NoContainerToWrite", "The shape's container is not there to write.")))
	{
		return Finish(Edit, FVerseShapeEditResult());
	}

	// Copied: the read's nodes and paths may not outlive the write.
	const FVerseShapeBinding Written = *Binding;
	TMap<FName, FString> Expected;
	for (const FVerseShapeBinding& Other : Row->Bindings)
	{
		Expected.Add(Other.Hole, Other.Hole == HoleName ? Text : Other.Text);
	}

	WriteBinding(Edit, *Class, Written, *Hole, Text);
	if (!Edit.HasFailed())
	{
		RunAfterWrite(Edit, *Class, ClassVersePath, Shape, RowIndex, HoleName);
	}
	FVerseShapeRead After;
	const FVerseShapeRow* Rewritten = !Edit.HasFailed() ? Rematch(Edit, *Class, Shape, RowIndex, Expected, After) : nullptr;

	FVerseShapeEditResult Result;
	Result.IndexRemap = MakeIdentityRemap(Read.Rows.Num());
	Result.RowIndex = RowIndex;
	Result.RowKey = Rewritten != nullptr ? Rewritten->Key : FString();
	return Finish(Edit, MoveTemp(Result));
}

FVerseShapeEditResult FVerseShapeEdits::Create(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 Index, const TMap<FName, FString>& Values)
{
	using namespace VerseShapeEditsPrivate;

	FVerseShapeRead Read;
	FVerseCodeModelClass* Class = ReadClass(Edit, ClassVersePath, Shape, Read);
	const int32 NumBefore = Read.Rows.Num();
	if (Class != nullptr && !Read.bHasContainer && EnsureContainer(Edit, FVerseShapeEditContext{Shape, ClassVersePath}))
	{
		Read = FVerseShapes::Read(*Class, Shape);
	}

	for (const TPair<FName, FString>& Value : Values)
	{
		if (Shape.FindHole(Value.Key) == nullptr)
		{
			Edit.Fail(FText::Format(LOCTEXT("CreateUnknownHole", "A {0} has no ${1} to fill."), FText::FromName(Shape.Name), FText::FromName(Value.Key)));
			return Finish(Edit, FVerseShapeEditResult());
		}
	}

	FString Text;
	FText Error;
	if (Class != nullptr && !Edit.Check(Read.bHasContainer, FText::Format(LOCTEXT("NoContainer", "'{0}' has no {1} of its own to hold a {2}."), ClassVersePath.AsText(), FText::FromString(Shape.Within), FText::FromName(Shape.Name))))
	{
		return Finish(Edit, FVerseShapeEditResult());
	}
	if (Class != nullptr && !FVerseShapes::Instantiate(Shape, 0, Values, Text, Error))
	{
		Edit.Fail(Error);
	}

	const TSharedPtr<const FVerseCodeModelExpr> Container = Class != nullptr ? FVerseShapes::FindContainer(*Class, Shape) : nullptr;
	const int32 Num = Read.Rows.Num();
	int32 At = Index == INDEX_NONE && Container.IsValid() ? FVerseShapes::GetInsertIndex(Shape, *Container) : Index;
	if (Class == nullptr || Edit.HasFailed())
	{
		return Finish(Edit, FVerseShapeEditResult());
	}
	const FText CreateRefused = FText::Format(LOCTEXT("CreateRefused", "{0} did not take the {1}:\n{2}"), FText::FromString(Shape.Within), FText::FromName(Shape.Name), FText::FromString(Text));

	if (FVerseShapes::IsMemberShape(Shape))
	{
		// A declaration is added after the class's members; the model orders them, not the caller.
		if (!Edit.Check(Index == INDEX_NONE || Index == Num, FText::Format(LOCTEXT("MemberGoesLast", "A {0} is declared after the class's members, not at {1}."), FText::FromName(Shape.Name), Index)))
		{
			return Finish(Edit, FVerseShapeEditResult());
		}
		const TSharedPtr<FVerseCodeModelFunction> Added = Class->ImportFunctionVerseText(Text).Pin();
		At = Added.IsValid() ? IndexOfItem(*Class, Shape, *Added) : INDEX_NONE;
		if (!Edit.Check(At != INDEX_NONE, CreateRefused))
		{
			return Finish(Edit, FVerseShapeEditResult());
		}
	}
	else
	{
		if (!Edit.Check(Container.IsValid() && At >= 0 && At <= Num,
			FText::Format(LOCTEXT("BadCreateIndex", "A {0} goes at 0 to {1} of {2}, not {3}."), FText::FromName(Shape.Name), Num, FText::FromString(Shape.Within), At)))
		{
			return Finish(Edit, FVerseShapeEditResult());
		}

		const TSharedPtr<FVerseCodeModelExpr> Statement = FVerseCodeModelExpr::ParseExprText(Text);
		const FListAccess List(Statement.IsValid() ? Edit.FindMutableAs<FVerseCodeModelExpr>(Read.ContainerPath) : nullptr);
		if (!Edit.Check(List.IsValid() && List.Insert(At, Statement.ToSharedRef()), CreateRefused))
		{
			return Finish(Edit, FVerseShapeEditResult());
		}
	}
	RunAfterWrite(Edit, *Class, ClassVersePath, Shape, At, NAME_None);

	TMap<FName, FString> Expected;
	for (const TPair<FName, FString>& Value : Values)
	{
		if (FVerseShapes::UsesHole(Shape, 0, Value.Key))
		{
			Expected.Add(Value.Key, Value.Value);
		}
	}
	FVerseShapeRead After;
	const FVerseShapeRow* Created = !Edit.HasFailed() ? Rematch(Edit, *Class, Shape, At, Expected, After) : nullptr;

	FVerseShapeEditResult Result;
	for (int32 Old = 0; Old < NumBefore; ++Old)
	{
		Result.IndexRemap.Add(Old < At ? Old : Old + 1);
	}
	Result.RowIndex = At;
	Result.RowKey = Created != nullptr ? Created->Key : FString();
	return Finish(Edit, MoveTemp(Result));
}

FVerseShapeEditResult FVerseShapeEdits::Remove(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 RowIndex)
{
	using namespace VerseShapeEditsPrivate;

	FVerseShapeRead Read;
	FVerseCodeModelClass* Class = ReadClass(Edit, ClassVersePath, Shape, Read);
	const FVerseShapeRow* Row = Class != nullptr ? FindMatchedRow(Edit, Read, Shape, ClassVersePath, RowIndex) : nullptr;
	if (Row == nullptr)
	{
		return Finish(Edit, FVerseShapeEditResult());
	}
	const FText RemoveRefused = FText::Format(LOCTEXT("RemoveRefused", "{0} did not let statement {1} go."), FText::FromString(Shape.Within), RowIndex);
	if (FVerseShapes::IsMemberShape(Shape))
	{
		FVerseCodeModelFunction* Member = Edit.FindMutableAs<FVerseCodeModelFunction>(Row->NodePath);
		const bool bRemoved = Member != nullptr && (Member->GetOverriddenVersePath().IsValid() ? Class->ClearFunctionOverride(*Member).IsValid() : Class->RemoveFunction(*Member).bOk);
		if (!Edit.Check(bRemoved, RemoveRefused))
		{
			return Finish(Edit, FVerseShapeEditResult());
		}
	}
	else
	{
		const FListAccess List(Edit.FindMutableAs<FVerseCodeModelExpr>(Read.ContainerPath));
		if (!Edit.Check(List.IsValid() && List.Remove(RowIndex), RemoveRefused))
		{
			return Finish(Edit, FVerseShapeEditResult());
		}
	}

	RunHooks(Edit, FVerseShapeEditContext{Shape, ClassVersePath, Row}, EHookPoint::AfterRemove);

	FVerseShapeEditResult Result;
	for (int32 Old = 0; Old < Read.Rows.Num(); ++Old)
	{
		Result.IndexRemap.Add(Old < RowIndex ? Old : Old == RowIndex ? INDEX_NONE : Old - 1);
	}
	return Finish(Edit, MoveTemp(Result));
}

FVerseShapeEditResult FVerseShapeEdits::Move(FVerseEditScope& Edit, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 FromIndex, int32 ToIndex)
{
	using namespace VerseShapeEditsPrivate;

	FVerseShapeRead Read;
	FVerseCodeModelClass* Class = ReadClass(Edit, ClassVersePath, Shape, Read);
	const FVerseShapeRow* Row = Class != nullptr ? FindMatchedRow(Edit, Read, Shape, ClassVersePath, FromIndex) : nullptr;
	const FString Key = Row != nullptr ? Row->Key : FString();
	const int32 Num = Read.Rows.Num();
	if (Row == nullptr
		|| !Edit.Check(!FVerseShapes::IsMemberShape(Shape), FText::Format(LOCTEXT("MembersNotMoved", "A {0} is a member of the class, which is not moved: member order carries no meaning the model reads."), FText::FromName(Shape.Name)))
		|| !Edit.Check(ToIndex >= 0 && ToIndex < Num, FText::Format(LOCTEXT("BadMoveIndex", "A row of {0} moves to 0 to {1}, not {2}."), FText::FromString(Shape.Within), Num - 1, ToIndex)))
	{
		return Finish(Edit, FVerseShapeEditResult());
	}

	const FListAccess List(Edit.FindMutableAs<FVerseCodeModelExpr>(Read.ContainerPath));
	if (!Edit.Check(List.IsValid() && List.Move(FromIndex, ToIndex), FText::Format(LOCTEXT("MoveRefused", "{0} did not move statement {1}."), FText::FromString(Shape.Within), FromIndex)))
	{
		return Finish(Edit, FVerseShapeEditResult());
	}

	FVerseShapeRead After;
	const FVerseShapeRow* Moved = Rematch(Edit, *Class, Shape, ToIndex, TMap<FName, FString>(), After);
	// A keyless shape keys rows by position, which a move changes by design.
	Edit.Check(Moved == nullptr || Shape.Key.IsEmpty() || StripOrdinal(Moved->Key) == StripOrdinal(Key), LOCTEXT("MovedRowChanged", "The moved row no longer reads with its key."));

	TArray<int32> Order = MakeIdentityRemap(Num);
	Order.RemoveAt(FromIndex);
	Order.Insert(FromIndex, ToIndex);
	FVerseShapeEditResult Result;
	Result.IndexRemap.SetNumUninitialized(Num);
	for (int32 New = 0; New < Num; ++New)
	{
		Result.IndexRemap[Order[New]] = New;
	}
	Result.RowIndex = ToIndex;
	Result.RowKey = Moved != nullptr ? Moved->Key : FString();
	return Finish(Edit, MoveTemp(Result));
}

FVerseShapeEditResult FVerseShapeEdits::SetHole(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 RowIndex, FName HoleName, const FString& Text, const FText& Description)
{
	FVerseEditScope Edit(Transactions, ClassVersePath, VerseShapeEditsPrivate::DescribeOr(Description, LOCTEXT("SetHoleTransaction", "Set Verse Shape Hole")));
	return SetHole(Edit, ClassVersePath, Shape, RowIndex, HoleName, Text);
}

FVerseShapeEditResult FVerseShapeEdits::Create(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 Index, const TMap<FName, FString>& Values, const FText& Description)
{
	FVerseEditScope Edit(Transactions, ClassVersePath, VerseShapeEditsPrivate::DescribeOr(Description, LOCTEXT("CreateRowTransaction", "Add Verse Shape Row")));
	return Create(Edit, ClassVersePath, Shape, Index, Values);
}

FVerseShapeEditResult FVerseShapeEdits::Remove(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 RowIndex, const FText& Description)
{
	FVerseEditScope Edit(Transactions, ClassVersePath, VerseShapeEditsPrivate::DescribeOr(Description, LOCTEXT("RemoveRowTransaction", "Remove Verse Shape Row")));
	return Remove(Edit, ClassVersePath, Shape, RowIndex);
}

FVerseShapeEditResult FVerseShapeEdits::Move(const TSharedRef<FVerseCodeModelTransactionContext>& Transactions, const UE::Core::FVersePath& ClassVersePath, const FVerseShape& Shape, int32 FromIndex, int32 ToIndex, const FText& Description)
{
	FVerseEditScope Edit(Transactions, ClassVersePath, VerseShapeEditsPrivate::DescribeOr(Description, LOCTEXT("MoveRowTransaction", "Move Verse Shape Row")));
	return Move(Edit, ClassVersePath, Shape, FromIndex, ToIndex);
}

#undef LOCTEXT_NAMESPACE
