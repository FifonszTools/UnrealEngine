// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "HAL/Platform.h"
#include "Templates/Function.h"

// LST: Legacy/Semantics/LegacySemanticTypes.cpp
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class FQueryRegistration;

// The relations between types that read and make no change, as those of SemanticTypeUtils of the legacy compiler
// (LegacySemanticTypes.cpp). Each is a function of type handles that the query that needs the answer calls: no relation is a
// query. A type the legacy compiler makes while it relates is the type's query.
//
// An answer is NotHandled, and never a guess, where the legacy compiler reads what no query has:
// - a type variable of FTypeRelationContext::Function whose bounds are not known yet, unless the two types are that one
//   variable: its bounds are flow types of the legacy compiler that no query has
// - a slot type where the context has no table of flow types, and a slot that requires a constraint of a class, or of a
//   slot one flowed into, whose castable or concrete answer is not handled (GetClassTypeConstraints)
// - whether a class or a struct is comparable where an attribute, a super type list or the type of a member that says so is
//   not handled, and of a struct that is native or imported
// - whether a class, a struct or an enumeration is persistable where an attribute of its macro is not handled, and of a
//   built-in enumeration
// - the super types of a class whose super type list is not handled, and of a class that is in a ring of classes
// - two instances of one parametric class with other arguments where a member of the class, its type or its signature is not
//   handled: they are related member by member
// - whether two instances of one parametric struct are distinct: the legacy compiler answers by the identity of the object it
//   has for each written use. And whether two classes are, where one is a subtype of the other by two instances of one
//   parametric class whose arguments are not equivalent, also through its super classes: the legacy compiler's subtype
//   test reads the castable and concrete flags of the arguments too, and may say no there
// - a class named as the agent class is, for a package uploaded before agent inherits from entity, where the module of
//   the agent class has more than one definition of the name
// - unions
// The super types and the members of an instance of a parametric class are those of the class with the instance's arguments
// for the type variables (Substitute): no query has them. Two instances of one class open the types and signatures of the
// class's members (DataDefinitionTypeQuery, FunctionSignatureQuery).
// Whether a type is castable or concrete takes part in the relation of two types of types, by the constraints they state
// (MatchTypeConstraintFlags), and where a type flows into a flow type: a class is castable and concrete there as
// GetClassTypeConstraints says, which opens ClassSpecifiersQuery and ClassConcreteQuery. A join of two classes, or with a
// type variable, that lacks a constraint both its types satisfy is a new flow type with it (JoinConstraints,
// LST:3509-3529) where the context has a table of flow types, and the join alone where it has none.
// To the legacy compiler an argument of an instance written in a type is a flow type with the flags of its child, and two
// instances of one class are related only where the flags of their arguments are too (MatchFlowConstraints in Subsumes,
// LST:3009-3018). Here an argument is its type, and the instances are related by their members alone.
// A flow type that can still change is a slot of the table of the analysis that made it (FFlowSlotTable), which a slot type
// names. The relations act on one as the legacy compiler does on a CFlowType: its normal type is its child's, Constrain
// merges what flows into it and into the slots it has edges to, Join and Meet with one make a new slot. That changes the
// table, and no handle. Substitute replaces one by its child, whatever its constraints are.
// A class whose castable or concrete answer is not handled flows into a positive slot as one that satisfies no constraint,
// and marks the slot: an edge of the slot is then removed where the children alone say so, which the legacy compiler
// keeps for a class that is castable or concrete. A kept edge merges what the children already imply.
// A query that calls one registers with AddTypeRelations, which AddTypeExpressionAnalysis does for it, and with
// AddTypeDeclarationWords if nothing else it registers with has those. AddTypeRelations adds a version and no data, so each
// of what a query registers with may call it.

// As CFlowType of the legacy compiler: one flow type that can still change
struct FFlowSlot
{
	ETypePolarity Polarity = ETypePolarity::Positive;

	// Never a slot type
	TQueryHandle<FType> Child;

	// As CFlowType::Constraints
	Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;

	// A class whose castable or concrete answer is not handled flowed in: what requires a constraint of the slot is not handled
	bool bConstraintsNotHandled = false;

	// Slots of the other polarity, in the order they were added
	TArray<int32> FlowEdges;
};

// The flow types of one analysis: state of it, as its locals are. FSlotType names a slot by its index.
struct FFlowSlotTable
{
	// As FSlotType::Owner
	SAstNodeRef Owner;

	TArray<FFlowSlot> Slots;
};

// What one relation is asked with: a context is for one question
struct FTypeRelationContext
{
	IQueryContext& Context;
	TQueryHandle<FDesugaredProject> Project;

	// Of the package the relation is asked for
	uint32 UploadedAtFNVersion = 0;

