// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include <type_traits>

#include "VerseCodeModelNode.generated.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;
class FVerseCodeModelClass;
class FVerseCodeModelScope;

namespace UE::VerseCodeModel
{
struct FExprBuilder;
struct FModelBuilder;
}

/**
 * Every concrete kind of node in the model. One enum for the whole tree, so one cast and one string serve a module, a
 * class, a member, a value and an expression alike. The kinds of one family are contiguous: see IsScopeKind, IsValueKind,
 * IsExprKind.
 */
UENUM(BlueprintType)
enum class EVerseCodeModelNodeKind : uint8
{
	Module,
	Class,
	Field,
	Function,
	/** A `block:` clause of a class body: see FVerseCodeModelBlockClause. Block is the expression a body is made of. */
	BlockClause,

	// Values: the right-hand side of a data definition, held by a field, an archetype member, an array element or a Literal expression.

	Logic,
	Int,
	Float,
	/** A `rational`: a fraction of two integers. */
	Rational,
	String,
	/** A `char`: one UTF-8 code unit. */
	Char8,
	/** A `char32`: one Unicode scalar value. */
	Char32,
	Archetype,
	Array,
	Asset,
	/** `?t`: unset, `false`, or holding one value of t, `option{value}`. */
	Option,
	/** `tuple(a, b)`: one value per element type, `(x, y)`. */
	Tuple,
	/** `[k]v`: entries of a key and a value, `map{k => v}`. */
	Map,
	/** A definition named as a value: an enumerator, or a class where a `subtype(t)` is declared. */
	Reference,
	/** An initializer the catalog has no value for, held as the expression it spells: see FVerseCodeModelExpressionValue. */
	Expression,
	/** A value the model has no form for and no text of, kept as the name of what it stands for. */
	Unsupported,
	/** A member an archetype does not write, inherited or whose default the program does not have: see FVerseCodeModelUnknownDefaultValue. */
	UnknownDefault,

	// Expressions: what a function body is made of.

	Block,
	If,
	Loop,
	Return,
	Definition,
	Assignment,
	Invocation,
	/** `type{Name := Value}` inside a body; Archetype is the value form a field holds. */
	ArchetypeExpr,
	Identifier,
	Cast,
	/** A literal inside a body, wrapping the value it spells. */
	Literal,
	/** `array{...}` inside a body; Array is the value form a field holds. */
	ArrayExpr,
	Operator,
	/** An expression the model has no form for, kept as its text and the name of its AST node. */
	Opaque,

	/** Not a kind. Anything that has to handle every kind counts against this. */
	Count UMETA(Hidden)
};

inline bool IsScopeKind(EVerseCodeModelNodeKind Kind)
{
	return Kind >= EVerseCodeModelNodeKind::Module && Kind <= EVerseCodeModelNodeKind::Class;
}

inline bool IsValueKind(EVerseCodeModelNodeKind Kind)
{
	return Kind >= EVerseCodeModelNodeKind::Logic && Kind <= EVerseCodeModelNodeKind::UnknownDefault;
}

inline bool IsExprKind(EVerseCodeModelNodeKind Kind)
{
	return Kind >= EVerseCodeModelNodeKind::Block && Kind <= EVerseCodeModelNodeKind::Opaque;
}

/** How many value kinds there are, for whatever has to handle every one of them. */
inline constexpr int32 VerseCodeModelValueKindNum = static_cast<int32>(EVerseCodeModelNodeKind::UnknownDefault) - static_cast<int32>(EVerseCodeModelNodeKind::Logic) + 1;

inline constexpr int32 VerseCodeModelExprKindNum = static_cast<int32>(EVerseCodeModelNodeKind::Opaque) - static_cast<int32>(EVerseCodeModelNodeKind::Block) + 1;

UE_API const TCHAR* LexToString(EVerseCodeModelNodeKind Kind);

