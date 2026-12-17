// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/FunctionDefinitionValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/NativeTypeValidation.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp
// LST: Legacy/Semantics/LegacySemanticTypes.cpp

// 1 - initial version
// 2 - reports an implicit type variable that no parameter determines, and one in the type of a `var` member, once for each
//     variable and member
// 3 - the effects of a function are known of a package uploaded at any version
// 4 - reports a class, struct or interface in the type of a parameter or in the return type of a native function that is
//     not native
// 5 - a union in a type is walked into no further
// 6 - an instance of a parametric union is walked into the payload types of its variants
// 7 - reports a return type that is an attribute class, of a function of a class, struct or interface that is none
// 8 - `var F()` with a return type is validated as any function
// 9 - reports a native function with data in a type of its signature whose type is that of its value (3502), and a
//     `predicts` method of the class of a parametric type in a package that cannot access `epic_internal` (3502)
static constexpr uint32 GFunctionDefinitionValidationQueryVersion = 9;

static void RegisterFunctionDefinitionValidationQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&FunctionDefinitionValidationQuery, "FunctionDefinitionValidationQuery")
		.AddVersion(GFunctionDefinitionValidationQueryVersion);

	// For GetFunctionDefinitionEffects and GetClassMacroCall
	AddFunctionSignatureAnalysis(Registration);
	AddTypeDeclarationWords(Registration);
	AddNativeTypeValidation(Registration);

	// For Substitute and GetInstanceMemberType
	AddTypeRelations(Registration);

	// For CanAccessEpicInternal
	AddAccessibility(Registration);
}
static const FQueryRegistrar GFunctionDefinitionValidationQueriesRegistrar(&RegisterFunctionDefinitionValidationQueries);

namespace
{
// A type and the polarity a walk meets it at
struct FTypeAtPolarity
{
	TQueryHandle<FType> Type;
	ETypePolarity Polarity = ETypePolarity::Positive;

	bool operator==(const FTypeAtPolarity& Other) const { return Type == Other.Type && Polarity == Other.Polarity; }
};
using FTypesAtPolarity = TArray<FTypeAtPolarity, TInlineAllocator<32>>;

// A data member or a method of a class, with its type as a member of that class
struct FClassMemberType
{
	TQueryHandle<FDefinition> Definition;
	TQueryHandle<FType> Type;
};
using FClassMemberTypes = TArray<FClassMemberType, TInlineAllocator<8>>;

// An implicit type variable of a function in the type of a `var` member
struct FTypeVariableVarUse
{
	TQueryHandle<FType> TypeVariable;
	TQueryHandle<FDefinition> Data;

