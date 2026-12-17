// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/OverrideLinkQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version: data members
// 2 - a method with no type variables and no qualifier on its name, where its type is a subtype of that of each function it
//     can access of what its class inherits of the name
// 3 - a method whose type is no subtype of an inherited function's: a new overload where the parameters of the two are distinct
// 4 - what the class inherits of the name is OverrideCandidatesQuery's, and a relation the link asks is answered as any other
// 5 - reports the glitches of LinkFunctionOverride, LinkDataDefinitionOverride and DetectIncorrectOverrideAttribute
// 6 - reports the glitches of LinkFunctionOverride and LinkDataDefinitionOverride, which are why a link is none, and no other
// 7 - a method with a qualifier on its name: none where the qualifier is its class, else of what the class inherits of the
//     name whose first definition is of the qualifier; not handled of a member that inherits a definition whose first
//     definition by the links is not the one by the candidates, unless the access test of both is one answer
// 8 - not handled of a method whose qualifier is not handled, where the candidates did not say so
// 9 - a member of a class the class inherits as an instance of a parametric class is related by its type with the
//     instance's arguments
// 10 - reports a data member that inherits data where the value domain of either is a value of a function type
// 11 - a method with type variables, and one that inherits a function with type variables: each is instantiated for the
//      subtype test
// 12 - a method whose qualifier names a type alias of the source: of the nominal type the alias is
static constexpr uint32 GOverrideLinksQueryVersion = 12;

// 1 - initial version
// 2 - says where the walk of what the class inherits is not handled
// 3 - a method with a qualifier on its name: none where the qualifier is its class, else of what the class inherits of the
//     name whose first definition, by the candidates, is of the qualifier
// 4 - a member of a class the class inherits as an instance of a parametric class is a candidate
// 5 - a method whose qualifier names a type alias of the source needs types: the link says
static constexpr uint32 GOverrideCandidatesQueryVersion = 5;

static void RegisterOverrideLinkQueries(IQuerySession& Session)
{
	FQueryRegistration& Candidates = Session.RegisterQuery(&OverrideCandidatesQuery, "OverrideCandidatesQuery")
		.AddVersion(GOverrideCandidatesQueryVersion);

	// For the qualifier of a method's name
	AddIdentifierLookup(Candidates);

	FQueryRegistration& Registration = Session.RegisterQuery(&OverrideLinksQuery, "OverrideLinksQuery")
		.AddVersion(GOverrideLinksQueryVersion);
	AddTypeRelations(Registration);

	// For the qualifier of a method's name
	AddIdentifierLookup(Registration);
}
static const FQueryRegistrar GOverrideLinkQueriesRegistrar(&RegisterOverrideLinkQueries);

namespace
{
using FInheritedDefinitions = TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>>;

// Whether what a walk reads of the classes a class inherits from is known
enum class EInherited : uint8
{
	Known,

	// It takes the override link of a member of one of those classes
	NeedsTypes,

	NotHandled,
};

// As CDefinition::TryMarkOverriddenAndConstrainedDefinitionsVisited (Def.h:165-187): false if Definition is in Visited, else
// adds it and every definition down its chain, of which GetOverridden gives the next and null at the end
template <typename GetOverriddenType>
bool TryMarkVisited(const TQueryHandle<FDefinition>& Definition, TArray<TQueryHandle<FDefinition>>& Visited, GetOverriddenType&& GetOverridden)
{
	// TODO: the prototype of a member of an instance of a parametric class (GetPrototypeDefinition)
	if (Visited.Contains(Definition))
	{
		return false;
	}

	for (TQueryHandle<FDefinition> Overridden = Definition; !Overridden.Identity.IsZero(); Overridden = GetOverridden(Overridden))
	{
		Visited.AddUnique(Overridden);
	}

	// TODO: what the definition constrains (_ConstrainedDefinition): compat constraints
	return true;
}

// As FindInstanceMember with the origin Inherited gives them (LegacySemanticScope.cpp:964-967): Visible, with what one found
// before it hides dropped. bByLinks: what a definition overrides is its link, else its candidate.
EInherited ListInherited(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, TConstArrayView<TQueryHandle<FDefinition>> Visible, bool bByLinks,
	FInheritedDefinitions& OutInherited)
{
	EInherited Result = EInherited::Known;
	const auto GetOverridden = [&Context, &Project, bByLinks, &Result](const TQueryHandle<FDefinition>& Definition)
	{
		TQueryHandle<FDefinition> Overridden;
		if (bByLinks)
		{
			if (GetOverriddenDefinition(Context, Project, Definition, Overridden) == EOverrideLinkKind::NotHandled)
			{
				Result = EInherited::NotHandled;
			}
			return Overridden;
		}

		switch (GetOverrideCandidate(Context, Project, Definition, Overridden))
		{
		case EOverrideCandidateKind::None:
		case EOverrideCandidateKind::Overrides:
			break;
		case EOverrideCandidateKind::NeedsTypes:
		case EOverrideCandidateKind::InheritedNeedsTypes:
			if (Result == EInherited::Known)
			{
				Result = EInherited::NeedsTypes;
			}
			break;
		case EOverrideCandidateKind::NotHandled:
			Result = EInherited::NotHandled;
			break;
		}
		return Overridden;
	};

	TArray<TQueryHandle<FDefinition>> Visited;
	for (const TQueryHandle<FDefinition>& Definition : Visible)
	{
		if (TryMarkVisited(Definition, Visited, GetOverridden))
		{
			OutInherited.Add(Definition);
		}
	}
	return Result;
}

// Of Inherited, those a member in Scope can access (LSA:2234, 2359). bByLinks: as of ListInherited. False where not handled.
// With no link read none needs types: ListInherited has walked the chain of each.
bool ListAccessible(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, TConstArrayView<TQueryHandle<FDefinition>> Inherited, const TQueryHandle<FScope>& Scope,
	bool bByLinks, FInheritedDefinitions& OutAccessible)
{
	bool bHandled = true;
	for (const TQueryHandle<FDefinition>& Definition : Inherited)
	{
		switch (bByLinks ? IsInheritedAccessibleFrom(Context, Project, Definition, Scope) : IsAccessibleFromWithNoLink(Context, Project, Definition, Scope))
		{
		case EAccessible::Yes:
			OutAccessible.Add(Definition);
			break;
		case EAccessible::No:
			break;
		case EAccessible::NotHandled:
			bHandled = false;
			break;
		}
	}
	return bHandled;
}

enum class EMethodQualifier : uint8
{
	// The name has none, or one the legacy compiler makes an error of: nothing is filtered
	None,

	Qualified,

	// The qualifier names a type alias of the source: what it is takes the type of the alias (GetMethodQualifierOfTypes)
	NeedsTypes,

