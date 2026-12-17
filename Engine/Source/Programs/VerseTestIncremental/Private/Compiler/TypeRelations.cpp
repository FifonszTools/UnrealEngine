// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeRelations.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ConcreteQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/UnionQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/Sort.h"
#include "Algo/StableSort.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/ScopeExit.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Misc/MathUtils.h"

// LST: Legacy/Semantics/LegacySemanticTypes.cpp
// LSC: Legacy/Semantics/LegacySemanticClass.cpp
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - AreDomainsDistinct; the comparability of a class and a struct, and whether a class, a struct or an enumeration is persistable
// 3 - whether a class is persistable is read from the attributes of its macro, and no longer from ClassSpecifiersQuery
// 4 - Join and Meet
// 5 - the join of two classes, and of a class with a type variable: whether a class is castable and concrete is read
// 6 - Substitute; the super types and the members of an instance of a parametric class; two instances of one class are related
//     member by member, and joined; the join of two uses of one instance is the instance, with no alias
// 7 - two negative instances, and a negative one against a positive one, are not handled by the constraints of their arguments;
//     two uses of a type with an instance in it are joined and met by their parts
// 8 - a relation an override link asks is answered as any other
// 9 - the castable and concrete flags of a type take no part: two instances of one class are related by their members alone, a
//     join is the join whatever its two types satisfy, and no relation reads whether a class is castable or concrete
// 10 - whether two instances of one parametric class or interface whose arguments are not equivalent are distinct, and two
//      instances of one parametric struct, is not handled
// 11 - two interfaces are never distinct, two instances of one with other arguments among them
// 12 - two classes neither of which is a subtype of the other are distinct, two instances of one class among them: not
//      handled only where one is a subtype by two instances of one class with other arguments. A tuple with a part that is
//      distinct is distinct, whatever is not handled of its other parts.
// 13 - a class that inherits from itself is not handled where a walk steps on it, read from InheritanceClosureQuery
// 14 - a slot type is the flow type of its slot: its normal type is its child's, Constrain merges into it and removes its
//      admissable edges, Join and Meet with one make a new slot, the list forms of Admissable and Matches act on its edges.
//      Not handled with no table of flow types.
// 15 - a built-in class is a class, with the super class, the comparability and the persistability the queries of its
//      definition say
// 16 - Instantiate and InstantiateFunction make the slots of a function's type variables; a class that flows into a
//      positive slot leaves it with no constraint, and what requires one of it is not handled
// 17 - the relations of a union of no function
// 18 - an instance of a parametric union: Substitute makes one, two of one union match by the payload types of each variant,
//      are joined and met by their arguments, and are distinct if the payloads of every variant are
// 19 - the arguments of two negative instances of a parametric union are met where those of two positive ones are joined
// 20 - two instances of a parametric union with the same arguments match by their payload types, as any two
// 21 - a class that inherits from itself, or from a class that does, is incomparable where no class of the walk has `unique`
// 22 - a class that flows into a flow type is castable and concrete as its queries say; the join of two classes, or of a
//      type variable and a type, that lacks a constraint both satisfy is a new flow type with it where there is a table
//      of flow types; the code of the type of a class alone with constraints is handled where what the class satisfies is
// 23 - two uses of a weak map are two normal types
// 24 - an interface that inherits from itself, or from one that does, and a class that inherits such an interface, is no
//      subtype of an interface it does not inherit with every super type as written
// 25 - a class is below its super class in a package uploaded before agent inherits from entity, but for `agent`
// 26 - a pair of types that Join or Meet is asked of while it is asking of that pair is joined as `any` and met as `false`;
//      a type variable whose bounds lead back to it is incomparable
// 27 - a type variable with no bounds yet is below `any` and above `false`, and the type of it is below one with no
//      constraints
static constexpr uint32 GTypeRelationsVersion = 27;

struct FTypeRelationWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// The module and the name of the agent class (CSemanticProgram::_agent_class)
	FOffsetString AgentModulePath;
	FOffsetString AgentClassName;
};
NESS_REFLECT_STRUCT(, FTypeRelationWords, void, AgentModulePath, AgentClassName);

static FTypeRelationWords MakeTypeRelationWords()
{
	FTypeRelationWords Words;
	Words.AgentModulePath = "/Verse.org/Simulation";
	Words.AgentClassName = "agent";
	return Words;
}

void AddTypeRelations(FQueryRegistration& Registration)
{
	Registration.AddVersion(GTypeRelationsVersion);
	Registration.AddData(MakeTypeRelationWords());
}

bool IsInstance(const FClassType& Class)
{
	for (const FTypeVariableSubstitution& Substitution : Class.TypeVariableSubstitutions)
	{
		const TQueryHandle<FType> TypeVariable(Substitution.TypeVariable);
		if (Substitution.NegativeType != TypeVariable || Substitution.PositiveType != TypeVariable)
		{
			return true;
		}
	}
	return false;
}

bool IsInstance(const FUnionType& Union)
{
	for (const FTypeVariableSubstitution& Substitution : Union.TypeVariableSubstitutions)
	{
		const TQueryHandle<FType> TypeVariable(Substitution.TypeVariable);
		if (Substitution.NegativeType != TypeVariable || Substitution.PositiveType != TypeVariable)
		{
			return true;
		}
	}
	return false;
}

namespace
{
ESubtype NotHandled(FTypeRelationContext& Relation, const char* What)
{
	if (Relation.NotHandled == nullptr)
	{
		Relation.NotHandled = What;
	}
	return ESubtype::NotHandled;
}

// As &AsPositiveClass(Class1) == &AsPositiveClass(Class2), of two classes of one definition
bool IsSamePositiveClass(const FClassType& Class1, const FClassType& Class2)
{
	if (Class1.TypeVariableSubstitutions.Num() != Class2.TypeVariableSubstitutions.Num())
	{
		return false;
	}
	for (int32 Index = 0; Index < Class1.TypeVariableSubstitutions.Num(); ++Index)
	{
		const FTypeVariableSubstitution& Substitution1 = Class1.TypeVariableSubstitutions[Index];
		const FTypeVariableSubstitution& Substitution2 = Class2.TypeVariableSubstitutions[Index];
		if (Substitution1.TypeVariable != Substitution2.TypeVariable || Substitution1.NegativeType != Substitution2.NegativeType || Substitution1.PositiveType != Substitution2.PositiveType)
		{
			return false;
		}
	}
	return true;
}

// The definition the queries of a class are keyed by: of a built-in class the one a lookup gives of it
static TQueryHandle<FDefinition> GetClassDefinition(FTypeRelationContext& Relation, const FClassType& Class)
{
	return Class.Definition.Declaration.IsNullOrEmpty()
		? FindLookupDefinition(*Relation.Context.Execute(BuiltInTableQuery).Get(), Class.Definition.BuiltIn)
		: Class.Definition.Declaration;
}

// As CClass::_ClassKind. False if not handled.
bool GetClassKind(FTypeRelationContext& Relation, const FClassType& Class, EClassDefinitionKind& OutKind)
{
	if (Class.Definition.Declaration.IsNullOrEmpty())
	{
		// A built-in class is a class (CreateAttributeClass of PopulateCoreAPI)
		check(!Class.Definition.BuiltIn.Identity.IsZero());
		OutKind = EClassDefinitionKind::Class;
		return true;
	}
	if (GetClassMacroCall(Relation.Context, *Class.Definition.Declaration.Get(), OutKind) == nullptr)
	{
		NotHandled(Relation, "class");
		return false;
	}
	return true;
}

// Whether Class inherits from itself, which is not handled: a walk through the super types asks it of each class it steps on
bool InheritsFromItself(FTypeRelationContext& Relation, const TQueryHandle<FDefinition>& Class)
{
	if (!Relation.Context.Execute(InheritanceClosureQuery, Relation.Project, Class).Get()->bCyclic)
	{
		return false;
	}

	// TODO: the super types of a class that inherits from itself, which the legacy compiler drops of the class of a ring
	// that it validates first, in the order of its work (the Deferred_ValidateCycles task of AnalyzeClass, LSA:6351-6363)
	NotHandled(Relation, "ring of classes");
	return true;
}

// As CClass::_Superclass and _SuperInterfaces of Class. Null if not handled.
const FSuperTypes* GetSuperTypes(FTypeRelationContext& Relation, const FClassType& Class)
{
	const TQueryHandle<FDefinition> Definition = GetClassDefinition(Relation, Class);
	const FSuperTypes& SuperTypes = *Relation.Context.Execute(SuperTypesQuery, Relation.Project, Definition).Get();
	if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
	{
		// TODO: a super type list that is not handled (SuperTypesQuery)
		NotHandled(Relation, "super types");
		return nullptr;
	}
	if (InheritsFromItself(Relation, Definition))
	{
		return nullptr;
	}
	return &SuperTypes;
}

ETypePolarity GetClassPolarity(const FClassType& Class)
{
	return Class.bNegative ? ETypePolarity::Negative : ETypePolarity::Positive;
}

// The class that SuperType, of GetSuperTypes of Class, is of Class: of an instance the class's super type with the instance's
// arguments for the type variables (InstantiatePositiveClass, LSC:1021-1039). Null if not handled.
TQueryHandle<FType> GetSuperType(FTypeRelationContext& Relation, const FClassType& Class, const FSuperType& SuperType)
{
	const TQueryHandle<FType>& Type = Class.bNegative ? SuperType.NegativeType : SuperType.PositiveType;
	return IsInstance(Class) ? Substitute(Relation, Type, GetClassPolarity(Class), Class.TypeVariableSubstitutions) : Type;
}

// As GetType of a data member and _Signature.GetFunctionType() of a method of Class, a definition of its scope: of the negative
// class the negative type (SetNegativeMemberTypes, LegacySemanticScope.cpp:1071-1095), and of an instance the class's with the
// instance's arguments for the type variables (InstantiateDefinition). False if not handled.
bool GetMemberType(FTypeRelationContext& Relation, const FClassType& Class, const TQueryHandle<FDefinition>& Member, TQueryHandle<FType>& OutType)
{
	if (Member.Get()->Kind == EDeclarationKind::Data)
	{
		const FDataDefinitionType& MemberType = *Relation.Context.Execute(DataDefinitionTypeQuery, Relation.Project, Member).Get();
		if (MemberType.Kind != EDataDefinitionTypeKind::HasType)
		{
			// TODO: a data member whose type is not handled (DataDefinitionTypeQuery)
			NotHandled(Relation, "type of a member");
			return false;
		}
		OutType = Class.bNegative ? MemberType.NegativeType : MemberType.PositiveType;
	}
	else if (Member.Get()->Kind == EDeclarationKind::Function)
	{
		const FFunctionSignature& Signature = *Relation.Context.Execute(FunctionSignatureQuery, Relation.Project, Member).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			// TODO: a method whose signature is not handled (FunctionSignatureQuery)
			NotHandled(Relation, "signature of a member");
			return false;
		}
		OutType = TQueryHandle<FType>(Class.bNegative ? Signature.NegativeType : Signature.PositiveType);
	}
	else
	{
		// TODO: a member that is neither, which the legacy compiler has none of in a class (MatchDefinition, LST:1814-1820)
		NotHandled(Relation, "member of a class");
		return false;
	}

	if (IsInstance(Class))
	{
		OutType = Substitute(Relation, OutType, GetClassPolarity(Class), Class.TypeVariableSubstitutions);
	}
	return !OutType.Identity.IsZero();
}

} // namespace

bool GetVariantPayloadType(FTypeRelationContext& Relation, const FUnionType& Union, const TQueryHandle<FDefinition>& Variant, TQueryHandle<FType>& OutType)
{
	const FUnionVariantType& VariantType = *Relation.Context.Execute(UnionVariantTypeQuery, Relation.Project, Variant).Get();
	if (VariantType.Kind != EUnionVariantTypeKind::HasType)
	{
		// TODO: a variant whose payload type is not handled (UnionVariantTypeQuery)
		NotHandled(Relation, "payload of a union variant");
		return false;
	}
	OutType = Union.bNegative ? VariantType.NegativePayloadType : VariantType.PositivePayloadType;
	if (IsInstance(Union))
	{
		OutType = Substitute(Relation, OutType, Union.bNegative ? ETypePolarity::Negative : ETypePolarity::Positive, Union.TypeVariableSubstitutions);
	}
	return !OutType.Identity.IsZero();
}

bool GetVariantConstructorType(FTypeRelationContext& Relation, const FUnionType& Union, const TQueryHandle<FDefinition>& Variant, TQueryHandle<FType>& OutType)
{
	check(!Union.bNegative);
	const FUnionVariantType& VariantType = *Relation.Context.Execute(UnionVariantTypeQuery, Relation.Project, Variant).Get();
	if (VariantType.Kind != EUnionVariantTypeKind::HasType)
	{
		// TODO: a variant whose payload type is not handled (UnionVariantTypeQuery)
		NotHandled(Relation, "payload of a union variant");
		return false;
	}
	OutType = VariantType.ConstructorType;
	if (IsInstance(Union))
	{
		OutType = Substitute(Relation, OutType, ETypePolarity::Positive, Union.TypeVariableSubstitutions);
	}
	return !OutType.Identity.IsZero();
}

namespace
{
// As MatchUnionUnion (LST:1935-1960): two unions of one definition by the payload types of each variant
ESubtype MatchUnionUnion(FTypeRelationContext& Relation, const FUnionType& Union1, ETypePolarity Type1Polarity, FTypePairs* Arg1, const FUnionType& Union2, ETypePolarity Type2Polarity,
	FTypePairs* Arg2, FMatchFunction F)
{
	if (!(Union1.Definition == Union2.Definition))
	{
		return ESubtype::No;
	}
	if (Union1.TypeVariableSubstitutions.IsEmpty())
	{
		// A union of no function is its one instance: each payload type is a type with no type variable, matched with itself
		return ESubtype::Yes;
	}
	for (const FTypeMember& Member : Relation.Context.Execute(TypeMembersQuery, Union1.Definition.Declaration).Get()->Members)
	{
		TQueryHandle<FType> PayloadType1;
		TQueryHandle<FType> PayloadType2;
		if (!GetVariantPayloadType(Relation, Union1, Member.Definition, PayloadType1) || !GetVariantPayloadType(Relation, Union2, Member.Definition, PayloadType2))
		{
			return ESubtype::NotHandled;
		}
		if (const ESubtype Result = F(PayloadType1, Type1Polarity, Arg1, PayloadType2, Type2Polarity, Arg2); Result != ESubtype::Yes)
		{
			return Result;
		}
	}
	return ESubtype::Yes;
}

// As CClass::GetAvailableSuperclass: the super class of a class of Class's polarity, null if it has none. False if not handled.
bool GetAvailableSuperclass(FTypeRelationContext& Relation, const FClassType& Class, TQueryHandle<FType>& OutSuperclass)
{
	const FSuperTypes* SuperTypes = GetSuperTypes(Relation, Class);
	if (SuperTypes == nullptr)
	{
		return false;
	}

	OutSuperclass = TQueryHandle<FType>();
	if (!SuperTypes->SuperClass.Definition.Identity.IsZero() && SuperTypes->SuperClass.AvailableAtVersion <= Relation.UploadedAtFNVersion)
	{
		OutSuperclass = GetSuperType(Relation, Class, SuperTypes->SuperClass);
		return !OutSuperclass.Identity.IsZero();
	}
	return true;
}

// As MatchAncestorInterfaces with Matched and Visited (LST:1962-2007)
ESubtype MatchAncestorInterfaces(FTypeRelationContext& Relation, const FClassType& Class1, ETypePolarity Type1Polarity, FTypePairs* Arg1, const TQueryHandle<FType>& InterfaceType2,
	const FClassType& Interface2, ETypePolarity Type2Polarity, FTypePairs* Arg2, FMatchFunction F, bool& bMatched, TArray<TQueryHandle<FType>, TInlineAllocator<8>>& Visited)
{
	const FSuperTypes* SuperTypes = GetSuperTypes(Relation, Class1);
	if (SuperTypes == nullptr)
	{
		return ESubtype::NotHandled;
	}

	for (const FSuperType& SuperInterface : SuperTypes->SuperInterfaces)
	{
		// As IsSuperTypeAvailable
		if (SuperInterface.AvailableAtVersion > Relation.UploadedAtFNVersion)
		{
			continue;
		}
		const TQueryHandle<FType> InterfaceType1 = GetSuperType(Relation, Class1, SuperInterface);
		if (InterfaceType1.Identity.IsZero())
		{
			return ESubtype::NotHandled;
		}
		if (Visited.Contains(InterfaceType1))
		{
			continue;
		}
		Visited.Add(InterfaceType1);

		const FClassType& Interface1 = *InterfaceType1.Get()->As<FClassType>();
		if (Interface1.Definition == Interface2.Definition)
		{
			if (const ESubtype Result = F(InterfaceType1, Type1Polarity, Arg1, InterfaceType2, Type2Polarity, Arg2); Result != ESubtype::Yes)
			{
				return Result;
			}
			// The same interface may be inherited again with other type arguments
			bMatched = true;
		}
		else if (const ESubtype Result = MatchAncestorInterfaces(Relation, Interface1, Type1Polarity, Arg1, InterfaceType2, Interface2, Type2Polarity, Arg2, F, bMatched, Visited);
			Result != ESubtype::Yes)
		{
			return Result;
		}
	}
	return ESubtype::Yes;
}

// Whether Class1 inherits an interface that inherits from itself, or is one, and does not inherit Interface2 with every super
// type as written. The legacy compiler drops the super types of the interface of a ring that it validates first, by its order
// of work, and the walk of MatchAncestorInterfaces reaches no more with them dropped: it does not come to Interface2 either way.
// False of a class that inherits from itself, whose super classes that walk does not end on.
static bool IsApartPastRing(FTypeRelationContext& Relation, const FClassType& Class1, const FClassType& Interface2)
{
	const TQueryHandle<FDefinition> Target = GetClassDefinition(Relation, Interface2);
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> Visited;
	Visited.Add(GetClassDefinition(Relation, Class1));
	bool bRing = false;
	for (int32 Index = 0; Index < Visited.Num(); ++Index)
	{
		const TQueryHandle<FDefinition> Current = Visited[Index];
		const FSuperTypes& SuperTypes = *Relation.Context.Execute(SuperTypesQuery, Relation.Project, Current).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			return false;
		}
		const bool bCyclic = Relation.Context.Execute(InheritanceClosureQuery, Relation.Project, Current).Get()->bCyclic;
		bRing = bRing || bCyclic;
		if (!SuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			if (bCyclic)
			{
				return false;
			}
			Visited.AddUnique(SuperTypes.SuperClass.Definition);
		}
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			if (SuperInterface.Definition == Target)
			{
				return false;
			}
			Visited.AddUnique(SuperInterface.Definition);
		}
	}
	return bRing;
}

// As SemanticTypeUtils::IsAgentTypeExclusive (LST:5674-5679): Class is the class at the Verse path of `agent`, none if the
// program has no definition there (FindDefinitionByVersePath). False if not handled.
static bool IsAgentTypeExclusive(FTypeRelationContext& Relation, const FClassType& Class, bool& bOutAgent)
{
	bOutAgent = false;
	const FTypeRelationWords& Words = *Relation.Context.GetQueryData<FTypeRelationWords>();
	if (Class.Definition.Declaration.IsNullOrEmpty() || !(Class.Definition.Declaration.Get()->Name == Words.AgentClassName))
	{
		return true;
	}
	const TQueryHandle<FModuleParts> Module = Relation.Context.Execute(ModulePartsQuery, Relation.Project, VerseLegacy::EPackageRole::Source, Words.AgentModulePath);
	const TArray<TQueryHandle<FDefinition>> Definitions = FindModuleDefinitions(Relation.Context, Module, Words.AgentClassName);
	if (Definitions.Num() > 1)
	{
		// TODO: the first definition of the name in the order the module has them: overloads
		return false;
	}
	bOutAgent = Definitions.Num() == 1 && Definitions[0] == Class.Definition.Declaration;
	return true;
}

// As MatchClassClass (LST:1819-1932)
ESubtype MatchClassClass(FTypeRelationContext& Relation, const FClassType& Class1, ETypePolarity Type1Polarity, FTypePairs* Arg1, const TQueryHandle<FType>& ClassType2, const FClassType& Class2,
	ETypePolarity Type2Polarity, FTypePairs* Arg2, FMatchFunction F)
{
	if (!(Class1.Definition == Class2.Definition))
	{
		EClassDefinitionKind ClassKind1 = EClassDefinitionKind::Class;
		if (!GetClassKind(Relation, Class1, ClassKind1))
		{
			return ESubtype::NotHandled;
		}
		if (ClassKind1 == EClassDefinitionKind::Interface)
		{
			if (IsApartPastRing(Relation, Class1, Class2))
			{
				return ESubtype::No;
			}

			// As MatchAncestorInterfaces with neither Matched nor Visited (LST:2009-2040)
			bool bMatched = false;
			TArray<TQueryHandle<FType>, TInlineAllocator<8>> Visited;
			const ESubtype Result = MatchAncestorInterfaces(Relation, Class1, Type1Polarity, Arg1, ClassType2, Class2, Type2Polarity, Arg2, F, bMatched, Visited);
			if (Result != ESubtype::Yes)
			{
				return Result;
			}
			return bMatched ? ESubtype::Yes : ESubtype::No;
		}

		EClassDefinitionKind ClassKind2 = EClassDefinitionKind::Class;
		if (!GetClassKind(Relation, Class2, ClassKind2))
		{
			return ESubtype::NotHandled;
		}
		if (ClassKind2 == EClassDefinitionKind::Interface)
		{
			if (IsApartPastRing(Relation, Class1, Class2))
			{
				return ESubtype::No;
			}

			// The interfaces of each class of the super class chain, one that is inherited by two ways once
			bool bMatched = false;
			TArray<TQueryHandle<FType>, TInlineAllocator<8>> Visited;
			for (const FClassType* Class = &Class1; Class != nullptr;)
			{
				if (const ESubtype Result = MatchAncestorInterfaces(Relation, *Class, Type1Polarity, Arg1, ClassType2, Class2, Type2Polarity, Arg2, F, bMatched, Visited); Result != ESubtype::Yes)
				{
					return Result;
				}
				TQueryHandle<FType> Superclass;
				if (!GetAvailableSuperclass(Relation, *Class, Superclass))
				{
					return ESubtype::NotHandled;
				}
				Class = Superclass.Identity.IsZero() ? nullptr : Superclass.Get()->As<FClassType>();
			}
			return bMatched ? ESubtype::Yes : ESubtype::No;
		}

		if (!VerseLegacy::VerseFN::UploadedAtFNVersion::AgentInheritsFromEntity(Relation.UploadedAtFNVersion))
		{
			// `agent` is below no other class in such a package (LST:1858)
			bool bAgent = false;
			if (!IsAgentTypeExclusive(Relation, Class1, bAgent))
			{
				return NotHandled(Relation, "agent class");
			}
			if (bAgent)
			{
				return ESubtype::No;
			}
		}

		TQueryHandle<FType> Superclass;
		if (!GetAvailableSuperclass(Relation, Class1, Superclass))
		{
			return ESubtype::NotHandled;
		}
		if (!Superclass.Identity.IsZero())
		{
			return F(Superclass, Type1Polarity, Arg1, ClassType2, Type2Polarity, Arg2);
		}
		return ESubtype::No;
	}
	// Two uses of one instance are two classes to the legacy compiler, which relates their members and may not end on a class that names itself
	if (IsSamePositiveClass(Class1, Class2))
	{
		return ESubtype::Yes;
	}

	// Two instances of one parametric class: each definition of the one with that of the other (LST:1877-1893)
	if (Class1.Definition.Declaration.IsNullOrEmpty())
	{
		return NotHandled(Relation, "built-in class");
	}
	for (const FTypeMember& Member : Relation.Context.Execute(TypeMembersQuery, Class1.Definition.Declaration).Get()->Members)
	{
		if (Member.bNotHandled)
		{
			// TODO: a member TypeMembersQuery does not handle
			return NotHandled(Relation, "member of a class");
		}

		// As MatchDefinition (LST:1772-1817): a definition the package's upload version does not have is not matched
		const FAvailableVersion& AvailableVersion = *Relation.Context.Execute(DefinitionAvailableVersionQuery, Relation.Project, Member.Definition).Get();
		if (AvailableVersion.bHasVersion && AvailableVersion.Version > Relation.UploadedAtFNVersion)
		{
			continue;
		}

		TQueryHandle<FType> MemberType1;
		TQueryHandle<FType> MemberType2;
		if (!GetMemberType(Relation, Class1, Member.Definition, MemberType1) || !GetMemberType(Relation, Class2, Member.Definition, MemberType2))
		{
			return ESubtype::NotHandled;
		}
		if (const ESubtype Result = F(MemberType1, Type1Polarity, Arg1, MemberType2, Type2Polarity, Arg2); Result != ESubtype::Yes)
		{
			return Result;
		}
	}

	if (VerseLegacy::VerseFN::UploadedAtFNVersion::FixSubtypingIgnoringInheritedFields(Relation.UploadedAtFNVersion))
	{
		// The super types of the two are those of one class too (LST:1894-1930)
		const FSuperTypes* SuperTypes = GetSuperTypes(Relation, Class1);
		if (SuperTypes == nullptr)
		{
			return ESubtype::NotHandled;
		}
		const auto MatchSuperType = [&](const FSuperType& SuperType)
		{
			// As IsSuperTypeAvailable
			if (SuperType.AvailableAtVersion > Relation.UploadedAtFNVersion)
			{
				return ESubtype::Yes;
			}
			const TQueryHandle<FType> SuperType1 = GetSuperType(Relation, Class1, SuperType);
			const TQueryHandle<FType> SuperType2 = GetSuperType(Relation, Class2, SuperType);
			if (SuperType1.Identity.IsZero() || SuperType2.Identity.IsZero())
			{
				return ESubtype::NotHandled;
			}
			return MatchClassClass(Relation, *SuperType1.Get()->As<FClassType>(), Type1Polarity, Arg1, SuperType2, *SuperType2.Get()->As<FClassType>(), Type2Polarity, Arg2, F);
		};
		if (!SuperTypes->SuperClass.Definition.Identity.IsZero())
		{
			if (const ESubtype Result = MatchSuperType(SuperTypes->SuperClass); Result != ESubtype::Yes)
			{
				return Result;
			}
		}
		for (const FSuperType& SuperInterface : SuperTypes->SuperInterfaces)
		{
			if (const ESubtype Result = MatchSuperType(SuperInterface); Result != ESubtype::Yes)
			{
				return Result;
			}
		}
	}
	return ESubtype::Yes;
}

// As MatchNamed (LST:2043-2064)
ESubtype MatchNamed(const FNamedType& Type1, ETypePolarity Type1Polarity, FTypePairs* Arg1, const FNamedType& Type2, ETypePolarity Type2Polarity, FTypePairs* Arg2, FMatchFunction F)
{
	if (Type1.Name != Type2.Name)
	{
		return ESubtype::No;
	}
	if (const ESubtype Result = F(Type1.ValueType, Type1Polarity, Arg1, Type2.ValueType, Type2Polarity, Arg2); Result != ESubtype::Yes)
	{
		return Result;
	}
	if (Type1.bHasValue && !Type2.bHasValue)
	{
		return ESubtype::No;
	}
	return ESubtype::Yes;
}

using FElements = TArray<TQueryHandle<FType>, TInlineAllocator<8>>;

// A named element of a tuple is a named type and no flow type: Substitute keeps a named element named.
const FNamedType& AsNamedType(const TQueryHandle<FType>& Type)
{
	const FNamedType* NamedType = GetNormalType(Type).Get()->As<FNamedType>();
	check(NamedType != nullptr);
	return *NamedType;
}