	bool operator==(const FTypeVariableVarUse& Other) const { return TypeVariable == Other.TypeVariable && Data == Other.Data; }
};

using FVisitType = TFunctionRef<void(const TQueryHandle<FType>& Type, ETypePolarity Polarity)>;

// As a class whose parent scope is a function: the class of a parametric type, which alone has instances
bool IsClassOfFunction(const FClassType& Class)
{
	return !Class.Definition.Declaration.IsNullOrEmpty() && Class.Definition.Declaration.Get()->Kind == EDeclarationKind::Function;
}

// As a union whose parent scope is a function
bool IsUnionOfFunction(const FUnionType& Union)
{
	return !Union.Definition.Declaration.IsNullOrEmpty() && Union.Definition.Declaration.Get()->Kind == EDeclarationKind::Function;
}

// The types NormalType is made of, each at the polarity it has where NormalType is at Polarity: as ForEachType and
// FillTypeVariablePolaritiesImpl have them of a type that is no class and no type variable (LST:5146-5241, 6077-6230).
// False if not handled.
bool ForEachPart(const FType& NormalType, ETypePolarity Polarity, FVisitType Visit)
{
	switch (NormalType.Kind)
	{
	case ETypeKind::Unknown:
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Void:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Logic:
	case ETypeKind::Int:
	case ETypeKind::Rational:
	case ETypeKind::Float:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
	case ETypeKind::Path:
	case ETypeKind::Range:
	case ETypeKind::Enumeration:
	case ETypeKind::Persistable:
	case ETypeKind::Object:
		return true;

	case ETypeKind::Class:
	case ETypeKind::Union:
	case ETypeKind::Variable:
		// The caller's
		return true;

	case ETypeKind::Module:
		// TODO: a module as a type, which no type of a definition is
		return false;

	case ETypeKind::TypeType:
	{
		const FTypeType& TypeType = static_cast<const FTypeType&>(NormalType);
		Visit(TypeType.NegativeType, FlipPolarity(Polarity));
		Visit(TypeType.PositiveType, Polarity);
		return true;
	}

	case ETypeKind::Array:
		Visit(static_cast<const FArrayType&>(NormalType).InnerType, Polarity);
		return true;

	case ETypeKind::Generator:
		Visit(static_cast<const FGeneratorType&>(NormalType).InnerType, Polarity);
		return true;

	case ETypeKind::Map:
	{
		const FMapType& MapType = static_cast<const FMapType&>(NormalType);
		Visit(MapType.KeyType, Polarity);
		Visit(MapType.ValueType, Polarity);
		return true;
	}

	case ETypeKind::Pointer:
	{
		const FPointerType& PointerType = static_cast<const FPointerType&>(NormalType);
		Visit(PointerType.NegativeValueType, FlipPolarity(Polarity));
		Visit(PointerType.PositiveValueType, Polarity);
		return true;
	}

	case ETypeKind::Reference:
	{
		const FReferenceType& ReferenceType = static_cast<const FReferenceType&>(NormalType);
		Visit(ReferenceType.NegativeValueType, FlipPolarity(Polarity));
		Visit(ReferenceType.PositiveValueType, Polarity);
		return true;
	}

	case ETypeKind::Option:
		Visit(static_cast<const FOptionType&>(NormalType).ValueType, Polarity);
		return true;

	case ETypeKind::Tuple:
		for (const TQueryHandle<FType>& Element : static_cast<const FTupleType&>(NormalType).Elements)
		{
			Visit(Element, Polarity);
		}
		return true;

	case ETypeKind::Function:
	{
		const FFunctionType& FunctionType = static_cast<const FFunctionType&>(NormalType);
		Visit(FunctionType.ParamsType, FlipPolarity(Polarity));
		Visit(FunctionType.ReturnType, Polarity);
		return true;
	}

	case ETypeKind::Named:
		Visit(static_cast<const FNamedType&>(NormalType).ValueType, Polarity);
		return true;

	case ETypeKind::Alias:
	case ETypeKind::Slot:
		// GetNormalType gives no alias, and no output of a query has a slot
		checkNoEntry();
		break;
	}
	return false;
}

// Whether a walk of NormalType goes on into another type, or is not handled
bool HasPart(const FType& NormalType)
{
	if (const FClassType* Class = NormalType.As<FClassType>())
	{
		return IsClassOfFunction(*Class);
	}
	if (const FUnionType* Union = NormalType.As<FUnionType>())
	{
		return IsUnionOfFunction(*Union);
	}
	bool bHasPart = false;
	return !ForEachPart(NormalType, ETypePolarity::Positive, [&bHasPart](const TQueryHandle<FType>&, ETypePolarity) { bHasPart = true; }) || bHasPart;
}

// As GetNegativeType of a type variable as a type of types, its PositiveType if Polarity is negative and its NegativeType if
// positive: what bounds the variable above, or below. A normal type. Null if the variable is of no type of types.
TQueryHandle<FType> GetBound(const FTypeVariableType& TypeVariable, ETypePolarity Polarity)
{
	const FTypeType* NegativeTypeType = TypeVariable.NegativeType.Identity.IsZero() ? nullptr : GetNormalType(TypeVariable.NegativeType).Get()->As<FTypeType>();
	if (NegativeTypeType == nullptr)
	{
		return TQueryHandle<FType>();
	}
	return GetNormalType(Polarity == ETypePolarity::Negative ? NegativeTypeType->PositiveType : NegativeTypeType->NegativeType);
}

// The walks of the type of a function that the legacy compiler checks the uses of the function's type variables with. One
// walk is of one check.
struct FTypeVariableUseWalk
{
	FTypeRelationContext& Relation;
	TQueryHandle<FDefinition> Function;
	const FFunctionType& FunctionType;

	// What the walk reads is not handled: its check reports nothing
	bool bNotHandled = false;

	// The types met, and of FindVarUses what it found
	FTypesAtPolarity Visited;
	TArray<FTypeVariableVarUse> VarUses;

	bool NotHandled()
	{
		bNotHandled = true;
		return false;
	}

	// True the first time NormalType is met at Polarity. False once the walk is not handled.
	bool Enter(FTypesAtPolarity& Types, const TQueryHandle<FType>& NormalType, ETypePolarity Polarity) const
	{
		const FTypeAtPolarity Key{NormalType, Polarity};
		if (bNotHandled || Types.Contains(Key))
		{
			return false;
		}
		Types.Add(Key);
		return true;
	}

	// The type variable of the function that NormalType is. Null if it is none of them.
	const FTypeVariableType* FindTypeVariable(const TQueryHandle<FType>& NormalType) const
	{
		for (const TQueryHandle<FTypeVariableType>& TypeVariable : FunctionType.TypeVariables)
		{
			if (TQueryHandle<FType>(TypeVariable) == NormalType)
			{
				return TypeVariable.Get();
			}
		}
		return nullptr;
	}

	// As _Superclass and _SuperInterfaces of Class, a class of a function: of an instance those of the class with the instance's
	// arguments for the type variables (InstantiatePositiveClass). False if not handled.
	bool GetSuperTypes(const FClassType& Class, FClassMemberTypes& OutTypes)
	{
		IQueryContext& Context = Relation.Context;
		const TQueryHandle<FDefinition>& Declaration = Class.Definition.Declaration;
		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Relation.Project, Declaration).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled || Context.Execute(InheritanceClosureQuery, Relation.Project, Declaration).Get()->bCyclic)
		{
			// TODO: a super type list that is not handled (SuperTypesQuery), and the super types of a class that inherits from
			// itself, which the legacy compiler drops of the class of the ring that it validates first (LSA:6351-6363)
			return NotHandled();
		}