	NotHandled,
};

// As Function->_Qualifier of Member, a member of a class (AnalyzeDefinitionQualifier, LSA:9995-9998), which
// LinkFunctionOverride and DetectIncorrectOverrideAttribute pass to FindInstanceMember. None of data, whose qualifier is not
// passed (LSA:2440, 6437).
EMethodQualifier GetMethodQualifier(IQueryContext& Context, const TQueryHandle<FDefinition>& Member, FQualifier& OutQualifier)
{
	const FDefinition& Function = *Member.Get();
	if (Function.Kind != EDeclarationKind::Function)
	{
		return EMethodQualifier::None;
	}
	const VerseInc::CExprIdentifierUnresolved* Name = Function.Node.Get()->GetNodeType() == VerseInc::EAstNodeType::Definition
		? GetDefinedName(static_cast<const VerseInc::CExprDefinition&>(*Function.Node.Get()))
		: nullptr;
	if (Name == nullptr)
	{
		return EMethodQualifier::NotHandled;
	}
	if (!Name->Qualifier())
	{
		return EMethodQualifier::None;
	}

	// The lookup of the qualifier may read a link, which may be this one: asked only where it reads none
	const VerseInc::CExpressionBase& Qualifier = *Name->Qualifier();
	if (Qualifier.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		if (!IsLocalQualifier(Context, Function.Scope, Qualifier)
			&& GetOverriddenMembers(Context, Function.Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Qualifier)) != EOverriddenMembers::None)
		{
			// TODO: a qualifier with a name that means members of a class of which one may override another
			return EMethodQualifier::NotHandled;
		}
	}
	else if (Qualifier.GetNodeType() != VerseInc::EAstNodeType::Literal_Path)
	{
		// TODO: a qualifier that is neither a name nor a path, whose names are not known here
		return EMethodQualifier::NotHandled;
	}

	const FDefinitionQualifier Analyzed = AnalyzeDefinitionQualifier(Context, Member);
	if (Analyzed.Kind != EIdentifierLookupKind::Scope)
	{
		// TODO: a qualifier that is not handled: one with attributes, the method's own name (AnalyzeDefinitionQualifier)
		return Analyzed.Alias.IsNullOrEmpty() ? EMethodQualifier::NotHandled : EMethodQualifier::NeedsTypes;
	}
	OutQualifier = Analyzed.Qualifier;
	return OutQualifier.IsUnspecified() ? EMethodQualifier::None : EMethodQualifier::Qualified;
}

// The same, with the type of an alias asked for: for the links, which read types. Never NeedsTypes.
EMethodQualifier GetMethodQualifierOfTypes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, FQualifier& OutQualifier)
{
	const EMethodQualifier Kind = GetMethodQualifier(Context, Member, OutQualifier);
	if (Kind != EMethodQualifier::NeedsTypes)
	{
		return Kind;
	}

	const FDefinitionQualifier Analyzed = AnalyzeDefinitionQualifierOfTypes(Context, Project, Member);
	if (Analyzed.Kind != EIdentifierLookupKind::Scope)
	{
		// TODO: an alias that is not handled (AnalyzeDefinitionQualifierOfTypes)
		return EMethodQualifier::NotHandled;
	}
	OutQualifier = Analyzed.Qualifier;
	return OutQualifier.IsUnspecified() ? EMethodQualifier::None : EMethodQualifier::Qualified;
}

// What a method with the qualifier Qualifier on its name in Class overrides of Visible, what Class inherits of the name:
// the walk of LinkFunctionOverride with a qualifier (LSA:2215-2225). bByLinks: as of ListInherited.
// False, with nothing listed, where the qualifier is the class: a new function. Else those of Visible whose first definition
// is of what Qualifier names, as the filter of CLogicalScope::FindDefinitions (LegacySemanticScope.cpp:957-958), with what
// one found before hides dropped, in OutInherited, and whether they are known in OutKind.
bool ListQualifiedInherited(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const FQualifier& Qualifier,
	TConstArrayView<TQueryHandle<FDefinition>> Visible, bool bByLinks, FInheritedDefinitions& OutInherited, EInherited& OutKind)
{
	OutKind = EInherited::NotHandled;
	if (Class.Get()->Kind == EDeclarationKind::Function || Qualifier.Type == FQualifier::EType::LogicalScope)
	{
		// TODO: the class of a parametric type as the context type, and as what a qualifier names (LogicalScopeToNominalType,
		// LSA:21063-21082)
		return true;
	}
	if (Qualifier.Type == FQualifier::EType::NominalType && Qualifier.Definition == Class)
	{
		// As QualifierNominalType == ContextType
		return false;
	}

	bool bNeedsTypes = false;
	TArray<TQueryHandle<FDefinition>> Filtered;
	for (const TQueryHandle<FDefinition>& Definition : Visible)
	{
		// As GetImplicitQualifier of a member of a class: the class of the first definition of its chain
		TQueryHandle<FDefinition> Base;
		if (bByLinks)
		{
			if (!GetBaseOverriddenDefinition(Context, Project, Definition, Base))
			{
				return true;
			}
		}
		else
		{
			bool bBaseNeedsTypes = false;
			if (!GetBaseOverrideCandidate(Context, Project, Definition, Base, bBaseNeedsTypes))
			{
				if (!bBaseNeedsTypes)
				{
					return true;
				}
				bNeedsTypes = true;
				continue;
			}
		}
		const TQueryHandle<FDefinition>& BaseClass = Base.Get()->Scope.Get()->Type;
		if (Qualifier == (BaseClass.Get()->Kind == EDeclarationKind::Function ? FQualifier::LogicalScope(BaseClass) : FQualifier::NominalType(BaseClass)))
		{
			Filtered.Add(Definition);
		}
	}

	OutKind = ListInherited(Context, Project, Filtered, bByLinks, OutInherited);
	if (bNeedsTypes && OutKind == EInherited::Known)
	{
		OutKind = EInherited::NeedsTypes;
	}
	return true;
}