// As CTupleType::ElementsWithSortedNames. The order of the names is that of their text: any one order of both tuples will do.
FElements ElementsWithSortedNames(const FTupleType& Tuple)
{
	FElements Elements(TConstArrayView<TQueryHandle<FType>>(Tuple.Elements));
	Algo::Sort(MakeArrayView(Elements).RightChop(Tuple.FirstNamedIndex), [](const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
	{
		return AsNamedType(Type1).Name < AsNamedType(Type2).Name;
	});
	return Elements;
}

// As MatchElements of two ranges (LST:2070-2087)
ESubtype MatchUnnamedElements(TConstArrayView<TQueryHandle<FType>> Elements1, ETypePolarity Type1Polarity, FTypePairs* Arg1, TConstArrayView<TQueryHandle<FType>> Elements2,
	ETypePolarity Type2Polarity, FTypePairs* Arg2, FMatchFunction F)
{
	if (Elements1.Num() != Elements2.Num())
	{
		return ESubtype::No;
	}
	for (int32 Index = 0; Index < Elements1.Num(); ++Index)
	{
		if (const ESubtype Result = F(Elements1[Index], Type1Polarity, Arg1, Elements2[Index], Type2Polarity, Arg2); Result != ESubtype::Yes)
		{
			return Result;
		}
	}
	return ESubtype::Yes;
}

// As MatchNamedElements (LST:2093-2144)
ESubtype MatchNamedElements(TConstArrayView<TQueryHandle<FType>> Elements1, ETypePolarity Type1Polarity, FTypePairs* Arg1, TConstArrayView<TQueryHandle<FType>> Elements2,
	ETypePolarity Type2Polarity, FTypePairs* Arg2, FMatchFunction F)
{
	int32 Index1 = 0;
	int32 Index2 = 0;
	while (Index1 != Elements1.Num() && Index2 != Elements2.Num())
	{
		const FNamedType& NamedElementType1 = AsNamedType(Elements1[Index1]);
		const FNamedType& NamedElementType2 = AsNamedType(Elements2[Index2]);
		if (NamedElementType1.Name < NamedElementType2.Name)
		{
			return ESubtype::No;
		}
		else if (NamedElementType2.Name < NamedElementType1.Name)
		{
			if (!NamedElementType2.bHasValue)
			{
				return ESubtype::No;
			}
			++Index2;
		}
		else
		{
			if (const ESubtype Result = F(NamedElementType1.ValueType, Type1Polarity, Arg1, NamedElementType2.ValueType, Type2Polarity, Arg2); Result != ESubtype::Yes)
			{
				return Result;
			}
			if (NamedElementType1.bHasValue && !NamedElementType2.bHasValue)
			{
				return ESubtype::No;
			}
			++Index1;
			++Index2;
		}
	}
	if (Index1 != Elements1.Num())
	{
		return ESubtype::No;
	}
	for (; Index2 != Elements2.Num(); ++Index2)
	{
		if (!AsNamedType(Elements2[Index2]).bHasValue)
		{
			return ESubtype::No;
		}
	}
	return ESubtype::Yes;
}

// As MatchElements of two ranges with where their named elements start (LST:2147-2167)
ESubtype MatchElements(TConstArrayView<TQueryHandle<FType>> ElementTypes1, int32 FirstNamedIndex1, ETypePolarity Type1Polarity, FTypePairs* Arg1,
	TConstArrayView<TQueryHandle<FType>> ElementTypes2, int32 FirstNamedIndex2, ETypePolarity Type2Polarity, FTypePairs* Arg2, FMatchFunction F)
{
	if (const ESubtype Result = MatchUnnamedElements(ElementTypes1.Left(FirstNamedIndex1), Type1Polarity, Arg1, ElementTypes2.Left(FirstNamedIndex2), Type2Polarity, Arg2, F);
		Result != ESubtype::Yes)
	{
		return Result;
	}
	return MatchNamedElements(ElementTypes1.RightChop(FirstNamedIndex1), Type1Polarity, Arg1, ElementTypes2.RightChop(FirstNamedIndex2), Type2Polarity, Arg2, F);
}

// As MatchTypeConstraintFlags (LST:2216-2223)
bool MatchTypeConstraintFlags(Verse::ETypeConstraintFlags TypeConstraintFlags1, Verse::ETypeConstraintFlags TypeConstraintFlags2, uint32 UploadedAtFNVersion)
{
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceCastableAndConcreteSubtype(UploadedAtFNVersion))
	{
		return true;
	}
	return EnumHasAllFlags(TypeConstraintFlags1, TypeConstraintFlags2);
}

// As TypeVariableBound (LST:2227-2232): null if the bound is no type of types
const FTypeType* TypeVariableBound(FTypeRelationContext& Relation, const FTypeVariableType& TypeVariable, ETypePolarity Polarity)
{
	return AsTypeType(Relation.Function, Polarity == ETypePolarity::Negative ? TypeVariable.NegativeType : TypeVariable.PositiveType);
}

bool IsUnknownBound(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type)
{
	return FindUnknownBound(Relation.Function, Type) != nullptr;
}

// As AsFlowType: the slot of the relation's table that Type names. INDEX_NONE if Type is no slot type, or one of no slot of
// the relation, which has no table or that of another analysis.
int32 FindFlowSlot(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type)
{
	if (Relation.FlowSlots == nullptr || IsUnknownBound(Relation, Type))
	{
		return INDEX_NONE;
	}
	const FSlotType* SlotType = Type.Get()->As<FSlotType>();
	if (SlotType == nullptr || !(SlotType->Owner.Member == Relation.FlowSlots->Owner.Member && SlotType->Owner.Id.Hash == Relation.FlowSlots->Owner.Id.Hash))
	{
		return INDEX_NONE;
	}
	check(Relation.FlowSlots->Slots.IsValidIndex(SlotType->Index));
	check(Relation.FlowSlots->Slots[SlotType->Index].Polarity == (SlotType->bNegative ? ETypePolarity::Negative : ETypePolarity::Positive));
	return SlotType->Index;
}

// Whether NormalType, as GetNormalTypeOrVariable gave it, is a slot type still: one of no slot of the relation
bool IsSlotType(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType)
{
	return !IsUnknownBound(Relation, NormalType) && NormalType.Get()->Kind == ETypeKind::Slot;
}

ESubtype SlotTypeNotHandled(FTypeRelationContext& Relation)
{
	return NotHandled(Relation, "live flow type with no table of its analysis");
}

// As MatchImpl (LST:2257-2637)
ESubtype MatchImpl(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType1, ETypePolarity Type1Polarity, FTypePairs* Arg1, const TQueryHandle<FType>& NormalType2,
	ETypePolarity Type2Polarity, FTypePairs* Arg2, FMatchFunction F)
{
	IQueryContext& Context = Relation.Context;

	if (IsSlotType(Relation, NormalType1) || IsSlotType(Relation, NormalType2))
	{
		return SlotTypeNotHandled(Relation);
	}

	// A type variable whose bounds are not known has no content: it is compared, and not read
	const bool bUnknownBound1 = IsUnknownBound(Relation, NormalType1);
	const bool bUnknownBound2 = IsUnknownBound(Relation, NormalType2);
	const FTypeVariableType* TypeVariable1 = bUnknownBound1 ? nullptr : NormalType1.Get()->As<FTypeVariableType>();
	if (bUnknownBound1 || TypeVariable1 != nullptr)
	{
		if (NormalType1 == NormalType2)
		{
			return ESubtype::Yes;
		}
		if (bUnknownBound1)
		{
			if (NormalType2.Get()->Kind == ETypeKind::Any)
			{
				// The bound is constrained to be within `type(false, any)`, as every bound is
				return ESubtype::Yes;
			}
			// TODO: the bound of a variable that is not known yet is a flow type, which F constrains (LST:2270-2279): flow types
			return NotHandled(Relation, "type variable with no bounds yet");
		}
		const FTypeType* TypeType1 = TypeVariableBound(Relation, *TypeVariable1, Type1Polarity);
		if (TypeType1 == nullptr)
		{
			const TQueryHandle<FType> FalseType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
			return F(TypeVariable1->PositiveType, Type1Polarity, Arg1, Context.Execute(TypeTypeQuery, FalseType, NormalType2, Verse::ETypeConstraintFlags::None), Type2Polarity, Arg2);
		}
		return F(TypeType1->PositiveType, Type1Polarity, Arg1, NormalType2, Type2Polarity, Arg2);
	}
	const FTypeVariableType* TypeVariable2 = bUnknownBound2 ? nullptr : NormalType2.Get()->As<FTypeVariableType>();
	if (bUnknownBound2 || TypeVariable2 != nullptr)
	{
		if (bUnknownBound2)
		{
			if (NormalType1.Get()->Kind == ETypeKind::False)
			{
				return ESubtype::Yes;
			}
			// TODO: as above (LST:2288-2297): flow types
			return NotHandled(Relation, "type variable with no bounds yet");
		}
		const FTypeType* TypeType2 = TypeVariableBound(Relation, *TypeVariable2, FlipPolarity(Type2Polarity));
		if (TypeType2 == nullptr)
		{
			const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
			return F(TypeVariable2->PositiveType, FlipPolarity(Type2Polarity), Arg2, Context.Execute(TypeTypeQuery, NormalType1, AnyType, Verse::ETypeConstraintFlags::None),
				FlipPolarity(Type1Polarity), Arg1);
		}
		return F(NormalType1, Type1Polarity, Arg1, TypeType2->NegativeType, Type2Polarity, Arg2);
	}

	const FType& Type1 = *NormalType1.Get();
	const FType& Type2 = *NormalType2.Get();
	if (Type1.Kind == ETypeKind::Unknown)
	{
		return ESubtype::Yes;
	}
	if (Type1.Kind == ETypeKind::False)
	{
		return ESubtype::Yes;
	}
	if (Type2.Kind == ETypeKind::Any)
	{
		return ESubtype::Yes;
	}
	if (Type2.Kind == ETypeKind::Comparable)
	{
		EComparability Comparability = EComparability::Incomparable;
		if (!GetComparability(Relation, NormalType1, Comparability))
		{
			return ESubtype::NotHandled;
		}
		if (Comparability != EComparability::Incomparable)
		{
			return ESubtype::Yes;
		}
	}
	if (Type2.Kind == ETypeKind::Persistable)
	{
		if (const ESubtype Persistable = IsPersistable(Relation, NormalType1); Persistable != ESubtype::No)
		{
			return Persistable;
		}
	}
	if (Type2.Kind == ETypeKind::Rational && Type1.Kind == ETypeKind::Int)
	{
		return ESubtype::Yes;
	}
	const FTupleType* TupleType1 = Type1.As<FTupleType>();
	const FTupleType* TupleType2 = Type2.As<FTupleType>();
	if (Type1.Kind == ETypeKind::True)
	{
		if (Type2.Kind == ETypeKind::Logic)
		{
			return ESubtype::Yes;
		}
		if (Type2.Kind == ETypeKind::Array)
		{
			return ESubtype::Yes;
		}
		if (TupleType2 != nullptr && TupleType2->Elements.Num() == 0)
		{
			return ESubtype::Yes;
		}
		if (Type2.Kind == ETypeKind::True)
		{
			return ESubtype::Yes;
		}
	}
	if (Type2.Kind == ETypeKind::True)
	{
		if (TupleType1 != nullptr && TupleType1->Elements.Num() == 0)
		{
			return ESubtype::Yes;
		}
		if (Type1.Kind == ETypeKind::True)
		{
			return ESubtype::Yes;
		}
		return ESubtype::No;
	}
	if (TupleType1 != nullptr && Type2.Kind == ETypeKind::Array && TupleType1->FirstNamedIndex == TupleType1->Elements.Num())
	{
		const TQueryHandle<FType>& ElementType2 = Type2.As<FArrayType>()->InnerType;
		for (const TQueryHandle<FType>& ElementType1 : TupleType1->Elements)
		{
			if (const ESubtype Result = F(ElementType1, Type1Polarity, Arg1, ElementType2, Type2Polarity, Arg2); Result != ESubtype::Yes)
			{
				return Result;
			}
		}
		return ESubtype::Yes;
	}
	if (TupleType1 != nullptr)
	{
		const FElements Elements1 = ElementsWithSortedNames(*TupleType1);
		if (TupleType2 != nullptr)
		{
			const FElements Elements2 = ElementsWithSortedNames(*TupleType2);
			return MatchElements(Elements1, TupleType1->FirstNamedIndex, Type1Polarity, Arg1, Elements2, TupleType2->FirstNamedIndex, Type2Polarity, Arg2, F);
		}
		if (TupleType1->Elements.Num() == 1)
		{
			// A singleton tuple is not a subtype of a single type
			return ESubtype::No;
		}
		// A tuple of named types with values may be a subtype of a single type
		return MatchElements(Elements1, TupleType1->FirstNamedIndex, Type1Polarity, Arg1, MakeArrayView(&NormalType2, 1), Type2.Kind == ETypeKind::Named ? 0 : 1, Type2Polarity, Arg2, F);
	}
	if (TupleType2 != nullptr)
	{
		if (TupleType2->Elements.Num() == 1)
		{
			// A single type is not a subtype of a singleton tuple type
			return ESubtype::No;
		}
		// A single type may be a subtype of a tuple of named types with values
		const FElements Elements2 = ElementsWithSortedNames(*TupleType2);
		return MatchElements(MakeArrayView(&NormalType1, 1), Type1.Kind == ETypeKind::Named ? 0 : 1, Type1Polarity, Arg1, Elements2, TupleType2->FirstNamedIndex, Type2Polarity, Arg2, F);
	}
	if (Type1.Kind != Type2.Kind)
	{
		return ESubtype::No;
	}
	switch (Type1.Kind)
	{
	case ETypeKind::Module:
	case ETypeKind::Enumeration:
	case ETypeKind::Path:
	case ETypeKind::Range:
		return NormalType1 == NormalType2 ? ESubtype::Yes : ESubtype::No;

	case ETypeKind::Union:
		return MatchUnionUnion(Relation, *Type1.As<FUnionType>(), Type1Polarity, Arg1, *Type2.As<FUnionType>(), Type2Polarity, Arg2, F);

	case ETypeKind::Class:
		return MatchClassClass(Relation, *Type1.As<FClassType>(), Type1Polarity, Arg1, NormalType2, *Type2.As<FClassType>(), Type2Polarity, Arg2, F);

	case ETypeKind::Array:
		return F(Type1.As<FArrayType>()->InnerType, Type1Polarity, Arg1, Type2.As<FArrayType>()->InnerType, Type2Polarity, Arg2);

	case ETypeKind::Generator:
		return F(Type1.As<FGeneratorType>()->InnerType, Type1Polarity, Arg1, Type2.As<FGeneratorType>()->InnerType, Type2Polarity, Arg2);

	case ETypeKind::Map:
	{
		const FMapType& MapType1 = *Type1.As<FMapType>();
		const FMapType& MapType2 = *Type2.As<FMapType>();
		if (MapType1.bWeak && !MapType2.bWeak)
		{
			return ESubtype::No;
		}
		if (const ESubtype Result = F(MapType1.KeyType, Type1Polarity, Arg1, MapType2.KeyType, Type2Polarity, Arg2); Result != ESubtype::Yes)
		{
			return Result;
		}
		return F(MapType1.ValueType, Type1Polarity, Arg1, MapType2.ValueType, Type2Polarity, Arg2);
	}
	case ETypeKind::Pointer:
	{
		const FPointerType& PointerType1 = *Type1.As<FPointerType>();
		const FPointerType& PointerType2 = *Type2.As<FPointerType>();
		if (const ESubtype Result = F(PointerType2.NegativeValueType, FlipPolarity(Type2Polarity), Arg2, PointerType1.NegativeValueType, FlipPolarity(Type1Polarity), Arg1);
			Result != ESubtype::Yes)
		{
			return Result;
		}
		return F(PointerType1.PositiveValueType, Type1Polarity, Arg1, PointerType2.PositiveValueType, Type2Polarity, Arg2);
	}
	case ETypeKind::Reference:
	{
		const FReferenceType& ReferenceType1 = *Type1.As<FReferenceType>();
		const FReferenceType& ReferenceType2 = *Type2.As<FReferenceType>();
		if (const ESubtype Result = F(ReferenceType2.NegativeValueType, FlipPolarity(Type2Polarity), Arg2, ReferenceType1.NegativeValueType, FlipPolarity(Type1Polarity), Arg1);
			Result != ESubtype::Yes)
		{
			return Result;
		}
		return F(ReferenceType1.PositiveValueType, Type1Polarity, Arg1, ReferenceType2.PositiveValueType, Type2Polarity, Arg2);
	}
	case ETypeKind::Option:
		return F(Type1.As<FOptionType>()->ValueType, Type1Polarity, Arg1, Type2.As<FOptionType>()->ValueType, Type2Polarity, Arg2);

	case ETypeKind::TypeType:
	{
		const FTypeType& TypeType1 = *Type1.As<FTypeType>();
		const FTypeType& TypeType2 = *Type2.As<FTypeType>();
		if (const ESubtype Result = F(TypeType2.NegativeType, FlipPolarity(Type2Polarity), Arg2, TypeType1.NegativeType, FlipPolarity(Type1Polarity), Arg1); Result != ESubtype::Yes)
		{
			return Result;
		}
		if (const ESubtype Result = F(TypeType1.PositiveType, Type1Polarity, Arg1, TypeType2.PositiveType, Type2Polarity, Arg2); Result != ESubtype::Yes)
		{
			return Result;
		}
		// `type(t, t)` of a type variable `t` whose bound is not known yet: the bound must satisfy the constraints of TypeType2.
		const TQueryHandle<FType> PositiveType1 = GetNormalTypeOrVariable(Relation, TypeType1.PositiveType);
		const TQueryHandle<FType> NegativeType1 = GetNormalTypeOrVariable(Relation, TypeType1.NegativeType);
		if (IsUnknownBound(Relation, PositiveType1))
		{
			if (NegativeType1 == PositiveType1 && TypeType2.Constraints != Verse::ETypeConstraintFlags::None)
			{
				// TODO: the bound is a flow type, which F constrains (LST:2544-2554): flow types. With no constraints it is
				// constrained to be within `type(false, any)`, as every bound is.
				return NotHandled(Relation, "type variable with no bounds yet");
			}
		}
		else if (PositiveType1.Get()->IsA<FTypeVariableType>())
		{
			const FTypeVariableType& PositiveTypeVariable1 = *PositiveType1.Get()->As<FTypeVariableType>();
			if (NegativeType1 == PositiveType1 && TypeVariableBound(Relation, PositiveTypeVariable1, Type1Polarity) == nullptr)
			{
				const TQueryHandle<FType> FalseType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
				const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
				return F(PositiveTypeVariable1.PositiveType, Type1Polarity, Arg1, Context.Execute(TypeTypeQuery, FalseType, AnyType, TypeType2.Constraints), Type2Polarity, Arg2);
			}
		}
		return MatchTypeConstraintFlags(TypeType1.Constraints, TypeType2.Constraints, Relation.UploadedAtFNVersion) ? ESubtype::Yes : ESubtype::No;
	}
	case ETypeKind::Function:
	{
		const FFunctionType& FunctionType1 = *Type1.As<FFunctionType>();
		const FFunctionType& FunctionType2 = *Type2.As<FFunctionType>();
		if (!FunctionType2.Effects.HasAll(FunctionType1.Effects))
		{
			return ESubtype::No;
		}
		// Function types are co-variant in return and contra-variant in parameter
		if (const ESubtype Result = F(FunctionType2.ParamsType, FlipPolarity(Type2Polarity), Arg2, FunctionType1.ParamsType, FlipPolarity(Type1Polarity), Arg1); Result != ESubtype::Yes)
		{
			return Result;
		}
		return F(FunctionType1.ReturnType, Type1Polarity, Arg1, FunctionType2.ReturnType, Type2Polarity, Arg2);
	}
	case ETypeKind::Named:
		return MatchNamed(*Type1.As<FNamedType>(), Type1Polarity, Arg1, *Type2.As<FNamedType>(), Type2Polarity, Arg2, F);

	case ETypeKind::Int:
	{
		const FIntType& IntType1 = *Type1.As<FIntType>();
		const FIntType& IntType2 = *Type2.As<FIntType>();

		// A bound that is not finite is the least of a Min and the greatest of a Max
		if (IntType2.Min.bFinite && (!IntType1.Min.bFinite || IntType1.Min.Value < IntType2.Min.Value))
		{
			return ESubtype::No;
		}
		if (IntType2.Max.bFinite && (!IntType1.Max.bFinite || IntType1.Max.Value > IntType2.Max.Value))
		{
			return ESubtype::No;
		}
		return ESubtype::Yes;
	}
	case ETypeKind::Float:
	{
		const FFloatType& FloatType1 = *Type1.As<FFloatType>();
		const FFloatType& FloatType2 = *Type2.As<FFloatType>();
		if (uLang::CMath::FloatRanking(FloatType1.Min) < uLang::CMath::FloatRanking(FloatType2.Min))
		{
			return ESubtype::No;
		}
		if (uLang::CMath::FloatRanking(FloatType1.Max) > uLang::CMath::FloatRanking(FloatType2.Max))
		{
			return ESubtype::No;
		}
		return ESubtype::Yes;
	}
	case ETypeKind::Object:
	case ETypeKind::Logic:
	case ETypeKind::Rational:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
		return ESubtype::Yes;

	// The conditions before the switch handle these
	case ETypeKind::Unknown:
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Void:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Tuple:
	case ETypeKind::Variable:
	case ETypeKind::Persistable:
	case ETypeKind::Alias:
	case ETypeKind::Slot:
	default:
		checkNoEntry();
		return ESubtype::No;
	}
}

// As FlattenType (LST:2639-2679): FixVoidType, then FixTypeVariable
TQueryHandle<FType> FlattenType(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType, ETypePolarity TypePolarity)
{
	if (IsUnknownBound(Relation, NormalType))
	{
		// A variable of a `where`, which is of no explicit type parameter
		return NormalType;
	}

	const FType& Type = *NormalType.Get();
	if (Type.Kind == ETypeKind::Void)
	{
		return Relation.Context.Execute(GlobalTypeQuery, TypePolarity == ETypePolarity::Negative ? ETypeKind::Any : ETypeKind::True);
	}
	if (const FTypeVariableType* TypeVariable = Type.As<FTypeVariableType>(); TypeVariable != nullptr && !TypeVariable->ExplicitParamVariable.IsNullOrEmpty())
	{
		return TQueryHandle<FType>(TypeVariable->ExplicitParamVariable);
	}
	return NormalType;
}

} // namespace

TQueryHandle<FType> GetNormalTypeOrVariable(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type)
{
	if (IsUnknownBound(Relation, Type))
	{
		return Type;
	}
	if (Type.Get()->Kind == ETypeKind::Slot)
	{
		// No alias is of a slot type. One of no slot of the relation stays: see IsSlotType.
		const int32 FlowType = FindFlowSlot(Relation, Type);
		if (FlowType == INDEX_NONE)
		{
			return Type;
		}
		const TQueryHandle<FType> Child = Relation.FlowSlots->Slots[FlowType].Child;
		return IsUnknownBound(Relation, Child) ? Child : GetNormalType(Child);
	}
	return GetNormalType(Type);
}

// As IsUnknownTypeImpl (LST:5018-5083). Visited: the slots it is in the child of.
static bool IsUnknownTypeImpl(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type, TArray<int32, TInlineAllocator<8>>& Visited)
{
	if (Type.IsNullOrEmpty())
	{
		return true;
	}
	if (const int32 FlowType = FindFlowSlot(Relation, Type); FlowType != INDEX_NONE)
	{
		if (Visited.Contains(FlowType))
		{
			return false;
		}
		Visited.Add(FlowType);
		return IsUnknownTypeImpl(Relation, TQueryHandle<FType>(Relation.FlowSlots->Slots[FlowType].Child), Visited);
	}
	const TQueryHandle<FType> NormalTypeHandle = GetNormalTypeOrVariable(Relation, Type);
	if (IsUnknownBound(Relation, NormalTypeHandle) || IsSlotType(Relation, NormalTypeHandle))
	{
		return false;
	}
	const auto IsUnknown = [&Relation, &Visited](const TQueryHandle<FType>& Part) { return IsUnknownTypeImpl(Relation, Part, Visited); };
	const FType& NormalType = *NormalTypeHandle.Get();
	if (const FPointerType* PointerType = NormalType.As<FPointerType>())
	{
		return IsUnknown(PointerType->NegativeValueType) || IsUnknown(PointerType->PositiveValueType);
	}
	if (const FReferenceType* ReferenceType = NormalType.As<FReferenceType>())
	{
		return IsUnknown(ReferenceType->NegativeValueType) || IsUnknown(ReferenceType->PositiveValueType);
	}
	if (const FArrayType* ArrayType = NormalType.As<FArrayType>())
	{
		return IsUnknown(ArrayType->InnerType);
	}
	if (const FMapType* MapType = NormalType.As<FMapType>())
	{
		return IsUnknown(MapType->KeyType) || IsUnknown(MapType->ValueType);
	}
	if (const FOptionType* OptionType = NormalType.As<FOptionType>())
	{
		return IsUnknown(OptionType->ValueType);
	}
	if (const FTupleType* TupleType = NormalType.As<FTupleType>())
	{
		return TupleType->Elements.ContainsByPredicate(IsUnknown);
	}
	if (const FFunctionType* FunctionType = NormalType.As<FFunctionType>())
	{
		return IsUnknown(FunctionType->ParamsType) || IsUnknown(FunctionType->ReturnType);
	}
	return NormalType.Kind == ETypeKind::Unknown;
}

bool IsUnknownType(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type)
{
	TArray<int32, TInlineAllocator<8>> Visited;
	return IsUnknownTypeImpl(Relation, Type, Visited);
}

namespace
{

// As ConnectedFlowTypes (LST:2695-2709): an edge is in the list of each end
bool ConnectedFlowTypes(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	const int32 FlowType1 = FindFlowSlot(Relation, Type1);
	const int32 FlowType2 = FindFlowSlot(Relation, Type2);
	return FlowType1 != INDEX_NONE && FlowType2 != INDEX_NONE && Relation.FlowSlots->Slots[FlowType1].FlowEdges.Contains(FlowType2);
}

// As Admissable with Visited (LST:2714-2738)
ESubtype AdmissableImpl(FTypeRelationContext& Relation, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType, FTypePairs& Visited)
{
	if (Visited.ContainsByPredicate([&](const FTypePair& Pair) { return Pair.Type1 == NegativeType && Pair.Type2 == PositiveType; }))
	{
		return ESubtype::Yes;
	}
	Visited.Add(FTypePair{NegativeType, PositiveType});

	if (ConnectedFlowTypes(Relation, NegativeType, PositiveType))
	{
		return ESubtype::Yes;
	}
	return Match(Relation, GetNormalTypeOrVariable(Relation, NegativeType), ETypePolarity::Negative, nullptr, GetNormalTypeOrVariable(Relation, PositiveType), ETypePolarity::Positive, nullptr,
		[&](const TQueryHandle<FType>& NegativeElementType, ETypePolarity, FTypePairs*, const TQueryHandle<FType>& PositiveElementType, ETypePolarity, FTypePairs*)
		{
			return AdmissableImpl(Relation, NegativeElementType, PositiveElementType, Visited);
		});
}
} // namespace

