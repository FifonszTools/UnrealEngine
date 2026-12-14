// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/FunctionDefinitionValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionSignatureQueries.h"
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
static constexpr uint32 GFunctionDefinitionValidationQueryVersion = 2;

static void RegisterFunctionDefinitionValidationQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&FunctionDefinitionValidationQuery, "FunctionDefinitionValidationQuery")
		.AddVersion(GFunctionDefinitionValidationQueryVersion);

	// For GetFunctionDefinitionEffects and GetClassMacroCall
	AddFunctionSignatureAnalysis(Registration);
	AddTypeDeclarationWords(Registration);

	// For Substitute and GetInstanceMemberType
	AddTypeRelations(Registration);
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
	case ETypeKind::Variable:
		// The caller's
		return true;

	case ETypeKind::Module:
	case ETypeKind::Union:
		// TODO: a module as a type, which no type of a definition is, and a `union`, whose payload types are walked
		// (LST:5242-5250, 6231-6246): no query makes a union type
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
	bool bHasEffects = false;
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

	bool HasEffects()
	{
		if (!bHasEffects)
		{
			// TODO: the effects of a package uploaded before 31.00 (GetEffectsFromAttributes)
			bNotHandled = true;
		}
		return bHasEffects;
	}

	void ReadSpecifiers(const FDefinitionAttributes& Attributes)
	{
		bHasEffects = GetFunctionDefinitionEffects(Context, Scope, Table, DefinitionNode, InvocationNode, nullptr, Effects);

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

		// TODO: ValidateRpcFunction of a function with an RPC attribute, which is a class of a package (LSA:9969-9981)

		ValidateConstructorReturnType();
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
			// TODO: ValidateTypeIsNative of the types of the parameters and of the return type (LSA:9930-9938): with the types
			// that have a native representation
			return;
		}
		if (HasEffects() && Effects.DefaultEffects[EVerseEffect::Diverges] && !Effects.Effects[EVerseEffect::Diverges] && DefinitionNode.Value())
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_InvalidEffectDeclaration, "The 'converges' effect is only allowed on native functions.");
		}
	}

	// As the Deferred_ValidateAttributes task of AnalyzeFunctionDefinition, of the effects of a constructor (LSA:9954-9960)
	void ValidateConstructorEffects()
	{
		if (!IsKnown(Constructor) || Constructor != ESpecifier::Yes)
		{
			return;
		}
		if (HasEffects() && Effects.Effects[EVerseEffect::Suspends])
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
	const VerseInc::CExpressionBase* Element = DefinitionNode.Element().Get();
	const VerseInc::CExprInvocation* Invocation = Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation
		? static_cast<const VerseInc::CExprInvocation*>(Element) : nullptr;
	if (Invocation == nullptr || !Invocation->GetCallee() || Invocation->GetCallee()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// TODO: the function `var F()` defines, and one whose callee is no identifier (TryAnalyzeDefinitionLhs)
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