/** The named slots a step can take under a field, a function or an expression. Lazy: an FName cannot be made at static initialization. */
namespace UE::VerseCodeModel::Slots
{
inline const FLazyName Value(TEXT("Value"));
inline const FLazyName Body(TEXT("Body"));
inline const FLazyName Condition(TEXT("Condition"));
inline const FLazyName Then(TEXT("Then"));
inline const FLazyName Else(TEXT("Else"));
inline const FLazyName Filters(TEXT("Filters"));
inline const FLazyName Result(TEXT("Result"));
inline const FLazyName Target(TEXT("Target"));
inline const FLazyName Callee(TEXT("Callee"));
inline const FLazyName Context(TEXT("Context"));
inline const FLazyName Type(TEXT("Type"));
inline const FLazyName Argument(TEXT("Argument"));
/** The word Verse spells a block clause with, which no member can be named. */
inline const FLazyName BlockClause(TEXT("block"));
}

/** What a visitor says after seeing a node. */
enum class EVerseCodeModelVisit : uint8
{
	Continue,
	/** Go on with the node's siblings, not its children. */
	SkipChildren,
	Stop
};

/** One step from a node to one of its children. */
struct FVerseCodeModelNodeStep
{
	/**
	 * What the step names: a class member or an archetype member by name; a slot of an expression (Body, Condition,
	 * Then, Else, Callee, Value...); `block` for a block clause of a class, which BlockClauseIndex then tells apart;
	 * `@name` for the arguments of an attribute of a class or member, which OwnerTypeVersePath gives the class of; or
	 * nothing, for a position in the children list of a block, array, call or tuple, which Index then gives.
	 */
	FName Slot;

	/** The child's position under a list; INDEX_NONE under a named slot or member. */
	int32 Index = INDEX_NONE;

	/**
	 * For a member step: the class or struct that declares the member, which is not the declared type (`var
	 * M:material = FrontColor{}` holds members of FrontColor). Empty for a slot or a list position.
	 */
	UE::Core::FVersePath OwnerTypeVersePath;

	/**
	 * For a class function member only, and only when the class declares the name more than once: the overload, as
	 * FVerseCodeModelFunction::GetSignature spells it. Empty otherwise.
	 */
	FString Signature;

	/**
	 * For a block clause step only: the clause's position among the block clauses of its class, which is all that
	 * tells one from another. INDEX_NONE otherwise.
	 */
	int32 BlockClauseIndex = INDEX_NONE;

	/**
	 * The one slot its parent is read through: a field's Value, a function's Body, a Literal's value. ToString leaves
	 * it out, so the string names the parent and the child alike, and FindDescendant descends through it on its own.
	 */
	bool bImplied = false;

	bool IsIndex() const { return Index != INDEX_NONE; }

	/** `Name`, `Name(sig)`, `block[2]` or the index as text. */
	UE_API FString ToString() const;

	/** Whether this step, as a parent reports it, is the one Query asks for: an empty owner or signature in Query matches any. */
	UE_API bool Matches(const FVerseCodeModelNodeStep& Query) const;
};

/**
 * Where a node sits: the module or class it is in, by Verse path, and the steps down from there. Members are steps
 * too, not roots: a step from a class reaches an inherited member, tells same-named members apart by owner, and
 * carries an overload's signature, none of which a member's own Verse path can. Nothing above the root is recorded:
 * a class's module is implied by its Verse path.
 *
 * Node objects do not survive a Verse build; paths do. Paths are positional, so a client re-resolves after an insertion
 * above its node.
 */
struct FVerseCodeModelNodePath
{
	UE::Core::FVersePath RootVersePath;

	/** Root first; empty for a module or class node. */
	TArray<FVerseCodeModelNodeStep> Steps;

	/**
	 * The dotted form the toolset uses: "Tint.R", "Slots.0.Material"; for a body: "OnReceive.1.Then.0". A number is a
	 * list position, a word a member or a slot; an implied step is left out. A function member prints its signature
	 * only when the class declares the name more than once: "Pick(:float)". A block clause prints its position among
	 * the block clauses of its class: "block[1].0" is the first statement of the second one.
	 */
	UE_API FString ToString() const;

	/** The steps a dotted string spells, owners left empty: FindDescendant fills in what the string leaves out. Unset for text that is not a path. */
	UE_API static TOptional<FVerseCodeModelNodePath> Parse(const UE::Core::FVersePath& RootVersePath, const FString& Text);
};