	// The function whose signature is being analyzed, whose type variables may have no bounds yet. Null outside one.
	FFunctionState* Function = nullptr;

	// The flow types of the analysis the relation is asked in, which Constrain, Join and Meet change. Null outside one.
	FFlowSlotTable* FlowSlots = nullptr;

	// Of an answer that is NotHandled: what is not. The first reason met, which nothing resets.
	const char* NotHandled = nullptr;

	// The structs and unions whose members GetComparability is asking of: as CClass::_bComparabilityInProgress
	TArray<TQueryHandle<FType>, TInlineAllocator<4>> ComparabilityInProgress;

	// The unions AreDomainsDistinct is asking the payloads of: as CUnion::_DistinctnessComparands
	TArray<TQueryHandle<FType>, TInlineAllocator<4>> DistinctnessInProgress;

	// The pairs of types Join is asking of, and those Meet is
	TArray<TQueryHandle<FType>, TInlineAllocator<8>> JoinsInProgress;
	TArray<TQueryHandle<FType>, TInlineAllocator<8>> MeetsInProgress;
};

// As EComparability of the legacy compiler
enum class EComparability : uint8
{
	Incomparable,
	Comparable,
	ComparableAndHashable,
};

// The pairs of types a relation has met, each type as it was given
struct FTypePair
{
	TQueryHandle<FType> Type1;
	TQueryHandle<FType> Type2;
};
using FTypePairs = TArray<FTypePair, TInlineAllocator<16>>;

// What Match relates the parts of the two types with. The lists are those Match was given, each with its side.
using FMatchFunction = TFunctionRef<ESubtype(const TQueryHandle<FType>& Type1, ETypePolarity Type1Polarity, FTypePairs* Arg1, const TQueryHandle<FType>& Type2, ETypePolarity Type2Polarity,
	FTypePairs* Arg2)>;

void AddTypeRelations(FQueryRegistration& Registration);

// As CNormalType::GetComparability. False if not handled, and OutComparability is then no answer.
[[nodiscard]] bool GetComparability(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType, EComparability& OutComparability);

// As CNormalType::IsPersistable
[[nodiscard]] ESubtype IsPersistable(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType);

// As Match: whether the first normal type is below the second, by F of their parts
[[nodiscard]] ESubtype Match(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType1, ETypePolarity Type1Polarity, FTypePairs* Arg1, const TQueryHandle<FType>& NormalType2, ETypePolarity Type2Polarity,
	FTypePairs* Arg2, FMatchFunction F);

// As Subsumes. A pair that is in Type1Type2 is not related again.
[[nodiscard]] ESubtype Subsumes(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, ETypePolarity Type1Polarity, FTypePairs& Type1Type2, const TQueryHandle<FType>& Type2, ETypePolarity Type2Polarity,
	FTypePairs& Type2Type1);

// Whether Class is an instance of a parametric class, and not the class itself, whose type variables are themselves
[[nodiscard]] bool IsInstance(const FClassType& Class);
[[nodiscard]] bool IsInstance(const FUnionType& Union);

// As GetType of the payload field of Variant, a variant of the definition of Union: of the negative union the negative type
// (SetNegativeMemberTypes), and of an instance the union's with the instance's arguments for the type variables
// (CUnionVariant::InstantiateDefinition). False if not handled.
bool GetVariantPayloadType(FTypeRelationContext& Relation, const FUnionType& Union, const TQueryHandle<FDefinition>& Variant, TQueryHandle<FType>& OutType);

// As CUnionVariant::_ConstructorType of Variant, a variant of the definition of the positive union Union: of an instance the
// union's with the instance's arguments for the type variables (CUnionVariant::InstantiateDefinition). False if not handled.
bool GetVariantConstructorType(FTypeRelationContext& Relation, const FUnionType& Union, const TQueryHandle<FDefinition>& Variant, TQueryHandle<FType>& OutType);

// As CSemanticProgram::CreateFlowType: a new slot of Relation.FlowSlots, and its slot type. A positive one starts with
// `false` and every constraint, a negative one with `any` and none.
TQueryHandle<FType> CreateFlowType(FTypeRelationContext& Relation, ETypePolarity Polarity);

// As CFlowType::AddFlowEdge, each way, of a negative and a positive slot type
void AddFlowEdges(FTypeRelationContext& Relation, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType);

// As CFlowType::GetChild of a slot type
TQueryHandle<FType> GetFlowTypeChild(FTypeRelationContext& Relation, const TQueryHandle<FType>& SlotType);

// As CTypeBase::GetNormalType of a type that may be a slot type, whose normal type is its child's, or a type variable with
// no content yet. A slot type of no slot of the relation stays, and what reads it is not handled.
TQueryHandle<FType> GetNormalTypeOrVariable(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type);