		const auto AddSuperType = [this, &Class, &OutTypes](const FSuperType& SuperType)
		{
			TQueryHandle<FType> Type = Class.bNegative ? SuperType.NegativeType : SuperType.PositiveType;
			if (IsInstance(Class))
			{
				Type = Substitute(Relation, Type, Class.bNegative ? ETypePolarity::Negative : ETypePolarity::Positive, Class.TypeVariableSubstitutions);
			}
			OutTypes.Add(FClassMemberType{SuperType.Definition, Type});
			return !Type.Identity.IsZero();
		};
		if (!SuperTypes.SuperClass.Definition.Identity.IsZero() && !AddSuperType(SuperTypes.SuperClass))
		{
			return NotHandled();
		}
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			if (!AddSuperType(SuperInterface))
			{
				return NotHandled();
			}
		}
		return true;
	}

	// The data members and the methods of Class, a class of a function, each with its type as a member of ClassType: as GetType
	// and _Signature.GetFunctionType() of the definitions of the class. False if not handled.
	bool GetMemberTypes(const TQueryHandle<FType>& ClassType, const FClassType& Class, FClassMemberTypes& OutTypes)
	{
		for (const FTypeMember& Member : Relation.Context.Execute(TypeMembersQuery, Class.Definition.Declaration).Get()->Members)
		{
			if (Member.Definition == Function)
			{
				// TODO: a class that has the function itself for a member: the legacy compiler meets the function's type
				// variables there as they are declared, not as it instantiated them (LST:5183-5186, LSA:24565)
				return NotHandled();
			}
			if (Member.bNotHandled || HasMemberDefinitionInValue(*Member.Definition.Get()))
			{
				// TODO: a member TypeMembersQuery does not handle, and a definition in the default value of a data member, which
				// is a member of the class for a package of an earlier upload version and which TypeMembersQuery does not list
				return NotHandled();
			}

			// TODO: a member whose type or signature is not handled (DataDefinitionTypeQuery, FunctionSignatureQuery)
			TQueryHandle<FType> Type;
			if (!GetInstanceMemberType(Relation, ClassType, Member.Definition, Type))
			{
				return NotHandled();
			}
			OutTypes.Add(FClassMemberType{Member.Definition, Type});
		}
		return true;
	}

	// The payload types of the variants of Union, a union of a function, as members of Union: as GetType of the payload field
	// of each variant (LST:5242-5250, 6231-6246). A union of no function has no type variable of a function in a payload, and
	// is not walked, as a class of no function is not. False if not handled.
	bool GetPayloadTypes(const FUnionType& Union, TArray<TQueryHandle<FType>, TInlineAllocator<8>>& OutTypes)
	{
		for (const FTypeMember& Member : Relation.Context.Execute(TypeMembersQuery, Union.Definition.Declaration).Get()->Members)
		{
			// TODO: a variant whose payload type is not handled (UnionVariantTypeQuery)
			TQueryHandle<FType> Type;
			if (Member.bNotHandled || !GetVariantPayloadType(Relation, Union, Member.Definition, Type))
			{
				return NotHandled();
			}
			OutTypes.Add(Type);
		}
		return true;
	}

	// The walk of Union at Polarity: of a union of a function each payload type, at Polarity
	void ForEachPayload(const FUnionType& Union, ETypePolarity Polarity, FVisitType Visit)
	{
		TArray<TQueryHandle<FType>, TInlineAllocator<8>> PayloadTypes;
		if (!IsUnionOfFunction(Union) || !GetPayloadTypes(Union, PayloadTypes))
		{
			return;
		}
		for (const TQueryHandle<FType>& PayloadType : PayloadTypes)
		{
			Visit(PayloadType, Polarity);
		}
	}

	// As FillTypeVariablePolaritiesImpl (LST:6011-6250): Uses gets each type variable Type has, with the polarity it is met at.
	// The legacy compiler walks the type as the function has it, with no type variable instantiated.
	void FillTypeVariablePolarities(const TQueryHandle<FType>& Type, ETypePolarity Polarity, FTypesAtPolarity& Uses)
	{
		const TQueryHandle<FType> NormalTypeHandle = GetNormalType(Type);
		if (!Enter(Visited, NormalTypeHandle, Polarity))
		{
			return;
		}

		const FType& NormalType = *NormalTypeHandle.Get();
		const auto Fill = [this, &Uses](const TQueryHandle<FType>& Part, ETypePolarity PartPolarity) { FillTypeVariablePolarities(Part, PartPolarity, Uses); };
		if (const FClassType* Class = NormalType.As<FClassType>())
		{
			FClassMemberTypes Types;
			if (!IsClassOfFunction(*Class) || !GetSuperTypes(*Class, Types) || !GetMemberTypes(NormalTypeHandle, *Class, Types))
			{
				return;
			}
			for (const FClassMemberType& ClassType : Types)
			{
				Fill(ClassType.Type, Polarity);
			}
		}
		else if (const FUnionType* Union = NormalType.As<FUnionType>())
		{
			ForEachPayload(*Union, Polarity, Fill);
		}
		else if (const FTypeVariableType* TypeVariable = NormalType.As<FTypeVariableType>())
		{
			// "Use the same type that instantiation uses (and not `GetType()`)."
			Uses.Add(FTypeAtPolarity{NormalTypeHandle, Polarity});
			const TQueryHandle<FType> Bound = GetBound(*TypeVariable, Polarity);
			if (!Bound.Identity.IsZero())
			{
				Fill(Bound, Polarity);
			}
		}
		else if (!ForEachPart(NormalType, Polarity, Fill))
		{
			NotHandled();
		}
	}

	// What a type variable of the function is bounded by where it is met at Polarity, above if negative and below if positive:
	// as the child of the flow type the legacy compiler instantiates it to (FlowTypeVariableSubsitutions, LST:1027-1078). Null
	// if a walk goes on into nothing there. False if not handled.
	bool GetInstantiatedBound(const FTypeVariableType& TypeVariable, ETypePolarity Polarity, TQueryHandle<FType>& OutBound)
	{
		// As ExplicitTypeVariableSubsitutions: the negative type of a variable of an explicit type parameter is the flow type of
		// the other variable of the two
		const bool bExplicit = !TypeVariable.ExplicitParamVariable.IsNullOrEmpty();
		const FTypeVariableType* Bounded = &TypeVariable;
		if (bExplicit && Polarity == ETypePolarity::Negative)
		{
			Bounded = (TypeVariable.NegativeTypeVariable.IsNullOrEmpty() ? TypeVariable.ExplicitParamVariable : TypeVariable.NegativeTypeVariable).Get();
		}

		// A bound that is a type variable of the function is that variable's flow type, which the legacy compiler merges into
		// this one with the child it has by then
		bool bMerged = false;
		TQueryHandle<FType> Bound;
		for (int32 NumMerged = 0;; ++NumMerged)
		{
			Bound = GetBound(*Bounded, Polarity);
			if (Bound.Identity.IsZero())
			{
				return true;
			}
			Bounded = FindTypeVariable(Bound);
			if (Bounded == nullptr)
			{
				break;
			}
			bMerged = true;
			if (NumMerged == FunctionType.TypeVariables.Num())
			{
				// TODO: type variables that bound each other in a ring, whose flow types the legacy compiler merges into each
				// other in the order of the `where` (LST:1040-1077)
				return NotHandled();
			}
		}
		if (!HasPart(*Bound.Get()))
		{
			return true;
		}
		if (bExplicit || bMerged)
		{
			// TODO: what the flow type of an explicit type parameter has for its child (LST:998-1025), and what a flow type that
			// another is merged into has (LST:1040-1077), where that is a type with a part: with the order the legacy compiler
			// instantiates the variables in
			return NotHandled();
		}
		OutBound = Bound;
		return true;
	}

	// As ForEachType of a type that is no class, in the function's type with its type variables instantiated (LST:5115-5255).
	// A type variable of another definition has no type variable of the function in its bounds.
	void ForEachInstantiatedPart(const TQueryHandle<FType>& NormalType, ETypePolarity Polarity, FVisitType Visit)
	{
		if (const FTypeVariableType* TypeVariable = FindTypeVariable(NormalType))
		{
			TQueryHandle<FType> Bound;
			if (GetInstantiatedBound(*TypeVariable, Polarity, Bound) && !Bound.Identity.IsZero())
			{
				Visit(Bound, Polarity);
			}
			return;
		}
		if (const FUnionType* Union = NormalType.Get()->As<FUnionType>())
		{
			ForEachPayload(*Union, Polarity, Visit);
			return;
		}
		if (!ForEachPart(*NormalType.Get(), Polarity, Visit))
		{
			NotHandled();
		}
	}

	// As the walk ValidateFunctionTypeVariableVarUse makes of the type of Data, a `var` member (LSA:24552-24579): VarUses gets
	// each implicit type variable of the function that is met at positive polarity, once
	void FindVarUsesInData(const TQueryHandle<FDefinition>& Data, const TQueryHandle<FType>& Type, ETypePolarity Polarity, FTypesAtPolarity& DataVisited)
	{
		const TQueryHandle<FType> NormalTypeHandle = GetNormalType(Type);
		if (!Enter(DataVisited, NormalTypeHandle, Polarity))
		{
			return;
		}

		const FTypeVariableType* TypeVariable = Polarity == ETypePolarity::Positive ? FindTypeVariable(NormalTypeHandle) : nullptr;
		if (TypeVariable != nullptr && TypeVariable->ExplicitParamVariable.IsNullOrEmpty())
		{
			VarUses.AddUnique(FTypeVariableVarUse{NormalTypeHandle, Data});
		}

		const auto Find = [this, &Data, &DataVisited](const TQueryHandle<FType>& Part, ETypePolarity PartPolarity) { FindVarUsesInData(Data, Part, PartPolarity, DataVisited); };
		if (const FClassType* Class = NormalTypeHandle.Get()->As<FClassType>())
		{
			// A class of no function has no type variable of the function in a member
			FClassMemberTypes Members;
			if (!IsClassOfFunction(*Class) || !GetMemberTypes(NormalTypeHandle, *Class, Members))
			{
				return;
			}
			for (const FClassMemberType& Member : Members)
			{
				Find(Member.Type, Polarity);
			}
		}
		else
		{
			ForEachInstantiatedPart(NormalTypeHandle, Polarity, Find);
		}
	}

	// As the walk of ValidateFunctionTypeVariableVarUse over the instantiated type (LSA:24527-24581), each type met once
	void FindVarUses(const TQueryHandle<FType>& Type, ETypePolarity Polarity)
	{
		const TQueryHandle<FType> NormalTypeHandle = GetNormalType(Type);
		if (!Enter(Visited, NormalTypeHandle, Polarity))
		{
			return;
		}

		const auto Find = [this](const TQueryHandle<FType>& Part, ETypePolarity PartPolarity) { FindVarUses(Part, PartPolarity); };
		const FClassType* Class = NormalTypeHandle.Get()->As<FClassType>();
		if (Class == nullptr)
		{
			ForEachInstantiatedPart(NormalTypeHandle, Polarity, Find);
			return;
		}

		FClassMemberTypes Members;
		if (!IsClassOfFunction(*Class) || !GetMemberTypes(NormalTypeHandle, *Class, Members))
		{
			return;
		}
		for (const FClassMemberType& Member : Members)
		{
			const FDefinition& Definition = *Member.Definition.Get();
			if (Definition.Kind == EDeclarationKind::Data && Definition.bVar)
			{
				FTypesAtPolarity DataVisited;
				FindVarUsesInData(Member.Definition, Member.Type, Polarity, DataVisited);
			}
		}
		for (const FClassMemberType& Member : Members)
		{
			Find(Member.Type, Polarity);
		}
	}
};