/**
 * What every model object is: a module, a class, a member, a value or an expression. One parent chain from a module down
 * to an identifier in a body, one walk, one path type, one modified flag.
 *
 * Ownership stays with the parent: a class owns its members, a field its value, a parent expression its children.
 * The base only knows who the parent is.
 */
class FVerseCodeModelNode
{
public:
	UE_NONCOPYABLE(FVerseCodeModelNode)

	virtual ~FVerseCodeModelNode() = default;

	/** Every kind: what CastNode<FVerseCodeModelNode> and FindAll<FVerseCodeModelNode> test. */
	static bool CoverKind(EVerseCodeModelNodeKind InTestedKind) { return true; }

	virtual EVerseCodeModelNodeKind GetNodeKind() const = 0;

	template <typename TNodeClass>
	bool IsA() const
	{
		static_assert(std::is_base_of_v<FVerseCodeModelNode, TNodeClass>, "IsA only tests Verse code model node classes.");
		return TNodeClass::CoverKind(GetNodeKind());
	}

	/** Null for a root the model holds on its own, and for a detached node such as a value made by hand. */
	UE_API virtual const FVerseCodeModelNode* GetParentNode() const;

	/** Direct children in document order: a class's members, a field's value, a function's body, a block's statements. */
	virtual void GetChildNodes(TArray<const FVerseCodeModelNode*>& OutChildren) const = 0;

	UE_API void GetChildNodes(TArray<FVerseCodeModelNode*>& OutChildren);

	/** The step from this node to Child; unset when Child is not one of this node's children. */
	virtual TOptional<FVerseCodeModelNodeStep> GetStepTo(const FVerseCodeModelNode& Child) const = 0;

	/** The child Step names, or null. A class answers for its inherited members too. */
	UE_API virtual const FVerseCodeModelNode* FindChild(const FVerseCodeModelNodeStep& Step) const;

	UE_API FVerseCodeModelNode* FindMutableChild(const FVerseCodeModelNodeStep& Step);

	/**
	 * The node Path names, if the path runs through this node or the node found is this one or under it: resolved from
	 * its root through the model, each step through FindChild, descending through an implied slot on its own. Null when
	 * Path names nothing or something this node does not lead to, and for a detached node, which has no model to resolve
	 * through. Positional, so a path recorded before an
	 * insertion above its node names the node that took its place. Valid for as long as this node is held.
	 *
	 * A member step reaches an inherited member, whose node is the supertype's and so is any edit to it: override the
	 * member first to edit it through a subclass.
	 */
	UE_API const FVerseCodeModelNode* FindDescendant(const FVerseCodeModelNodePath& Path) const;

	UE_API FVerseCodeModelNode* FindMutableDescendant(const FVerseCodeModelNodePath& Path);

	virtual bool IsModified() const = 0;

	/** The module or class whose tree this node is in: itself for a module or a class, null for a detached node. */
	UE_API const FVerseCodeModelScope* GetOwningScope() const;

	/** The class whose tree this node is in; null for a module, and for a detached node. */
	UE_API const FVerseCodeModelClass* GetOwningClass() const;

	/** The model whose module or class this node is in; null for a detached node. Never null for a module or a class. */
	UE_API const FVerseCodeModel* GetCodeModel() const;

	UE_API FVerseCodeModel* GetMutableCodeModel();

	/** Unset for a detached node. */
	UE_API TOptional<FVerseCodeModelNodePath> GetNodePath() const;

	/**
	 * Pre-order walk of this node and everything under it.
	 *
	 * @return Stop when the visitor stopped it, Continue otherwise
	 */
	UE_API EVerseCodeModelVisit Visit(TFunctionRef<EVerseCodeModelVisit(const FVerseCodeModelNode&)> Visitor) const;

	UE_API EVerseCodeModelVisit Visit(TFunctionRef<EVerseCodeModelVisit(FVerseCodeModelNode&)> Visitor);