// As SemanticTypeUtils::IsUnknownType of a type that may have slot types in it: of each its child
bool IsUnknownType(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type);

// Type with every slot type in it replaced by the child of its slot, and so in the child: what a type of an analysis is
// when the analysis ends. Type itself if it has none. Null if not handled.
[[nodiscard]] TQueryHandle<FType> ReplaceFlowTypes(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type);

// As SemanticTypeUtils::Substitute: Type, of polarity Polarity, with what Substitutions has for each type variable in it. The
// normal type of Type where nothing changes, of a slot type its child's. Null if not handled.
[[nodiscard]] TQueryHandle<FType> Substitute(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type, ETypePolarity Polarity, TConstArrayView<FTypeVariableSubstitution> Substitutions);

// As SemanticTypeUtils::Instantiate of type variables (LST:984-1083): for each a negative and a positive slot with an edge
// between them, which its bounds are merged into. Of the variable of an explicit type parameter the negative one is that
// of the variable the parameter is known by. False if not handled.
[[nodiscard]] bool Instantiate(FTypeRelationContext& Relation, TConstArrayView<TQueryHandle<FTypeVariableType>> TypeVariables, TArray<FTypeVariableSubstitution>& OutSubstitutions);

// As Instantiate of the legacy analyzer makes the type a function is called through (LSA:23877-23896): FunctionType with
// OutSubstitutions, those of Instantiate of its type variables, for them, not closed and with no type variable.
// FunctionType itself if it has none. Null if not handled.
[[nodiscard]] TQueryHandle<FFunctionType> InstantiateFunction(FTypeRelationContext& Relation, const TQueryHandle<FFunctionType>& FunctionType, TArray<FTypeVariableSubstitution>& OutSubstitutions);

// The type Member, a data member or a method of a class that the class ClassType is or inherits from, has as a member of
// ClassType: as the type of the definition CClass::FindInstanceMember gives, of an instance of a parametric class the
// class's with the instance's arguments for the type variables. False if not handled: also a member of a class that
// ClassType inherits as two instances.
[[nodiscard]] bool GetInstanceMemberType(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType, const TQueryHandle<FDefinition>& Member, TQueryHandle<FType>& OutType);

// What the legacy analyzer constrains the type of the context of Member to (LSA:14618-14659): the negative type of the
// class, struct or interface the definition CClass::FindInstanceMember gives is of.
// ClassType and Member as of GetInstanceMemberType. False if not handled.
[[nodiscard]] bool GetNegativeMemberScopeType(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType, const TQueryHandle<FDefinition>& Member, TQueryHandle<FType>& OutType);

// What a `var` on the left of the dot, whose positive value type is ClassType and whose negative one NegativeValueType, is
// constrained to for the definition Member: the reference of the class that has Member among what ClassType inherits, and
// of the one among what NegativeValueType inherits, `false` if none has. False if not handled.
[[nodiscard]] bool GetReferenceMemberScopeType(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType, const TQueryHandle<FType>& NegativeValueType,
	const TQueryHandle<FDefinition>& Member, TQueryHandle<FType>& OutType);

// As SemanticTypeUtils::Constrain: whether Type1, a positive type, can be required to be below Type2, a negative type. It
// changes the slots of Relation.FlowSlots it meets, also where the answer is no, and nothing else. Not handled where a type
// variable whose bounds are not known is met, unless the two types are that one variable.
[[nodiscard]] ESubtype Constrain(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2);

// As Admissable of one negative and one positive type
[[nodiscard]] ESubtype Admissable(FTypeRelationContext& Relation, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType);

// As SemanticTypeUtils::IsSubtype: whether every instance of Type1 is one of Type2
[[nodiscard]] ESubtype IsSubtype(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2);

// As SemanticTypeUtils::IsEquivalent
[[nodiscard]] ESubtype IsEquivalent(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2);

// As SemanticTypeUtils::Matches: Type1 is positive and Type2 negative
[[nodiscard]] ESubtype Matches(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2);

// As SemanticTypeUtils::Join: the least type both are subtypes of. Null if not handled, and Relation.NotHandled says what is not.
[[nodiscard]] TQueryHandle<FType> Join(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2);

// As SemanticTypeUtils::Meet: the greatest type that is a subtype of both. Null if not handled.
[[nodiscard]] TQueryHandle<FType> Meet(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2);

// As SemanticTypeUtils::AreDomainsDistinct: whether no value is of both types
[[nodiscard]] ESubtype AreDomainsDistinct(FTypeRelationContext& Relation, const TQueryHandle<FType>& DomainType1, const TQueryHandle<FType>& DomainType2);