struct FFunctionDefinitionValidation
{
	IQueryContext& Context;
	TQueryHandle<FDesugaredProject> Project;
	TQueryHandle<FDefinition> Definition;
	const FDefinition& Self;
	const VerseInc::CExprDefinition& DefinitionNode;
	const VerseInc::CExprInvocation& InvocationNode;
	const FScope& Scope;
	const FBuiltInTable& Table;

	FGlitchList Glitches;

	// Something a check reads is not handled: that check reports nothing
	bool bNotHandled = false;

	// As CFunction::IsNative, and HasAttributeClass of `constructor`, once the attributes are analyzed
	ESpecifier Native = ESpecifier::NotHandled;
	ESpecifier Constructor = ESpecifier::NotHandled;
	ESpecifier Final = ESpecifier::NotHandled;

	// The effects as AnalyzeFunctionDefinition reads them of the invocation, by name (LSA:9815-9845)
	FFunctionDefinitionEffects Effects;

	// As AppendGlitch on the CExprFunctionDefinition, which has the mapping of the definition
	void Report(VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message = uLang::CUTF8String())
	{
		ReportGlitch(Glitches, DefinitionNode, Id, MoveTemp(Message));
	}

	// True if Specifier is known. A check that reads one that is not, is not made.
	bool IsKnown(ESpecifier Specifier)
	{
		if (Specifier == ESpecifier::NotHandled)
		{
			bNotHandled = true;
			return false;
		}
		return true;
	}