	/** Every node of type TNodeClass under this one, itself included, in document order. */
	template <typename TNodeClass>
	TArray<const TNodeClass*> FindAll() const
	{
		return FindAll<TNodeClass>([](const TNodeClass&) { return true; });
	}

	template <typename TNodeClass>
	TArray<const TNodeClass*> FindAll(TFunctionRef<bool(const TNodeClass&)> Predicate) const;

	template <typename TNodeClass>
	TArray<TNodeClass*> FindAll()
	{
		return FindAll<TNodeClass>([](const TNodeClass&) { return true; });
	}

	template <typename TNodeClass>
	TArray<TNodeClass*> FindAll(TFunctionRef<bool(const TNodeClass&)> Predicate);

protected:
	FVerseCodeModelNode() = default;

	/** The Verse path a path roots at; set by a scope, null for everything declared inside one. */
	virtual const UE::Core::FVersePath* GetRootVersePath() const { return nullptr; }

	/** The model that made this node; set by a scope, null for everything it holds. */
	virtual FVerseCodeModel* GetRootCodeModel() const { return nullptr; }

	/**
	 * Records Parent as what holds Child, or forgets it with null. Whoever attaches a child calls it, and calls it again
	 * with null when letting go.
	 */
	UE_API static void SetParentNode(FVerseCodeModelNode& Child, const FVerseCodeModelNode* Parent);

private:
	friend struct UE::VerseCodeModel::FExprBuilder;

	friend struct UE::VerseCodeModel::FModelBuilder;

	const FVerseCodeModelNode* Parent = nullptr;
};

/** Null unless TNodeClass::CoverKind(Node->GetNodeKind()): one comparison for a concrete class, a range test for a family base such as FVerseCodeModelValue. */
template <typename TNodeClass>
TNodeClass* CastNode(FVerseCodeModelNode* Node)
{
	return Node != nullptr && Node->IsA<TNodeClass>()
		? static_cast<TNodeClass*>(Node)
		: nullptr;
}

template <typename TNodeClass>
const TNodeClass* CastNode(const FVerseCodeModelNode* Node)
{
	return Node != nullptr && Node->IsA<TNodeClass>()
		? static_cast<const TNodeClass*>(Node)
		: nullptr;
}

template <typename TNodeClass, typename TSourceClass>
auto CastNode(const TSharedPtr<TSourceClass>& Node)
{
	static_assert(std::is_base_of_v<FVerseCodeModelNode, std::remove_const_t<TSourceClass>>, "CastNode only casts Verse code model nodes.");

	using TTarget = std::conditional_t<std::is_const_v<TSourceClass>, const TNodeClass, TNodeClass>;

	return Node.IsValid() && Node->template IsA<TNodeClass>()
		? StaticCastSharedPtr<TTarget>(Node)
		: TSharedPtr<TTarget>();
}

template <typename TNodeClass, typename TSourceClass>
auto CastNode(const TSharedRef<TSourceClass>& Node)
{
	return CastNode<TNodeClass>(Node.ToSharedPtr());
}

template <typename TNodeClass>
TArray<const TNodeClass*> FVerseCodeModelNode::FindAll(TFunctionRef<bool(const TNodeClass&)> Predicate) const
{
	TArray<const TNodeClass*> Found;
	Visit([&Found, &Predicate](const FVerseCodeModelNode& Node)
	{
		if (const TNodeClass* Typed = CastNode<TNodeClass>(&Node); Typed != nullptr && Predicate(*Typed))
		{
			Found.Add(Typed);
		}
		return EVerseCodeModelVisit::Continue;
	});
	return Found;
}

template <typename TNodeClass>
TArray<TNodeClass*> FVerseCodeModelNode::FindAll(TFunctionRef<bool(const TNodeClass&)> Predicate)
{
	TArray<TNodeClass*> Found;
	Visit([&Found, &Predicate](FVerseCodeModelNode& Node)
	{
		if (TNodeClass* Typed = CastNode<TNodeClass>(&Node); Typed != nullptr && Predicate(*Typed))
		{
			Found.Add(Typed);
		}
		return EVerseCodeModelVisit::Continue;
	});
	return Found;
}

#undef UE_API