namespace
{
using FVisitedClasses = TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>>;

// As CClass::GetComparability with VisitSet of a class or an interface (LegacySemanticClass.cpp:827-849): whether it, a class
// up its super class chain or an interface of one of those has `unique`, by its name. False if not handled.
// bPastRing: the walk has gone on from a class that inherits from itself. No `unique` on a walk over the lists as they are
// written is none over what the legacy compiler leaves of them; one found past such a class is not handled.
bool GetClassComparability(FTypeRelationContext& Relation, const FBuiltInTable& Table, const TQueryHandle<FDefinition>& Class, FVisitedClasses& Visited, bool& bPastRing,
	EComparability& OutComparability)
{
	IQueryContext& Context = Relation.Context;

	OutComparability = EComparability::Incomparable;
	for (TQueryHandle<FDefinition> DefinitionClass = Class; !DefinitionClass.Identity.IsZero();)
	{
		// As TryMarkVisited
		if (Visited.Contains(DefinitionClass))
		{
			break;
		}
		Visited.Add(DefinitionClass);

		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Relation.Project, DefinitionClass).Get();
		const ESpecifier Unique = Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClassHack(Attributes.MacroAttributes, Table.UniqueClass);
		if (Unique == ESpecifier::Yes && bPastRing)
		{
			// TODO: the super types of a class that inherits from itself, which the legacy compiler drops of the class of a ring
			// that it validates first, in the order of its work (the Deferred_ValidateCycles task of AnalyzeClass, LSA:6351-6363)
			NotHandled(Relation, "ring of classes");
			return false;
		}
		if (Unique == ESpecifier::Yes)
		{
			OutComparability = EComparability::ComparableAndHashable;
			return true;
		}
		if (Unique == ESpecifier::NotHandled)
		{
			// TODO: an attribute of the macro of a class that is not handled (DefinitionAttributesQuery)
			NotHandled(Relation, "attributes of a class");
			return false;
		}

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Relation.Project, DefinitionClass).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			// TODO: a super type list that is not handled (SuperTypesQuery)
			NotHandled(Relation, "super types");
			return false;
		}
		if (Context.Execute(InheritanceClosureQuery, Relation.Project, DefinitionClass).Get()->bCyclic)
		{
			bPastRing = true;
		}
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			EComparability InterfaceComparability = EComparability::Incomparable;
			if (!GetClassComparability(Relation, Table, SuperInterface.Definition, Visited, bPastRing, InterfaceComparability))
			{
				return false;
			}
			if (InterfaceComparability == EComparability::ComparableAndHashable)
			{
				OutComparability = EComparability::ComparableAndHashable;
				return true;
			}
		}
		DefinitionClass = SuperTypes.SuperClass.Definition;
	}
	return true;
}

// As CClass::GetComparability of a struct (LegacySemanticClass.cpp:769-824). False if not handled.
bool GetStructComparability(FTypeRelationContext& Relation, const FBuiltInTable& Table, const TQueryHandle<FType>& StructType, const FClassType& Struct, EComparability& OutComparability)
{
	IQueryContext& Context = Relation.Context;
	const TQueryHandle<FDefinition>& Definition = Struct.Definition.Declaration;

	// "Structs are only comparable following the versioned change to require struct fields to be public."
	OutComparability = EComparability::Incomparable;
	const FScope& Scope = *Definition.Get()->Scope.Get();
	if (!Scope.Package.Identity.IsZero() && !AreStructFieldsPublicAtVerseVersion(Context, Scope.Package.Get()->EffectiveVerseVersion))
	{
		return true;
	}

	// TODO: a struct with `@import_as`, whose text is an argument of an attribute, and one that is `native` in a package that
	// does not enable VNI, which is comparable only with `uht_comparable`, no class of the built-in table (GetImportAsMode,
	// LegacySemanticClass.cpp:37-54, 776-791). Nothing here tests for `import_as`: a struct with it is not handled because
	// DefinitionAttributesQuery handles no attribute that is a call. Once it does, an opaque import (`@import_as("*")`) must be
	// tested for, which is incomparable (LegacySemanticClass.cpp:780-783): attribute expressions
	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Relation.Project, Definition).Get();
	if (IsNativeClass(Table, Attributes) != ESpecifier::No)
	{
		NotHandled(Relation, "comparability of a native struct");
		return false;
	}

	// "A struct that contains itself is rejected with ErrSemantic_StructContainsItself. Stop here, rather than recursing forever."
	if (Relation.ComparabilityInProgress.Contains(StructType))
	{
		OutComparability = EComparability::ComparableAndHashable;
		return true;
	}
	Relation.ComparabilityInProgress.Add(StructType);
	ON_SCOPE_EXIT { Relation.ComparabilityInProgress.Pop(EAllowShrinking::No); };

	// "Otherwise, if a struct has only comparable fields, it is considered to be comparable."
	bool bAllDataMembersAreHashable = true;
	for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Definition).Get()->Members)
	{
		if (Member.bNotHandled)
		{
			// TODO: a member TypeMembersQuery does not handle
			NotHandled(Relation, "member of a struct");
			return false;
		}
		if (Member.Definition.Get()->Kind != EDeclarationKind::Data)
		{
			continue;
		}

		// TODO: a data member with no type is incomparable. One whose type is not handled says not handled.
		TQueryHandle<FType> MemberType;
		if (!GetMemberType(Relation, Struct, Member.Definition, MemberType))
		{
			return false;
		}
		EComparability DataMemberComparability = EComparability::Incomparable;
		if (!GetComparability(Relation, GetNormalTypeOrVariable(Relation, MemberType), DataMemberComparability))
		{
			return false;
		}
		if (DataMemberComparability == EComparability::Incomparable)
		{
			return true;
		}
		bAllDataMembersAreHashable = bAllDataMembersAreHashable && DataMemberComparability == EComparability::ComparableAndHashable;
	}

	// "The struct is only hashable if all data members are hashable."
	OutComparability = bAllDataMembersAreHashable ? EComparability::ComparableAndHashable : EComparability::Comparable;
	return true;
}

// As CUnion::GetComparability
bool GetUnionComparability(FTypeRelationContext& Relation, const TQueryHandle<FType>& UnionType, EComparability& OutComparability)
{
	// As bIsComparing: a union that contains itself
	if (Relation.ComparabilityInProgress.Contains(UnionType))
	{
		OutComparability = EComparability::ComparableAndHashable;
		return true;
	}
	Relation.ComparabilityInProgress.Add(UnionType);
	ON_SCOPE_EXIT { Relation.ComparabilityInProgress.Pop(EAllowShrinking::No); };

	bool bAllPayloadsAreHashable = true;
	const FUnionType& Union = *UnionType.Get()->As<FUnionType>();
	for (const FTypeMember& Member : Relation.Context.Execute(TypeMembersQuery, Union.Definition.Declaration).Get()->Members)
	{
		TQueryHandle<FType> VariantPayloadType;
		if (!GetVariantPayloadType(Relation, Union, Member.Definition, VariantPayloadType))
		{
			return false;
		}
		const TQueryHandle<FType> PayloadType = GetNormalTypeOrVariable(Relation, VariantPayloadType);
		if (PayloadType.Get()->Kind == ETypeKind::Void)
		{
			continue;
		}
		EComparability PayloadComparability = EComparability::Incomparable;
		if (!GetComparability(Relation, PayloadType, PayloadComparability))
		{
			return false;
		}
		if (PayloadComparability == EComparability::Incomparable)
		{
			return true;
		}
		bAllPayloadsAreHashable = bAllPayloadsAreHashable && PayloadComparability == EComparability::ComparableAndHashable;
	}

	OutComparability = bAllPayloadsAreHashable ? EComparability::ComparableAndHashable : EComparability::Comparable;
	return true;
}

// As IsUnionDistinct (LST:4772-4808) of two unions: "Two instantiations share a value if any variant's payloads overlap"
ESubtype IsUnionDistinct(FTypeRelationContext& Relation, const TQueryHandle<FType>& UnionType1, const TQueryHandle<FType>& UnionType2)
{
	if (!(UnionType1.Get()->As<FUnionType>()->Definition == UnionType2.Get()->As<FUnionType>()->Definition))
	{
		return ESubtype::Yes;
	}
	const TQueryHandle<FType> PositiveType1 = AsPositive(Relation.Context, UnionType1);
	const TQueryHandle<FType> PositiveType2 = AsPositive(Relation.Context, UnionType2);

	// "A recursive union reaches the same pair again through its own payloads. Values are finite, so a shared value can't
	// depend on that path; treat it as sharing nothing." The pairs in progress, two entries each.
	for (int32 Index = 0; Index + 1 < Relation.DistinctnessInProgress.Num(); Index += 2)
	{
		const TQueryHandle<FType>& First = Relation.DistinctnessInProgress[Index];
		const TQueryHandle<FType>& Second = Relation.DistinctnessInProgress[Index + 1];
		if ((First == PositiveType1 && Second == PositiveType2) || (First == PositiveType2 && Second == PositiveType1))
		{
			return ESubtype::Yes;
		}
	}
	Relation.DistinctnessInProgress.Add(PositiveType1);
	Relation.DistinctnessInProgress.Add(PositiveType2);
	ON_SCOPE_EXIT { Relation.DistinctnessInProgress.SetNum(Relation.DistinctnessInProgress.Num() - 2, EAllowShrinking::No); };

	const FUnionType& Union1 = *PositiveType1.Get()->As<FUnionType>();
	const FUnionType& Union2 = *PositiveType2.Get()->As<FUnionType>();
	for (const FTypeMember& Member : Relation.Context.Execute(TypeMembersQuery, Union1.Definition.Declaration).Get()->Members)
	{
		TQueryHandle<FType> PayloadType1;
		TQueryHandle<FType> PayloadType2;
		if (!GetVariantPayloadType(Relation, Union1, Member.Definition, PayloadType1) || !GetVariantPayloadType(Relation, Union2, Member.Definition, PayloadType2))
		{
			return ESubtype::NotHandled;
		}
		if (const ESubtype Distinct = AreDomainsDistinct(Relation, PayloadType1, PayloadType2); Distinct != ESubtype::Yes)
		{
			return Distinct;
		}
	}
	return ESubtype::Yes;
}

// Two unions of one definition joined or met: the union of the definition with each argument joined or met, negative if
// both unions are. The join of two positive unions and the meet of two negative ones widen each argument: its negative
// type is met and its positive type joined. The meet of two positive unions and the join of two negative ones narrow it:
// its negative type is joined and its positive type met. The arguments alone are read: the legacy compiler holds an
// argument as a flow type, and both its join and its meet of two flow types then give the widened list (MergeChild,
// LST:578-611).
// Null if not handled; bCommon is false of two unions of other definitions.
TQueryHandle<FType> CombineUnions(FTypeRelationContext& Relation, const FUnionType& Union1, const FUnionType& Union2, bool bJoin, bool& bCommon)
{
	bCommon = Union1.Definition == Union2.Definition;
	if (!bCommon)
	{
		return TQueryHandle<FType>();
	}

	// The widened list as JoinTypeVariableSubstitutions, the narrowed one as MeetTypeVariableSubstitutions (LST:1615-1668)
	check(Union1.TypeVariableSubstitutions.Num() == Union2.TypeVariableSubstitutions.Num());
	const bool bNegative = Union1.bNegative && Union2.bNegative;
	const bool bJoinLists = bJoin != bNegative;
	FTypeVariableSubstitutionList Substitutions;
	for (int32 Index = 0; Index < Union1.TypeVariableSubstitutions.Num(); ++Index)
	{
		const FTypeVariableSubstitution& Substitution1 = Union1.TypeVariableSubstitutions[Index];
		const FTypeVariableSubstitution& Substitution2 = Union2.TypeVariableSubstitutions[Index];
		FTypeVariableSubstitution Substitution;
		Substitution.TypeVariable = Substitution1.TypeVariable;
		Substitution.NegativeType = bJoinLists ? Meet(Relation, Substitution1.NegativeType, Substitution2.NegativeType) : Join(Relation, Substitution1.NegativeType, Substitution2.NegativeType);
		if (!Substitution.NegativeType.Identity.IsZero())
		{
			Substitution.PositiveType = bJoinLists ? Join(Relation, Substitution1.PositiveType, Substitution2.PositiveType) : Meet(Relation, Substitution1.PositiveType, Substitution2.PositiveType);
		}
		if (Substitution.NegativeType.Identity.IsZero() || Substitution.PositiveType.Identity.IsZero())
		{
			// What Meet and Join do not handle, with their reason
			return TQueryHandle<FType>();
		}
		Substitutions.Substitutions.Add(MoveTemp(Substitution));
	}
	return Relation.Context.Execute(UnionTypeQuery, Union1.Definition, bNegative, Substitutions);
}
} // namespace

bool GetComparability(FTypeRelationContext& Relation, const TQueryHandle<FType>& InNormalType, EComparability& OutComparability)
{
	OutComparability = EComparability::Incomparable;

	// A slot type is its own normal type to who has no table
	const TQueryHandle<FType> NormalType = GetNormalTypeOrVariable(Relation, InNormalType);
	if (IsSlotType(Relation, NormalType))
	{
		SlotTypeNotHandled(Relation);
		return false;
	}
	if (IsUnknownBound(Relation, NormalType))
	{
		// TODO: the bound of a variable that is not known yet is a flow type (CTypeVariable::GetComparability): flow types
		NotHandled(Relation, "type variable with no bounds yet");
		return false;
	}

	const FType& Type = *NormalType.Get();
	switch (Type.Kind)
	{
	// As CGlobalType::GetComparability
	case ETypeKind::False:
	case ETypeKind::Comparable:
	case ETypeKind::Object:
	case ETypeKind::Logic:
	case ETypeKind::True:
	case ETypeKind::Rational:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
		OutComparability = EComparability::ComparableAndHashable;
		return true;

	case ETypeKind::Void:
		OutComparability = EComparability::Comparable;
		return true;

	case ETypeKind::Int:
	case ETypeKind::Float:
	case ETypeKind::Enumeration:
		OutComparability = EComparability::ComparableAndHashable;
		return true;

	case ETypeKind::Option:
		return GetComparability(Relation, GetNormalTypeOrVariable(Relation, Type.As<FOptionType>()->ValueType), OutComparability);

	case ETypeKind::Array:
	{
		const TQueryHandle<FType> ElementType = GetNormalTypeOrVariable(Relation, Type.As<FArrayType>()->InnerType);

		// As IsStringType, which a backend hashes
		if (!IsUnknownBound(Relation, ElementType) && ElementType.Get()->Kind == ETypeKind::Char8)
		{
			OutComparability = EComparability::ComparableAndHashable;
			return true;
		}
		EComparability ElementComparability = EComparability::Incomparable;
		if (!GetComparability(Relation, ElementType, ElementComparability))
		{
			return false;
		}
		OutComparability = ElementComparability != EComparability::Incomparable ? EComparability::Comparable : EComparability::Incomparable;
		return true;
	}
	case ETypeKind::Map:
	{
		const FMapType& MapType = *Type.As<FMapType>();
		if (MapType.bWeak)
		{
			return true;
		}
		EComparability KeyComparability = EComparability::Incomparable;
		if (!GetComparability(Relation, GetNormalTypeOrVariable(Relation, MapType.KeyType), KeyComparability))
		{
			return false;
		}
		if (KeyComparability == EComparability::Incomparable)
		{
			return true;
		}
		EComparability ValueComparability = EComparability::Incomparable;
		if (!GetComparability(Relation, GetNormalTypeOrVariable(Relation, MapType.ValueType), ValueComparability))
		{
			return false;
		}
		OutComparability = ValueComparability != EComparability::Incomparable ? EComparability::Comparable : EComparability::Incomparable;
		return true;
	}
	case ETypeKind::Tuple:
	{
		// The comparability of the least comparable element
		bool bAllElementsAreHashable = true;
		for (const TQueryHandle<FType>& Element : Type.As<FTupleType>()->Elements)
		{
			EComparability ElementComparability = EComparability::Incomparable;
			if (!GetComparability(Relation, GetNormalTypeOrVariable(Relation, Element), ElementComparability))
			{
				return false;
			}
			if (ElementComparability == EComparability::Incomparable)
			{
				return true;
			}
			bAllElementsAreHashable = bAllElementsAreHashable && ElementComparability == EComparability::ComparableAndHashable;
		}
		OutComparability = bAllElementsAreHashable ? EComparability::ComparableAndHashable : EComparability::Comparable;
		return true;
	}
	case ETypeKind::Variable:
	{
		// As CTypeVariable::GetComparability: that of the positive type of the bound, if the bound is a type of types
		const FTypeType* TypeType = AsTypeType(Relation.Function, Type.As<FTypeVariableType>()->PositiveType);
		if (TypeType == nullptr)
		{
			return true;
		}

		// Variables that bound each other, `t:subtype(u), u:subtype(t)`: no bound says that one is comparable. The legacy
		// compiler never ends there.
		if (Relation.ComparabilityInProgress.Contains(NormalType))
		{
			return true;
		}
		Relation.ComparabilityInProgress.Add(NormalType);
		ON_SCOPE_EXIT { Relation.ComparabilityInProgress.Pop(EAllowShrinking::No); };
		return GetComparability(Relation, GetNormalTypeOrVariable(Relation, TypeType->PositiveType), OutComparability);
	}
	case ETypeKind::Class:
	{
		// As CClass::GetComparability (LegacySemanticClass.cpp:765-850)
		const FClassType& Class = *Type.As<FClassType>();
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (!GetClassKind(Relation, Class, ClassKind))
		{
			return false;
		}
		const FBuiltInTable& Table = *Relation.Context.Execute(BuiltInTableQuery).Get();
		if (ClassKind == EClassDefinitionKind::Struct)
		{
			return GetStructComparability(Relation, Table, NormalType, Class, OutComparability);
		}

		// The classes an instance of a parametric class inherits from are those its class does, with other arguments
		FVisitedClasses Visited;
		bool bPastRing = false;
		return GetClassComparability(Relation, Table, GetClassDefinition(Relation, Class), Visited, bPastRing, OutComparability);
	}

	case ETypeKind::Union:
		return GetUnionComparability(Relation, NormalType, OutComparability);

	// As CNormalType::GetComparability
	case ETypeKind::Unknown:
	case ETypeKind::Any:
	case ETypeKind::Path:
	case ETypeKind::Range:
	case ETypeKind::TypeType:
	case ETypeKind::Module:
	case ETypeKind::Generator:
	case ETypeKind::Pointer:
	case ETypeKind::Reference:
	case ETypeKind::Function:
	case ETypeKind::Named:
	case ETypeKind::Persistable:
	case ETypeKind::Alias:
	case ETypeKind::Slot:
	default:
		return true;
	}
}

ESubtype IsPersistable(FTypeRelationContext& Relation, const TQueryHandle<FType>& InNormalType)
{
	const TQueryHandle<FType> NormalType = GetNormalTypeOrVariable(Relation, InNormalType);
	if (IsSlotType(Relation, NormalType))
	{
		return SlotTypeNotHandled(Relation);
	}
	if (IsUnknownBound(Relation, NormalType))
	{
		// As CTypeVariable::IsPersistable
		return ESubtype::No;
	}

	const FType& Type = *NormalType.Get();
	switch (Type.Kind)
	{
	// As CGlobalType::IsPersistable
	case ETypeKind::False:
	case ETypeKind::Void:
	case ETypeKind::Logic:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
	case ETypeKind::Object:
	case ETypeKind::Persistable:
		return ESubtype::Yes;

	case ETypeKind::Unknown:
	case ETypeKind::Int:
	case ETypeKind::Float:
		return ESubtype::Yes;

	case ETypeKind::Option:
		return IsPersistable(Relation, GetNormalTypeOrVariable(Relation, Type.As<FOptionType>()->ValueType));

	case ETypeKind::Array:
		return IsPersistable(Relation, GetNormalTypeOrVariable(Relation, Type.As<FArrayType>()->InnerType));

	case ETypeKind::Map:
	{
		const FMapType& MapType = *Type.As<FMapType>();
		if (MapType.bWeak)
		{
			return ESubtype::No;
		}
		if (const ESubtype Key = IsPersistable(Relation, GetNormalTypeOrVariable(Relation, MapType.KeyType)); Key != ESubtype::Yes)
		{
			return Key;
		}
		return IsPersistable(Relation, GetNormalTypeOrVariable(Relation, MapType.ValueType));
	}
	case ETypeKind::Tuple:
		for (const TQueryHandle<FType>& Element : Type.As<FTupleType>()->Elements)
		{
			if (const ESubtype ElementPersistable = IsPersistable(Relation, GetNormalTypeOrVariable(Relation, Element)); ElementPersistable != ESubtype::Yes)
			{
				return ElementPersistable;
			}
		}
		return ESubtype::Yes;

	case ETypeKind::Class:
	{
		// As CClass::IsPersistable: no interface is
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (!GetClassKind(Relation, *Type.As<FClassType>(), ClassKind))
		{
			return ESubtype::NotHandled;
		}
		if (ClassKind == EClassDefinitionKind::Interface)
		{
			return ESubtype::No;
		}

		// `persistable` among the attributes of the macro, by its name (HasAttributeClassHack, LegacySemanticClass.cpp:852-856).
		// Not ClassSpecifiersQuery: no relation opens it.
		const FDefinitionAttributes& Attributes = *Relation.Context.Execute(DefinitionAttributesQuery, Relation.Project, GetClassDefinition(Relation, *Type.As<FClassType>())).Get();
		const FBuiltInTable& Table = *Relation.Context.Execute(BuiltInTableQuery).Get();
		switch (Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClassHack(Attributes.MacroAttributes, Table.PersistableClass))
		{
		case ESpecifier::Yes:
			return ESubtype::Yes;
		case ESpecifier::No:
			return ESubtype::No;
		case ESpecifier::NotHandled:
		default:
			// TODO: an attribute of the macro of a class that is not handled (DefinitionAttributesQuery)
			return NotHandled(Relation, "attributes of a class");
		}
	}
	case ETypeKind::Enumeration:
	{
		// As CEnumeration::IsPersistable
		const FTypeDefinition& Enumeration = static_cast<const FDefinitionType&>(Type).Definition;
		if (Enumeration.Declaration.IsNullOrEmpty())
		{
			// TODO: a built-in enumeration, which is a definition of no member of the source (FTypeDefinition)
			return NotHandled(Relation, "built-in enumeration");
		}
		switch (Relation.Context.Execute(EnumSpecifiersQuery, Relation.Project, Enumeration.Declaration).Get()->Persistable)
		{
		case ESpecifier::Yes:
			return ESubtype::Yes;
		case ESpecifier::No:
			return ESubtype::No;
		case ESpecifier::NotHandled:
		default:
			// TODO: an attribute of the macro of an enumeration that is not handled (DefinitionAttributesQuery)
			return NotHandled(Relation, "attributes of an enumeration");
		}
	}

	case ETypeKind::Union:
		// As CUnion::IsPersistable
		switch (Relation.Context.Execute(UnionSpecifiersQuery, Relation.Project, Type.As<FUnionType>()->Definition.Declaration).Get()->Persistable)
		{
		case ESpecifier::Yes:
			return ESubtype::Yes;
		case ESpecifier::No:
			return ESubtype::No;
		case ESpecifier::NotHandled:
		default:
			// TODO: an attribute of the macro of a union that is not handled (DefinitionAttributesQuery)
			return NotHandled(Relation, "attributes of a union");
		}

	// Not persistable
	case ETypeKind::True:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Rational:
	case ETypeKind::Path:
	case ETypeKind::Range:
	case ETypeKind::TypeType:
	case ETypeKind::Module:
	case ETypeKind::Generator:
	case ETypeKind::Pointer:
	case ETypeKind::Reference:
	case ETypeKind::Function:
	case ETypeKind::Variable:
	case ETypeKind::Named:
	case ETypeKind::Alias:
	case ETypeKind::Slot:
	default:
		return ESubtype::No;
	}
}