// The candidate of a member: the choice of LinkFunctionOverride (LSA:2261-2326) and of LinkDataDefinitionOverride
// (LSA:2391-2427) among Candidate.Accessible, where no type test of theirs says no. OverrideLinksQuery checks that a link
// it makes of the same definitions with no glitch is this one.
void ChooseCandidate(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, FOverrideCandidate& Candidate)
{
	const FDefinition& Member = *Candidate.Member.Get();

	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (Member.Kind == EDeclarationKind::Function && GetClassMacroCall(Context, *Member.Scope.Get()->Type.Get(), ClassKind) == nullptr)
	{
		Candidate.Kind = EOverrideCandidateKind::NotHandled;
		return;
	}

	int32 NumOtherKind = 0;
	int32 NumSameKind = 0;
	TQueryHandle<FDefinition> SameKind;
	for (const TQueryHandle<FDefinition>& Definition : Candidate.Accessible)
	{
		if (Definition.Get()->Kind == Member.Kind)
		{
			++NumSameKind;
			SameKind = Definition;
		}
		else
		{
			++NumOtherKind;
		}
	}
	if (NumOtherKind > 0 || NumSameKind == 0)
	{
		// ErrSemantic_OverrideSignatureMismatch of a function over what is none and of data over what is none (LSA:2261-2271,
		// 2391-2401), or nothing to override
		return;
	}

	if (Member.Kind == EDeclarationKind::Data)
	{
		// The subtype test chooses none: one that fails it is ErrSemantic_OverrideSignatureMismatch, and two that pass are
		// ErrSemantic_AmbiguousOverride (LSA:2402-2421)
		if (NumSameKind == 1)
		{
			Candidate.Kind = EOverrideCandidateKind::Overrides;
			Candidate.Overridden = SameKind;
		}
		return;
	}

	if (ClassKind == EClassDefinitionKind::Interface)
	{
		// A function of an interface overrides none: ErrSemantic_IncorrectOverride, ErrSemantic_AmbiguousDefinition, or a new
		// overload (LSA:2272-2292)
		return;
	}

	// As DetectIncorrectOverrideAttribute (LSA:1642-1676): a function has `override` where it has a link, or it is
	// ErrSemantic_IncorrectOverride. With it, a function whose type is no subtype of the one inherited function's has no link
	// and that error, or ErrSemantic_AmbiguousDefinition (LSA:2282-2292).
	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Candidate.Member).Get();
	switch (Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, Context.Execute(BuiltInTableQuery).Get()->OverrideClass))
	{
	case ESpecifier::No:
		break;
	case ESpecifier::Yes:
		if (NumSameKind == 1)
		{
			Candidate.Kind = EOverrideCandidateKind::Overrides;
			Candidate.Overridden = SameKind;
			break;
		}
		// Of two or more inherited functions the one its type is a subtype of
		[[fallthrough]];
	case ESpecifier::NotHandled:
		// TODO: an attribute that is not handled (DefinitionAttributesQuery) may be `override`
		Candidate.Kind = EOverrideCandidateKind::NeedsTypes;
		break;
	}
}