	void ReadSpecifiers(const FDefinitionAttributes& Attributes)
	{
		Effects = GetFunctionDefinitionEffects(Context, Scope, Table, DefinitionNode, InvocationNode, nullptr);

		Native = IsNative(Table, Attributes);
		Constructor = IsConstructor(Table, Attributes);
		Final = IsFinal(Table, Attributes);

		if (Effects.bMarkedAsConstructor && HasAttributeClass(Attributes.MovedAttributes, Table.NativeClass) != ESpecifier::No)
		{
			// TODO: DefinitionAttributesQuery gives the class that is the body of a function marked `constructor` the
			// function's `native`, as it does of a parametric type. The legacy compiler makes no parametric type of that
			// function and moves nothing: it is a native constructor, ErrSyntax_Unimplemented (LSA:10090-10093), whose body
			// is ErrSemantic_ConstructorFunctionBody (ValidateConstructorFunctionBody). Neither is reported.
			Native = ESpecifier::NotHandled;
		}
	}

	void Validate()
	{
		// The first two are of one task, queued for a function with an attribute or with no `diverges` (LSA:9888): a
		// function with neither has nothing they report. What that task reports of an attribute by where the function is
		// written is DefinitionAttributeGlitchesQuery's (LSA:9893-9921, 9945-9967).
		// ValidateDefinitionUseOrOverride of the definition the function overrides (LSA:9923-9926) is OverrideValidationQuery's
		ValidateConverges();
		ValidateConstructorEffects();
		ValidateParametricPredicts();

		// TODO: ValidateRpcFunction of a function with an RPC attribute, which is a class of a package (LSA:9969-9981)

		ValidateConstructorReturnType();
		ValidateNonAttributeReturnType();
		ValidateTypeVariables();
		ValidateImplementation();
		ValidateNativeBody();
		ValidateFinal();
	}