// As CInstantiatedClass::CreateNormalType of what Substitute makes of a class: CClass::Instantiate, up to where the instance is
// looked up (LSC:983-1019, 1057-1069). The class is known by its list, so that of the class's own list is the class itself.
static TQueryHandle<FType> SubstituteClass(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType, const FClassType& Class, ETypePolarity Polarity,
	TConstArrayView<FTypeVariableSubstitution> Substitutions)
{
	if (Class.Definition.Declaration.IsNullOrEmpty() || Class.Definition.Declaration.Get()->Kind != EDeclarationKind::Function)
	{
		// "Only function-scoped classes can be instantiated"
		return ClassType;
	}

	FTypeVariableSubstitutionList InstTypeVariables;
	for (const FTypeVariableSubstitution& TypeVariable : Class.TypeVariableSubstitutions)
	{
		FTypeVariableSubstitution InstTypeVariable;
		InstTypeVariable.TypeVariable = TypeVariable.TypeVariable;
		InstTypeVariable.NegativeType = Substitute(Relation, TypeVariable.NegativeType, ETypePolarity::Negative, Substitutions);
		InstTypeVariable.PositiveType = Substitute(Relation, TypeVariable.PositiveType, ETypePolarity::Positive, Substitutions);
		if (InstTypeVariable.NegativeType.Identity.IsZero() || InstTypeVariable.PositiveType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		InstTypeVariables.Substitutions.Add(MoveTemp(InstTypeVariable));
	}
	return Relation.Context.Execute(ClassTypeQuery, Class.Definition, Polarity == ETypePolarity::Negative, InstTypeVariables);
}

// As CInstantiatedUnion::CreateNormalType of what Substitute makes of a union: CUnion::Instantiate, up to where the instance
// is looked up
static TQueryHandle<FType> SubstituteUnion(FTypeRelationContext& Relation, const TQueryHandle<FType>& UnionType, const FUnionType& Union, ETypePolarity Polarity,
	TConstArrayView<FTypeVariableSubstitution> Substitutions)
{
	if (Union.Definition.Declaration.Get()->Kind != EDeclarationKind::Function)
	{
		// InstantiatePositiveUnion makes none of a union that is in no function
		return UnionType;
	}

	FTypeVariableSubstitutionList InstTypeVariables;
	for (const FTypeVariableSubstitution& TypeVariable : Union.TypeVariableSubstitutions)
	{
		FTypeVariableSubstitution InstTypeVariable;
		InstTypeVariable.TypeVariable = TypeVariable.TypeVariable;
		InstTypeVariable.NegativeType = Substitute(Relation, TypeVariable.NegativeType, ETypePolarity::Negative, Substitutions);
		InstTypeVariable.PositiveType = Substitute(Relation, TypeVariable.PositiveType, ETypePolarity::Positive, Substitutions);
		if (InstTypeVariable.NegativeType.Identity.IsZero() || InstTypeVariable.PositiveType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		InstTypeVariables.Substitutions.Add(MoveTemp(InstTypeVariable));
	}
	return Relation.Context.Execute(UnionTypeQuery, Union.Definition, Polarity == ETypePolarity::Negative, InstTypeVariables);
}

TQueryHandle<FType> Substitute(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type, ETypePolarity Polarity, TConstArrayView<FTypeVariableSubstitution> Substitutions)
{
	// As SemanticTypeUtils::Substitute (LST:763-982). Of a flow type its child is substituted (LST:765-810): no flow type is
	// made of one whose constraints are not its child's.
	IQueryContext& Context = Relation.Context;
	const TQueryHandle<FType> NormalTypeHandle = GetNormalTypeOrVariable(Relation, Type);
	if (IsSlotType(Relation, NormalTypeHandle))
	{
		SlotTypeNotHandled(Relation);
		return TQueryHandle<FType>();
	}
	if (IsUnknownBound(Relation, NormalTypeHandle) || NormalTypeHandle.Get()->Kind == ETypeKind::Variable)
	{
		// A type variable with no content is read by its handle alone
		for (const FTypeVariableSubstitution& Substitution : Substitutions)
		{
			if (TQueryHandle<FType>(Substitution.TypeVariable) == NormalTypeHandle)
			{
				return Polarity == ETypePolarity::Negative ? Substitution.NegativeType : Substitution.PositiveType;
			}
		}
		return NormalTypeHandle;
	}

	const FType& NormalType = *NormalTypeHandle.Get();
	const auto IsNull = [](const TQueryHandle<FType>& Handle) { return Handle.Identity.IsZero(); };
	if (const FArrayType* ArrayType = NormalType.As<FArrayType>())
	{
		const TQueryHandle<FType> InstElementType = Substitute(Relation, ArrayType->InnerType, Polarity, Substitutions);
		if (IsNull(InstElementType))
		{
			return TQueryHandle<FType>();
		}
		return ArrayType->InnerType == InstElementType ? NormalTypeHandle : TQueryHandle<FType>(Context.Execute(ArrayTypeQuery, InstElementType));
	}
	if (const FGeneratorType* GeneratorType = NormalType.As<FGeneratorType>())
	{
		const TQueryHandle<FType> InstElementType = Substitute(Relation, GeneratorType->InnerType, Polarity, Substitutions);
		if (IsNull(InstElementType))
		{
			return TQueryHandle<FType>();
		}
		return GeneratorType->InnerType == InstElementType ? NormalTypeHandle : TQueryHandle<FType>(Context.Execute(GeneratorTypeQuery, InstElementType));
	}
	if (const FMapType* MapType = NormalType.As<FMapType>())
	{
		// As SubstituteMapType (LST:749-761)
		const TQueryHandle<FType> InstKeyType = Substitute(Relation, MapType->KeyType, Polarity, Substitutions);
		const TQueryHandle<FType> InstValueType = Substitute(Relation, MapType->ValueType, Polarity, Substitutions);
		if (IsNull(InstKeyType) || IsNull(InstValueType))
		{
			return TQueryHandle<FType>();
		}
		return MapType->KeyType == InstKeyType && MapType->ValueType == InstValueType ? NormalTypeHandle : TQueryHandle<FType>(Context.Execute(MapTypeQuery, InstKeyType, InstValueType, MapType->bWeak));
	}
	if (const FPointerType* PointerType = NormalType.As<FPointerType>())
	{
		const TQueryHandle<FType> InstNegativeValueType = Substitute(Relation, PointerType->NegativeValueType, FlipPolarity(Polarity), Substitutions);
		const TQueryHandle<FType> InstPositiveValueType = Substitute(Relation, PointerType->PositiveValueType, Polarity, Substitutions);
		if (IsNull(InstNegativeValueType) || IsNull(InstPositiveValueType))
		{
			return TQueryHandle<FType>();
		}
		return PointerType->NegativeValueType == InstNegativeValueType && PointerType->PositiveValueType == InstPositiveValueType
			? NormalTypeHandle
			: TQueryHandle<FType>(Context.Execute(PointerTypeQuery, InstNegativeValueType, InstPositiveValueType));
	}
	if (const FReferenceType* ReferenceType = NormalType.As<FReferenceType>())
	{
		const TQueryHandle<FType> InstNegativeValueType = Substitute(Relation, ReferenceType->NegativeValueType, FlipPolarity(Polarity), Substitutions);
		const TQueryHandle<FType> InstPositiveValueType = Substitute(Relation, ReferenceType->PositiveValueType, Polarity, Substitutions);
		if (IsNull(InstNegativeValueType) || IsNull(InstPositiveValueType))
		{
			return TQueryHandle<FType>();
		}
		return ReferenceType->NegativeValueType == InstNegativeValueType && ReferenceType->PositiveValueType == InstPositiveValueType
			? NormalTypeHandle
			: TQueryHandle<FType>(Context.Execute(ReferenceTypeQuery, InstNegativeValueType, InstPositiveValueType));
	}
	if (const FOptionType* OptionType = NormalType.As<FOptionType>())
	{
		const TQueryHandle<FType> InstValueType = Substitute(Relation, OptionType->ValueType, Polarity, Substitutions);
		if (IsNull(InstValueType))
		{
			return TQueryHandle<FType>();
		}
		return OptionType->ValueType == InstValueType ? NormalTypeHandle : TQueryHandle<FType>(Context.Execute(OptionTypeQuery, InstValueType));
	}
	if (const FTypeType* TypeType = NormalType.As<FTypeType>())
	{
		const TQueryHandle<FType> InstNegativeType = Substitute(Relation, TypeType->NegativeType, FlipPolarity(Polarity), Substitutions);
		const TQueryHandle<FType> InstPositiveType = Substitute(Relation, TypeType->PositiveType, Polarity, Substitutions);
		if (IsNull(InstNegativeType) || IsNull(InstPositiveType))
		{
			return TQueryHandle<FType>();
		}
		return TypeType->NegativeType == InstNegativeType && TypeType->PositiveType == InstPositiveType
			? NormalTypeHandle
			: TQueryHandle<FType>(Context.Execute(TypeTypeQuery, InstNegativeType, InstPositiveType, TypeType->Constraints));
	}
	if (const FClassType* Class = NormalType.As<FClassType>())
	{
		return SubstituteClass(Relation, NormalTypeHandle, *Class, Polarity, Substitutions);
	}
	if (const FUnionType* Union = NormalType.As<FUnionType>())
	{
		// As CreateInstantiatedUnion (LST:887-896)
		return SubstituteUnion(Relation, NormalTypeHandle, *Union, Polarity, Substitutions);
	}
	if (const FTupleType* TupleType = NormalType.As<FTupleType>())
	{
		FTypeList InstantiatedElements;
		bool bInstantiated = false;
		for (const TQueryHandle<FType>& Element : TupleType->Elements)
		{
			const TQueryHandle<FType> InstElement = Substitute(Relation, Element, Polarity, Substitutions);
			if (IsNull(InstElement))
			{
				return TQueryHandle<FType>();
			}
			bInstantiated |= Element != InstElement;
			InstantiatedElements.Types.Add(InstElement);
		}
		return !bInstantiated ? NormalTypeHandle : TQueryHandle<FType>(Context.Execute(TupleTypeQuery, MoveTemp(InstantiatedElements), TupleType->FirstNamedIndex));
	}
	if (const FFunctionType* FunctionType = NormalType.As<FFunctionType>())
	{
		// The bounds of the function's own type variables are not substituted: "this requires higher rank types"
		const TQueryHandle<FType> InstParamsType = Substitute(Relation, FunctionType->ParamsType, FlipPolarity(Polarity), Substitutions);
		const TQueryHandle<FType> InstReturnType = Substitute(Relation, FunctionType->ReturnType, Polarity, Substitutions);
		if (IsNull(InstParamsType) || IsNull(InstReturnType))
		{
			return TQueryHandle<FType>();
		}
		return FunctionType->ParamsType == InstParamsType && FunctionType->ReturnType == InstReturnType
			? NormalTypeHandle
			: TQueryHandle<FType>(Context.Execute(FunctionTypeQuery, InstParamsType, InstReturnType, FunctionType->Effects, FTypeVariableList{FunctionType->TypeVariables},
				FunctionType->bImplicitlySpecialized, FunctionType->bClosed));
	}
	if (const FNamedType* NamedType = NormalType.As<FNamedType>())
	{
		const TQueryHandle<FType> InstValueType = Substitute(Relation, NamedType->ValueType, Polarity, Substitutions);
		if (IsNull(InstValueType))
		{
			return TQueryHandle<FType>();
		}
		return NamedType->ValueType == InstValueType ? NormalTypeHandle : TQueryHandle<FType>(Context.Execute(NamedTypeQuery, NamedType->Name, InstValueType, NamedType->bHasValue));
	}
	return NormalTypeHandle;
}

// ReplaceFlowTypes of a part: null if it has no slot type and stays as it is. InProgress: the slots whose child it is in.
static TQueryHandle<FType> ReplaceFlowTypesImpl(FTypeRelationContext& Relation, const TQueryHandle<FType>& Handle, TArray<int32, TInlineAllocator<8>>& InProgress, bool& bOutNotHandled)
{
	if (bOutNotHandled || !MentionsSlotType(Handle))
	{
		return TQueryHandle<FType>();
	}
	const auto Replace = [&Relation, &InProgress, &bOutNotHandled](const TQueryHandle<FType>& Part) { return ReplaceFlowTypesImpl(Relation, Part, InProgress, bOutNotHandled); };
	const FType& Type = *Handle.Get();
	if (Type.Kind == ETypeKind::Slot)
	{
		const int32 FlowType = FindFlowSlot(Relation, Handle);
		if (FlowType == INDEX_NONE)
		{
			SlotTypeNotHandled(Relation);
			bOutNotHandled = true;
			return TQueryHandle<FType>();
		}
		if (InProgress.Contains(FlowType))
		{
			NotHandled(Relation, "live flow type in its own child");
			bOutNotHandled = true;
			return TQueryHandle<FType>();
		}
		InProgress.Push(FlowType);
		const TQueryHandle<FType> Child = Relation.FlowSlots->Slots[FlowType].Child;
		const TQueryHandle<FType> NewChild = Replace(Child);
		InProgress.Pop();
		return NewChild.IsNullOrEmpty() ? Child : NewChild;
	}
	if (const FClassType* Class = Type.As<FClassType>())
	{
		// Transform has no case of a class: the arguments of an instance
		FTypeVariableSubstitutionList Substitutions{Class->TypeVariableSubstitutions};
		for (FTypeVariableSubstitution& Substitution : Substitutions.Substitutions)
		{
			if (const TQueryHandle<FType> NegativeType = Replace(Substitution.NegativeType); !NegativeType.IsNullOrEmpty())
			{
				Substitution.NegativeType = NegativeType;
			}
			if (const TQueryHandle<FType> PositiveType = Replace(Substitution.PositiveType); !PositiveType.IsNullOrEmpty())
			{
				Substitution.PositiveType = PositiveType;
			}
		}
		return Relation.Context.Execute(ClassTypeQuery, Class->Definition, Class->bNegative, MoveTemp(Substitutions));
	}
	if (const FUnionType* Union = Type.As<FUnionType>())
	{
		// The same of a union
		FTypeVariableSubstitutionList Substitutions{Union->TypeVariableSubstitutions};
		for (FTypeVariableSubstitution& Substitution : Substitutions.Substitutions)
		{
			if (const TQueryHandle<FType> NegativeType = Replace(Substitution.NegativeType); !NegativeType.IsNullOrEmpty())
			{
				Substitution.NegativeType = NegativeType;
			}
			if (const TQueryHandle<FType> PositiveType = Replace(Substitution.PositiveType); !PositiveType.IsNullOrEmpty())
			{
				Substitution.PositiveType = PositiveType;
			}
		}
		return Relation.Context.Execute(UnionTypeQuery, Union->Definition, Union->bNegative, MoveTemp(Substitutions));
	}

	// No alias has a slot type (MentionsSlotType), and Transform leaves a part that stays as it is, an alias too
	return TransformType(Relation.Context, Handle, ETypePolarity::Positive, [&Replace](const TQueryHandle<FType>& Part, ETypePolarity) { return Replace(Part); });
}

TQueryHandle<FType> ReplaceFlowTypes(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type)
{
	TArray<int32, TInlineAllocator<8>> InProgress;
	bool bNotHandled = false;
	const TQueryHandle<FType> NewType = ReplaceFlowTypesImpl(Relation, Type, InProgress, bNotHandled);
	if (bNotHandled)
	{
		return TQueryHandle<FType>();
	}
	return NewType.IsNullOrEmpty() ? Type : NewType;
}

ESubtype Match(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType1, ETypePolarity Type1Polarity, FTypePairs* Arg1, const TQueryHandle<FType>& NormalType2, ETypePolarity Type2Polarity,
	FTypePairs* Arg2, FMatchFunction F)
{
	return MatchImpl(Relation, FlattenType(Relation, NormalType1, Type1Polarity), Type1Polarity, Arg1, FlattenType(Relation, NormalType2, Type2Polarity), Type2Polarity, Arg2, F);
}

TQueryHandle<FType> CreateFlowType(FTypeRelationContext& Relation, ETypePolarity Polarity)
{
	check(Relation.FlowSlots != nullptr);
	FFlowSlotTable& Table = *Relation.FlowSlots;
	FFlowSlot& FlowType = Table.Slots.AddDefaulted_GetRef();
	FlowType.Polarity = Polarity;
	FlowType.Child = Relation.Context.Execute(GlobalTypeQuery, Polarity == ETypePolarity::Positive ? ETypeKind::False : ETypeKind::Any);
	FlowType.Constraints = Polarity == ETypePolarity::Positive ? Verse::ETypeConstraintFlags::All : Verse::ETypeConstraintFlags::None;
	return Relation.Context.Execute(SlotTypeQuery, Table.Owner, Table.Slots.Num() - 1, Polarity == ETypePolarity::Negative);
}

void AddFlowEdges(FTypeRelationContext& Relation, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType)
{
	const int32 NegativeFlowType = FindFlowSlot(Relation, NegativeType);
	const int32 PositiveFlowType = FindFlowSlot(Relation, PositiveType);
	check(NegativeFlowType != INDEX_NONE && PositiveFlowType != INDEX_NONE);
	Relation.FlowSlots->Slots[NegativeFlowType].FlowEdges.AddUnique(PositiveFlowType);
	Relation.FlowSlots->Slots[PositiveFlowType].FlowEdges.AddUnique(NegativeFlowType);
}

TQueryHandle<FType> GetFlowTypeChild(FTypeRelationContext& Relation, const TQueryHandle<FType>& SlotType)
{
	const int32 FlowType = FindFlowSlot(Relation, SlotType);
	check(FlowType != INDEX_NONE);
	return Relation.FlowSlots->Slots[FlowType].Child;
}

namespace
{
// As TypeConstraints (LST:2239-2254). bOutNotHandled: Type is a class whose castable or concrete answer is not handled, or
// a slot one flowed into, and OutConstraints are those of a class that satisfies none. False if not handled.
bool GetTypeConstraints(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type, ETypePolarity Polarity, Verse::ETypeConstraintFlags& OutConstraints, bool& bOutNotHandled)
{
	bOutNotHandled = false;
	if (const int32 FlowType = FindFlowSlot(Relation, Type); FlowType != INDEX_NONE)
	{
		OutConstraints = Relation.FlowSlots->Slots[FlowType].Constraints;
		bOutNotHandled = Relation.FlowSlots->Slots[FlowType].bConstraintsNotHandled;
		return true;
	}
	if (Polarity == ETypePolarity::Negative)
	{
		OutConstraints = Verse::ETypeConstraintFlags::None;
		return true;
	}
	const TQueryHandle<FType> NormalType = GetNormalTypeOrVariable(Relation, Type);
	if (IsUnknownBound(Relation, NormalType))
	{
		// "The bound of an inferred type variable may not yet be known": every constraint then, and those of the bound later
		NotHandled(Relation, "type variable with no bounds yet");
		return false;
	}
	if (IsSlotType(Relation, NormalType))
	{
		SlotTypeNotHandled(Relation);
		return false;
	}
	if (const FClassType* Class = NormalType.Get()->As<FClassType>())
	{
		// What the class is castable and concrete by (CClass::IsCastable, IsConcrete in PositiveTypeConstraints, LST:5911-5927)
		if (!GetClassTypeConstraints(Relation.Context, Relation.Project, *Class, OutConstraints))
		{
			OutConstraints = Verse::ETypeConstraintFlags::None;
			bOutNotHandled = true;
		}
		return true;
	}
	OutConstraints = PositiveTypeConstraints(*NormalType.Get());
	return true;
}

// As MatchFlowConstraints (LST:2822-2825)
ESubtype MatchFlowConstraints(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, ETypePolarity Type1Polarity, int32 FlowType2)
{
	const Verse::ETypeConstraintFlags Constraints2 = Relation.FlowSlots->Slots[FlowType2].Constraints;
	if (MatchTypeConstraintFlags(Verse::ETypeConstraintFlags::None, Constraints2, Relation.UploadedAtFNVersion))
	{
		// Whatever those of Type1 are
		return ESubtype::Yes;
	}
	Verse::ETypeConstraintFlags Constraints1 = Verse::ETypeConstraintFlags::None;
	bool bNotHandled1 = false;
	if (!GetTypeConstraints(Relation, Type1, Type1Polarity, Constraints1, bNotHandled1))
	{
		return ESubtype::NotHandled;
	}
	if (bNotHandled1)
	{
		// TODO: a class whose castable or concrete answer is not handled (GetClassTypeConstraints)
		return NotHandled(Relation, "castable or concrete of a class");
	}
	return MatchTypeConstraintFlags(Constraints1, Constraints2, Relation.UploadedAtFNVersion) ? ESubtype::Yes : ESubtype::No;
}
} // namespace

ESubtype Subsumes(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, ETypePolarity Type1Polarity, FTypePairs& Type1Type2, const TQueryHandle<FType>& Type2, ETypePolarity Type2Polarity,
	FTypePairs& Type2Type1)
{
	if (Type1Type2.ContainsByPredicate([&](const FTypePair& Pair) { return Pair.Type1 == Type1 && Pair.Type2 == Type2; }))
	{
		return ESubtype::Yes;
	}
	Type1Type2.Add(FTypePair{Type1, Type2});

	// "The constraints of `Type1` must include those of a flow type `Type2`" (LST:3009-3018). An argument of an instance is
	// no flow type, and its flags relate nothing.
	if (const int32 FlowType2 = FindFlowSlot(Relation, Type2); FlowType2 != INDEX_NONE)
	{
		if (const ESubtype Result = MatchFlowConstraints(Relation, Type1, Type1Polarity, FlowType2); Result != ESubtype::Yes)
		{
			return Result;
		}
	}
	const TQueryHandle<FType> NormalType1 = GetNormalTypeOrVariable(Relation, Type1);
	const TQueryHandle<FType> NormalType2 = GetNormalTypeOrVariable(Relation, Type2);
	return Match(Relation, NormalType1, Type1Polarity, &Type1Type2, NormalType2, Type2Polarity, &Type2Type1,
		[&Relation](const TQueryHandle<FType>& ElementType1, ETypePolarity ElementType1Polarity, FTypePairs* ElementType1Type2, const TQueryHandle<FType>& ElementType2,
			ETypePolarity ElementType2Polarity, FTypePairs* ElementType2Type1)
		{
			return Subsumes(Relation, ElementType1, ElementType1Polarity, *ElementType1Type2, ElementType2, ElementType2Polarity, *ElementType2Type1);
		});
}

namespace
{
// As MergeFlowEdges (LST:616-623)
void MergeFlowEdges(FTypeRelationContext& Relation, int32 Dest, int32 Src)
{
	TArray<FFlowSlot>& FlowTypes = Relation.FlowSlots->Slots;
	const TArray<int32, TInlineAllocator<8>> SrcFlowEdges(FlowTypes[Src].FlowEdges);
	for (const int32 FlowType : SrcFlowEdges)
	{
		FlowTypes[Dest].FlowEdges.AddUnique(FlowType);
		FlowTypes[FlowType].FlowEdges.AddUnique(Dest);
	}
}

// As MergeChild (LST:580-613), with the identity as its Transform. False if not handled.
bool MergeChild(FTypeRelationContext& Relation, int32 Dest, const TQueryHandle<FType>& Src, ETypePolarity Polarity)
{
	check(Relation.FlowSlots->Slots[Dest].Polarity == Polarity);
	const TQueryHandle<FType> DestChild = Relation.FlowSlots->Slots[Dest].Child;
	const TQueryHandle<FType> NewType = Polarity == ETypePolarity::Negative ? Meet(Relation, DestChild, Src) : Join(Relation, DestChild, Src);
	if (NewType.Identity.IsZero())
	{
		return false;
	}

	// "The join of two types that are not flow types may be a flow type (see `JoinConstraints`), whose constraints describe
	// the two, which `Dest`'s constraints already account for. Its child is the join."
	if (const int32 NewSrc = FindFlowSlot(Relation, NewType); NewSrc != INDEX_NONE)
	{
		Relation.FlowSlots->Slots[Dest].Child = Relation.FlowSlots->Slots[NewSrc].Child;
		MergeFlowEdges(Relation, Dest, NewSrc);
		return true;
	}
	Relation.FlowSlots->Slots[Dest].Child = NewType;
	return true;
}

// As MergeConstraints (LST:627-635) of what TypeConstraints gives for Src. False if not handled.
bool MergeConstraints(FTypeRelationContext& Relation, int32 Dest, const TQueryHandle<FType>& Src, ETypePolarity Polarity)
{
	if (Polarity == ETypePolarity::Positive && Relation.FlowSlots->Slots[Dest].Constraints == Verse::ETypeConstraintFlags::None)
	{
		// Whatever those of Src are
		return true;
	}
	Verse::ETypeConstraintFlags SrcConstraints = Verse::ETypeConstraintFlags::None;
	bool bSrcNotHandled = false;
	if (!GetTypeConstraints(Relation, Src, Polarity, SrcConstraints, bSrcNotHandled))
	{
		return false;
	}
	FFlowSlot& DestFlowType = Relation.FlowSlots->Slots[Dest];
	DestFlowType.Constraints = Polarity == ETypePolarity::Negative ? DestFlowType.Constraints | SrcConstraints : DestFlowType.Constraints & SrcConstraints;
	DestFlowType.bConstraintsNotHandled |= bSrcNotHandled;
	return true;
}

// As Merge of a type flowing into Dest (LST:638-663), a flow type or not. MergeNegative, MergePositive, MergeNegativeChild
// and MergePositiveChild are this with their polarity. False if not handled.
bool Merge(FTypeRelationContext& Relation, int32 Dest, const TQueryHandle<FType>& Src, ETypePolarity Polarity)
{
	check(Relation.FlowSlots->Slots[Dest].Polarity == Polarity);
	if (const int32 SrcFlowType = FindFlowSlot(Relation, Src); SrcFlowType != INDEX_NONE)
	{
		check(Relation.FlowSlots->Slots[SrcFlowType].Polarity == Polarity);
		if (Dest == SrcFlowType)
		{
			return true;
		}
		const TQueryHandle<FType> SrcChild = Relation.FlowSlots->Slots[SrcFlowType].Child;
		if (!MergeConstraints(Relation, Dest, Src, Polarity) || !MergeChild(Relation, Dest, SrcChild, Polarity))
		{
			return false;
		}
		MergeFlowEdges(Relation, Dest, SrcFlowType);
		return true;
	}
	if (IsSlotType(Relation, Src))
	{
		SlotTypeNotHandled(Relation);
		return false;
	}
	return MergeConstraints(Relation, Dest, Src, Polarity) && MergeChild(Relation, Dest, Src, Polarity);
}

// As Compose (LST:984-994). False if not handled.
bool Compose(FTypeRelationContext& Relation, TConstArrayView<FTypeVariableSubstitution> First, TConstArrayView<FTypeVariableSubstitution> Second, TArray<FTypeVariableSubstitution>& OutResult)
{
	for (const FTypeVariableSubstitution& Substitution : First)
	{
		const TQueryHandle<FType> NegativeType = Substitute(Relation, Substitution.NegativeType, ETypePolarity::Negative, Second);
		const TQueryHandle<FType> PositiveType = Substitute(Relation, Substitution.PositiveType, ETypePolarity::Positive, Second);
		if (NegativeType.Identity.IsZero() || PositiveType.Identity.IsZero())
		{
			return false;
		}
		OutResult.Add(FTypeVariableSubstitution{Substitution.TypeVariable, NegativeType, PositiveType});
	}
	return true;
}

// As ExplicitTypeVariableSubsitutions (LST:998-1025)
TArray<FTypeVariableSubstitution> ExplicitTypeVariableSubstitutions(TConstArrayView<TQueryHandle<FTypeVariableType>> TypeVariables)
{
	TArray<FTypeVariableSubstitution> Result;
	Result.Reserve(TypeVariables.Num());
	for (const TQueryHandle<FTypeVariableType>& TypeVariableHandle : TypeVariables)
	{
		const FTypeVariableType& TypeVariable = *TypeVariableHandle.Get();
		TQueryHandle<FTypeVariableType> NegativeTypeVariable = TypeVariableHandle;
		if (!TypeVariable.ExplicitParamVariable.IsNullOrEmpty())
		{
			NegativeTypeVariable = !TypeVariable.NegativeTypeVariable.IsNullOrEmpty() ? TypeVariable.NegativeTypeVariable : TypeVariable.ExplicitParamVariable;
		}
		Result.Add(FTypeVariableSubstitution{TypeVariableHandle, TQueryHandle<FType>(NegativeTypeVariable), TQueryHandle<FType>(TypeVariableHandle)});
	}
	return Result;
}

// As FlowTypeVariableSubsitutions (LST:1027-1078). False if not handled.
bool FlowTypeVariableSubstitutions(FTypeRelationContext& Relation, TConstArrayView<TQueryHandle<FTypeVariableType>> TypeVariables, TArray<FTypeVariableSubstitution>& OutResult)
{
	OutResult.Reserve(TypeVariables.Num());
	for (const TQueryHandle<FTypeVariableType>& TypeVariable : TypeVariables)
	{
		const TQueryHandle<FType> NegativeFlowType = CreateFlowType(Relation, ETypePolarity::Negative);
		const TQueryHandle<FType> PositiveFlowType = CreateFlowType(Relation, ETypePolarity::Positive);
		AddFlowEdges(Relation, NegativeFlowType, PositiveFlowType);
		OutResult.Add(FTypeVariableSubstitution{TypeVariable, NegativeFlowType, PositiveFlowType});
	}
	for (int32 Index = 0; Index < OutResult.Num(); ++Index)
	{
		const FTypeVariableType& TypeVariable = *OutResult[Index].TypeVariable.Get();
		const int32 NegativeFlowType = FindFlowSlot(Relation, OutResult[Index].NegativeType);
		const int32 PositiveFlowType = FindFlowSlot(Relation, OutResult[Index].PositiveType);

		const FTypeType* NegativeTypeType = TypeVariableBound(Relation, TypeVariable, ETypePolarity::Negative);
		if (NegativeTypeType == nullptr)
		{
			continue;
		}

		// "An inferred type variable has no type literal argument to check its constraints on, so the type inferred for it
		// is checked instead"
		if (TypeVariable.ExplicitParamVariable.IsNullOrEmpty())
		{
			Relation.FlowSlots->Slots[NegativeFlowType].Constraints |= NegativeTypeType->Constraints;
		}

		// "Merging (rather than setting the child) maintains the invariant that a `CFlowType`'s child is not a `CFlowType`,
		// and the constraints"
		const TQueryHandle<FType> InstNegativeType = Substitute(Relation, NegativeTypeType->PositiveType, ETypePolarity::Negative, OutResult);
		if (InstNegativeType.Identity.IsZero() || !Merge(Relation, NegativeFlowType, InstNegativeType, ETypePolarity::Negative))
		{
			return false;
		}
		const TQueryHandle<FType> InstPositiveType = Substitute(Relation, NegativeTypeType->NegativeType, ETypePolarity::Positive, OutResult);
		if (InstPositiveType.Identity.IsZero() || !Merge(Relation, PositiveFlowType, InstPositiveType, ETypePolarity::Positive))
		{
			return false;
		}
	}
	return true;
}

// As SemanticTypeUtils::RemoveAdmissableFlowEdges (LST:3175-3215). False if not handled.
bool RemoveAdmissableFlowEdges(FTypeRelationContext& Relation, int32 FlowType, ETypePolarity Polarity)
{
	TArray<FFlowSlot>& FlowTypes = Relation.FlowSlots->Slots;
	TArray<int32, TInlineAllocator<16>> AdmissableFlowEdges;
	for (const int32 OtherFlowType : FlowTypes[FlowType].FlowEdges)
	{
		// "An edge is admissible if what may yet flow through it is implied by the children." The constraints are asked first:
		// where they say no, the children are not asked.
		const bool bConstraints = Polarity == ETypePolarity::Negative
			? EnumHasAllFlags(FlowTypes[FlowType].Constraints, FlowTypes[OtherFlowType].Constraints)
			: EnumHasAllFlags(FlowTypes[OtherFlowType].Constraints, FlowTypes[FlowType].Constraints);
		if (!bConstraints)
		{
			continue;
		}
		FTypePairs Visited;
		const ESubtype Result = Polarity == ETypePolarity::Negative
			? AdmissableImpl(Relation, FlowTypes[FlowType].Child, FlowTypes[OtherFlowType].Child, Visited)
			: AdmissableImpl(Relation, FlowTypes[OtherFlowType].Child, FlowTypes[FlowType].Child, Visited);
		if (Result == ESubtype::NotHandled)
		{
			return false;
		}
		if (Result == ESubtype::Yes)
		{
			AdmissableFlowEdges.Add(OtherFlowType);
		}
	}
	for (const int32 OtherFlowType : AdmissableFlowEdges)
	{
		FlowTypes[OtherFlowType].FlowEdges.Remove(FlowType);
		FlowTypes[FlowType].FlowEdges.Remove(OtherFlowType);
	}
	return true;
}

// Merge of Src into each flow type FlowType has an edge to, of polarity Polarity: as the loops over CopyFlowEdges of
// ConstrainImpl. False if not handled.
bool MergeIntoFlowEdges(FTypeRelationContext& Relation, int32 FlowType, const TQueryHandle<FType>& Src, ETypePolarity Polarity)
{
	// "Merging can add edges"
	const TArray<int32, TInlineAllocator<8>> FlowEdges(Relation.FlowSlots->Slots[FlowType].FlowEdges);
	for (const int32 OtherFlowType : FlowEdges)
	{
		if (!Merge(Relation, OtherFlowType, Src, Polarity))
		{
			return false;
		}
	}
	return true;
}
} // namespace

bool Instantiate(FTypeRelationContext& Relation, TConstArrayView<TQueryHandle<FTypeVariableType>> TypeVariables, TArray<FTypeVariableSubstitution>& OutSubstitutions)
{
	check(Relation.FlowSlots != nullptr);
	for (const TQueryHandle<FTypeVariableType>& TypeVariable : TypeVariables)
	{
		if (IsUnknownBound(Relation, TQueryHandle<FType>(TypeVariable)))
		{
			// TODO: a type variable whose bounds are not known yet, which FlowTypeVariableSubsitutions reads and merges into
			// its flow types (LST:1046-1075): it is of the signature being analyzed, which calls no function
			NotHandled(Relation, "type variable with no bounds yet");
			return false;
		}
	}
	TArray<FTypeVariableSubstitution> FlowSubstitutions;
	return FlowTypeVariableSubstitutions(Relation, TypeVariables, FlowSubstitutions) && Compose(Relation, ExplicitTypeVariableSubstitutions(TypeVariables), FlowSubstitutions, OutSubstitutions);
}

TQueryHandle<FFunctionType> InstantiateFunction(FTypeRelationContext& Relation, const TQueryHandle<FFunctionType>& FunctionTypeHandle, TArray<FTypeVariableSubstitution>& OutSubstitutions)
{
	const FFunctionType& FunctionType = *FunctionTypeHandle.Get();
	if (!Instantiate(Relation, FunctionType.TypeVariables, OutSubstitutions))
	{
		return TQueryHandle<FFunctionType>();
	}
	if (OutSubstitutions.IsEmpty())
	{
		return FunctionTypeHandle;
	}
	const TQueryHandle<FType> InstParamsType = Substitute(Relation, FunctionType.ParamsType, ETypePolarity::Negative, OutSubstitutions);
	const TQueryHandle<FType> InstReturnType = Substitute(Relation, FunctionType.ReturnType, ETypePolarity::Positive, OutSubstitutions);
	if (InstParamsType.Identity.IsZero() || InstReturnType.Identity.IsZero())
	{
		return TQueryHandle<FFunctionType>();
	}
	return Relation.Context.Execute(FunctionTypeQuery, InstParamsType, InstReturnType, FunctionType.Effects, FTypeVariableList(), FunctionType.bImplicitlySpecialized, /*bClosed*/ false);
}

// As ConstrainImpl (LST:2839-2920), with the identity as its Transform
static ESubtype ConstrainImpl(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2, FTypePairs& Visited, int32 Depth)
{
	if (Visited.ContainsByPredicate([&](const FTypePair& Pair) { return Pair.Type1 == Type1 && Pair.Type2 == Type2; }))
	{
		return ESubtype::Yes;
	}
	Visited.Add(FTypePair{Type1, Type2});

	// TODO: Constrain answers no at the depth of Verse.MaxConstrainDepth (LST:2851-2854), a console variable no query has
	static constexpr int32 DefaultMaxConstrainDepth = 512;
	if (Depth >= DefaultMaxConstrainDepth)
	{
		return NotHandled(Relation, "deeper than Verse.MaxConstrainDepth");
	}

	const int32 FlowType1 = FindFlowSlot(Relation, Type1);
	const int32 FlowType2 = FindFlowSlot(Relation, Type2);
	if (FlowType1 != INDEX_NONE)
	{
		checkf(Relation.FlowSlots->Slots[FlowType1].Polarity == ETypePolarity::Positive, TEXT("`Type1` must be positive"));
		if (FlowType2 != INDEX_NONE)
		{
			checkf(Relation.FlowSlots->Slots[FlowType2].Polarity == ETypePolarity::Negative, TEXT("`Type2` must be negative"));
			if (const ESubtype Result = MatchFlowConstraints(Relation, Type1, ETypePolarity::Positive, FlowType2); Result != ESubtype::Yes)
			{
				return Result;
			}
			if (const ESubtype Result = ConstrainImpl(Relation, TQueryHandle<FType>(Relation.FlowSlots->Slots[FlowType1].Child), TQueryHandle<FType>(Relation.FlowSlots->Slots[FlowType2].Child), Visited, Depth + 1);
				Result != ESubtype::Yes)
			{
				return Result;
			}
			if (!RemoveAdmissableFlowEdges(Relation, FlowType1, ETypePolarity::Positive) || !RemoveAdmissableFlowEdges(Relation, FlowType2, ETypePolarity::Negative)
				|| !MergeIntoFlowEdges(Relation, FlowType1, Type2, ETypePolarity::Negative) || !MergeIntoFlowEdges(Relation, FlowType2, Type1, ETypePolarity::Positive))
			{
				return ESubtype::NotHandled;
			}
			return ESubtype::Yes;
		}
		if (const ESubtype Result = ConstrainImpl(Relation, TQueryHandle<FType>(Relation.FlowSlots->Slots[FlowType1].Child), Type2, Visited, Depth + 1); Result != ESubtype::Yes)
		{
			return Result;
		}
		if (!RemoveAdmissableFlowEdges(Relation, FlowType1, ETypePolarity::Positive) || !MergeIntoFlowEdges(Relation, FlowType1, Type2, ETypePolarity::Negative))
		{
			return ESubtype::NotHandled;
		}
		return ESubtype::Yes;
	}
	else if (FlowType2 != INDEX_NONE)
	{
		checkf(Relation.FlowSlots->Slots[FlowType2].Polarity == ETypePolarity::Negative, TEXT("`Type2` must be negative"));
		if (const ESubtype Result = MatchFlowConstraints(Relation, Type1, ETypePolarity::Positive, FlowType2); Result != ESubtype::Yes)
		{
			return Result;
		}
		if (const ESubtype Result = ConstrainImpl(Relation, Type1, TQueryHandle<FType>(Relation.FlowSlots->Slots[FlowType2].Child), Visited, Depth + 1); Result != ESubtype::Yes)
		{
			return Result;
		}
		if (!RemoveAdmissableFlowEdges(Relation, FlowType2, ETypePolarity::Negative) || !MergeIntoFlowEdges(Relation, FlowType2, Type1, ETypePolarity::Positive))
		{
			return ESubtype::NotHandled;
		}
		return ESubtype::Yes;
	}

	// A bound of a type variable that is not known yet is a flow type no query has, which Match answers for
	return Match(Relation, GetNormalTypeOrVariable(Relation, Type1), ETypePolarity::Positive, nullptr, GetNormalTypeOrVariable(Relation, Type2), ETypePolarity::Negative, nullptr,
		[&Relation, &Visited, Depth](const TQueryHandle<FType>& ElementType1, ETypePolarity, FTypePairs*, const TQueryHandle<FType>& ElementType2, ETypePolarity, FTypePairs*)
		{
			return ConstrainImpl(Relation, ElementType1, ElementType2, Visited, Depth + 1);
		});
}

ESubtype Constrain(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	FTypePairs Visited;
	return ConstrainImpl(Relation, Type1, Type2, Visited, 0);
}

ESubtype Admissable(FTypeRelationContext& Relation, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType)
{
	FTypePairs Visited;
	return AdmissableImpl(Relation, NegativeType, PositiveType, Visited);
}

// As Admissable of the two lists of Subsumes (LST:2746-2775): a pair of NegativeTypes is a type and the negative type it
// was related to, one of PositiveTypes a positive type and the type it was related to
static ESubtype AdmissableFlowTypes(FTypeRelationContext& Relation, const FTypePairs& NegativeTypes, const FTypePairs& PositiveTypes)
{
	for (const FTypePair& NegativeTypePair : NegativeTypes)
	{
		const int32 NegativeFlowType1 = FindFlowSlot(Relation, NegativeTypePair.Type2);
		if (NegativeFlowType1 == INDEX_NONE)
		{
			continue;
		}
		for (const int32 PositiveFlowType1 : Relation.FlowSlots->Slots[NegativeFlowType1].FlowEdges)
		{
			const FTypePair* PositiveTypePair = PositiveTypes.FindByPredicate([&](const FTypePair& Pair) { return FindFlowSlot(Relation, Pair.Type1) == PositiveFlowType1; });
			if (PositiveTypePair == nullptr)
			{
				continue;
			}
			if (const ESubtype Result = Admissable(Relation, NegativeTypePair.Type1, PositiveTypePair->Type2); Result != ESubtype::Yes)
			{
				return Result;
			}
		}
	}
	return ESubtype::Yes;
}

ESubtype IsSubtype(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	FTypePairs NegativeFlowTypes;
	FTypePairs PositiveFlowTypes;
	if (const ESubtype Result = Subsumes(Relation, Type1, ETypePolarity::Positive, PositiveFlowTypes, Type2, ETypePolarity::Positive, NegativeFlowTypes); Result != ESubtype::Yes)
	{
		return Result;
	}
	return AdmissableFlowTypes(Relation, NegativeFlowTypes, PositiveFlowTypes);
}

ESubtype IsEquivalent(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	// Both ways with the same two lists, as the legacy compiler: a pair the first way met is not related again the second way
	FTypePairs NegativeFlowTypes;
	FTypePairs PositiveFlowTypes;
	if (const ESubtype Result = Subsumes(Relation, Type1, ETypePolarity::Positive, PositiveFlowTypes, Type2, ETypePolarity::Positive, NegativeFlowTypes); Result != ESubtype::Yes)
	{
		return Result;
	}

	if (const ESubtype Result = Subsumes(Relation, Type2, ETypePolarity::Positive, PositiveFlowTypes, Type1, ETypePolarity::Positive, NegativeFlowTypes); Result != ESubtype::Yes)
	{
		return Result;
	}
	return AdmissableFlowTypes(Relation, NegativeFlowTypes, PositiveFlowTypes);
}

ESubtype Matches(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	FTypePairs PositiveType1NegativeType2;
	FTypePairs PositiveType2NegativeType1;

	if (const ESubtype Result = Subsumes(Relation, Type1, ETypePolarity::Positive, PositiveType1NegativeType2, Type2, ETypePolarity::Negative, PositiveType2NegativeType1);
		Result != ESubtype::Yes)
	{
		return Result;
	}

	// As the loop over the pairs with a negative flow type (LST:3117-3142)
	FTypePairs PositiveType1NegativeType1;
	for (const FTypePair& Type1Type2 : PositiveType1NegativeType2)
	{
		const int32 NegativeFlowType2 = FindFlowSlot(Relation, Type1Type2.Type2);
		if (NegativeFlowType2 == INDEX_NONE)
		{
			continue;
		}
		for (const int32 PositiveFlowType2 : Relation.FlowSlots->Slots[NegativeFlowType2].FlowEdges)
		{
			const FTypePair* Type2Type1 = PositiveType2NegativeType1.FindByPredicate([&](const FTypePair& Pair) { return FindFlowSlot(Relation, Pair.Type1) == PositiveFlowType2; });
			if (Type2Type1 == nullptr)
			{
				continue;
			}
			if (const ESubtype Result = Subsumes(Relation, Type1Type2.Type1, ETypePolarity::Positive, PositiveType1NegativeType1, Type2Type1->Type2, ETypePolarity::Negative, PositiveType1NegativeType1);
				Result != ESubtype::Yes)
			{
				return Result;
			}
		}
	}
	return ESubtype::Yes;
}

namespace
{
ESubtype AreNormalDomainsDistinct(FTypeRelationContext& Relation, const TQueryHandle<FType>& DomainType1, const TQueryHandle<FType>& DomainType2);

// Not of an answer: what is not handled stays so
ESubtype Not(ESubtype Answer)
{
	return Answer == ESubtype::Yes ? ESubtype::No : Answer == ESubtype::No ? ESubtype::Yes : ESubtype::NotHandled;
}

// As IsDomainTop (LST:4507-4510)
bool IsDomainTop(ETypeKind Kind)
{
	return Kind == ETypeKind::Void || Kind == ETypeKind::Any;
}

// As IsBottom (LST:4512-4515)
bool IsBottom(ETypeKind Kind)
{
	return Kind == ETypeKind::Unknown || Kind == ETypeKind::False;
}

// As IsDomainTrueDistinct (LST:4520-4538): not of a type `true` is a value of
bool IsDomainTrueDistinct(const FType& DomainType)
{
	if (DomainType.Kind == ETypeKind::Function || DomainType.Kind == ETypeKind::Map || DomainType.Kind == ETypeKind::Array || DomainType.Kind == ETypeKind::Generator
		|| DomainType.Kind == ETypeKind::Logic || DomainType.Kind == ETypeKind::Option || DomainType.Kind == ETypeKind::True)
	{
		return false;
	}
	if (const FTupleType* DomainTupleType = DomainType.As<FTupleType>())
	{
		return DomainTupleType->Elements.Num() != 0;
	}
	return true;
}

// As AnyOf of AreDomainsDistinct of DomainType and each of ElementTypes: not handled only if none is distinct
ESubtype IsDistinctFromAnyOf(FTypeRelationContext& Relation, const TQueryHandle<FType>& DomainType, TConstArrayView<TQueryHandle<FType>> ElementTypes)
{
	ESubtype Answer = ESubtype::No;
	for (const TQueryHandle<FType>& ElementType : ElementTypes)
	{
		const ESubtype Result = AreNormalDomainsDistinct(Relation, DomainType, GetNormalTypeOrVariable(Relation, ElementType));
		if (Result == ESubtype::Yes)
		{
			return Result;
		}
		if (Result == ESubtype::NotHandled)
		{
			Answer = Result;
		}
	}
	return Answer;
}

// As IsNamedTypeDistinct (LST:4540-4588)
ESubtype IsNamedTypeDistinct(FTypeRelationContext& Relation, const TQueryHandle<FType>& NamedType1, const TQueryHandle<FType>& Type2)
{
	// "F(?X:int=42)" and "F(?X:int=10, ?Y:int=42)" are not distinct, nor are "F(?X:int)" and "F(P:tuple(?X:int))"
	if (Type2.Get()->IsA<FTupleType>())
	{
		// As CNamedType::ToTupleType
		FTypeList Elements;
		Elements.Types.Add(NamedType1);
		return AreNormalDomainsDistinct(Relation, Relation.Context.Execute(TupleTypeQuery, MoveTemp(Elements), 0), Type2);
	}

	const FNamedType* NamedType2 = Type2.Get()->As<FNamedType>();
	if (NamedType2 == nullptr)
	{
		return ESubtype::Yes;
	}

	const FNamedType& Named1 = *NamedType1.Get()->As<FNamedType>();
	if (Named1.bHasValue && NamedType2->bHasValue)
	{
		return ESubtype::No;
	}
	if (Named1.Name != NamedType2->Name)
	{
		return ESubtype::Yes;
	}

	// With a default value in one or in neither, they are distinct if their types are
	return AreDomainsDistinct(Relation, Named1.ValueType, NamedType2->ValueType);
}

// As IsDomainNonEmptyTupleDistinct (LST:4590-4681)
ESubtype IsDomainNonEmptyTupleDistinct(FTypeRelationContext& Relation, const TQueryHandle<FType>& DomainType1, const FTupleType& DomainTupleType2)
{
	const FType& Type1 = *DomainType1.Get();
	if (Type1.IsA<FFunctionType>())
	{
		return ESubtype::No;
	}
	if (const FMapType* MapType = Type1.As<FMapType>())
	{
		const TQueryHandle<FType> KeyType = GetNormalTypeOrVariable(Relation, MapType->KeyType);
		if (IsUnknownBound(Relation, KeyType) || !KeyType.Get()->IsA<FIntType>())
		{
			return ESubtype::Yes;
		}
		return IsDistinctFromAnyOf(Relation, GetNormalTypeOrVariable(Relation, MapType->ValueType), DomainTupleType2.Elements);
	}
	if (const FArrayType* ArrayType = Type1.As<FArrayType>())
	{
		return IsDistinctFromAnyOf(Relation, GetNormalTypeOrVariable(Relation, ArrayType->InnerType), DomainTupleType2.Elements);
	}
	if (Type1.Kind == ETypeKind::Logic)
	{
		return DomainTupleType2.Elements.Num() != 1 ? ESubtype::Yes : ESubtype::No;
	}
	if (const FOptionType* OptionType = Type1.As<FOptionType>())
	{
		if (DomainTupleType2.Elements.Num() != 1)
		{
			return ESubtype::Yes;
		}
		const TQueryHandle<FType> ValueType = GetNormalTypeOrVariable(Relation, OptionType->ValueType);
		if (IsUnknownBound(Relation, ValueType) || !ValueType.Get()->IsA<FIntType>())
		{
			return ESubtype::Yes;
		}
		return AreNormalDomainsDistinct(Relation, ValueType, GetNormalTypeOrVariable(Relation, DomainTupleType2.Elements[0]));
	}
	if (const FTupleType* DomainTupleType1 = Type1.As<FTupleType>())
	{
		const int32 NumNonNamedElements = DomainTupleType1->FirstNamedIndex;
		if (NumNonNamedElements != DomainTupleType2.FirstNamedIndex)
		{
			return ESubtype::Yes;
		}
		// Not handled only if no part is distinct
		ESubtype Answer = ESubtype::No;
		for (int32 Index = 0; Index < NumNonNamedElements; ++Index)
		{
			const ESubtype Result = AreDomainsDistinct(Relation, DomainTupleType1->Elements[Index], DomainTupleType2.Elements[Index]);
			if (Result == ESubtype::Yes)
			{
				return Result;
			}
			if (Result == ESubtype::NotHandled)
			{
				Answer = Result;
			}
		}

		// The named parts are distinct if a name of both is, or if a name of one alone has no default value
		TArray<uLang::CUTF8String, TInlineAllocator<8>> SeenNames;
		for (int32 Index1 = DomainTupleType1->FirstNamedIndex; Index1 < DomainTupleType1->Elements.Num(); ++Index1)
		{
			const TQueryHandle<FType> NamedType = GetNormalType(DomainTupleType1->Elements[Index1]);
			const FNamedType& Named = AsNamedType(NamedType);
			SeenNames.Add(Named.Name);

			// As CTupleType::FindNamedType
			TQueryHandle<FType> Match;
			for (int32 Index2 = DomainTupleType2.FirstNamedIndex; Index2 < DomainTupleType2.Elements.Num() && Match.Identity.IsZero(); ++Index2)
			{
				if (const TQueryHandle<FType> MaybeMatch = GetNormalType(DomainTupleType2.Elements[Index2]); AsNamedType(MaybeMatch).Name == Named.Name)
				{
					Match = MaybeMatch;
				}
			}
			if (!Match.Identity.IsZero())
			{
				const ESubtype Result = IsNamedTypeDistinct(Relation, NamedType, Match);
				if (Result == ESubtype::Yes)
				{
					return Result;
				}
				if (Result == ESubtype::NotHandled)
				{
					Answer = Result;
				}
			}
			else if (!Named.bHasValue)
			{
				return ESubtype::Yes;
			}
		}
		for (int32 Index2 = DomainTupleType2.FirstNamedIndex; Index2 < DomainTupleType2.Elements.Num(); ++Index2)
		{
			const FNamedType& Named = AsNamedType(DomainTupleType2.Elements[Index2]);
			if (!SeenNames.Contains(Named.Name) && !Named.bHasValue)
			{
				return ESubtype::Yes;
			}
		}
		return Answer;
	}
	return ESubtype::Yes;
}

// As IsAnyClassDistinct (LST:4683-4690): not of an interface. False if not handled.
bool IsAnyClassDistinct(FTypeRelationContext& Relation, const FType& Type, bool& bOutDistinct)
{
	bOutDistinct = true;
	if (const FClassType* Class = Type.As<FClassType>())
	{
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (!GetClassKind(Relation, *Class, ClassKind))
		{
			return false;
		}
		bOutDistinct = ClassKind != EClassDefinitionKind::Interface;
	}
	return true;
}

// Whether each argument of Class1 is equivalent to that of Class2, two classes of one definition
ESubtype AreArgumentsEquivalent(FTypeRelationContext& Relation, const FClassType& Class1, const FClassType& Class2)
{
	check(Class1.TypeVariableSubstitutions.Num() == Class2.TypeVariableSubstitutions.Num());
	for (int32 Index = 0; Index < Class1.TypeVariableSubstitutions.Num(); ++Index)
	{
		const FTypeVariableSubstitution& Substitution1 = Class1.TypeVariableSubstitutions[Index];
		const FTypeVariableSubstitution& Substitution2 = Class2.TypeVariableSubstitutions[Index];
		if (Substitution1.NegativeType == Substitution2.NegativeType && Substitution1.PositiveType == Substitution2.PositiveType)
		{
			continue;
		}
		if (const ESubtype Result = IsEquivalent(Relation, Substitution1.PositiveType, Substitution2.PositiveType); Result != ESubtype::Yes)
		{
			return Result;
		}
	}
	return ESubtype::Yes;
}

// Yes, or not handled: that one of two classes is a subtype of the other, so that the two are not distinct, where the two
// are of one definition, one of them an instance, and their arguments are not equivalent.
// TODO: the legacy compiler's subtype test of two instances of one parametric class reads the castable and concrete flags of
// their arguments too (LST:4707-4711, MatchFlowConstraints), which are no part of a relation here: it may say no, and
// distinct, where the test here says yes. The flags only add a requirement, so a no here is a no there, and with
// equivalent arguments the flags are the same.
ESubtype IsInstanceDistinctnessHandled(FTypeRelationContext& Relation, const FClassType& Class1, const FClassType& Class2)
{
	if (!(Class1.Definition == Class2.Definition) || (!IsInstance(Class1) && !IsInstance(Class2)))
	{
		return ESubtype::Yes;
	}
	const ESubtype Result = AreArgumentsEquivalent(Relation, Class1, Class2);
	return Result == ESubtype::No ? NotHandled(Relation, "instances of one parametric class") : Result;
}

// IsInstanceDistinctnessHandled of Class2 and the class of the super class chain of ClassType1 that is of its definition,
// which a subtype test of the two comes to
ESubtype IsInheritedInstanceDistinctnessHandled(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType1, const FClassType& Class2)
{
	for (TQueryHandle<FType> ClassType = ClassType1; !ClassType.Identity.IsZero();)
	{
		const FClassType& Class = *ClassType.Get()->As<FClassType>();
		if (Class.Definition == Class2.Definition)
		{
			return IsInstanceDistinctnessHandled(Relation, Class, Class2);
		}
		TQueryHandle<FType> Superclass;
		if (!GetAvailableSuperclass(Relation, Class, Superclass))
		{
			return ESubtype::NotHandled;
		}
		ClassType = Superclass;
	}
	return ESubtype::Yes;
}

// As IsClassDistinct (LST:4692-4722)
ESubtype IsClassDistinct(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& ClassType2)
{
	const FClassType* Class1 = Type1.Get()->As<FClassType>();
	if (Class1 == nullptr)
	{
		return ESubtype::Yes;
	}

	const FClassType& Class2 = *ClassType2.Get()->As<FClassType>();
	EClassDefinitionKind ClassKind1 = EClassDefinitionKind::Class;
	EClassDefinitionKind ClassKind2 = EClassDefinitionKind::Class;
	if (!GetClassKind(Relation, Class2, ClassKind2) || !GetClassKind(Relation, *Class1, ClassKind1))
	{
		return ESubtype::NotHandled;
	}
	switch (ClassKind2)
	{
	case EClassDefinitionKind::Class:
		switch (ClassKind1)
		{
		case EClassDefinitionKind::Struct:
			return ESubtype::Yes;
		case EClassDefinitionKind::Interface:
			return ESubtype::No;
		case EClassDefinitionKind::Class:
		default:
		{
			// As AsPositiveClass
			const TQueryHandle<FType> PositiveClass1 = Relation.Context.Execute(ClassTypeQuery, Class1->Definition, false, FTypeVariableSubstitutionList{Class1->TypeVariableSubstitutions});
			const TQueryHandle<FType> PositiveClass2 = Relation.Context.Execute(ClassTypeQuery, Class2.Definition, false, FTypeVariableSubstitutionList{Class2.TypeVariableSubstitutions});

			// Distinct if neither is a subtype of the other. Where one is, by two instances of one class with other arguments,
			// the legacy compiler may say that it is not: not handled (IsInstanceDistinctnessHandled).
			switch (IsSubtype(Relation, PositiveClass1, PositiveClass2))
			{
			case ESubtype::Yes:
				return IsInheritedInstanceDistinctnessHandled(Relation, PositiveClass1, Class2) == ESubtype::Yes ? ESubtype::No : ESubtype::NotHandled;
			case ESubtype::NotHandled:
				return ESubtype::NotHandled;
			case ESubtype::No:
			default:
				break;
			}
			switch (IsSubtype(Relation, PositiveClass2, PositiveClass1))
			{
			case ESubtype::Yes:
				return IsInheritedInstanceDistinctnessHandled(Relation, PositiveClass2, *Class1) == ESubtype::Yes ? ESubtype::No : ESubtype::NotHandled;
			case ESubtype::NotHandled:
				return ESubtype::NotHandled;
			case ESubtype::No:
			default:
				return ESubtype::Yes;
			}
		}
		}
	case EClassDefinitionKind::Struct:
		if (Class1->Definition == Class2.Definition && (IsInstance(*Class1) || IsInstance(Class2)))
		{
			// TODO: the legacy compiler answers by the identity of the object it has for each (Class1 != &Class2), and it has one
			// for each written use of an instance of a parametric struct (CInstantiatedClass::CreateNormalType): two uses of
			// `s(int)` are distinct and one use through a type alias is not, whatever the arguments. With instantiation.
			return NotHandled(Relation, "instances of one parametric class");
		}
		return Type1 != ClassType2 ? ESubtype::Yes : ESubtype::No;
	case EClassDefinitionKind::Interface:
	default:
		return ClassKind1 != EClassDefinitionKind::Class ? ESubtype::Yes : ESubtype::No;
	}
}

// Whether a type against itself is not answered as one object of Legacy is (LST:4844-4847): an instance of a parametric struct, and
// a type whose parts are walked and may be one
bool IsWalkedAgainstItself(FTypeRelationContext& Relation, const TQueryHandle<FType>& DomainType)
{
	if (IsUnknownBound(Relation, DomainType))
	{
		return false;
	}
	const FType& Type = *DomainType.Get();
	if (const FClassType* Class = Type.As<FClassType>())
	{
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		return IsInstance(*Class) && (!GetClassKind(Relation, *Class, ClassKind) || ClassKind == EClassDefinitionKind::Struct);
	}
	if (const FUnionType* Union = Type.As<FUnionType>())
	{
		return IsInstance(*Union);
	}
	if (const FTupleType* TupleType = Type.As<FTupleType>())
	{
		return TupleType->Elements.Num() != 0;
	}
	return Type.Kind == ETypeKind::Named || Type.Kind == ETypeKind::TypeType || Type.Kind == ETypeKind::Pointer || Type.Kind == ETypeKind::Reference;
}

// As IsDomainTypeDistinct, IsPointerDistinct and IsReferenceDistinct (LST:4724-4770), of two types of one kind: distinct
// only if both their negative and their positive parts are
ESubtype ArePartsDistinct(FTypeRelationContext& Relation, const TQueryHandle<FType>& NegativeType1, const TQueryHandle<FType>& PositiveType1, const TQueryHandle<FType>& NegativeType2,
	const TQueryHandle<FType>& PositiveType2)
{
	if (const ESubtype Result = AreDomainsDistinct(Relation, NegativeType1, NegativeType2); Result != ESubtype::Yes)
	{
		return Result;
	}
	return AreDomainsDistinct(Relation, PositiveType1, PositiveType2);
}

// As IsIntDistinct (LST:4819-4828). A bound that is not finite is the least of a Min and the greatest of a Max.
bool IsIntDistinct(const FType& Type1, const FIntType& Int2)
{
	if (const FIntType* Int1 = Type1.As<FIntType>())
	{
		const auto IsInhabitable = [](const FIntType& Int) { return !Int.Min.bFinite || !Int.Max.bFinite || Int.Min.Value <= Int.Max.Value; };
		const auto IsMinBelowMin = [](const FIntBound& Min1, const FIntBound& Min2) { return Min1.bFinite ? Min2.bFinite && Min1.Value < Min2.Value : Min2.bFinite; };
		const auto IsMaxBelowMin = [](const FIntBound& Max1, const FIntBound& Min2) { return Max1.bFinite && Min2.bFinite && Max1.Value < Min2.Value; };
		return !IsInhabitable(*Int1) || !IsInhabitable(Int2)
			|| (IsMinBelowMin(Int1->Min, Int2.Min) && IsMaxBelowMin(Int1->Max, Int2.Min))
			|| (IsMinBelowMin(Int2.Min, Int1->Min) && IsMaxBelowMin(Int2.Max, Int1->Min));
	}
	return Type1.Kind != ETypeKind::Rational;
}

// As IsFloatDistinct (LST:4830-4840)
bool IsFloatDistinct(const FType& Type1, const FFloatType& Float2)
{
	if (const FFloatType* Float1 = Type1.As<FFloatType>())
	{
		const int64 MinRanking1 = uLang::CMath::FloatRanking(Float1->Min);
		const int64 MaxRanking1 = uLang::CMath::FloatRanking(Float1->Max);
		const int64 MinRanking2 = uLang::CMath::FloatRanking(Float2.Min);
		const int64 MaxRanking2 = uLang::CMath::FloatRanking(Float2.Max);
		return MinRanking1 > MaxRanking1 || MinRanking2 > MaxRanking2
			|| (MinRanking1 < MinRanking2 && MaxRanking1 < MinRanking2)
			|| (MinRanking2 < MinRanking1 && MaxRanking2 < MinRanking1);
	}
	return true;
}

// As AreDomainsDistinct of two normal types (LST:4842-4996): the first test that applies answers
ESubtype AreNormalDomainsDistinct(FTypeRelationContext& Relation, const TQueryHandle<FType>& DomainType1, const TQueryHandle<FType>& DomainType2)
{
	if (IsSlotType(Relation, DomainType1) || IsSlotType(Relation, DomainType2))
	{
		return SlotTypeNotHandled(Relation);
	}
	if (DomainType1 == DomainType2 && !IsWalkedAgainstItself(Relation, DomainType1))
	{
		return ESubtype::No;
	}

	// A type variable whose bounds are not known has no content: it is a type variable, and not read
	const ETypeKind Kind1 = IsUnknownBound(Relation, DomainType1) ? ETypeKind::Variable : DomainType1.Get()->Kind;
	const ETypeKind Kind2 = IsUnknownBound(Relation, DomainType2) ? ETypeKind::Variable : DomainType2.Get()->Kind;
	if (IsDomainTop(Kind1) || IsDomainTop(Kind2))
	{
		return ESubtype::No;
	}
	if (Kind1 == ETypeKind::Comparable || Kind2 == ETypeKind::Comparable)
	{
		EComparability Comparability = EComparability::Incomparable;
		if (!GetComparability(Relation, Kind1 == ETypeKind::Comparable ? DomainType2 : DomainType1, Comparability))
		{
			return ESubtype::NotHandled;
		}
		return Comparability == EComparability::Incomparable ? ESubtype::Yes : ESubtype::No;
	}
	if (Kind1 == ETypeKind::Persistable)
	{
		return Not(IsPersistable(Relation, DomainType2));
	}
	if (Kind2 == ETypeKind::Persistable)
	{
		return Not(IsPersistable(Relation, DomainType1));
	}
	if (Kind1 == ETypeKind::Variable || Kind2 == ETypeKind::Variable)
	{
		return ESubtype::No;
	}
	if (IsBottom(Kind1) || IsBottom(Kind2))
	{
		return ESubtype::No;
	}

	// Types `true` is a value of
	const FType& Type1 = *DomainType1.Get();
	const FType& Type2 = *DomainType2.Get();
	if (!IsDomainTrueDistinct(Type1) && !IsDomainTrueDistinct(Type2))
	{
		return ESubtype::No;
	}

	// Named types, before tuples: a named type against a tuple is the tuple of it against the tuple
	if (Kind1 == ETypeKind::Named)
	{
		return IsNamedTypeDistinct(Relation, DomainType1, DomainType2);
	}
	if (Kind2 == ETypeKind::Named)
	{
		return IsNamedTypeDistinct(Relation, DomainType2, DomainType1);
	}

	// Tuples `true` is no value of
	if (const FTupleType* DomainTupleType1 = Type1.As<FTupleType>(); DomainTupleType1 != nullptr && DomainTupleType1->Elements.Num() != 0)
	{
		return IsDomainNonEmptyTupleDistinct(Relation, DomainType2, *DomainTupleType1);
	}
	if (const FTupleType* DomainTupleType2 = Type2.As<FTupleType>(); DomainTupleType2 != nullptr && DomainTupleType2->Elements.Num() != 0)
	{
		return IsDomainNonEmptyTupleDistinct(Relation, DomainType1, *DomainTupleType2);
	}

	// Two interfaces: a class may be of both
	bool bAnyClassDistinct1 = true;
	if (!IsAnyClassDistinct(Relation, Type1, bAnyClassDistinct1))
	{
		return ESubtype::NotHandled;
	}
	if (!bAnyClassDistinct1)
	{
		bool bAnyClassDistinct2 = true;
		if (!IsAnyClassDistinct(Relation, Type2, bAnyClassDistinct2))
		{
			return ESubtype::NotHandled;
		}
		if (!bAnyClassDistinct2)
		{
			return ESubtype::No;
		}
	}

	// Classes and structs
	if (Kind1 == ETypeKind::Class)
	{
		return IsClassDistinct(Relation, DomainType2, DomainType1);
	}
	if (Kind2 == ETypeKind::Class)
	{
		return IsClassDistinct(Relation, DomainType1, DomainType2);
	}

	// Types of types, pointers and references: against a type of another kind, distinct
	if (Kind1 == ETypeKind::TypeType || Kind2 == ETypeKind::TypeType)
	{
		if (Kind1 != Kind2)
		{
			return ESubtype::Yes;
		}
		const FTypeType& DomainTypeType1 = *Type1.As<FTypeType>();
		const FTypeType& DomainTypeType2 = *Type2.As<FTypeType>();
		return ArePartsDistinct(Relation, DomainTypeType1.NegativeType, DomainTypeType1.PositiveType, DomainTypeType2.NegativeType, DomainTypeType2.PositiveType);
	}
	if (Kind1 == ETypeKind::Pointer || Kind2 == ETypeKind::Pointer)
	{
		if (Kind1 != Kind2)
		{
			return ESubtype::Yes;
		}
		const FPointerType& PointerType1 = *Type1.As<FPointerType>();
		const FPointerType& PointerType2 = *Type2.As<FPointerType>();
		return ArePartsDistinct(Relation, PointerType1.NegativeValueType, PointerType1.PositiveValueType, PointerType2.NegativeValueType, PointerType2.PositiveValueType);
	}
	if (Kind1 == ETypeKind::Reference || Kind2 == ETypeKind::Reference)
	{
		if (Kind1 != Kind2)
		{
			return ESubtype::Yes;
		}
		const FReferenceType& ReferenceType1 = *Type1.As<FReferenceType>();
		const FReferenceType& ReferenceType2 = *Type2.As<FReferenceType>();
		return ArePartsDistinct(Relation, ReferenceType1.NegativeValueType, ReferenceType1.PositiveValueType, ReferenceType2.NegativeValueType, ReferenceType2.PositiveValueType);
	}

	// Unions
	if (Kind1 == ETypeKind::Union || Kind2 == ETypeKind::Union)
	{
		if (Kind1 != Kind2)
		{
			return ESubtype::Yes;
		}
		return IsUnionDistinct(Relation, DomainType1, DomainType2);
	}

	// Enumerations
	if (Kind1 == ETypeKind::Enumeration || Kind2 == ETypeKind::Enumeration)
	{
		return ESubtype::Yes;
	}

	// Ints
	if (const FIntType* DomainInt1 = Type1.As<FIntType>())
	{
		return IsIntDistinct(Type2, *DomainInt1) ? ESubtype::Yes : ESubtype::No;
	}
	if (const FIntType* DomainInt2 = Type2.As<FIntType>())
	{
		return IsIntDistinct(Type1, *DomainInt2) ? ESubtype::Yes : ESubtype::No;
	}

	// Floats
	if (const FFloatType* DomainFloat1 = Type1.As<FFloatType>())
	{
		return IsFloatDistinct(Type2, *DomainFloat1) ? ESubtype::Yes : ESubtype::No;
	}
	if (const FFloatType* DomainFloat2 = Type2.As<FFloatType>())
	{
		return IsFloatDistinct(Type1, *DomainFloat2) ? ESubtype::Yes : ESubtype::No;
	}

	return ESubtype::Yes;
}
} // namespace

ESubtype AreDomainsDistinct(FTypeRelationContext& Relation, const TQueryHandle<FType>& DomainType1, const TQueryHandle<FType>& DomainType2)
{
	return AreNormalDomainsDistinct(Relation, GetNormalTypeOrVariable(Relation, DomainType1), GetNormalTypeOrVariable(Relation, DomainType2));
}

namespace
{
// Null, with what is not handled
TQueryHandle<FType> NotHandledType(FTypeRelationContext& Relation, const char* What)
{
	NotHandled(Relation, What);
	return TQueryHandle<FType>();
}

// The kind of a normal type. Variable of a type variable with no content, which is not read.
ETypeKind GetTypeKind(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType)
{
	return IsUnknownBound(Relation, NormalType) ? ETypeKind::Variable : NormalType.Get()->Kind;
}

// The normal type as a T. Null if it is none, or is a type variable with no content.
template <typename T>
const T* AsType(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType)
{
	return IsUnknownBound(Relation, NormalType) ? nullptr : NormalType.Get()->As<T>();
}

// As _ExplicitParam->_ImplicitParam of a type variable that has content: the variable its explicit type parameter is known
// by, itself if it is of none. Null if that variable has no bounds yet.
const FTypeVariableType* FixTypeVariable(FTypeRelationContext& Relation, const TQueryHandle<FType>& TypeVariableType, TQueryHandle<FType>& OutTypeVariableType)
{
	const FTypeVariableType* TypeVariable = TypeVariableType.Get()->As<FTypeVariableType>();
	OutTypeVariableType = TypeVariable->ExplicitParamVariable.IsNullOrEmpty() ? TypeVariableType : TQueryHandle<FType>(TypeVariable->ExplicitParamVariable);
	if (IsUnknownBound(Relation, OutTypeVariableType))
	{
		// TODO: the bound of a variable that is not known yet is a flow type: flow types
		NotHandled(Relation, "type variable with no bounds yet");
		return nullptr;
	}
	return OutTypeVariableType.Get()->As<FTypeVariableType>();
}

// Whether Type has an instance of a parametric class, or a weak map, in it that no alias is around
bool HasWrittenInstance(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type)
{
	if (IsUnknownBound(Relation, Type))
	{
		return false;
	}

	// An alias is no normal type: what it names is one type wherever the alias is written
	const FType& Normal = *Type.Get();
	const auto HasAny = [&Relation](std::initializer_list<TQueryHandle<FType>> Parts)
	{
		for (const TQueryHandle<FType>& Part : Parts)
		{
			if (HasWrittenInstance(Relation, Part))
			{
				return true;
			}
		}
		return false;
	};
	if (const FClassType* Class = Normal.As<FClassType>())
	{
		return IsInstance(*Class);
	}
	if (const FUnionType* Union = Normal.As<FUnionType>())
	{
		return IsInstance(*Union);
	}
	if (const FTypeType* TypeType = Normal.As<FTypeType>())
	{
		return HasAny({TypeType->NegativeType, TypeType->PositiveType});
	}
	if (const FArrayType* ArrayType = Normal.As<FArrayType>())
	{
		return HasAny({ArrayType->InnerType});
	}
	if (const FGeneratorType* GeneratorType = Normal.As<FGeneratorType>())
	{
		return HasAny({GeneratorType->InnerType});
	}
	if (const FMapType* MapType = Normal.As<FMapType>())
	{
		// A weak map is what `weak_map(k, v)` is where it is written, a map of the flow types of that call
		return MapType->bWeak || HasAny({MapType->KeyType, MapType->ValueType});
	}
	if (const FPointerType* PointerType = Normal.As<FPointerType>())
	{
		return HasAny({PointerType->NegativeValueType, PointerType->PositiveValueType});
	}
	if (const FReferenceType* ReferenceType = Normal.As<FReferenceType>())
	{
		return HasAny({ReferenceType->NegativeValueType, ReferenceType->PositiveValueType});
	}
	if (const FOptionType* OptionType = Normal.As<FOptionType>())
	{
		return HasAny({OptionType->ValueType});
	}
	if (const FFunctionType* FunctionType = Normal.As<FFunctionType>())
	{
		return HasAny({FunctionType->ParamsType, FunctionType->ReturnType});
	}
	if (const FNamedType* NamedType = Normal.As<FNamedType>())
	{
		return HasAny({NamedType->ValueType});
	}
	if (const FTupleType* TupleType = Normal.As<FTupleType>())
	{
		for (const TQueryHandle<FType>& ElementType : TupleType->Elements)
		{
			if (HasWrittenInstance(Relation, ElementType))
			{
				return true;
			}
		}
	}
	return false;
}

// As &NormalType1 == &NormalType2 of Type1 and Type2, whose normal type is NormalType. An instance of a parametric class is a
// class of its own to the legacy compiler for each place it is written at (CInstantiatedClass), a weak map a map of flow types
// of its own, and a type with one in it is made of its parts (GetOrCreate*Type of CSemanticProgram): two uses of such a type
// are two normal types. One use is what one
// alias names. Two handles that are the same are taken as one use.
bool IsOneNormalType(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2, const TQueryHandle<FType>& NormalType)
{
	const auto GetUse = [&NormalType](TQueryHandle<FType> Type)
	{
		for (const FAliasType* Alias = Type.Get()->As<FAliasType>(); Alias != nullptr && Alias->AliasedType != NormalType; Alias = Type.Get()->As<FAliasType>())
		{
			Type = Alias->AliasedType;
		}
		return Type;
	};
	return Type1 == Type2 || GetUse(Type1) == GetUse(Type2) || !HasWrittenInstance(Relation, NormalType);
}

// As GetOrCreateNamedType of a named type and true (LST:3218-3228): of one that has no value, the one that has
TQueryHandle<FType> GetOrCreateNamedTypeWithValue(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType)
{
	const FNamedType& NamedType = *NormalType.Get()->As<FNamedType>();
	if (NamedType.bHasValue)
	{
		return NormalType;
	}
	return Relation.Context.Execute(NamedTypeQuery, NamedType.Name, NamedType.ValueType, true);
}

// As JoinElements of two ranges with where their named elements start (LST:3252-3346). No: the two have no such join.
ESubtype JoinElements(FTypeRelationContext& Relation, TConstArrayView<TQueryHandle<FType>> ElementTypes1, int32 FirstNamedIndex1, TConstArrayView<TQueryHandle<FType>> ElementTypes2,
	int32 FirstNamedIndex2, FTypeList& OutElements)
{
	if (FirstNamedIndex1 != FirstNamedIndex2)
	{
		return ESubtype::No;
	}
	for (int32 Index = 0; Index < FirstNamedIndex1; ++Index)
	{
		const TQueryHandle<FType> Element = Join(Relation, ElementTypes1[Index], ElementTypes2[Index]);
		if (Element.Identity.IsZero())
		{
			return ESubtype::NotHandled;
		}
		OutElements.Types.Add(Element);
	}

	// As JoinNamedElements: an element only one of the two has is in the join, with a value
	int32 Index1 = FirstNamedIndex1;
	int32 Index2 = FirstNamedIndex2;
	while (Index1 != ElementTypes1.Num() && Index2 != ElementTypes2.Num())
	{
		const TQueryHandle<FType> NormalElementType1 = GetNormalType(ElementTypes1[Index1]);
		const TQueryHandle<FType> NormalElementType2 = GetNormalType(ElementTypes2[Index2]);
		const FNamedType& NamedElementType1 = *NormalElementType1.Get()->As<FNamedType>();
		const FNamedType& NamedElementType2 = *NormalElementType2.Get()->As<FNamedType>();
		if (NamedElementType1.Name < NamedElementType2.Name)
		{
			OutElements.Types.Add(GetOrCreateNamedTypeWithValue(Relation, NormalElementType1));
			++Index1;
		}
		else if (NamedElementType2.Name < NamedElementType1.Name)
		{
			OutElements.Types.Add(GetOrCreateNamedTypeWithValue(Relation, NormalElementType2));
			++Index2;
		}
		else
		{
			const TQueryHandle<FType> ValueType = Join(Relation, NamedElementType1.ValueType, NamedElementType2.ValueType);
			if (ValueType.Identity.IsZero())
			{
				return ESubtype::NotHandled;
			}
			OutElements.Types.Add(Relation.Context.Execute(NamedTypeQuery, NamedElementType1.Name, ValueType, NamedElementType1.bHasValue || NamedElementType2.bHasValue));
			++Index1;
			++Index2;
		}
	}
	for (; Index1 != ElementTypes1.Num(); ++Index1)
	{
		OutElements.Types.Add(GetOrCreateNamedTypeWithValue(Relation, GetNormalType(ElementTypes1[Index1])));
	}
	for (; Index2 != ElementTypes2.Num(); ++Index2)
	{
		OutElements.Types.Add(GetOrCreateNamedTypeWithValue(Relation, GetNormalType(ElementTypes2[Index2])));
	}
	return ESubtype::Yes;
}

// As MeetElements of two ranges with where their named elements start (LST:3955-4061). No: the two have no such meet.
ESubtype MeetElements(FTypeRelationContext& Relation, TConstArrayView<TQueryHandle<FType>> ElementTypes1, int32 FirstNamedIndex1, TConstArrayView<TQueryHandle<FType>> ElementTypes2,
	int32 FirstNamedIndex2, FTypeList& OutElements)
{
	if (FirstNamedIndex1 != FirstNamedIndex2)
	{
		return ESubtype::No;
	}
	for (int32 Index = 0; Index < FirstNamedIndex1; ++Index)
	{
		const TQueryHandle<FType> Element = Meet(Relation, ElementTypes1[Index], ElementTypes2[Index]);
		if (Element.Identity.IsZero())
		{
			return ESubtype::NotHandled;
		}
		OutElements.Types.Add(Element);
	}

	// As MeetNamedElements: an element only one of the two has is not in the meet, and has a value
	int32 Index1 = FirstNamedIndex1;
	int32 Index2 = FirstNamedIndex2;
	while (Index1 != ElementTypes1.Num() && Index2 != ElementTypes2.Num())
	{
		const FNamedType& NamedElementType1 = AsNamedType(ElementTypes1[Index1]);
		const FNamedType& NamedElementType2 = AsNamedType(ElementTypes2[Index2]);
		if (NamedElementType1.Name < NamedElementType2.Name)
		{
			if (!NamedElementType1.bHasValue)
			{
				return ESubtype::No;
			}
			++Index1;
		}
		else if (NamedElementType2.Name < NamedElementType1.Name)
		{
			if (!NamedElementType2.bHasValue)
			{
				return ESubtype::No;
			}
			++Index2;
		}
		else
		{
			const TQueryHandle<FType> ValueType = Meet(Relation, NamedElementType1.ValueType, NamedElementType2.ValueType);
			if (ValueType.Identity.IsZero())
			{
				return ESubtype::NotHandled;
			}
			OutElements.Types.Add(Relation.Context.Execute(NamedTypeQuery, NamedElementType1.Name, ValueType, NamedElementType1.bHasValue && NamedElementType2.bHasValue));
			++Index1;
			++Index2;
		}
	}
	for (; Index1 != ElementTypes1.Num(); ++Index1)
	{
		if (!AsNamedType(ElementTypes1[Index1]).bHasValue)
		{
			return ESubtype::No;
		}
	}
	for (; Index2 != ElementTypes2.Num(); ++Index2)
	{
		if (!AsNamedType(ElementTypes2[Index2]).bHasValue)
		{
			return ESubtype::No;
		}
	}
	return ESubtype::Yes;
}

// As CClass::SClassAtVersion, of the type of a class: an instance of a parametric class with its arguments
struct FClassTypeAtVersion
{
	TQueryHandle<FType> Class;
	uint64 AvailableAtVersion = 0;
};
using FClassTypesAtVersion = TArray<FClassTypeAtVersion, TInlineAllocator<8>>;

// As CClass::GetOrComputeInheritanceClosure (LegacySemanticClass.cpp:111-184): Class, then what it inherits by its super class
// and super interfaces in the order of the legacy compiler's walk, those of a lesser version first. False if not handled.
bool GetInheritanceClosure(FTypeRelationContext& Relation, const TQueryHandle<FType>& Class, FClassTypesAtVersion& OutClosure)
{
	// What InheritanceClosureQuery has is by the definition of each class: the types an instance inherits, with its arguments
	// for the type variables, are in no query (Substitute). A class that inherits from itself is not handled: GetSuperTypes.
	FClassTypesAtVersion Pending;
	const auto VisitClass = [&Relation, &Pending](const TQueryHandle<FType>& ClassType, uint64 AvailableAtVersion)
	{
		const FClassType& VisitedClass = *ClassType.Get()->As<FClassType>();
		const FSuperTypes* SuperTypes = GetSuperTypes(Relation, VisitedClass);
		if (SuperTypes == nullptr)
		{
			return false;
		}
		if (!SuperTypes->SuperClass.Definition.Identity.IsZero())
		{
			const FSuperType& SuperClass = SuperTypes->SuperClass;
			Pending.Add(FClassTypeAtVersion{GetSuperType(Relation, VisitedClass, SuperClass), FMath::Max(SuperClass.AvailableAtVersion, AvailableAtVersion)});
		}
		for (const FSuperType& SuperInterface : SuperTypes->SuperInterfaces)
		{
			Pending.Add(FClassTypeAtVersion{GetSuperType(Relation, VisitedClass, SuperInterface), FMath::Max(SuperInterface.AvailableAtVersion, AvailableAtVersion)});
		}
		return !Pending.ContainsByPredicate([](const FClassTypeAtVersion& Entry) { return Entry.Class.Identity.IsZero(); });
	};

	OutClosure.Add(FClassTypeAtVersion{Class, 0});
	if (!VisitClass(Class, 0))
	{
		return false;
	}
	while (Pending.Num() > 0)
	{
		const FClassTypeAtVersion Current = Pending.Pop(EAllowShrinking::No);
		if (FClassTypeAtVersion* Existing = OutClosure.FindByPredicate([&Current](const FClassTypeAtVersion& Seen) { return Seen.Class == Current.Class; }))
		{
			// Seen at a version that is not greater: nothing new. Else it is walked again at the lesser version.
			if (Current.AvailableAtVersion >= Existing->AvailableAtVersion)
			{
				continue;
			}
			Existing->AvailableAtVersion = Current.AvailableAtVersion;
		}
		else
		{
			OutClosure.Add(Current);
		}
		if (!VisitClass(Current.Class, Current.AvailableAtVersion))
		{
			return false;
		}
	}

	Algo::StableSortBy(OutClosure, &FClassTypeAtVersion::AvailableAtVersion);
	return true;
}

using FInterfaceSet = TArray<TQueryHandle<FType>, TInlineAllocator<8>>;

// As CClass::GetImplementedInterfaces of an upload version (LegacySemanticClass.cpp:223-244): the interfaces of the closure
// that are inherited at Relation's version, in the closure's order. False if not handled.
bool GetImplementedInterfaces(FTypeRelationContext& Relation, const TQueryHandle<FType>& Class, FInterfaceSet& OutInterfaces)
{
	FClassTypesAtVersion Closure;
	if (!GetInheritanceClosure(Relation, Class, Closure))
	{
		return false;
	}
	for (const FClassTypeAtVersion& Entry : Closure)
	{
		if (Entry.AvailableAtVersion > Relation.UploadedAtFNVersion)
		{
			break;
		}
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (!GetClassKind(Relation, *Entry.Class.Get()->As<FClassType>(), ClassKind))
		{
			return false;
		}
		if (ClassKind == EClassDefinitionKind::Interface)
		{
			OutInterfaces.Add(Entry.Class);
		}
	}
	return true;
}

// As JoinTypeVariableSubstitutions and Instantiate of the class that two classes of one definition are instances of
// (LST:1615-1640, 3434-3443): the positive class of the definition if it is of no parametric type. Null if not handled.
TQueryHandle<FType> JoinInstances(FTypeRelationContext& Relation, const FClassType& Class1, const FClassType& Class2)
{
	// The meet of the negative and the join of the positive type of each type variable. Instantiate of the class with them puts
	// each for its variable in the class's own list, where the variable is itself (InstantiatePositiveClass, LSC:999-1014).
	check(Class1.TypeVariableSubstitutions.Num() == Class2.TypeVariableSubstitutions.Num());
	FTypeVariableSubstitutionList Substitutions;
	for (int32 Index = 0; Index < Class1.TypeVariableSubstitutions.Num(); ++Index)
	{
		const FTypeVariableSubstitution& Substitution1 = Class1.TypeVariableSubstitutions[Index];
		const FTypeVariableSubstitution& Substitution2 = Class2.TypeVariableSubstitutions[Index];
		FTypeVariableSubstitution Substitution;
		Substitution.TypeVariable = Substitution1.TypeVariable;
		Substitution.NegativeType = Meet(Relation, Substitution1.NegativeType, Substitution2.NegativeType);
		Substitution.PositiveType = Substitution.NegativeType.Identity.IsZero() ? TQueryHandle<FType>() : Join(Relation, Substitution1.PositiveType, Substitution2.PositiveType);
		if (Substitution.NegativeType.Identity.IsZero() || Substitution.PositiveType.Identity.IsZero())
		{
			// What Meet and Join do not handle, with their reason
			return TQueryHandle<FType>();
		}
		Substitutions.Substitutions.Add(MoveTemp(Substitution));
	}
	return Relation.Context.Execute(ClassTypeQuery, Class1.Definition, false, Substitutions);
}

// As JoinClasses (LST:3400-3448): the nearest class the super class chains of both have, null if none. False if not handled.
bool JoinClasses(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType1, const TQueryHandle<FType>& ClassType2, TQueryHandle<FType>& OutCommonClass)
{
	using FHierarchy = TArray<TQueryHandle<FType>, TInlineAllocator<8>>;

	// A class of a ring, which has no hierarchy, is not handled: GetAvailableSuperclass says so
	const auto CollectHierarchy = [&Relation](const TQueryHandle<FType>& ClassType, FHierarchy& OutHierarchy)
	{
		for (TQueryHandle<FType> Class = ClassType; !Class.Identity.IsZero();)
		{
			OutHierarchy.Add(Class);
			TQueryHandle<FType> Superclass;
			if (!GetAvailableSuperclass(Relation, *Class.Get()->As<FClassType>(), Superclass))
			{
				return false;
			}
			Class = Superclass;
		}
		return true;
	};

	OutCommonClass = TQueryHandle<FType>();

	FHierarchy Hierarchy1;
	FHierarchy Hierarchy2;
	if (!CollectHierarchy(ClassType1, Hierarchy1) || !CollectHierarchy(ClassType2, Hierarchy2))
	{
		return false;
	}
	if (Hierarchy1.Num() > Hierarchy2.Num())
	{
		Swap(Hierarchy1, Hierarchy2);
	}

	const int32 Offset = Hierarchy2.Num() - Hierarchy1.Num();
	for (int32 Index = 0; Index < Hierarchy1.Num(); ++Index)
	{
		const FClassType& HierarchyClass1 = *Hierarchy1[Index].Get()->As<FClassType>();
		const FClassType& HierarchyClass2 = *Hierarchy2[Index + Offset].Get()->As<FClassType>();
		if (HierarchyClass1.Definition == HierarchyClass2.Definition)
		{
			OutCommonClass = JoinInstances(Relation, HierarchyClass1, HierarchyClass2);
			return !OutCommonClass.Identity.IsZero();
		}
	}
	return true;
}

// As FindCommonInterfaces (LST:1672-1719): the interfaces both classes implement, either itself if it is one, none of them a
// super interface of another. False if not handled.
bool FindCommonInterfaces(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType1, const TQueryHandle<FType>& ClassType2, FInterfaceSet& OutCommonInterfaces)
{
	FInterfaceSet Interfaces1;
	FInterfaceSet Interfaces2;
	if (!GetImplementedInterfaces(Relation, ClassType1, Interfaces1) || !GetImplementedInterfaces(Relation, ClassType2, Interfaces2))
	{
		return false;
	}
	for (const TQueryHandle<FType>& InterfaceType1 : Interfaces1)
	{
		const FClassType& Interface1 = *InterfaceType1.Get()->As<FClassType>();
		for (const TQueryHandle<FType>& InterfaceType2 : Interfaces2)
		{
			const FClassType& Interface2 = *InterfaceType2.Get()->As<FClassType>();
			if (!(Interface1.Definition == Interface2.Definition))
			{
				continue;
			}
			const TQueryHandle<FType> Interface = JoinInstances(Relation, Interface1, Interface2);
			if (Interface.Identity.IsZero())
			{
				return false;
			}

			bool bImplemented = false;
			for (const TQueryHandle<FType>& CommonInterface : OutCommonInterfaces)
			{
				const ESubtype Result = IsSubtype(Relation, CommonInterface, Interface);
				if (Result == ESubtype::NotHandled)
				{
					return false;
				}
				if (Result == ESubtype::Yes)
				{
					bImplemented = true;
					break;
				}
			}
			if (bImplemented)
			{
				continue;
			}

			// Need to add, but first remove things implemented by the new interface
			for (int32 Index = 0, Last = OutCommonInterfaces.Num(); Index != Last; ++Index)
			{
				const ESubtype Result = IsSubtype(Relation, Interface, OutCommonInterfaces[Index]);
				if (Result == ESubtype::NotHandled)
				{
					return false;
				}
				if (Result == ESubtype::Yes)
				{
					OutCommonInterfaces.RemoveAtSwap(Index, EAllowShrinking::No);
					--Last;
					--Index;
				}
			}
			OutCommonInterfaces.Add(Interface);
		}
	}
	return true;
}

// `comparable` if neither normal type is incomparable, else `any`. Null if not handled.
TQueryHandle<FType> JoinAsComparableOrAny(FTypeRelationContext& Relation, const TQueryHandle<FType>& NormalType1, const TQueryHandle<FType>& NormalType2)
{
	EComparability Comparability1 = EComparability::Incomparable;
	if (!GetComparability(Relation, NormalType1, Comparability1))
	{
		return TQueryHandle<FType>();
	}
	if (Comparability1 != EComparability::Incomparable)
	{
		EComparability Comparability2 = EComparability::Incomparable;
		if (!GetComparability(Relation, NormalType2, Comparability2))
		{
			return TQueryHandle<FType>();
		}
		if (Comparability2 != EComparability::Incomparable)
		{
			return Relation.Context.Execute(GlobalTypeQuery, ETypeKind::Comparable);
		}
	}
	return Relation.Context.Execute(GlobalTypeQuery, ETypeKind::Any);
}

// As JoinConstraints (LST:3509-3529): Joined, or a new positive flow type around it where the constraints Type1 and Type2
// both satisfy are not those of Joined. With no table of flow types the join is Joined. Null if not handled.
TQueryHandle<FType> JoinConstraints(FTypeRelationContext& Relation, const TQueryHandle<FType>& Joined, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	if (Joined.Identity.IsZero() || Relation.FlowSlots == nullptr)
	{
		return Joined;
	}
	Verse::ETypeConstraintFlags Constraints1 = Verse::ETypeConstraintFlags::None;
	Verse::ETypeConstraintFlags Constraints2 = Verse::ETypeConstraintFlags::None;
	Verse::ETypeConstraintFlags JoinedConstraints = Verse::ETypeConstraintFlags::None;
	bool bNotHandled1 = false;
	bool bNotHandled2 = false;
	bool bJoinedNotHandled = false;
	if (!GetTypeConstraints(Relation, Type1, ETypePolarity::Positive, Constraints1, bNotHandled1)
		|| !GetTypeConstraints(Relation, Type2, ETypePolarity::Positive, Constraints2, bNotHandled2)
		|| !GetTypeConstraints(Relation, Joined, ETypePolarity::Positive, JoinedConstraints, bJoinedNotHandled))
	{
		return TQueryHandle<FType>();
	}

	// Where what a class satisfies is not handled the flow type has none: what requires one of it is not handled
	const bool bNotHandled = bNotHandled1 || bNotHandled2 || bJoinedNotHandled;
	const Verse::ETypeConstraintFlags Constraints = Constraints1 & Constraints2;
	if (!bNotHandled && JoinedConstraints == Constraints)
	{
		return Joined;
	}
	const TQueryHandle<FType> Result = CreateFlowType(Relation, ETypePolarity::Positive);
	const int32 ResultFlowType = FindFlowSlot(Relation, Result);

	// "A flow type's child is not a flow type"
	if (const int32 JoinedFlowType = FindFlowSlot(Relation, Joined); JoinedFlowType != INDEX_NONE)
	{
		Relation.FlowSlots->Slots[ResultFlowType].Child = Relation.FlowSlots->Slots[JoinedFlowType].Child;
		MergeFlowEdges(Relation, ResultFlowType, JoinedFlowType);
	}
	else
	{
		Relation.FlowSlots->Slots[ResultFlowType].Child = Joined;
	}
	Relation.FlowSlots->Slots[ResultFlowType].Constraints = bNotHandled ? Verse::ETypeConstraintFlags::None : Constraints;
	Relation.FlowSlots->Slots[ResultFlowType].bConstraintsNotHandled = bNotHandled;
	return Result;
}

// As the Class case of JoinImpl (LST:3769-3804)
TQueryHandle<FType> JoinClassClass(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType1, const TQueryHandle<FType>& ClassType2)
{
	// For classes, find the most derived common ancestor
	TQueryHandle<FType> CommonClass;
	if (!JoinClasses(Relation, ClassType1, ClassType2, CommonClass))
	{
		return TQueryHandle<FType>();
	}

	// Find the set of interfaces both classes/interfaces implement
	FInterfaceSet CommonInterfaces;
	if (!FindCommonInterfaces(Relation, ClassType1, ClassType2, CommonInterfaces))
	{
		return TQueryHandle<FType>();
	}

	// The common class if it is a subtype of every common interface; with no common class, the common interface if it is one
	if (!CommonClass.Identity.IsZero())
	{
		bool bSubtypeOfAll = true;
		for (const TQueryHandle<FType>& CommonInterface : CommonInterfaces)
		{
			const ESubtype Result = IsSubtype(Relation, CommonClass, CommonInterface);
			if (Result == ESubtype::NotHandled)
			{
				return TQueryHandle<FType>();
			}
			if (Result == ESubtype::No)
			{
				bSubtypeOfAll = false;
				break;
			}
		}
		if (bSubtypeOfAll)
		{
			return JoinConstraints(Relation, CommonClass, ClassType1, ClassType2);
		}
	}
	else if (CommonInterfaces.Num() == 1)
	{
		return JoinConstraints(Relation, CommonInterfaces[0], ClassType1, ClassType2);
	}
	return JoinConstraints(Relation, JoinAsComparableOrAny(Relation, ClassType1, ClassType2), ClassType1, ClassType2);
}

// As JoinInt (LST:3482-3499)
TQueryHandle<FType> JoinInt(FTypeRelationContext& Relation, const FIntType& IntType1, const TQueryHandle<FType>& NormalType2)
{
	if (const FIntType* IntType2 = AsType<FIntType>(Relation, NormalType2))
	{
		// An end with no bound in either has none
		FIntBound Min;
		if (IntType1.Min.bFinite && IntType2->Min.bFinite)
		{
			Min = FIntBound{true, FMath::Min(IntType1.Min.Value, IntType2->Min.Value)};
		}
		FIntBound Max;
		if (IntType1.Max.bFinite && IntType2->Max.bFinite)
		{
			Max = FIntBound{true, FMath::Max(IntType1.Max.Value, IntType2->Max.Value)};
		}
		return Relation.Context.Execute(IntTypeQuery, Min, Max);
	}
	if (GetTypeKind(Relation, NormalType2) == ETypeKind::Rational)
	{
		return NormalType2;
	}
	EComparability Comparability2 = EComparability::Incomparable;
	if (!GetComparability(Relation, NormalType2, Comparability2))
	{
		return TQueryHandle<FType>();
	}
	return Relation.Context.Execute(GlobalTypeQuery, Comparability2 != EComparability::Incomparable ? ETypeKind::Comparable : ETypeKind::Any);
}

// As MeetInt (LST:4123-4136). IntTypeHandle1 is IntType1.
TQueryHandle<FType> MeetInt(FTypeRelationContext& Relation, const TQueryHandle<FType>& IntTypeHandle1, const FIntType& IntType1, const TQueryHandle<FType>& NormalType2)
{
	if (const FIntType* IntType2 = AsType<FIntType>(Relation, NormalType2))
	{
		// An end with a bound in one alone has that bound
		FIntBound Min = IntType1.Min.bFinite ? IntType1.Min : IntType2->Min;
		if (IntType1.Min.bFinite && IntType2->Min.bFinite)
		{
			Min.Value = FMath::Max(IntType1.Min.Value, IntType2->Min.Value);
		}
		FIntBound Max = IntType1.Max.bFinite ? IntType1.Max : IntType2->Max;
		if (IntType1.Max.bFinite && IntType2->Max.bFinite)
		{
			Max.Value = FMath::Min(IntType1.Max.Value, IntType2->Max.Value);
		}
		return Relation.Context.Execute(IntTypeQuery, Min, Max);
	}
	if (GetTypeKind(Relation, NormalType2) == ETypeKind::Rational)
	{
		return IntTypeHandle1;
	}
	return Relation.Context.Execute(GlobalTypeQuery, ETypeKind::False);
}

// The bounds of the type of types that is the positive type of a type variable, as JoinTypeVariable and MeetTypeVariable read
// it (LST:3555-3563, 4162-4170): those of `type` if it is none. False if not handled.
bool GetPositiveTypeType(FTypeRelationContext& Relation, const TQueryHandle<FType>& TypeVariableType, TQueryHandle<FType>& OutFixedTypeVariable, TQueryHandle<FType>& OutNegativeType,
	TQueryHandle<FType>& OutPositiveType)
{
	if (IsUnknownBound(Relation, TypeVariableType))
	{
		// TODO: the bound of a variable that is not known yet is a flow type, whose child is read: flow types
		NotHandled(Relation, "type variable with no bounds yet");
		return false;
	}
	const FTypeVariableType* TypeVariable = FixTypeVariable(Relation, TypeVariableType, OutFixedTypeVariable);
	if (TypeVariable == nullptr)
	{
		return false;
	}
	if (const FTypeType* PositiveTypeType = AsTypeType(Relation.Function, TypeVariable->PositiveType))
	{
		OutNegativeType = PositiveTypeType->NegativeType;
		OutPositiveType = PositiveTypeType->PositiveType;
	}
	else
	{
		OutNegativeType = Relation.Context.Execute(GlobalTypeQuery, ETypeKind::False);
		OutPositiveType = Relation.Context.Execute(GlobalTypeQuery, ETypeKind::Any);
	}
	return true;
}

// As JoinTypeVariable (LST:3531-3569). Type1 is a type variable.
TQueryHandle<FType> JoinTypeVariable(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	if (const ESubtype Result = IsSubtype(Relation, Type2, Type1); Result != ESubtype::No)
	{
		return Result == ESubtype::Yes ? JoinConstraints(Relation, Type1, Type1, Type2) : TQueryHandle<FType>();
	}
	if (const ESubtype Result = IsSubtype(Relation, Type1, Type2); Result != ESubtype::No)
	{
		return Result == ESubtype::Yes ? JoinConstraints(Relation, Type2, Type1, Type2) : TQueryHandle<FType>();
	}

	TQueryHandle<FType> FixedType1;
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
	if (!GetPositiveTypeType(Relation, Type1, FixedType1, NegativeType, PositiveType))
	{
		return TQueryHandle<FType>();
	}
	return JoinConstraints(Relation, Join(Relation, PositiveType, Type2), Type1, Type2);
}

// As MeetTypeVariable (LST:4138-4172). Type1 is a type variable.
TQueryHandle<FType> MeetTypeVariable(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	if (const ESubtype Result = IsSubtype(Relation, Type1, Type2); Result != ESubtype::No)
	{
		return Result == ESubtype::Yes ? Type1 : TQueryHandle<FType>();
	}
	if (const ESubtype Result = IsSubtype(Relation, Type2, Type1); Result != ESubtype::No)
	{
		return Result == ESubtype::Yes ? Type2 : TQueryHandle<FType>();
	}

	TQueryHandle<FType> FixedType1;
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
	if (!GetPositiveTypeType(Relation, Type1, FixedType1, NegativeType, PositiveType))
	{
		return TQueryHandle<FType>();
	}
	return Meet(Relation, NegativeType, Type2);
}

// Whether every named element of the tuple has a value
bool NamedElementsHaveValues(const FTupleType& TupleType)
{
	for (int32 Index = TupleType.FirstNamedIndex; Index < TupleType.Elements.Num(); ++Index)
	{
		if (!AsNamedType(TupleType.Elements[Index]).bHasValue)
		{
			return false;
		}
	}
	return true;
}
} // namespace

// The class Member is a definition of, among the class ClassType and what it inherits: of an instance of a parametric
// class, with the instance's arguments. OutNumFound: how many of them are. False if not handled.
static bool FindInstanceMemberClass(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType, const TQueryHandle<FDefinition>& Member, TQueryHandle<FType>& OutClass,
	int32& OutNumFound)
{
	FClassTypesAtVersion Closure;
	if (!GetInheritanceClosure(Relation, GetNormalType(ClassType), Closure))
	{
		return false;
	}

	// Of what ClassType inherits at Relation's version, the classes of the definition of the member's class
	const TQueryHandle<FDefinition>& MemberClass = Member.Get()->Scope.Get()->Type;
	OutNumFound = 0;
	for (const FClassTypeAtVersion& Entry : Closure)
	{
		if (Entry.AvailableAtVersion > Relation.UploadedAtFNVersion)
		{
			break;
		}
		if (Entry.Class.Get()->As<FClassType>()->Definition.Declaration == MemberClass)
		{
			OutClass = Entry.Class;
			++OutNumFound;
		}
	}
	return true;
}

// As FindInstanceMemberClass, of a class that has Member. False if not handled.
static bool GetInstanceMemberClass(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType, const TQueryHandle<FDefinition>& Member, TQueryHandle<FType>& OutClass)
{
	int32 NumFound = 0;
	if (!FindInstanceMemberClass(Relation, ClassType, Member, OutClass, NumFound))
	{
		return false;
	}
	if (NumFound != 1)
	{
		// TODO: a member of a parametric interface the class inherits as two instances, of which the legacy compiler has
		// the one its walk finds first (CClass::FindInstanceMember, LegacySemanticClass.cpp:667-720): with the first form
		// that has one
		NotHandled(Relation, "member of two instances of one class");
		return false;
	}
	return true;
}

bool GetInstanceMemberType(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType, const TQueryHandle<FDefinition>& Member, TQueryHandle<FType>& OutType)
{
	TQueryHandle<FType> Class;
	return GetInstanceMemberClass(Relation, ClassType, Member, Class) && GetMemberType(Relation, *Class.Get()->As<FClassType>(), Member, OutType);
}

bool GetNegativeMemberScopeType(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType, const TQueryHandle<FDefinition>& Member, TQueryHandle<FType>& OutType)
{
	TQueryHandle<FType> ScopeType;
	if (!GetInstanceMemberClass(Relation, ClassType, Member, ScopeType))
	{
		return false;
	}

	// An interface is a CClass too: PositiveScopeClass->_Negative of each (LSA:14648-14651)
	const FClassType& Class = *ScopeType.Get()->As<FClassType>();
	OutType = Relation.Context.Execute(ClassTypeQuery, Class.Definition, /*bNegative*/ true, FTypeVariableSubstitutionList{Class.TypeVariableSubstitutions});
	return true;
}

bool GetReferenceMemberScopeType(FTypeRelationContext& Relation, const TQueryHandle<FType>& ClassType, const TQueryHandle<FType>& NegativeValueType, const TQueryHandle<FDefinition>& Member,
	TQueryHandle<FType>& OutType)
{
	TQueryHandle<FType> PositiveScopeType;
	if (!GetInstanceMemberClass(Relation, ClassType, Member, PositiveScopeType))
	{
		return false;
	}

	// The class of the negative value type that has the member, `false` if none has. Of the normal types a class, a type
	// and a module find an instance member (FindInstanceMember), and no other does.
	TQueryHandle<FType> NegativeScopeType;
	int32 NumFound = 0;
	const TQueryHandle<FType> NegativeNormalType = GetNormalTypeOrVariable(Relation, NegativeValueType);
	const ETypeKind NegativeKind = NegativeNormalType.Get()->Kind;
	if (NegativeKind == ETypeKind::TypeType || NegativeKind == ETypeKind::Module)
	{
		// TODO: FindInstanceMember of a negative value type that is a type or a module (LSA:14629)
		NotHandled(Relation, "member of a negative value type that is a type or a module");
		return false;
	}
	if (NegativeKind == ETypeKind::Class && !FindInstanceMemberClass(Relation, NegativeNormalType, Member, NegativeScopeType, NumFound))
	{
		return false;
	}
	if (NumFound > 1)
	{
		// TODO: a member of a parametric interface the class inherits as two instances
		NotHandled(Relation, "member of two instances of one class");
		return false;
	}
	if (NumFound == 0)
	{
		NegativeScopeType = Relation.Context.Execute(GlobalTypeQuery, ETypeKind::False);
	}
	OutType = TQueryHandle<FType>(Relation.Context.Execute(ReferenceTypeQuery, PositiveScopeType, NegativeScopeType));
	return true;
}

// As the head of JoinImpl and of MeetImpl (LST:3586-3608, 4185-4207): where either type is a flow type, OutType is a new one
// of its polarity that the two are merged into. Null where neither is one. False if not handled.
static bool MergeIntoNewFlowType(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2, TQueryHandle<FType>& OutType)
{
	OutType = TQueryHandle<FType>();
	const int32 FlowType1 = FindFlowSlot(Relation, Type1);
	const int32 FlowType2 = FindFlowSlot(Relation, Type2);
	if (FlowType1 == INDEX_NONE && FlowType2 == INDEX_NONE)
	{
		return true;
	}
	const ETypePolarity Polarity = Relation.FlowSlots->Slots[FlowType1 != INDEX_NONE ? FlowType1 : FlowType2].Polarity;
	const TQueryHandle<FType> Result = CreateFlowType(Relation, Polarity);
	const int32 ResultFlowType = FindFlowSlot(Relation, Result);
	if (!Merge(Relation, ResultFlowType, Type1, Polarity) || !Merge(Relation, ResultFlowType, Type2, Polarity))
	{
		return false;
	}
	OutType = Result;
	return true;
}

// Whether the pair of Type1 and Type2, in either order, is one of Pairs
static bool IsPairInProgress(TConstArrayView<TQueryHandle<FType>> Pairs, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	for (int32 Index = 0; Index + 1 < Pairs.Num(); Index += 2)
	{
		if ((Pairs[Index] == Type1 && Pairs[Index + 1] == Type2) || (Pairs[Index] == Type2 && Pairs[Index + 1] == Type1))
		{
			return true;
		}
	}
	return false;
}

// As JoinImpl with the identity for Transform (LST:3571-3919)
TQueryHandle<FType> Join(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	IQueryContext& Context = Relation.Context;

	// A flow type that can no longer change is its child here, as the return type of a function with no declared return
	// type: the join with one is that of its child, and no flow type.
	TQueryHandle<FType> FlowType;
	if (!MergeIntoNewFlowType(Relation, Type1, Type2, FlowType) || !FlowType.Identity.IsZero())
	{
		return FlowType;
	}
	const TQueryHandle<FType> NormalType1 = GetNormalTypeOrVariable(Relation, Type1);
	const TQueryHandle<FType> NormalType2 = GetNormalTypeOrVariable(Relation, Type2);
	if (IsSlotType(Relation, NormalType1) || IsSlotType(Relation, NormalType2))
	{
		SlotTypeNotHandled(Relation);
		return TQueryHandle<FType>();
	}
	// Two uses of a type with an instance of a parametric class in it go on, and are joined by their parts
	if (NormalType1 == NormalType2 && IsOneNormalType(Relation, Type1, Type2, NormalType1))
	{
		return Type1;
	}

	// A pair met again: two classes that each inherit an instance of one parametric class over themselves are joined by
	// that class over the join of the two, which asks this again. The legacy compiler never ends there. `any` is above both.
	if (IsPairInProgress(Relation.JoinsInProgress, NormalType1, NormalType2))
	{
		return Context.Execute(GlobalTypeQuery, ETypeKind::Any);
	}
	Relation.JoinsInProgress.Add(NormalType1);
	Relation.JoinsInProgress.Add(NormalType2);
	ON_SCOPE_EXIT { Relation.JoinsInProgress.SetNum(Relation.JoinsInProgress.Num() - 2, EAllowShrinking::No); };

	const ETypeKind Kind1 = GetTypeKind(Relation, NormalType1);
	const ETypeKind Kind2 = GetTypeKind(Relation, NormalType2);

	// If either type is unknown or false, the result is the other type
	if (Kind1 == ETypeKind::Unknown)
	{
		return Type2;
	}
	if (Kind2 == ETypeKind::Unknown)
	{
		return Type1;
	}
	if (Kind1 == ETypeKind::False)
	{
		return Type2;
	}
	if (Kind2 == ETypeKind::False)
	{
		return Type1;
	}
	if ((Kind1 == ETypeKind::Tuple && Kind2 == ETypeKind::Array) || (Kind2 == ETypeKind::Tuple && Kind1 == ETypeKind::Array))
	{
		const FTupleType& TupleType = *(Kind1 == ETypeKind::Tuple ? NormalType1 : NormalType2).Get()->As<FTupleType>();
		const FArrayType& ArrayType = *(Kind1 == ETypeKind::Array ? NormalType1 : NormalType2).Get()->As<FArrayType>();
		if (TupleType.FirstNamedIndex == TupleType.Elements.Num())
		{
			// With no named element of the tuple, the join is the array of joined elements
			TQueryHandle<FType> ResultElementType = ArrayType.InnerType;
			for (const TQueryHandle<FType>& ElementType : TupleType.Elements)
			{
				ResultElementType = Join(Relation, ResultElementType, ElementType);
				if (ResultElementType.Identity.IsZero())
				{
					return ResultElementType;
				}
			}
			return Context.Execute(ArrayTypeQuery, ResultElementType);
		}

		// No type is of the array and of the tuple with its named elements: approximated with `any`
		return Context.Execute(GlobalTypeQuery, ETypeKind::Any);
	}
	if (Kind1 == ETypeKind::True)
	{
		return Join(Relation, Context.Execute(GlobalTypeQuery, ETypeKind::Void), Type2);
	}
	if (Kind2 == ETypeKind::True)
	{
		return Join(Relation, Type1, Context.Execute(GlobalTypeQuery, ETypeKind::Void));
	}
	if (Kind1 == ETypeKind::Void)
	{
		return Join(Relation, Context.Execute(TupleTypeQuery, FTypeList(), 0), Type2);
	}
	if (Kind2 == ETypeKind::Void)
	{
		return Join(Relation, Type1, Context.Execute(TupleTypeQuery, FTypeList(), 0));
	}
	if (Kind1 == ETypeKind::Variable)
	{
		return JoinTypeVariable(Relation, NormalType1, Type2);
	}
	if (Kind2 == ETypeKind::Variable)
	{
		return JoinTypeVariable(Relation, NormalType2, Type1);
	}
	if (const FTupleType* TupleType1 = AsType<FTupleType>(Relation, NormalType1))
	{
		const FElements Elements1 = ElementsWithSortedNames(*TupleType1);
		FTypeList Elements;
		ESubtype Joined = ESubtype::No;
		if (const FTupleType* TupleType2 = AsType<FTupleType>(Relation, NormalType2))
		{
			const FElements Elements2 = ElementsWithSortedNames(*TupleType2);
			Joined = JoinElements(Relation, Elements1, TupleType1->FirstNamedIndex, Elements2, TupleType2->FirstNamedIndex, Elements);
		}
		else if (TupleType1->Elements.Num() != 1)
		{
			Joined = JoinElements(Relation, Elements1, TupleType1->FirstNamedIndex, MakeArrayView(&Type2, 1), Kind2 == ETypeKind::Named ? 0 : 1, Elements);
		}
		if (Joined == ESubtype::NotHandled)
		{
			return TQueryHandle<FType>();
		}
		if (Joined == ESubtype::Yes)
		{
			return Context.Execute(TupleTypeQuery, MoveTemp(Elements), TupleType1->FirstNamedIndex);
		}
		if (TupleType1->Elements.Num() == 0 && Kind2 == ETypeKind::Logic)
		{
			return Type2;
		}
		return JoinAsComparableOrAny(Relation, NormalType1, NormalType2);
	}
	if (const FTupleType* TupleType2 = AsType<FTupleType>(Relation, NormalType2))
	{
		if (TupleType2->Elements.Num() != 1)
		{
			const FElements Elements2 = ElementsWithSortedNames(*TupleType2);
			FTypeList Elements;
			const ESubtype Joined = JoinElements(Relation, MakeArrayView(&Type1, 1), Kind1 == ETypeKind::Named ? 0 : 1, Elements2, TupleType2->FirstNamedIndex, Elements);
			if (Joined == ESubtype::NotHandled)
			{
				return TQueryHandle<FType>();
			}
			if (Joined == ESubtype::Yes)
			{
				return Context.Execute(TupleTypeQuery, MoveTemp(Elements), TupleType2->FirstNamedIndex);
			}
		}
		if (TupleType2->Elements.Num() == 0 && Kind1 == ETypeKind::Logic)
		{
			return Type1;
		}
		return JoinAsComparableOrAny(Relation, NormalType1, NormalType2);
	}
	if (const FIntType* IntType1 = AsType<FIntType>(Relation, NormalType1))
	{
		return JoinInt(Relation, *IntType1, NormalType2);
	}
	if (const FIntType* IntType2 = AsType<FIntType>(Relation, NormalType2))
	{
		return JoinInt(Relation, *IntType2, NormalType1);
	}
	if (Kind1 != Kind2)
	{
		return JoinAsComparableOrAny(Relation, NormalType1, NormalType2);
	}

	const FType& Normal1 = *NormalType1.Get();
	const FType& Normal2 = *NormalType2.Get();
	switch (Kind1)
	{
	case ETypeKind::Module:
		// These types have no join less than any
		return Context.Execute(GlobalTypeQuery, ETypeKind::Any);

	case ETypeKind::Union:
	{
		// As JoinUnions. Two unions of other definitions have no join less than `comparable`.
		bool bCommon = false;
		const TQueryHandle<FType> CommonUnion = CombineUnions(Relation, *Normal1.As<FUnionType>(), *Normal2.As<FUnionType>(), true, bCommon);
		return bCommon ? CommonUnion : JoinAsComparableOrAny(Relation, NormalType1, NormalType2);
	}

	case ETypeKind::Enumeration:
		return Context.Execute(GlobalTypeQuery, ETypeKind::Comparable);

	case ETypeKind::Class:
		return JoinClassClass(Relation, NormalType1, NormalType2);

	case ETypeKind::TypeType:
	{
		const FTypeType& TypeType1 = *Normal1.As<FTypeType>();
		const FTypeType& TypeType2 = *Normal2.As<FTypeType>();
		const TQueryHandle<FType> NegativeType = Meet(Relation, TypeType1.NegativeType, TypeType2.NegativeType);
		const TQueryHandle<FType> PositiveType = Join(Relation, TypeType1.PositiveType, TypeType2.PositiveType);
		if (NegativeType.Identity.IsZero() || PositiveType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}

		// The join ranges over the types of either operand, so satisfies only the constraints both do
		return Context.Execute(TypeTypeQuery, NegativeType, PositiveType, TypeType1.Constraints & TypeType2.Constraints);
	}
	case ETypeKind::Array:
	{
		const TQueryHandle<FType> JoinElementType = Join(Relation, Normal1.As<FArrayType>()->InnerType, Normal2.As<FArrayType>()->InnerType);
		return JoinElementType.Identity.IsZero() ? JoinElementType : TQueryHandle<FType>(Context.Execute(ArrayTypeQuery, JoinElementType));
	}
	case ETypeKind::Generator:
	{
		const TQueryHandle<FType> JoinElementType = Join(Relation, Normal1.As<FGeneratorType>()->InnerType, Normal2.As<FGeneratorType>()->InnerType);
		return JoinElementType.Identity.IsZero() ? JoinElementType : TQueryHandle<FType>(Context.Execute(GeneratorTypeQuery, JoinElementType));
	}
	case ETypeKind::Map:
	{
		const FMapType& MapType1 = *Normal1.As<FMapType>();
		const FMapType& MapType2 = *Normal2.As<FMapType>();
		const TQueryHandle<FType> JoinKeyType = Join(Relation, MapType1.KeyType, MapType2.KeyType);
		const TQueryHandle<FType> JoinValueType = Join(Relation, MapType1.ValueType, MapType2.ValueType);
		if (JoinKeyType.Identity.IsZero() || JoinValueType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		return Context.Execute(MapTypeQuery, JoinKeyType, JoinValueType, MapType1.bWeak || MapType2.bWeak);
	}
	case ETypeKind::Pointer:
	{
		const FPointerType& PointerType1 = *Normal1.As<FPointerType>();
		const FPointerType& PointerType2 = *Normal2.As<FPointerType>();
		const TQueryHandle<FType> MeetNegativeValueType = Meet(Relation, PointerType1.NegativeValueType, PointerType2.NegativeValueType);
		const TQueryHandle<FType> JoinPositiveValueType = Join(Relation, PointerType1.PositiveValueType, PointerType2.PositiveValueType);
		if (MeetNegativeValueType.Identity.IsZero() || JoinPositiveValueType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		return Context.Execute(PointerTypeQuery, MeetNegativeValueType, JoinPositiveValueType);
	}
	case ETypeKind::Reference:
	{
		const FReferenceType& ReferenceType1 = *Normal1.As<FReferenceType>();
		const FReferenceType& ReferenceType2 = *Normal2.As<FReferenceType>();
		const TQueryHandle<FType> MeetNegativeValueType = Meet(Relation, ReferenceType1.NegativeValueType, ReferenceType2.NegativeValueType);
		const TQueryHandle<FType> JoinPositiveValueType = Join(Relation, ReferenceType1.PositiveValueType, ReferenceType2.PositiveValueType);
		if (MeetNegativeValueType.Identity.IsZero() || JoinPositiveValueType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		return Context.Execute(ReferenceTypeQuery, MeetNegativeValueType, JoinPositiveValueType);
	}
	case ETypeKind::Option:
	{
		const TQueryHandle<FType> CommonValueType = Join(Relation, Normal1.As<FOptionType>()->ValueType, Normal2.As<FOptionType>()->ValueType);
		return CommonValueType.Identity.IsZero() ? CommonValueType : TQueryHandle<FType>(Context.Execute(OptionTypeQuery, CommonValueType));
	}
	case ETypeKind::Function:
	{
		// The join of two function types is the meet of their parameter types and the join of their return types
		const FFunctionType& FunctionType1 = *Normal1.As<FFunctionType>();
		const FFunctionType& FunctionType2 = *Normal2.As<FFunctionType>();
		const TQueryHandle<FType> MeetParamsType = Meet(Relation, FunctionType1.ParamsType, FunctionType2.ParamsType);
		const TQueryHandle<FType> JoinReturnType = Join(Relation, FunctionType1.ReturnType, FunctionType2.ReturnType);
		if (MeetParamsType.Identity.IsZero() || JoinReturnType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		return Context.Execute(FunctionTypeQuery, MeetParamsType, JoinReturnType, FunctionType1.Effects | FunctionType2.Effects, FTypeVariableList(), false, false);
	}
	case ETypeKind::Named:
	{
		// As JoinNamed (LST:3230-3250)
		const FNamedType& NamedType1 = *Normal1.As<FNamedType>();
		const FNamedType& NamedType2 = *Normal2.As<FNamedType>();
		if (NamedType1.Name != NamedType2.Name)
		{
			FTypeList JoinedElements;
			JoinedElements.Types.Add(GetOrCreateNamedTypeWithValue(Relation, NormalType1));
			JoinedElements.Types.Add(GetOrCreateNamedTypeWithValue(Relation, NormalType2));
			return Context.Execute(TupleTypeQuery, MoveTemp(JoinedElements), 0);
		}
		const TQueryHandle<FType> ValueType = Join(Relation, NamedType1.ValueType, NamedType2.ValueType);
		return ValueType.Identity.IsZero() ? ValueType : TQueryHandle<FType>(Context.Execute(NamedTypeQuery, NamedType1.Name, ValueType, NamedType1.bHasValue || NamedType2.bHasValue));
	}
	case ETypeKind::Float:
	{
		const FFloatType& FloatType1 = *Normal1.As<FFloatType>();
		const FFloatType& FloatType2 = *Normal2.As<FFloatType>();
		const double Min = uLang::CMath::FloatRanking(FloatType1.Min) <= uLang::CMath::FloatRanking(FloatType2.Min) ? FloatType1.Min : FloatType2.Min;
		const double Max = uLang::CMath::FloatRanking(FloatType1.Max) >= uLang::CMath::FloatRanking(FloatType2.Max) ? FloatType1.Max : FloatType2.Max;
		return Context.Execute(FloatTypeQuery, Min, Max);
	}
	case ETypeKind::Object:
		return Context.Execute(GlobalTypeQuery, ETypeKind::Object);

	// A type its kind alone says is one handle, which the first condition answers; those before the switch answer the others
	case ETypeKind::Unknown:
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Void:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Persistable:
	case ETypeKind::Logic:
	case ETypeKind::Rational:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
	case ETypeKind::Path:
	case ETypeKind::Range:
	case ETypeKind::Int:
	case ETypeKind::Tuple:
	case ETypeKind::Variable:
	case ETypeKind::Alias:
	case ETypeKind::Slot:
	default:
		checkNoEntry();
		return TQueryHandle<FType>();
	}
}

// As MeetImpl with the identity for Transform (LST:4174-4494)
TQueryHandle<FType> Meet(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
{
	IQueryContext& Context = Relation.Context;

	// As in Join. The legacy compiler's meet with a flow type that can no longer change is `any` met with the other type and
	// then with the child: not the child's meet where the other type is an alias of `any`.
	TQueryHandle<FType> FlowType;
	if (!MergeIntoNewFlowType(Relation, Type1, Type2, FlowType) || !FlowType.Identity.IsZero())
	{
		return FlowType;
	}
	const TQueryHandle<FType> NormalType1 = GetNormalTypeOrVariable(Relation, Type1);
	const TQueryHandle<FType> NormalType2 = GetNormalTypeOrVariable(Relation, Type2);
	if (IsSlotType(Relation, NormalType1) || IsSlotType(Relation, NormalType2))
	{
		SlotTypeNotHandled(Relation);
		return TQueryHandle<FType>();
	}
	// As in Join
	if (NormalType1 == NormalType2 && IsOneNormalType(Relation, Type1, Type2, NormalType1))
	{
		return Type1;
	}

	// A pair met again: two classes that each inherit an instance of one parametric class over themselves are joined by
	// that class over the meet of the two, which asks this again. The legacy compiler never ends there. `false` is below both.
	if (IsPairInProgress(Relation.MeetsInProgress, NormalType1, NormalType2))
	{
		return Context.Execute(GlobalTypeQuery, ETypeKind::False);
	}
	Relation.MeetsInProgress.Add(NormalType1);
	Relation.MeetsInProgress.Add(NormalType2);
	ON_SCOPE_EXIT { Relation.MeetsInProgress.SetNum(Relation.MeetsInProgress.Num() - 2, EAllowShrinking::No); };

	const ETypeKind Kind1 = GetTypeKind(Relation, NormalType1);
	const ETypeKind Kind2 = GetTypeKind(Relation, NormalType2);
	const FTupleType* TupleType1 = AsType<FTupleType>(Relation, NormalType1);
	const FTupleType* TupleType2 = AsType<FTupleType>(Relation, NormalType2);

	// `void` is `any` where it is negative, and `any` is preferred to it
	if (Kind1 == ETypeKind::Void)
	{
		return Type2;
	}
	if (Kind2 == ETypeKind::Void)
	{
		return Type1;
	}
	if (Kind1 == ETypeKind::Any)
	{
		return Type2;
	}
	if (Kind2 == ETypeKind::Any)
	{
		return Type1;
	}
	if (Kind1 == ETypeKind::Comparable)
	{
		EComparability Comparability2 = EComparability::Incomparable;
		if (!GetComparability(Relation, NormalType2, Comparability2))
		{
			return TQueryHandle<FType>();
		}
		if (Comparability2 != EComparability::Incomparable)
		{
			return Type2;
		}
	}
	if (Kind2 == ETypeKind::Comparable)
	{
		EComparability Comparability1 = EComparability::Incomparable;
		if (!GetComparability(Relation, NormalType1, Comparability1))
		{
			return TQueryHandle<FType>();
		}
		if (Comparability1 != EComparability::Incomparable)
		{
			return Type1;
		}
	}
	if (Kind1 == ETypeKind::Persistable)
	{
		if (const ESubtype Persistable2 = IsPersistable(Relation, NormalType2); Persistable2 != ESubtype::No)
		{
			return Persistable2 == ESubtype::Yes ? Type2 : TQueryHandle<FType>();
		}
	}
	if (Kind2 == ETypeKind::Persistable)
	{
		if (const ESubtype Persistable1 = IsPersistable(Relation, NormalType1); Persistable1 != ESubtype::No)
		{
			return Persistable1 == ESubtype::Yes ? Type1 : TQueryHandle<FType>();
		}
	}
	if (Kind1 == ETypeKind::True && Kind2 == ETypeKind::Logic)
	{
		return Type1;
	}
	if (Kind2 == ETypeKind::True && Kind1 == ETypeKind::Logic)
	{
		return Type2;
	}
	if (Kind1 == ETypeKind::True && Kind2 == ETypeKind::Array)
	{
		return Type1;
	}
	if (Kind2 == ETypeKind::True && Kind1 == ETypeKind::Array)
	{
		return Type2;
	}
	if (Kind1 == ETypeKind::True && TupleType2 != nullptr && TupleType2->Elements.Num() == 0)
	{
		return Type1;
	}
	if (Kind2 == ETypeKind::True && TupleType1 != nullptr && TupleType1->Elements.Num() == 0)
	{
		return Type2;
	}
	if ((Kind1 == ETypeKind::Tuple && Kind2 == ETypeKind::Array) || (Kind2 == ETypeKind::Tuple && Kind1 == ETypeKind::Array))
	{
		const FTupleType& TupleType = TupleType1 != nullptr ? *TupleType1 : *TupleType2;
		const TQueryHandle<FType>& ArrayTypeHandle = Kind1 == ETypeKind::Array ? NormalType1 : NormalType2;
		const FArrayType& ArrayType = *ArrayTypeHandle.Get()->As<FArrayType>();
		if (!NamedElementsHaveValues(TupleType))
		{
			// An array cannot provide named elements: if the tuple has one with no default, the meet is `false`
			return Context.Execute(GlobalTypeQuery, ETypeKind::False);
		}
		if (TupleType.FirstNamedIndex == 1 && TupleType.Elements.Num() != 1)
		{
			// With named elements and a single unnamed element, the meet may be that of the unnamed element and the array
			const TQueryHandle<FType> ResultType = Meet(Relation, TupleType.Elements[0], ArrayTypeHandle);
			if (ResultType.Identity.IsZero())
			{
				return ResultType;
			}
			if (GetTypeKind(Relation, GetNormalTypeOrVariable(Relation, ResultType)) != ETypeKind::False)
			{
				return ResultType;
			}

			// If `false`, the meet element by element is a higher type
		}
		FTypeList ResultElements;
		for (int32 Index = 0; Index < TupleType.FirstNamedIndex; ++Index)
		{
			const TQueryHandle<FType> ResultElement = Meet(Relation, TupleType.Elements[Index], ArrayType.InnerType);
			if (ResultElement.Identity.IsZero())
			{
				return ResultElement;
			}
			ResultElements.Types.Add(ResultElement);
		}
		const int32 NumResultElements = ResultElements.Types.Num();
		return Context.Execute(TupleTypeQuery, MoveTemp(ResultElements), NumResultElements);
	}

	// If either type is false or unknown, the result is that type
	if (Kind1 == ETypeKind::False)
	{
		return Type1;
	}
	if (Kind2 == ETypeKind::False)
	{
		return Type2;
	}
	if (Kind1 == ETypeKind::Unknown)
	{
		return Type1;
	}
	if (Kind2 == ETypeKind::Unknown)
	{
		return Type2;
	}
	if (Kind1 == ETypeKind::Variable)
	{
		return MeetTypeVariable(Relation, NormalType1, Type2);
	}
	if (Kind2 == ETypeKind::Variable)
	{
		return MeetTypeVariable(Relation, NormalType2, Type1);
	}
	if (TupleType1 != nullptr || TupleType2 != nullptr)
	{
		// A tuple with a tuple, or with one type, which a tuple of one element is not met with
		const FTupleType& TupleType = TupleType1 != nullptr ? *TupleType1 : *TupleType2;
		const FElements TupleElements = ElementsWithSortedNames(TupleType);
		FTypeList Elements;
		ESubtype Met = ESubtype::No;
		if (TupleType1 != nullptr && TupleType2 != nullptr)
		{
			const FElements Elements2 = ElementsWithSortedNames(*TupleType2);
			Met = MeetElements(Relation, TupleElements, TupleType1->FirstNamedIndex, Elements2, TupleType2->FirstNamedIndex, Elements);
		}
		else if (TupleType.Elements.Num() == 1)
		{
			return Context.Execute(GlobalTypeQuery, ETypeKind::False);
		}
		else if (TupleType1 != nullptr)
		{
			Met = MeetElements(Relation, TupleElements, TupleType1->FirstNamedIndex, MakeArrayView(&Type2, 1), Kind2 == ETypeKind::Named ? 0 : 1, Elements);
		}
		else
		{
			Met = MeetElements(Relation, MakeArrayView(&Type1, 1), Kind1 == ETypeKind::Named ? 0 : 1, TupleElements, TupleType2->FirstNamedIndex, Elements);
		}
		if (Met == ESubtype::NotHandled)
		{
			return TQueryHandle<FType>();
		}
		if (Met == ESubtype::No)
		{
			return Context.Execute(GlobalTypeQuery, ETypeKind::False);
		}
		if (Elements.Types.Num() == 1 && (TupleType1 == nullptr || TupleType2 == nullptr))
		{
			// Of a tuple with one type: the named elements of the tuple all have values, and it has one unnamed element
			return Elements.Types[0];
		}
		return Context.Execute(TupleTypeQuery, MoveTemp(Elements), TupleType.FirstNamedIndex);
	}
	if (const FIntType* IntType1 = AsType<FIntType>(Relation, NormalType1))
	{
		return MeetInt(Relation, NormalType1, *IntType1, NormalType2);
	}
	if (const FIntType* IntType2 = AsType<FIntType>(Relation, NormalType2))
	{
		return MeetInt(Relation, NormalType2, *IntType2, NormalType1);
	}
	if (Kind1 != Kind2)
	{
		return Context.Execute(GlobalTypeQuery, ETypeKind::False);
	}

	const FType& Normal1 = *NormalType1.Get();
	const FType& Normal2 = *NormalType2.Get();
	switch (Kind1)
	{
	case ETypeKind::Module:
	case ETypeKind::Enumeration:
		// These types have no meet greater than false
		return Context.Execute(GlobalTypeQuery, ETypeKind::False);

	case ETypeKind::Union:
	{
		// As MeetUnions. Two unions of other definitions have no meet greater than false.
		bool bCommon = false;
		const TQueryHandle<FType> CommonUnion = CombineUnions(Relation, *Normal1.As<FUnionType>(), *Normal2.As<FUnionType>(), false, bCommon);
		return bCommon ? CommonUnion : TQueryHandle<FType>(Relation.Context.Execute(GlobalTypeQuery, ETypeKind::False));
	}

	case ETypeKind::Class:
	{
		// For classes and interfaces, the one that is a subtype of the other
		if (const ESubtype Result = IsSubtype(Relation, NormalType1, NormalType2); Result != ESubtype::No)
		{
			return Result == ESubtype::Yes ? Type1 : TQueryHandle<FType>();
		}
		if (const ESubtype Result = IsSubtype(Relation, NormalType2, NormalType1); Result != ESubtype::No)
		{
			return Result == ESubtype::Yes ? Type2 : TQueryHandle<FType>();
		}
		return Context.Execute(GlobalTypeQuery, ETypeKind::False);
	}
	case ETypeKind::TypeType:
	{
		const FTypeType& TypeType1 = *Normal1.As<FTypeType>();
		const FTypeType& TypeType2 = *Normal2.As<FTypeType>();
		const TQueryHandle<FType> NegativeType = Join(Relation, TypeType1.NegativeType, TypeType2.NegativeType);
		const TQueryHandle<FType> PositiveType = Meet(Relation, TypeType1.PositiveType, TypeType2.PositiveType);
		if (NegativeType.Identity.IsZero() || PositiveType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}

		// The meet ranges over the types of both operands, so satisfies the constraints of either
		return Context.Execute(TypeTypeQuery, NegativeType, PositiveType, TypeType1.Constraints | TypeType2.Constraints);
	}
	case ETypeKind::Array:
	{
		const TQueryHandle<FType> MeetElementType = Meet(Relation, Normal1.As<FArrayType>()->InnerType, Normal2.As<FArrayType>()->InnerType);
		return MeetElementType.Identity.IsZero() ? MeetElementType : TQueryHandle<FType>(Context.Execute(ArrayTypeQuery, MeetElementType));
	}
	case ETypeKind::Generator:
	{
		const TQueryHandle<FType> MeetElementType = Meet(Relation, Normal1.As<FGeneratorType>()->InnerType, Normal2.As<FGeneratorType>()->InnerType);
		return MeetElementType.Identity.IsZero() ? MeetElementType : TQueryHandle<FType>(Context.Execute(GeneratorTypeQuery, MeetElementType));
	}
	case ETypeKind::Map:
	{
		const FMapType& MapType1 = *Normal1.As<FMapType>();
		const FMapType& MapType2 = *Normal2.As<FMapType>();
		const TQueryHandle<FType> MeetKeyType = Meet(Relation, MapType1.KeyType, MapType2.KeyType);
		const TQueryHandle<FType> MeetValueType = Meet(Relation, MapType1.ValueType, MapType2.ValueType);
		if (MeetKeyType.Identity.IsZero() || MeetValueType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		return Context.Execute(MapTypeQuery, MeetKeyType, MeetValueType, MapType1.bWeak && MapType2.bWeak);
	}
	case ETypeKind::Pointer:
	{
		const FPointerType& PointerType1 = *Normal1.As<FPointerType>();
		const FPointerType& PointerType2 = *Normal2.As<FPointerType>();
		const TQueryHandle<FType> JoinNegativeValueType = Join(Relation, PointerType1.NegativeValueType, PointerType2.NegativeValueType);
		const TQueryHandle<FType> MeetPositiveValueType = Meet(Relation, PointerType1.PositiveValueType, PointerType2.PositiveValueType);
		if (JoinNegativeValueType.Identity.IsZero() || MeetPositiveValueType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		return Context.Execute(PointerTypeQuery, JoinNegativeValueType, MeetPositiveValueType);
	}
	case ETypeKind::Reference:
	{
		const FReferenceType& ReferenceType1 = *Normal1.As<FReferenceType>();
		const FReferenceType& ReferenceType2 = *Normal2.As<FReferenceType>();
		const TQueryHandle<FType> JoinNegativeValueType = Join(Relation, ReferenceType1.NegativeValueType, ReferenceType2.NegativeValueType);
		const TQueryHandle<FType> MeetPositiveValueType = Meet(Relation, ReferenceType1.PositiveValueType, ReferenceType2.PositiveValueType);
		if (JoinNegativeValueType.Identity.IsZero() || MeetPositiveValueType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		return Context.Execute(ReferenceTypeQuery, JoinNegativeValueType, MeetPositiveValueType);
	}
	case ETypeKind::Option:
	{
		const TQueryHandle<FType> MeetValueType = Meet(Relation, Normal1.As<FOptionType>()->ValueType, Normal2.As<FOptionType>()->ValueType);
		return MeetValueType.Identity.IsZero() ? MeetValueType : TQueryHandle<FType>(Context.Execute(OptionTypeQuery, MeetValueType));
	}
	case ETypeKind::Function:
	{
		// The meet of two function types is the join of their parameter types and the meet of their return types
		const FFunctionType& FunctionType1 = *Normal1.As<FFunctionType>();
		const FFunctionType& FunctionType2 = *Normal2.As<FFunctionType>();
		const TQueryHandle<FType> JoinParamsType = Join(Relation, FunctionType1.ParamsType, FunctionType2.ParamsType);
		const TQueryHandle<FType> MeetReturnType = Meet(Relation, FunctionType1.ReturnType, FunctionType2.ReturnType);
		if (JoinParamsType.Identity.IsZero() || MeetReturnType.Identity.IsZero())
		{
			return TQueryHandle<FType>();
		}
		return Context.Execute(FunctionTypeQuery, JoinParamsType, MeetReturnType, FunctionType1.Effects & FunctionType2.Effects, FTypeVariableList(), false, false);
	}
	case ETypeKind::Named:
	{
		// As MeetNamed (LST:3928-3953)
		const FNamedType& NamedType1 = *Normal1.As<FNamedType>();
		const FNamedType& NamedType2 = *Normal2.As<FNamedType>();
		if (NamedType1.Name != NamedType2.Name)
		{
			if (!NamedType1.bHasValue || !NamedType2.bHasValue)
			{
				return Context.Execute(GlobalTypeQuery, ETypeKind::False);
			}
			return Context.Execute(TupleTypeQuery, FTypeList(), 0);
		}
		const TQueryHandle<FType> ValueType = Meet(Relation, NamedType1.ValueType, NamedType2.ValueType);
		return ValueType.Identity.IsZero() ? ValueType : TQueryHandle<FType>(Context.Execute(NamedTypeQuery, NamedType1.Name, ValueType, NamedType1.bHasValue && NamedType2.bHasValue));
	}
	case ETypeKind::Float:
	{
		const FFloatType& FloatType1 = *Normal1.As<FFloatType>();
		const FFloatType& FloatType2 = *Normal2.As<FFloatType>();
		const double Min = uLang::CMath::FloatRanking(FloatType1.Min) >= uLang::CMath::FloatRanking(FloatType2.Min) ? FloatType1.Min : FloatType2.Min;
		const double Max = uLang::CMath::FloatRanking(FloatType1.Max) <= uLang::CMath::FloatRanking(FloatType2.Max) ? FloatType1.Max : FloatType2.Max;
		return Context.Execute(FloatTypeQuery, Min, Max);
	}
	case ETypeKind::Object:
		return Context.Execute(GlobalTypeQuery, ETypeKind::Object);

	// As in Join
	case ETypeKind::Unknown:
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Void:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Persistable:
	case ETypeKind::Logic:
	case ETypeKind::Rational:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
	case ETypeKind::Path:
	case ETypeKind::Range:
	case ETypeKind::Int:
	case ETypeKind::Tuple:
	case ETypeKind::Variable:
	case ETypeKind::Alias:
	case ETypeKind::Slot:
	default:
		checkNoEntry();
		return TQueryHandle<FType>();
	}
}