// What the links of the members of one name of a class are made from
struct FOverrideLinker
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;

	// As Class->GetPackage(), and _Context._Package of the type tests
	const TQueryHandle<FDesugaredPackage>& Package;

	// The class whose members are linked
	const TQueryHandle<FDefinition>& Class;

	FGlitchList Glitches;

	// As AppendGlitch on the member's GetAstNode()
	void ReportGlitch(const FOverrideLink& Link, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message)
	{
		::ReportGlitch(Glitches, *Link.Member.Get()->Node.Get(), Id, MoveTemp(Message));
	}

	// As FormatDefinitionList (LSA:12751-12770)
	static uLang::CUTF8String FormatDefinitionList(TConstArrayView<TQueryHandle<FDefinition>> Definitions, const char* Conjunction = "")
	{
		uLang::CUTF8StringBuilder Text;
		for (int32 Index = 0; Index < Definitions.Num(); ++Index)
		{
			if (Index != 0)
			{
				Text.Append(Definitions.Num() > 2 ? ", " : " ");
				if (Index + 1 == Definitions.Num())
				{
					Text.Append(Conjunction);
				}
			}

			// As GetScopePath() of _EnclosingScope: "p.c" where GetScopePath is "/p/c"
			const FDefinition& Definition = *Definitions[Index].Get();
			const uLang::CUTF8String ScopePath = GetScopePath(Definition.Scope);
			for (const char* Char = ScopePath.AsCString() + 1; *Char != 0; ++Char)
			{
				Text.Append(*Char == '/' ? '.' : *Char);
			}
			Text.AppendFormat(".%s", Definition.Name.AsCString());
		}
		return Text.MoveToString();
	}

	// As FormatOverloadList of functions (LSA:12804-12892): DescribeAmbiguousDefinition of each
	uLang::CUTF8String FormatOverloadList(TConstArrayView<TQueryHandle<FDefinition>> Functions)
	{
		uLang::CUTF8StringBuilder Text;
		TArray<TQueryHandle<FFunctionSignature>> Signatures;
		Signatures.Reserve(Functions.Num());
		for (const TQueryHandle<FDefinition>& Function : Functions)
		{
			Signatures.Add(Context.ExecuteAndDemand(FunctionSignatureQuery, Project, Function));
		}
		for (int32 Index = 0; Index < Functions.Num(); ++Index)
		{
			const TQueryHandle<FDefinition>& Function = Functions[Index];

			// TODO: the code of a parameter's type that FormatParameterList does not handle
			uLang::CUTF8String Parameters;
			FormatParameterList(Context, Signatures[Index].Get()->PositiveType.Get()->ParamsType, Parameters);
			Text.AppendFormat("\n    function %s(%s)", GetQualifiedName(*Function.Get()).AsCString(), Parameters.AsCString());
			const TQueryHandle<FDesugaredPackage>& FunctionPackage = Function.Get()->Scope.Get()->Package;
			if (!FunctionPackage.Identity.IsZero())
			{
				Text.AppendFormat(" in package %s", FunctionPackage.Get()->Settings.Get()->Name.AsCString());
			}
		}
		return Text.MoveToString();
	}

	// The type of a method's signature. Null where it is not handled.
	TQueryHandle<FFunctionType> GetFunctionType(const TQueryHandle<FDefinition>& Function)
	{
		const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Function).Get();
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			// TODO: a signature that is not handled
			return TQueryHandle<FFunctionType>();
		}
		return Signature.PositiveType;
	}

	// The type an inherited definition has as the definition CClass::FindInstanceMember gives: Type, of a member of a class
	// the class inherits as an instance of a parametric class with the instance's arguments for the type variables
	// (InstantiateDefinition). Null where it is not handled.
	TQueryHandle<FType> GetInheritedType(FTypeRelationContext& Relation, const TQueryHandle<FDefinition>& Inherited, const TQueryHandle<FType>& Type)
	{
		if (!IsMemberOfParametricClass(*Inherited.Get()))
		{
			return Type;
		}

		TQueryHandle<FType> InstanceType;
		return GetInheritedInstanceMemberType(Relation, Class, Inherited, InstanceType) ? InstanceType : TQueryHandle<FType>();
	}

	// As LinkFunctionOverride (LSA:2204-2327), of the inherited definitions the function can access
	void LinkFunctionOverride(FOverrideLink& Link, TConstArrayView<TQueryHandle<FDefinition>> Accessible)
	{
		const FDefinition& Function = *Link.Member.Get();
		const TQueryHandle<FFunctionType> FunctionType = GetFunctionType(Link.Member);
		if (FunctionType.Identity.IsZero())
		{
			Link.Kind = EOverrideLinkKind::NotHandled;
			return;
		}

		bool bNotHandled = false;
		FInheritedDefinitions OverriddenNonFunctionDefinitions;
		FInheritedDefinitions OverriddenFunctionCandidates;
		FInheritedDefinitions IndistinctDomainFunctions;
		for (const TQueryHandle<FDefinition>& OverriddenDefinition : Accessible)
		{
			if (OverriddenDefinition.Get()->Kind != EDeclarationKind::Function)
			{
				OverriddenNonFunctionDefinitions.Add(OverriddenDefinition);
				continue;
			}

			FTypeRelationContext Relation{Context, Project, Package.Get()->UploadedAtFNVersion};
			const TQueryHandle<FFunctionType> CandidateFunctionType = GetFunctionType(OverriddenDefinition);
			if (CandidateFunctionType.Identity.IsZero())
			{
				bNotHandled = true;
				continue;
			}

			// As Instantiate of the function and of the candidate (LSA:2247-2248): each has flow types of its own for its
			// type variables, which the test of this candidate alone reads
			FFlowSlotTable FlowSlots;
			TQueryHandle<FType> InstFunctionType(FunctionType);
			TQueryHandle<FType> CandidateType(CandidateFunctionType);
			if (FunctionType.Get()->TypeVariables.Num() > 0 || CandidateFunctionType.Get()->TypeVariables.Num() > 0)
			{
				if (IsMemberOfParametricClass(*OverriddenDefinition.Get()))
				{
					// TODO: a candidate of an instance of a parametric class, instantiated
					bNotHandled = true;
					continue;
				}
				Relation.FlowSlots = &FlowSlots;
				TArray<FTypeVariableSubstitution> FunctionSubstitutions;
				TArray<FTypeVariableSubstitution> CandidateSubstitutions;
				InstFunctionType = TQueryHandle<FType>(InstantiateFunction(Relation, FunctionType, FunctionSubstitutions));
				CandidateType = TQueryHandle<FType>(InstantiateFunction(Relation, CandidateFunctionType, CandidateSubstitutions));
				if (InstFunctionType.Identity.IsZero() || CandidateType.Identity.IsZero())
				{
					bNotHandled = true;
					continue;
				}
			}
			else
			{
				CandidateType = GetInheritedType(Relation, OverriddenDefinition, CandidateType);
			}
			if (CandidateType.Identity.IsZero() || CandidateType.Get()->As<FFunctionType>() == nullptr)
			{
				bNotHandled = true;
				continue;
			}

			switch (IsSubtype(Relation, InstFunctionType, CandidateType))
			{
			case ESubtype::Yes:
				OverriddenFunctionCandidates.Add(OverriddenDefinition);
				break;
			case ESubtype::No:
				// IsSuspendingOverrideOfHostProvidedFunction (LSA:2175-2202) is of the BPVerse dialect and of a function a
				// host provides: there is none here. Distinct parameters make the function a new overload (LSA:2254).
				switch (AreDomainsDistinct(Relation, CandidateType.Get()->As<FFunctionType>()->ParamsType, FunctionType.Get()->As<FFunctionType>()->ParamsType))
				{
				case ESubtype::Yes:
					break;
				case ESubtype::No:
					IndistinctDomainFunctions.Add(OverriddenDefinition);
					break;
				case ESubtype::NotHandled:
					bNotHandled = true;
					break;
				}
				break;
			case ESubtype::NotHandled:
				bNotHandled = true;
				break;
			}
		}

		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const bool bHasClassKind = GetClassMacroCall(Context, *Function.Scope.Get()->Type.Get(), ClassKind) != nullptr;
		if (bNotHandled || !bHasClassKind)
		{
			// TODO: a relation that is not handled. Whether the parameters of two functions are distinct is one, where one is a
			// subtype of the other by two instances of one parametric class with other arguments (AreDomainsDistinct)
			Link.Kind = EOverrideLinkKind::NotHandled;
			return;
		}

		if (OverriddenNonFunctionDefinitions.Num() > 0)
		{
			ReportGlitch(Link, VerseLegacy::EDiagnostic::ErrSemantic_OverrideSignatureMismatch,
				uLang::CUTF8String("This function overrides non-function definition%s %s.", OverriddenNonFunctionDefinitions.Num() == 1 ? "" : "s",
					FormatDefinitionList(OverriddenNonFunctionDefinitions, "and ").AsCString()));
		}
		else if (OverriddenFunctionCandidates.Num() > 0 && ClassKind == EClassDefinitionKind::Interface)
		{
			ReportGlitch(Link, VerseLegacy::EDiagnostic::ErrSemantic_IncorrectOverride,
				uLang::CUTF8String("This isn't a class function but tries to override:%s", FormatOverloadList(OverriddenFunctionCandidates).AsCString()));
		}
		else if (IndistinctDomainFunctions.Num() > 0)
		{
			ReportGlitch(Link, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousDefinition,
				uLang::CUTF8String("Function %s must have a distinct domain from these other functions with the same name:%s", GetQualifiedName(Function).AsCString(),
					FormatOverloadList(IndistinctDomainFunctions).AsCString()));
		}
		else if (OverriddenFunctionCandidates.Num() > 1)
		{
			ReportGlitch(Link, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousOverride,
				uLang::CUTF8String("Function %s override is ambiguous. Could be any of:%s", GetQualifiedName(Function).AsCString(),
					FormatOverloadList(OverriddenFunctionCandidates).AsCString()));
		}
		else if (OverriddenFunctionCandidates.Num() == 1)
		{
			// DeferredRequireOverrideDoesntChangeDeprecation (LSA:2309) is CheckDefinitionOverrides's
			// ErrSemantic_InvalidQualifier, "This qualifier must be the defining class '..'" (LSA:2310-2325), is of no link made
			// here: a qualifier leaves what the class inherits from the qualifier's class alone (ListQualifiedInherited)
			// TODO: that glitch of a member of an instance of a parametric class, whose first definition is of the instance
			Link.Kind = EOverrideLinkKind::Overrides;
			Link.Overridden = OverriddenFunctionCandidates[0];
		}
	}

	// As HasFunctionValueDomain (LSA:2329-2347): the value domain is a value of a function type
	// TODO: a value domain that is not handled for another reason, which may be one: the link is then not handled
	static bool HasFunctionValueDomain(const FDataDefinitionType& Type)
	{
		return !Type.ValueDomain.IsNullOrEmpty() && Type.ValueDomain.Get()->bFunctionValue;
	}

	// As LinkDataDefinitionOverride (LSA:2350-2448), of the inherited definitions the data member can access
	// ErrSemantic_AmbiguousDefinition of AnalyzeClass, "Instance data member .. is already defined in .." of a member that
	// overrides one with no <override> (LSA:6473), and "Interface data member .. is already defined in .." (LSA:6685), are
	// CheckDefinitionOverrides's
	void LinkDataDefinitionOverride(FOverrideLink& Link, TConstArrayView<TQueryHandle<FDefinition>> Accessible)
	{
		// TODO: a member with no value domain, `X<override> := 1`: the legacy compiler has its type as Unknown, not null
		// (LSA:2438), and links it by the tests below. DataDefinitionTypeQuery does not handle one.
		const FDataDefinitionType& DefinitionType = *Context.Execute(DataDefinitionTypeQuery, Project, Link.Member).Get();

		// As LSA:2370-2376, of each inherited data definition, before the type of either is read
		// Null of what is no data definition, and where the member's own value domain has answered the test
		TArray<TQueryHandle<FDataDefinitionType>> OverriddenTypes;
		OverriddenTypes.Reserve(Accessible.Num());
		for (const TQueryHandle<FDefinition>& OverriddenDefinition : Accessible)
		{
			OverriddenTypes.Add(OverriddenDefinition.Get()->Kind == EDeclarationKind::Data && !HasFunctionValueDomain(DefinitionType)
					? Context.ExecuteAndDemand(DataDefinitionTypeQuery, Project, OverriddenDefinition)
					: TQueryHandle<FDataDefinitionType>());
		}
		for (int32 Index = 0; Index < Accessible.Num(); ++Index)
		{
			const TQueryHandle<FDefinition>& OverriddenDefinition = Accessible[Index];
			if (OverriddenDefinition.Get()->Kind == EDeclarationKind::Data
				&& (HasFunctionValueDomain(DefinitionType) || HasFunctionValueDomain(*OverriddenTypes[Index].Get())))
			{
				ReportGlitch(Link, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Overriding data with a function as the type is not yet implemented.");
			}
		}

		if (DefinitionType.Kind != EDataDefinitionTypeKind::HasType)
		{
			Link.Kind = EOverrideLinkKind::NotHandled;
			return;
		}

		bool bNotHandled = false;
		FInheritedDefinitions OverriddenNonDataDefinitions;
		FInheritedDefinitions OverriddenCandidates;
		FInheritedDefinitions IncorrectDomainCandidates;
		// Null of what is no data definition
		TArray<TQueryHandle<FDataDefinitionType>> CandidateTypes;
		CandidateTypes.Reserve(Accessible.Num());
		for (const TQueryHandle<FDefinition>& OverriddenDefinition : Accessible)
		{
			CandidateTypes.Add(OverriddenDefinition.Get()->Kind == EDeclarationKind::Data
					? Context.ExecuteAndDemand(DataDefinitionTypeQuery, Project, OverriddenDefinition)
					: TQueryHandle<FDataDefinitionType>());
		}
		for (int32 Index = 0; Index < Accessible.Num(); ++Index)
		{
			const TQueryHandle<FDefinition>& OverriddenDefinition = Accessible[Index];
			if (OverriddenDefinition.Get()->Kind != EDeclarationKind::Data)
			{
				OverriddenNonDataDefinitions.Add(OverriddenDefinition);
				continue;
			}

			// TODO: a candidate with no value domain: its type is Unknown, not null (LSA:2380), and the subtype test below is
			// asked of it. DataDefinitionTypeQuery does not handle one.
			const FDataDefinitionType& CandidateType = *CandidateTypes[Index].Get();
			if (CandidateType.Kind != EDataDefinitionTypeKind::HasType)
			{
				bNotHandled = true;
				continue;
			}

			FTypeRelationContext Relation{Context, Project, Package.Get()->UploadedAtFNVersion};
			const TQueryHandle<FType> InheritedType = GetInheritedType(Relation, OverriddenDefinition, CandidateType.PositiveType);
			if (InheritedType.Identity.IsZero())
			{
				bNotHandled = true;
				continue;
			}
			switch (IsSubtype(Relation, DefinitionType.PositiveType, InheritedType))
			{
			case ESubtype::Yes: OverriddenCandidates.Add(OverriddenDefinition); break;
			case ESubtype::No: IncorrectDomainCandidates.Add(OverriddenDefinition); break;
			case ESubtype::NotHandled: bNotHandled = true; break;
			}
		}

		if (bNotHandled)
		{
			// TODO: a relation that is not handled, as of LinkFunctionOverride
			Link.Kind = EOverrideLinkKind::NotHandled;
		}
		else if (OverriddenNonDataDefinitions.Num() > 0)
		{
			ReportGlitch(Link, VerseLegacy::EDiagnostic::ErrSemantic_OverrideSignatureMismatch,
				uLang::CUTF8String("This data definition overrides non-data definition%s: %s", OverriddenNonDataDefinitions.Num() == 1 ? "" : "s",
					FormatDefinitionList(OverriddenNonDataDefinitions, "and ").AsCString()));
		}
		else if (IncorrectDomainCandidates.Num() > 0)
		{
			ReportGlitch(Link, VerseLegacy::EDiagnostic::ErrSemantic_OverrideSignatureMismatch,
				uLang::CUTF8String("This overriding data definition must be a subtype of the definition it tried to override: %s",
					FormatDefinitionList(IncorrectDomainCandidates).AsCString()));
		}
		else if (OverriddenCandidates.Num() > 1)
		{
			ReportGlitch(Link, VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousOverride,
				uLang::CUTF8String("This data member override is ambiguous. Could be any of:%s", FormatDefinitionList(OverriddenCandidates).AsCString()));
		}
		else if (OverriddenCandidates.Num() == 1)
		{
			// DeferredRequireOverrideDoesntChangeDeprecation (LSA:2426) is CheckDefinitionOverrides's
			Link.Kind = EOverrideLinkKind::Overrides;
			Link.Overridden = OverriddenCandidates[0];
		}
	}
};