	// As the Deferred_ValidateAttributes task of AnalyzeFunctionDefinition, of `native` and `converges` (LSA:9928-9943)
	void ValidateConverges()
	{
		if (!IsKnown(Native))
		{
			return;
		}
		if (Native == ESpecifier::Yes)
		{
			ValidateNativeTypes();
			return;
		}
		if (Effects.DefaultEffects[EVerseEffect::Diverges] && !Effects.Effects[EVerseEffect::Diverges] && DefinitionNode.Value())
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_InvalidEffectDeclaration, "The 'converges' effect is only allowed on native functions.");
		}
	}

	// Whether Type, a type of the signature, has data with no value domain in it, whose type is that of its value. A macro
	// there is a scope of its own, and `if` and `X^` are not analyzed.
	bool HasDataTypedByValue(const VerseInc::CAstNode& Type)
	{
		const VerseInc::EAstNodeType NodeType = Type.GetNodeType();
		if (NodeType == VerseInc::EAstNodeType::MacroCall || NodeType == VerseInc::EAstNodeType::Flow_If || NodeType == VerseInc::EAstNodeType::Invoke_PointerToReference)
		{
			return false;
		}
		if (NodeType == VerseInc::EAstNodeType::Definition)
		{
			const VerseInc::CExprDefinition& Data = static_cast<const VerseInc::CExprDefinition&>(Type);
			if (!Data.Element())
			{
				return false;
			}

			// As AnalyzeDefinition chooses: a type definition and a function are no data
			const FDefinition& Declaration = *Context.Execute(DefinitionQuery, MakeAstNodeRef(Self.Node, Data), TLazyQueryHandle<FScope>(Self.Scope), EDefinitionSite::Local).Get();
			if (Declaration.Kind == EDeclarationKind::TypeUnlessDefined || Declaration.Kind == EDeclarationKind::TypeIfGenerators)
			{
				// TODO: a call that is a type by what is in scope or by the upload version of the package
				bNotHandled = true;
				return false;
			}
			if (Declaration.Kind != EDeclarationKind::Data)
			{
				return false;
			}
			if (Data.ValueDomain())
			{
				return HasDataTypedByValue(*Data.ValueDomain());
			}
			return Data.Value() && !Declaration.bVar && !Declaration.bLive;
		}

		bool bHas = false;
		Type.VisitChildrenLambda([this, &bHas](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			bHas = HasDataTypedByValue(Child) || bHas;
		});
		return bHas;
	}

	// The same of the types of Params, the parameters of the function or of a parameter that is a function. A default is
	// no type.
	bool HasParamDataTypedByValue(const VerseInc::CExpressionBase& Params)
	{
		bool bHas = false;
		if (Params.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Params).GetSubExprs())
			{
				bHas = HasParamDataTypedByValue(*SubExpr) || bHas;
			}
		}
		else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			const VerseInc::CExprWhere& Where = static_cast<const VerseInc::CExprWhere&>(Params);
			bHas = HasParamDataTypedByValue(*Where.Lhs());
			for (const uLang::TSPtr<VerseInc::CExpressionBase>& Rhs : Where.Rhs())
			{
				if (Rhs->GetNodeType() == VerseInc::EAstNodeType::Definition && static_cast<const VerseInc::CExprDefinition&>(*Rhs).ValueDomain())
				{
					bHas = HasDataTypedByValue(*static_cast<const VerseInc::CExprDefinition&>(*Rhs).ValueDomain()) || bHas;
				}
			}
		}
		else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			const VerseInc::CExprDefinition& Param = static_cast<const VerseInc::CExprDefinition&>(Params);
			bHas = Param.ValueDomain() && HasDataTypedByValue(*Param.ValueDomain());
			const VerseInc::CExprInvocation* ParamInvocation = GetFunctionInvocation(Param);
			if (ParamInvocation != nullptr && ParamInvocation->GetArgument())
			{
				bHas = HasParamDataTypedByValue(*ParamInvocation->GetArgument()) || bHas;
			}
		}
		return bHas;
	}

	// Whether IsTypeKnown of the legacy analyzer is false of the type of a parameter or of the return type where
	// AnalyzeFunctionDefinition validates them (LSA:10230-10252): the function's parameters have each data definition its
	// signature makes, and one with no value domain has no type until its value is analyzed
	bool HasSignatureDataTypedByValue()
	{
		bool bHas = false;
		const VerseInc::CExpressionBase* ExtensionParam = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*InvocationNode.GetCallee()).Context().Get();
		const VerseInc::CExpressionBase* ExtensionCore = ExtensionParam;
		while (ExtensionCore != nullptr && ExtensionCore->GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			ExtensionCore = static_cast<const VerseInc::CExprWhere*>(ExtensionCore)->Lhs().Get();
		}
		if (ExtensionCore != nullptr && ExtensionCore->GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			bHas = HasParamDataTypedByValue(*ExtensionParam);
		}
		if (InvocationNode.GetArgument())
		{
			bHas = HasParamDataTypedByValue(*InvocationNode.GetArgument()) || bHas;
		}
		if (DefinitionNode.ValueDomain())
		{
			bHas = HasDataTypedByValue(*DefinitionNode.ValueDomain()) || bHas;
		}
		return bHas;
	}

	// As the ValidateTypeIsNative of the type of each parameter and of the return type of a native function, and what is
	// reported once of the types that are not known there (LSA:10223-10253)
	void ValidateNativeTypes()
	{
		if (HasSignatureDataTypedByValue())
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "The parameter and result types of a native function can't be inferred from a definition's value.");
		}

		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Definition).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			// TODO: a function whose signature is not handled (FunctionSignatureQuery)
			bNotHandled = true;
			return;
		}

		const int32 NumGlitches = Glitches.Glitches.Num();
		bool bHandled = true;
		for (const FFunctionParam& Param : Signature.Params)
		{
			bHandled = ValidateTypeIsNative(Context, Project, Table, Param.PositiveType, EValidateTypeIsNativeContext::Parameter, DefinitionNode, Glitches) && bHandled;
		}
		bHandled = ValidateTypeIsNative(Context, Project, Table, Signature.PositiveType.Get()->ReturnType, EValidateTypeIsNativeContext::Parameter, DefinitionNode, Glitches) && bHandled;
		if (!bHandled)
		{
			Glitches.Glitches.SetNum(NumGlitches);
			bNotHandled = true;
		}
	}

	// As the test of the type task of AnalyzeFunctionDefinition, of a function with no type variable whose effects have no
	// `dictates` in a package that cannot access `epic_internal` (LSA:10455-10461). Of one with a type variable the
	// analysis of its signature reports.
	void ValidateParametricPredicts()
	{
		if (Effects.Effects[EVerseEffect::Dictates] || CanAccessEpicInternal(Context, Self.Scope))
		{
			return;
		}
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Definition).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			// TODO: the type variables of a function whose signature is not handled (FunctionSignatureQuery)
			bNotHandled = true;
			return;
		}
		if (Signature.PositiveType.Get()->TypeVariables.Num() > 0)
		{
			return;
		}

		bool bParametric = false;
		if (!IsDirectMemberOfParametricClass(Context, Project, Self, bParametric))
		{
			bNotHandled = true;
		}
		else if (bParametric)
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "<predicts> methods on parametric types are not supported.");
		}
	}

	// As the Deferred_ValidateAttributes task of AnalyzeFunctionDefinition, of the effects of a constructor (LSA:9954-9960)
	void ValidateConstructorEffects()
	{
		if (!IsKnown(Constructor) || Constructor != ESpecifier::Yes)
		{
			return;
		}
		if (Effects.Effects[EVerseEffect::Suspends])
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_AttributeNotAllowed, "Constructor functions cannot be marked `<suspends>`.");
		}
	}

	// As the task the type task of AnalyzeFunctionDefinition makes for the return type of a constructor (LSA:10072-10102)
	void ValidateConstructorReturnType()
	{
		if (!IsKnown(Constructor) || Constructor != ESpecifier::Yes)
		{
			return;
		}
		if (IsExternalPackage(Scope))
		{
			if (!DefinitionNode.ValueDomain())
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_InvalidReturnType, "External constructor functions must declare a return type.");
			}
			return;
		}
		if (!IsKnown(Native))
		{
			return;
		}
		if (Native == ESpecifier::Yes)
		{
			Report(VerseLegacy::EDiagnostic::ErrSyntax_Unimplemented, "Native constructor functions are not currently supported.");
		}
		else if (DefinitionNode.ValueDomain())
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_InvalidReturnType, "Constructor functions must not declare a return type.");
		}
	}

	// As the Deferred_ValidateType task the type task of AnalyzeFunctionDefinition makes of a return type that is written
	// (LSA:10052-10060): of a function of a class, struct or interface that is not `attribute` or below it, the return type
	// is no attribute class
	void ValidateNonAttributeReturnType()
	{
		if (!DefinitionNode.ValueDomain() || Scope.Kind != EScopeKind::Class)
		{
			return;
		}
		switch (IsAttributeType(Context, Project, Scope.Type))
		{
		case ESpecifier::Yes:
			return;
		case ESpecifier::No:
			break;
		case ESpecifier::NotHandled:
		default:
			// TODO: a super class list that is not handled (SuperTypesQuery)
			bNotHandled = true;
			return;
		}

		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Definition).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature
			|| !ValidateNonAttributeType(Context, Project, Signature.PositiveType.Get()->ReturnType, *DefinitionNode.ValueDomain(), Glitches))
		{
			// TODO: a function whose signature is not handled (FunctionSignatureQuery)
			bNotHandled = true;
		}
	}

	// As the Deferred_ValidateType task the type task of AnalyzeFunctionDefinition makes of a function with type variables
	// (LSA:10123-10129)
	void ValidateTypeVariables()
	{
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Definition).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			// TODO: a function whose signature is not handled (FunctionSignatureQuery): also one with no return type whose body
			// is no class, of which the legacy compiler requires that its type is not recursive too (RequireTypeIsNotRecursive,
			// LSA:10344-10367)
			bNotHandled = true;
			return;
		}

		// Both checks report of a type variable of a `where` alone
		const FFunctionType& FunctionType = *Signature.PositiveType.Get();
		const bool bHasImplicitTypeVariable = FunctionType.TypeVariables.ContainsByPredicate([](const TQueryHandle<FTypeVariableType>& TypeVariable)
		{
			return TypeVariable.Get()->ExplicitParamVariable.IsNullOrEmpty();
		});
		if (bHasImplicitTypeVariable)
		{
			ValidateTypeVariablePolarityUse(FunctionType, TQueryHandle<FType>(Signature.PositiveType));
			ValidateTypeVariableVarUse(FunctionType);
		}
	}

	// As ValidateFunctionTypeVariablePolarityUse (LSA:24425-24484)
	void ValidateTypeVariablePolarityUse(const FFunctionType& FunctionType, const TQueryHandle<FType>& FunctionTypeHandle)
	{
		FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(Scope)};
		FTypeVariableUseWalk Walk{Relation, Definition, FunctionType};
		FTypesAtPolarity Uses;
		Walk.FillTypeVariablePolarities(FunctionTypeHandle, ETypePolarity::Positive, Uses);
		if (Walk.bNotHandled)
		{
			bNotHandled = true;
			return;
		}

		for (const TQueryHandle<FTypeVariableType>& TypeVariable : FunctionType.TypeVariables)
		{
			const TQueryHandle<FType> Type(TypeVariable);
			const char* Name = TypeVariable.Get()->Name.AsCString();
			if (!TypeVariable.Get()->ExplicitParamVariable.IsNullOrEmpty() || Uses.Contains(FTypeAtPolarity{Type, ETypePolarity::Negative}))
			{
				continue;
			}
			if (Uses.Contains(FTypeAtPolarity{Type, ETypePolarity::Positive}))
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousTypeVariable,
					uLang::CUTF8String("Type variable %s used only in a result position.  To avoid an ambiguous type for %s, ensure it is also used in an argument position.", Name, Name));
			}
			else
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousTypeVariable,
					uLang::CUTF8String("Type variable %s is unused.  To avoid an ambiguous type for %s, ensure it is used in an argument position.", Name, Name));
			}
		}
	}

	// As ValidateFunctionTypeVariableVarUse (LSA:24486-24582)
	void ValidateTypeVariableVarUse(const FFunctionType& FunctionType)
	{
		if (!DefinitionNode.ValueDomain())
		{
			return;
		}

		FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(Scope)};
		FTypeVariableUseWalk Walk{Relation, Definition, FunctionType};
		Walk.FindVarUses(FunctionType.ParamsType, ETypePolarity::Negative);
		Walk.FindVarUses(FunctionType.ReturnType, ETypePolarity::Positive);
		if (Walk.bNotHandled)
		{
			bNotHandled = true;
			return;
		}

		for (const FTypeVariableVarUse& VarUse : Walk.VarUses)
		{
			const FDefinition& Data = *VarUse.Data.Get();
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
				uLang::CUTF8String("An implicit type parameter (`%s`) used in the type of mutable data (`%s.%s`) may not be used in the type of a function.",
					VarUse.TypeVariable.Get()->As<FTypeVariableType>()->Name.AsCString(), GetScopePath(Data.Scope).AsCString(), Data.Name.AsCString()));
		}
	}

	// As the Deferred_Attributes task of AnalyzeFunctionDefinition, of a function with no implementation (LSA:10232-10237)
	void ValidateImplementation()
	{
		// As CFunction::HasImplementation: `native`, or a body. No scope of a member is a `type{..}`.
		if (DefinitionNode.Value() || Scope.Kind == EScopeKind::Class)
		{
			return;
		}
		if (!IsModuleOrSnippet(Scope))
		{
			bNotHandled = true;
			return;
		}
		if (IsKnown(Native) && Native == ESpecifier::No)
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedAbstractFunction);
		}
	}

	// As the Deferred_FinalValidation task of AnalyzeFunctionDefinition, of `native` (LSA:10243-10256)
	void ValidateNativeBody()
	{
		// The class of a parametric type is a Definition_Class, and its function's `native` is the class's by then
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (!DefinitionNode.Value() || GetClassMacroCall(Context, Self, ClassKind) != nullptr)
		{
			return;
		}
		if (IsKnown(Native) && Native == ESpecifier::Yes)
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_NativeWithBody);
		}
	}

	// As the Deferred_ValidateAttributes task of a function with no body (LSA:10370-10384)
	void ValidateFinal()
	{
		if (DefinitionNode.Value() || !VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFinalSpecifierFixes(GetUploadedAtFNVersion(Scope)))
		{
			return;
		}
		if (!IsKnown(Final) || Final != ESpecifier::Yes || !IsKnown(Native) || Native != ESpecifier::No)
		{
			return;
		}

		// On the definee, as GetDefineeAst
		ReportGlitch(Glitches, InvocationNode, VerseLegacy::EDiagnostic::ErrSemantic_MissingFinalFieldInitializer,
			uLang::CUTF8String("Final function '%s' is not initialized. Since it cannot be overridden, it must be initialized here.", Self.Name.AsCString()));
	}
};
} // namespace

void FunctionDefinitionValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Self = *Definition.Get();
	check(IsSourceMember(Self) && Self.Kind == EDeclarationKind::Function);

	const VerseInc::CExpressionBase* Node = Self.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);

	FDefinitionValidation Result;
	const VerseInc::CExprInvocation* Invocation = Self.bLive || (Self.bVar && !DefinitionNode.ValueDomain()) ? nullptr : GetFunctionInvocation(DefinitionNode);
	if (Invocation == nullptr || !Invocation->GetCallee() || Invocation->GetCallee()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// TODO: the function `var F()` with no return type defines, a live function, and one whose callee is no identifier
		// (TryAnalyzeDefinitionLhs)
		Result.bNotHandled = true;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	const FScope& Scope = *Self.Scope.Get();
	if (Scope.Kind == EScopeKind::Class && IsConstructorFunctionBody(Context, *Scope.Type.Get()))
	{
		// TODO: a method of a class that is the body of a function marked `constructor`. The legacy compiler analyzes that
		// class as a definition in the function's body (ValidateConstructorFunctionBody), and does not report all of these
		// of its methods: no ErrSemantic_InvalidReturnType of a constructor.
		Result.bNotHandled = true;
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	FFunctionDefinitionValidation Validation{Context, Project, Definition, Self, DefinitionNode, *Invocation, Scope, *Context.Execute(BuiltInTableQuery).Get()};
	Validation.ReadSpecifiers(*Context.Execute(DefinitionAttributesQuery, Project, Definition).Get());
	Validation.Validate();
	Result.bNotHandled = Validation.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Validation.Glitches));
}

bool ValidateLocalFunctionTypeVariables(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition,
	FGlitchList& OutGlitches)
{
	const FDefinition& Self = *Definition.Get();
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Self.Node.Get());
	const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(*DefinitionNode.Element());
	FFunctionDefinitionValidation Validation{Context, Project, Definition, Self, DefinitionNode, Invocation, *Self.Scope.Get(), *Context.Execute(BuiltInTableQuery).Get()};
	Validation.ValidateTypeVariables();
	OutGlitches.Glitches.Append(Validation.Glitches.Glitches);
	return !Validation.bNotHandled;
}