// Whether a class the class of Definition inherits from has its name, as ClassDefinitionsQuery says through the super types
// of every version: Found of a definition that is no member of a class, which overrides none
EClassDefinitionsKind GetInheritedNameKind(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Definition)
{
	if (!IsSourceMember(Definition) || Definition.Scope.Get()->Kind != EScopeKind::Class)
	{
		// A definition of a module, of a function, of an enumeration or of the program overrides none
		// TODO: a data member of a built-in class. No lookup finds one yet.
		return EClassDefinitionsKind::Found;
	}
	return Context.Execute(ClassDefinitionsQuery, Project, Definition.Scope.Get()->Type, Definition.Name, MAX_uint64).Get()->Kind;
}
} // namespace

bool IsMemberOfParametricClass(const FDefinition& Member)
{
	return !Member.Scope.Identity.IsZero() && Member.Scope.Get()->Kind == EScopeKind::Class && Member.Scope.Get()->Type.Get()->Kind == EDeclarationKind::Function;
}

// The positive type of Class, of the class of a parametric type with its type variables. Null where it is not handled.
static TQueryHandle<FType> GetClassPositiveType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class)
{
	if (Class.Get()->Kind != EDeclarationKind::Function)
	{
		const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Project, Class).Get();
		return Declared.Kind == ETypeExpressionKind::IsType ? Declared.PositiveType : TQueryHandle<FType>();
	}

	// The type the function of a parametric type returns is the type of its class
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Class).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
	{
		return TQueryHandle<FType>();
	}
	const FTypeType* ClassTypeType = GetNormalType(Signature.PositiveType.Get()->ReturnType).Get()->As<FTypeType>();
	return ClassTypeType != nullptr ? ClassTypeType->PositiveType : TQueryHandle<FType>();
}

bool GetInheritedInstanceMemberType(FTypeRelationContext& Relation, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& Inherited, TQueryHandle<FType>& OutType)
{
	// TODO: a member of a class the class inherits as two instances with other arguments, of which the legacy compiler
	// has the one its walk comes to first (GetInstanceMemberType)
	const TQueryHandle<FType> ClassType = GetClassPositiveType(Relation.Context, Relation.Project, Class);
	return !ClassType.Identity.IsZero() && GetInstanceMemberType(Relation, ClassType, Inherited, OutType);
}

void OverrideCandidatesQuery(IQueryContext& Context, TOutputHandle<FOverrideCandidates> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class, uLang::CUTF8String Name)
{
	// As LinkClassOverrides (LSA:2459-2510) for the members of one name, up to the type tests. The classes the class inherits
	// from are linked first there: here their candidates are asked for where they are read.
	// TODO: the instantiations of the class (LSA:2504-2508): the members of an instance of a parametric class
	FOverrideCandidates Result;
	for (const FTypeMember& Member : Context.Execute(TypeMemberQuery, Class, Name).Get()->Members)
	{
		Result.Candidates.Add(FOverrideCandidate{Member.Definition});
	}
	if (Result.Candidates.IsEmpty())
	{
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	const auto FinalizeAs = [&Result, &OutHandle](EOverrideCandidateKind Kind)
	{
		for (FOverrideCandidate& Candidate : Result.Candidates)
		{
			Candidate.Kind = Kind;
		}
		OutHandle.Finalize(MoveTemp(Result));
	};

	// As FindInstanceMember(Name, EMemberOrigin::Inherited, .., the member's package) (LSA:2221-2225, 2441-2445): what the
	// classes the class inherits from have of the name, through the super types its package has
	const TQueryHandle<FDesugaredPackage>& Package = Result.Candidates[0].Member.Get()->Scope.Get()->Package;
	const FClassDefinitions& Walk = *Context.Execute(ClassDefinitionsQuery, Project, Class, Name, GetSuperTypeContextVersion(Package)).Get();
	if (Walk.Kind == EClassDefinitionsKind::SuperType || Walk.Kind == EClassDefinitionsKind::Member)
	{
		// TODO: what the class inherits through a super type list that is not handled (SuperTypesQuery), and a member
		// TypeMembersQuery does not handle
		Result.bWalkNotHandled = true;
		FinalizeAs(EOverrideCandidateKind::NotHandled);
		return;
	}

	for (const FClassDefinition& Definition : Walk.Definitions)
	{
		if (Definition.Class == Class)
		{
			continue;
		}

		// Before a candidate of another class is read: a ring of classes ends here. A member of a class the class inherits
		// as an instance is a candidate by its definition, as the legacy compiler marks what is found by the prototype of
		// each definition (Def.h:165-187): the link relates its type with the instance's arguments.
		if (InheritsFrom(Context, Project, Class, Definition.Class) != ESubtype::Yes)
		{
			// TODO: a ring of classes, which the legacy compiler cuts at the class it validates first (LSA:6302-6325)
			Result.Visible.Empty();
			Result.bWalkNotHandled = true;
			FinalizeAs(EOverrideCandidateKind::NotHandled);
			return;
		}

		// As CLogicalScope::FindDefinitions (LegacySemanticScope.cpp:938-975) of the candidate's class. The qualifier of a
		// method's name filters these for that method (LegacySemanticScope.cpp:957-958, ListQualifiedInherited).
		if (IsDefinitionVisibleFromPackage(Context, Project, Definition.Definition, Package))
		{
			Result.Visible.Add(Definition.Definition);
		}
	}

	FInheritedDefinitions Inherited;
	switch (ListInherited(Context, Project, Result.Visible, false, Inherited))
	{
	case EInherited::Known:
		break;
	case EInherited::NeedsTypes:
		// Which definition an override among two or more inherited functions hides
		FinalizeAs(EOverrideCandidateKind::InheritedNeedsTypes);
		return;
	case EInherited::NotHandled:
		// What a definition of the walk hides is not known
		FinalizeAs(EOverrideCandidateKind::NotHandled);
		return;
	}

	if (Inherited.Num() > 0)
	{
		for (FOverrideCandidate& Candidate : Result.Candidates)
		{
			// A definition with no syntax, of a host's definition provider, overrides nothing (LSA:2473): there is none here
			const FDefinition& Member = *Candidate.Member.Get();
			if (Member.Kind != EDeclarationKind::Function && Member.Kind != EDeclarationKind::Data)
			{
				// A member that is neither
				Candidate.Kind = EOverrideCandidateKind::NotHandled;
				continue;
			}

			// The qualifier of a method's name filters the walk by the first definition of each chain, here by the candidates.
			// The data member's qualifier is not passed to the walk (LSA:2440).
			FQualifier Qualifier;
			FInheritedDefinitions QualifiedInherited;
			const EMethodQualifier QualifierKind = GetMethodQualifier(Context, Candidate.Member, Qualifier);
			if (QualifierKind == EMethodQualifier::NotHandled)
			{
				Candidate.Kind = EOverrideCandidateKind::NotHandled;
				continue;
			}
			if (QualifierKind == EMethodQualifier::NeedsTypes)
			{
				// What the qualifier leaves of what the class inherits takes the type of the alias
				Candidate.Kind = EOverrideCandidateKind::InheritedNeedsTypes;
				continue;
			}
			if (QualifierKind == EMethodQualifier::Qualified)
			{
				EInherited QualifiedKind = EInherited::Known;
				if (!ListQualifiedInherited(Context, Project, Class, Qualifier, Result.Visible, false, QualifiedInherited, QualifiedKind))
				{
					// A new function
					continue;
				}
				if (QualifiedKind != EInherited::Known)
				{
					Candidate.Kind = QualifiedKind == EInherited::NeedsTypes ? EOverrideCandidateKind::InheritedNeedsTypes : EOverrideCandidateKind::NotHandled;
					continue;
				}
			}

			FInheritedDefinitions Accessible;
			if (!ListAccessible(Context, Project, QualifierKind == EMethodQualifier::Qualified ? QualifiedInherited : Inherited, Member.Scope, false, Accessible))
			{
				Candidate.Kind = EOverrideCandidateKind::NotHandled;
				continue;
			}
			Candidate.Accessible = TArray<TQueryHandle<FDefinition>>(Accessible);
			ChooseCandidate(Context, Project, Candidate);
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

EOverrideCandidateKind GetOverrideCandidate(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutOverridden)
{
	OutOverridden = TQueryHandle<FDefinition>();

	const FDefinition& Definition = *Member.Get();
	switch (GetInheritedNameKind(Context, Project, Definition))
	{
	case EClassDefinitionsKind::Found:
		return EOverrideCandidateKind::None;
	case EClassDefinitionsKind::SuperType:
	case EClassDefinitionsKind::Member:
		return EOverrideCandidateKind::NotHandled;
	case EClassDefinitionsKind::Override:
		break;
	}

	for (const FOverrideCandidate& Candidate : Context.Execute(OverrideCandidatesQuery, Project, Definition.Scope.Get()->Type, Definition.Name).Get()->Candidates)
	{
		if (Candidate.Member == Member)
		{
			OutOverridden = Candidate.Overridden;
			return Candidate.Kind;
		}
	}

	// A member TypeMembersQuery does not list
	return EOverrideCandidateKind::NotHandled;
}

bool GetBaseOverrideCandidate(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutBase, bool& OutNeedsTypes)
{
	// A candidate is a member of a class the member's class inherits from, and there is none in a ring of classes
	OutBase = Member;
	OutNeedsTypes = false;
	for (;;)
	{
		TQueryHandle<FDefinition> Overridden;
		switch (GetOverrideCandidate(Context, Project, OutBase, Overridden))
		{
		case EOverrideCandidateKind::None:
			return true;
		case EOverrideCandidateKind::Overrides:
			break;
		case EOverrideCandidateKind::NeedsTypes:
		case EOverrideCandidateKind::InheritedNeedsTypes:
			OutNeedsTypes = true;
			return false;
		case EOverrideCandidateKind::NotHandled:
			return false;
		}
		OutBase = Overridden;
	}
}

bool GetAccessibilityRoot(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutRoot)
{
	bool bNeedsTypes = false;
	if (GetBaseOverrideCandidate(Context, Project, Member, OutRoot, bNeedsTypes))
	{
		return true;
	}
	if (!bNeedsTypes)
	{
		return false;
	}

	// Interim: from the definition whose candidate needs types, by the links. It goes once such a candidate has an answer
	// that reads no type, and the access level is then of the candidates alone.
	const TQueryHandle<FDefinition> NeedsTypes = OutRoot;
	return GetBaseOverriddenDefinition(Context, Project, NeedsTypes, OutRoot);
}

void OverrideLinksQuery(IQueryContext& Context, TOutputHandle<FOverrideLinks> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class, uLang::CUTF8String Name)
{
	// As LinkClassOverrides (LSA:2459-2510) for the members of one name: LinkFunctionOverride and LinkDataDefinitionOverride,
	// of what OverrideCandidatesQuery says the class inherits of the name
	const FOverrideCandidates& Candidates = *Context.Execute(OverrideCandidatesQuery, Project, Class, Name).Get();

	FOverrideLinks Result;
	for (const FOverrideCandidate& Candidate : Candidates.Candidates)
	{
		Result.Links.Add(FOverrideLink{Candidate.Member});
	}
	if (Result.Links.IsEmpty() || Candidates.Visible.IsEmpty())
	{
		// Nothing inherited of the name, or a walk that is not handled
		for (int32 Index = 0; Index < Result.Links.Num(); ++Index)
		{
			if (Candidates.Candidates[Index].Kind != EOverrideCandidateKind::None)
			{
				Result.Links[Index].Kind = EOverrideLinkKind::NotHandled;
			}
		}
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	FOverrideLinker Linker{Context, Project, Result.Links[0].Member.Get()->Scope.Get()->Package, Class};

	// What a definition found before hides is of its link (Def.h:173-176, LegacySemanticScope.cpp:965): below a link that is
	// an error it is not what the candidates hide
	FInheritedDefinitions Inherited;
	const EInherited InheritedKind = ListInherited(Context, Project, Candidates.Visible, true, Inherited);

	for (int32 Index = 0; Index < Result.Links.Num(); ++Index)
	{
		const FOverrideCandidate& Candidate = Candidates.Candidates[Index];
		FOverrideLink& Link = Result.Links[Index];

		// Of a method with a qualifier on its name, what the qualifier leaves, by the links
		FQualifier Qualifier;
		FInheritedDefinitions QualifiedInherited;
		EInherited MemberInheritedKind = InheritedKind;
		const EMethodQualifier QualifierKind = Candidate.Kind != EOverrideCandidateKind::NotHandled ? GetMethodQualifierOfTypes(Context, Project, Link.Member, Qualifier) : EMethodQualifier::None;
		if (QualifierKind == EMethodQualifier::NotHandled)
		{
			// What the qualifier leaves is not known
			Link.Kind = EOverrideLinkKind::NotHandled;
			continue;
		}
		const bool bQualified = QualifierKind == EMethodQualifier::Qualified;
		if (bQualified && !ListQualifiedInherited(Context, Project, Class, Qualifier, Candidates.Visible, true, QualifiedInherited, MemberInheritedKind))
		{
			// A new function: the candidate is none
			continue;
		}

		FInheritedDefinitions Accessible;
		if (Candidate.Kind == EOverrideCandidateKind::NotHandled || MemberInheritedKind != EInherited::Known
			|| !ListAccessible(Context, Project, bQualified ? QualifiedInherited : Inherited, Link.Member.Get()->Scope, true, Accessible))
		{
			// The walk, what a definition of it hides, or whether the member can access one, is not known
			Link.Kind = EOverrideLinkKind::NotHandled;
			continue;
		}

		const int32 NumGlitches = Linker.Glitches.Glitches.Num();
		if (Link.Member.Get()->Kind == EDeclarationKind::Data)
		{
			Linker.LinkDataDefinitionOverride(Link, Accessible);
		}
		else
		{
			Linker.LinkFunctionOverride(Link, Accessible);
		}

		// A link made with no glitch is the candidate's, where the candidate is of the same definitions and of no type. Of a
		// function one is made and the other is not where its `override` is ErrSemantic_IncorrectOverride
		// (DetectIncorrectOverrideAttribute, which CheckDefinitionOverrides reports).
		if (Link.Kind != EOverrideLinkKind::NotHandled && Linker.Glitches.Glitches.Num() == NumGlitches
			&& (Candidate.Kind == EOverrideCandidateKind::None || Candidate.Kind == EOverrideCandidateKind::Overrides)
			&& TArray<TQueryHandle<FDefinition>>(Accessible) == Candidate.Accessible)
		{
			const bool bBothOrNeither = (Link.Kind == EOverrideLinkKind::Overrides) == (Candidate.Kind == EOverrideCandidateKind::Overrides);
			check(bBothOrNeither ? Link.Overridden == Candidate.Overridden : Link.Member.Get()->Kind == EDeclarationKind::Function);
		}
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Linker.Glitches));
}

TQueryHandle<FOverrideLinks> GetOverrideLinksOfName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member)
{
	const FDefinition& Definition = *Member.Get();
	if (GetInheritedNameKind(Context, Project, Definition) != EClassDefinitionsKind::Override)
	{
		return TQueryHandle<FOverrideLinks>();
	}
	return Context.Execute(OverrideLinksQuery, Project, Definition.Scope.Get()->Type, Definition.Name);
}

bool GetInheritedDefinitionsOfName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TArray<TQueryHandle<FDefinition>>& OutInherited)
{
	const FDefinition& Definition = *Member.Get();
	switch (GetInheritedNameKind(Context, Project, Definition))
	{
	case EClassDefinitionsKind::Found:
		return true;
	case EClassDefinitionsKind::SuperType:
	case EClassDefinitionsKind::Member:
		return false;
	case EClassDefinitionsKind::Override:
		break;
	}

	const FOverrideCandidates& Candidates = *Context.Execute(OverrideCandidatesQuery, Project, Definition.Scope.Get()->Type, Definition.Name).Get();
	if (Candidates.bWalkNotHandled)
	{
		return false;
	}

	// Of a method with a qualifier on its name, those the qualifier leaves
	FQualifier Qualifier;
	FInheritedDefinitions Inherited;
	EInherited InheritedKind = EInherited::NotHandled;
	switch (GetMethodQualifierOfTypes(Context, Project, Member, Qualifier))
	{
	case EMethodQualifier::None:
		InheritedKind = ListInherited(Context, Project, Candidates.Visible, true, Inherited);
		break;
	case EMethodQualifier::Qualified:
		if (!ListQualifiedInherited(Context, Project, Definition.Scope.Get()->Type, Qualifier, Candidates.Visible, true, Inherited, InheritedKind))
		{
			// The qualifier is the method's class: nothing it inherits is of it
			return true;
		}
		break;
	case EMethodQualifier::NeedsTypes:
	case EMethodQualifier::NotHandled:
		break;
	}
	if (InheritedKind != EInherited::Known)
	{
		return false;
	}
	OutInherited.Append(Inherited);
	return true;
}

EOverrideLinkKind GetOverriddenDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutOverridden)
{
	OutOverridden = TQueryHandle<FDefinition>();

	// No class the member's class inherits from has the name, through the super types of every version: no link is read
	const FDefinition& Definition = *Member.Get();
	switch (GetInheritedNameKind(Context, Project, Definition))
	{
	case EClassDefinitionsKind::Found:
		return EOverrideLinkKind::None;
	case EClassDefinitionsKind::SuperType:
	case EClassDefinitionsKind::Member:
		return EOverrideLinkKind::NotHandled;
	case EClassDefinitionsKind::Override:
		break;
	}

	for (const FOverrideLink& Link : Context.Execute(OverrideLinksQuery, Project, Definition.Scope.Get()->Type, Definition.Name).Get()->Links)
	{
		if (Link.Member == Member)
		{
			OutOverridden = Link.Overridden;
			return Link.Kind;
		}
	}

	// A member TypeMembersQuery does not list
	return EOverrideLinkKind::NotHandled;
}

bool GetBaseOverriddenDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutBase)
{
	// A link is to a member of a class the member's class inherits from, and no link is made in a ring of classes
	OutBase = Member;
	for (;;)
	{
		TQueryHandle<FDefinition> Overridden;
		switch (GetOverriddenDefinition(Context, Project, OutBase, Overridden))
		{
		case EOverrideLinkKind::None: return true;
		case EOverrideLinkKind::NotHandled: return false;
		case EOverrideLinkKind::Overrides: break;
		}
		OutBase = Overridden;
	}
}

bool IsAccessibilityRootLinked(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member)
{
	TQueryHandle<FDefinition> Root;
	TQueryHandle<FDefinition> Base;
	return GetAccessibilityRoot(Context, Project, Member, Root) && GetBaseOverriddenDefinition(Context, Project, Member, Base) && Base == Root;
}

EAccessible IsInheritedAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Inherited, const TQueryHandle<FScope>& Scope)
{
	TQueryHandle<FDefinition> Root;
	TQueryHandle<FDefinition> Base;
	if (!GetAccessibilityRoot(Context, Project, Inherited, Root) || !GetBaseOverriddenDefinition(Context, Project, Inherited, Base))
	{
		// TODO: a candidate or a link that is not handled (OverrideCandidatesQuery, OverrideLinksQuery)
		return EAccessible::NotHandled;
	}
	const EAccessible Accessible = IsAccessibleFrom(Context, Project, Inherited, Scope);
	if (Root == Base)
	{
		return Accessible;
	}

	TQueryHandle<FDefinition> BaseRoot;
	if (!GetAccessibilityRoot(Context, Project, Base, BaseRoot) || BaseRoot != Base)
	{
		// TODO: a first definition by the links that overrides one by its candidate, as one whose link is an error: the
		// legacy compiler tests its own level, which DefinitionAccessLevelQuery does not give
		return EAccessible::NotHandled;
	}

	// TODO: a method that is linked with no `override` and whose level is not that of what it is linked to: the level, and
	// so every access test of it, is to be of the first definition by the links
	return IsAccessibleFrom(Context, Project, Base, Scope) == Accessible ? Accessible : EAccessible::NotHandled;
}

ESpecifier HasPredictsAttribute(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Data)
{
	TQueryHandle<FDefinition> Base;
	if (!GetBaseOverriddenDefinition(Context, Project, Data, Base))
	{
		// TODO: a link that is not handled (OverrideLinksQuery)
		return ESpecifier::NotHandled;
	}
	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Base).Get();
	return Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, Context.Execute(BuiltInTableQuery).Get()->PredictsClass);
}

bool TryMarkOverriddenDefinitionsVisited(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, TArray<TQueryHandle<FDefinition>>& Visited,
	bool& OutNotHandled)
{
	return TryMarkVisited(Definition, Visited, [&Context, &Project, &OutNotHandled](const TQueryHandle<FDefinition>& Overridden)
	{
		TQueryHandle<FDefinition> Next;
		if (GetOverriddenDefinition(Context, Project, Overridden, Next) == EOverrideLinkKind::NotHandled)
		{
			OutNotHandled = true;
		}
		return Next;
	});
}
