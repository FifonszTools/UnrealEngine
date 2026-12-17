// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/OverrideValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/DataAccessorQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/EffectSet.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/PackageRole.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - the checks of a class and of an interface over a data member: `override` with nothing inherited, an inherited member
//     with no `override`, and a data member of an interface that has `override` or overrides one
// 3 - an attribute of a `var` whose class is a class of the source that is no subclass of `scoped` is no level
// 4 - a member with no `@available` of its own that overrides one available from a later version than it is (3703); the
//     3593 and 3523 of `override` on a method with a qualifier on its name read what the qualifier leaves of what the class
//     inherits
// 5 - reports what a member overrides that is deprecated, discontinued or experimental, and a function it overrides that
//     is not accessible or of a package its package does not depend on
// 6 - reports the override of a data member with accessors, and of a function that is an accessor of a `var`
// 7 - an accessor of a `var` is one of the number of parameters a level of its type requires
// 8 - an attribute that is a call is no `available`
// 9 - reports a `predicts` function of a package that cannot access `epic_internal` that overrides a member of the class
//     of a parametric type or a function with a type variable (3502)
static constexpr uint32 GOverrideValidationQueryVersion = 9;

static void RegisterOverrideValidationQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&OverrideValidationQuery, "OverrideValidationQuery")
		.AddVersion(GOverrideValidationQueryVersion);
	AddAccessLevelAnalysis(Registration);
	AddIdentifierLookup(Registration);
	AddDefinitionUseChecks(Registration);
	AddAvailableWords(Registration);

	// For GetFunctionDefinitionEffects
	AddFunctionSignatureAnalysis(Registration);
}
static const FQueryRegistrar GOverrideValidationQueriesRegistrar(&RegisterOverrideValidationQueries);

namespace
{
struct FOverrideValidation
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const TQueryHandle<FDefinition>& Definition;
	const FDefinition& Self;
	const FBuiltInTable& Table;
	const FDefinitionAttributes& Attributes;

	FGlitchList Glitches;

	// Something a check reads is not handled: that check reports nothing
	bool bNotHandled = false;

	// As AppendGlitch on the definition's GetAstNode()
	void Report(VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message)
	{
		ReportGlitch(Glitches, *Self.Node.Get(), Id, MoveTemp(Message));
	}

	// The definition as a use of what it overrides, from the scope it is written in
	FDefinitionUse MakeUse()
	{
		FDefinitionUse Use{Context, Project, Self.Scope, &Glitches};
		Use.EnclosingDefinitions.Add(Definition);
		return Use;
	}

	// As CAttributable::HasAttributeClass of the definition
	ESpecifier HasAttribute(const TQueryHandle<FBuiltInDefinition>& Class) const
	{
		return Attributes.bNotHandled ? ESpecifier::NotHandled : HasAttributeClass(Attributes.Attributes, Class);
	}

	// Of a function or data
	void Validate()
	{
		if (Self.Kind == EDeclarationKind::Data)
		{
			ValidateDataMember();
		}

		TQueryHandle<FDefinition> Overridden;
		const EOverrideLinkKind Link = GetOverriddenDefinition(Context, Project, Definition, Overridden);
		if (Link == EOverrideLinkKind::NotHandled)
		{
			// TODO: a link that is not handled (OverrideLinksQuery)
			bNotHandled = true;
			return;
		}

		const bool bOverrides = Link == EOverrideLinkKind::Overrides;
		if (Self.Kind == EDeclarationKind::Function)
		{
			DetectIncorrectOverrideAttribute(Overridden);
			ValidatePredictsOverride(Overridden);
		}
		if (!bOverrides)
		{
			return;
		}

		RequireOverrideDoesntChangeAccessLevel();
		DetectAvailableOverride(Overridden);
		if (Self.Kind == EDeclarationKind::Data)
		{
			ValidateDataOverride();
		}
		RequireOverrideDoesntChangeDeprecation();
		ValidateExperimentalAttribute();

		// As ValidateDefinitionUseOrOverride of the first definition of the chain it overrides (LSA:9923-9926, 22333-22335)
		TQueryHandle<FDefinition> Base;
		if (!IsAccessibilityRootLinked(Context, Project, Definition))
		{
			// TODO: a member whose first definition by its links, which the legacy compiler reads the markers of, is not the
			// one by its candidates (IsAccessibilityRootLinked)
			bNotHandled = true;
		}
		else if (!GetBaseOverriddenDefinition(Context, Project, Definition, Base) || !ValidateDefinitionUseOrOverride(MakeUse(), *Self.Node.Get(), Base, Definition))
		{
			bNotHandled = true;
		}
	}

	// As the test of the Deferred_ValidateAttributes task of AnalyzeFunctionDefinition, of a function whose effects have no
	// `dictates` in a package that cannot access `epic_internal` (LSA:10600-10622): no definition up its chain of overrides
	// is a member of the class of a parametric type or has a type variable. Overridden: what the function's link says it
	// overrides, null if nothing.
	void ValidatePredictsOverride(TQueryHandle<FDefinition> Overridden)
	{
		if (Overridden.Identity.IsZero() || CanAccessEpicInternal(Context, Self.Scope))
		{
			return;
		}
		const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Self.Node.Get());
		const VerseInc::CExprInvocation* Invocation = Self.bLive ? nullptr : GetFunctionInvocation(DefinitionNode);
		if (Invocation == nullptr || !Invocation->GetCallee() || Invocation->GetCallee()->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// TODO: a live function, and one whose callee is no identifier
			bNotHandled = true;
			return;
		}
		if (GetFunctionDefinitionEffects(Context, *Self.Scope.Get(), Table, DefinitionNode, *Invocation, nullptr).Effects[EVerseEffect::Dictates])
		{
			return;
		}

		// A definition of the source is its own prototype
		while (!Overridden.Identity.IsZero())
		{
			const FDefinition& Prototype = *Overridden.Get();
			bool bParametric = false;
			if (IsBuiltIn(Prototype) || !IsDirectMemberOfParametricClass(Context, Project, Prototype, bParametric))
			{
				// TODO: a built-in function, and a class whose signature is not handled
				bNotHandled = true;
				return;
			}
			if (!bParametric)
			{
				const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Overridden).Get();
				if (Signature.Kind != EFunctionSignatureKind::HasSignature)
				{
					bNotHandled = true;
					return;
				}
				bParametric = Signature.PositiveType.Get()->TypeVariables.Num() > 0;
			}
			if (bParametric)
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "<predicts> overrides of parametric members are not supported.");
				return;
			}

			TQueryHandle<FDefinition> Next;
			if (GetOverriddenDefinition(Context, Project, Overridden, Next) == EOverrideLinkKind::NotHandled)
			{
				bNotHandled = true;
				return;
			}
			Overridden = Next;
		}
	}

	// As FindInstanceMember with the origin Inherited (LSA:1650, 6438-6442): what the class inherits of the name, none of a
	// function of a module and of a class whose classes have none of the name its package sees. Those the class can access
	// are in OutAccessible, the others counted. False where either is not handled.
	bool FindInheritedMembers(TArray<TQueryHandle<FDefinition>>& OutAccessible, int32& OutNumInaccessible)
	{
		TArray<TQueryHandle<FDefinition>> Inherited;
		if (!GetInheritedDefinitionsOfName(Context, Project, Definition, Inherited))
		{
			// TODO: what the class inherits of the name where the walk or a link on it is not handled (OverrideCandidatesQuery,
			// OverrideLinksQuery)
			return false;
		}

		OutNumInaccessible = 0;
		for (const TQueryHandle<FDefinition>& InheritedDefinition : Inherited)
		{
			switch (IsInheritedAccessibleFrom(Context, Project, InheritedDefinition, Self.Scope))
			{
			case EAccessible::Yes:
				OutAccessible.Add(InheritedDefinition);
				break;
			case EAccessible::No:
				++OutNumInaccessible;
				break;
			case EAccessible::NotHandled:
				return false;
			}
		}
		return true;
	}

	// As DetectIncorrectOverrideAttribute (LSA:1642-1676), which the Deferred_ValidateAttributes task of a function calls
	// (LSA:10264). Overridden: what the function's link says it overrides, null if nothing.
	void DetectIncorrectOverrideAttribute(const TQueryHandle<FDefinition>& Overridden)
	{
		const bool bOverrides = !Overridden.Identity.IsZero();
		const ESpecifier Override = HasAttribute(Table.OverrideClass);
		if (Override == ESpecifier::NotHandled)
		{
			// TODO: an attribute that is not handled (DefinitionAttributesQuery) may be `override`
			bNotHandled = true;
			return;
		}

		const bool bHasOverride = Override == ESpecifier::Yes;
		if (bHasOverride && !bOverrides)
		{
			// A qualifier on the name leaves only what the named class gives (GetInheritedDefinitionsOfName)
			TArray<TQueryHandle<FDefinition>> Accessible;
			int32 NumInaccessibleMembers = 0;
			if (!FindInheritedMembers(Accessible, NumInaccessibleMembers))
			{
				bNotHandled = true;
				return;
			}
			if (NumInaccessibleMembers > 0)
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_Inaccessible, uLang::CUTF8String("definition %s cannot override an inaccessible parent definition", Self.Name.AsCString()));
				return;
			}
		}

		if (bHasOverride != bOverrides)
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_IncorrectOverride,
				uLang::CUTF8String(bOverrides ? "Function %s overrides a superclass function but has no <override> attribute"
					: "Function %s has an <override> attribute, but could not find a parent function to override.",
					GetQualifiedName(Self).AsCString()));
			return;
		}

		// What it overrides is visible to it (LSA:1678-1685): the legacy compiler tests the first definition by the links
		if (bOverrides)
		{
			const EAccessible Accessible = IsInheritedAccessibleFrom(Context, Project, Overridden, Self.Scope);
			if (Accessible == EAccessible::NotHandled || (Accessible == EAccessible::No && !IsAccessibilityRootLinked(Context, Project, Overridden)))
			{
				// TODO: what it overrides where the access test of its first definition by the links and by the candidates is
				// not one answer (IsInheritedAccessibleFrom), and the level a 3593 names where the two are not one definition
				bNotHandled = true;
				return;
			}
			if (!RequireAccessible(MakeUse(), *Self.Node.Get(), Overridden))
			{
				bNotHandled = true;
				return;
			}
		}

		// "This function is explicitly new in this scope, it can't override anything" (LSA:1687-1702) is never reached: a
		// method whose qualifier is its class has no link, and with `override` it has returned (LSA:1662-1675)

		// if the function is a getter or a setter of some class field, it's not allowed to be overridden (LSA:1705-1712)
		if (bHasOverride && bOverrides && !IsBuiltIn(*Overridden.Get()))
		{
			switch (Context.Execute(AccessorOfClassVarQuery, Project, Overridden).Get()->Kind)
			{
			case EAccessorOfClassVar::Yes:
				Report(VerseLegacy::EDiagnostic::ErrSemantic_IncorrectOverride, "This function is used as an accessor of a class var. It cannot be overridden.");
				break;
			case EAccessorOfClassVar::NotHandled:
				bNotHandled = true;
				break;
			case EAccessorOfClassVar::No:
			default:
				break;
			}
		}
	}

	// As the checks of AnalyzeClass over the data members of a class (LSA:6435-6493) and of an interface (LSA:6668-6691). A
	// struct has none.
	void ValidateDataMember()
	{
		const TQueryHandle<FDefinition>& Class = Self.Scope.Get()->Type;
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (Class.Identity.IsZero() || GetClassMacroCall(Context, *Class.Get(), ClassKind) == nullptr || ClassKind == EClassDefinitionKind::Struct)
		{
			return;
		}

		const ESpecifier Override = HasAttribute(Table.OverrideClass);
		if (Override == ESpecifier::NotHandled)
		{
			// TODO: an attribute that is not handled (DefinitionAttributesQuery) may be `override`
			bNotHandled = true;
			return;
		}

		if (ClassKind == EClassDefinitionKind::Interface)
		{
			ValidateInterfaceDataMember(Override == ESpecifier::Yes);
		}
		else
		{
			ValidateClassDataMember(Override == ESpecifier::Yes);
		}
	}

	// "Ensure no inherited data members are shadowed." (LSA:6435-6493)
	void ValidateClassDataMember(bool bHasOverride)
	{
		TArray<TQueryHandle<FDefinition>> OverriddenMembers;
		int32 NumInaccessibleMembers = 0;
		if (!FindInheritedMembers(OverriddenMembers, NumInaccessibleMembers))
		{
			bNotHandled = true;
			return;
		}

		if (OverriddenMembers.IsEmpty())
		{
			// "if we are not overriding a member, we shouldn't have the <override> attribute on ourselves"
			if (bHasOverride && NumInaccessibleMembers > 0)
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_Inaccessible, uLang::CUTF8String("definition %s cannot override an inaccessible parent definition", Self.Name.AsCString()));
			}
			else if (bHasOverride)
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_IncorrectOverride,
					uLang::CUTF8String("Instance data member `%s` is marked with the <override> specifier, but it doesn't override anything", GetQualifiedName(Self).AsCString()));
			}
			return;
		}

		const FDefinition& OverriddenMember = *OverriddenMembers[0].Get();
		if (!bHasOverride)
		{
			// The name of the scope the inherited member is in: of a class or an interface of the source its name
			const TQueryHandle<FScope>& OverriddenScope = OverriddenMember.Scope;
			if (OverriddenScope.Identity.IsZero() || OverriddenScope.Get()->Type.Identity.IsZero() || OverriddenScope.Get()->Type.Get()->Kind == EDeclarationKind::Function)
			{
				// TODO: GetScopeName of a built-in class and of the class of a parametric type
				bNotHandled = true;
			}
			else
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousDefinition,
					uLang::CUTF8String("Instance data member `%s` is already defined in `%s`, did you mean to add the <override> specifier?", GetQualifiedName(Self).AsCString(),
						OverriddenScope.Get()->Type.Get()->Name.AsCString()));
			}
		}

		// glitch if the data member is overriding a data member that has custom accessors (LSA:6480-6492)
		if (!IsBuiltIn(OverriddenMember))
		{
			const EDataAccessorsKind Accessors = GetDataAccessorsKind(Context, Project, OverriddenMembers[0]);
			if (Accessors == EDataAccessorsKind::NotHandled)
			{
				bNotHandled = true;
			}
			else if (Accessors == EDataAccessorsKind::Valid)
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_IncorrectOverride,
					uLang::CUTF8String("Data member `%s` cannot be overridden because it has the <getter(...)> and <setter(...)> attributes.", GetQualifiedName(Self).AsCString()));
			}
		}
	}

	// The data members of an interface (LSA:6668-6691)
	void ValidateInterfaceDataMember(bool bHasOverride)
	{
		// "glitch if the data member tries to override"
		if (bHasOverride)
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_IncorrectOverride, uLang::CUTF8String("Instance data member cannot use <override>: `%s`", GetQualifiedName(Self).AsCString()));
		}

		// "Verify that there is no overridden definition"
		TQueryHandle<FDefinition> Overridden;
		switch (GetOverriddenDefinition(Context, Project, Definition, Overridden))
		{
		case EOverrideLinkKind::None:
			break;
		case EOverrideLinkKind::Overrides:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_AmbiguousDefinition,
				uLang::CUTF8String("Interface data member `%s` is already defined in `%s`, and <override> of data members is not allowed in interfaces",
					GetQualifiedName(Self).AsCString(), GetQualifiedName(*Overridden.Get()).AsCString()));
			break;
		case EOverrideLinkKind::NotHandled:
			// TODO: a link that is not handled (OverrideLinksQuery)
			bNotHandled = true;
			break;
		}
	}

	// Whether each of Written that is the name of a built-in access class means that class where it is looked up, as the
	// attributes of a definition's name and of its `var` are. The queries that say a level take such a name as the class
	// with no lookup, and the legacy compiler analyzes it as any use (LSA:11016-11067): with a definition of the source of
	// that name in reach it is ambiguous, and no level.
	bool MeanAccessSpecifierClasses(TConstArrayView<FDefinitionAttribute> Written, FLookupNameFunction LookupNameFunction)
	{
		if (LookupNameFunction == nullptr)
		{
			return false;
		}

		const TQueryHandle<FScope> Scope = GetAttributeScope(Context, Self.Scope);
		for (const FDefinitionAttribute& Attribute : Written)
		{
			const VerseInc::CExpressionBase* Expression = SAstNodeRef{Self.Node.Member, Attribute.Node}.Get();
			if (Expression == nullptr
				|| (!Attribute.bScoped && FindAccessSpecifierClass(Table, *Expression) != nullptr && !MeansAccessSpecifierClass(Context, Scope, *Expression, LookupNameFunction)))
			{
				return false;
			}
		}
		return true;
	}

	// As DeferredRequireOverrideDoesntChangeAccessLevel (LSA:2131-2156) of a member whose link is made: the link is to a
	// definition the member can access
	void RequireOverrideDoesntChangeAccessLevel()
	{
		// As SelfAccessLevel: of a member that overrides one, whether a level is stated is of its own access attributes
		const FDefinitionAccessLevel& Level = *Context.Execute(DefinitionAccessLevelQuery, Project, Definition).Get();
		if (Level.Kind == EDefinitionAccessLevelKind::NotHandled)
		{
			// TODO: a level that is not handled, the member's or that of the first definition of its chain
			// (DefinitionAccessLevelQuery)
			bNotHandled = true;
			return;
		}
		if (!Level.bStated)
		{
			return;
		}
		if (Attributes.bNotHandled || !MeanAccessSpecifierClasses(Attributes.Attributes, GetAccessAttributes(Context, Definition).LookupNameFunction))
		{
			// TODO: the name of a level that means another definition, or more than one (MeansAccessSpecifierClass)
			bNotHandled = true;
			return;
		}
		Report(VerseLegacy::EDiagnostic::ErrSemantic_OverrideCantChangeAccessLevel,
			uLang::CUTF8String("Overridden definition %s cannot specify an accessibility level because it inherits accessibility from its parent definition", Self.Name.AsCString()));
	}

	// As the Deferred_ValidateAttributes task of AnalyzeDataDefinition of data that overrides (LSA:22333-22357)
	void ValidateDataOverride()
	{
		if (Self.bVar)
		{
			ValidateVarAccessLevel();
		}

		// As SelfHasPredictsAttribute and SelfHasPredictsExternAttribute: a definition of the source is its own prototype
		switch (HasAttribute(Table.PredictsClass))
		{
		case ESpecifier::Yes:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_IncorrectOverride,
				uLang::CUTF8String("Overriding data member %s cannot specify <predicts>. <predicts> is inherited from the data member it overrides.", Self.Name.AsCString()));
			break;
		case ESpecifier::No:
			break;
		case ESpecifier::NotHandled:
			bNotHandled = true;
			break;
		}
		switch (HasAttribute(Table.AttributeClasses.PredictsExternClass))
		{
		case ESpecifier::Yes:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_IncorrectOverride,
				uLang::CUTF8String("Overriding data member %s cannot specify @predicts_extern. @predicts_extern is inherited from the data member it overrides.",
					Self.Name.AsCString()));
			break;
		case ESpecifier::No:
			break;
		case ESpecifier::NotHandled:
			bNotHandled = true;
			break;
		}
	}

	// As SelfVarAccessLevel (LSA:22337-22342): a level any attribute of the `var` says by its class
	void ValidateVarAccessLevel()
	{
		if (Attributes.bNotHandled)
		{
			bNotHandled = true;
			return;
		}

		const FDefinitionAccessLevel VarLevel = GetAttributesAccessLevel(Context, Project, Attributes.VarAttributes, *Self.Scope.Get(), false);
		if (VarLevel.Kind == EDefinitionAccessLevelKind::NotHandled)
		{
			// TODO: an attribute of the `var` whose class is not handled, or is a subclass of `scoped` (GetAttributesAccessLevel)
			bNotHandled = true;
			return;
		}
		if (!VarLevel.bStated)
		{
			return;
		}
		if (!MeanAccessSpecifierClasses(Attributes.VarAttributes, &LookupName))
		{
			// TODO: the name of a level that means another definition, or more than one (MeansAccessSpecifierClass)
			bNotHandled = true;
			return;
		}
		Report(VerseLegacy::EDiagnostic::ErrSemantic_OverrideCantChangeAccessLevel,
			uLang::CUTF8String("Overridden var %s cannot specify an access level. Access levels are inherited from the parent definition.", Self.Name.AsCString()));
	}

	// As DeferredRequireOverrideDoesntChangeDeprecation (LSA:2111-2129), which a link that is made calls (LSA:2309, 2426)
	void RequireOverrideDoesntChangeDeprecation()
	{
		const ESpecifier Deprecated = HasAttribute(Table.DeprecatedClass);
		if (Deprecated == ESpecifier::No)
		{
			return;
		}

		const TQueryHandle<FDesugaredPackage>& Package = Self.Scope.Get()->Package;
		if (Package.Identity.IsZero() || Package.Get()->Settings.Get()->Settings._Role == VerseLegacy::ExternalPackageRole)
		{
			return;
		}

		TQueryHandle<FDefinition> Base;
		if (Deprecated == ESpecifier::NotHandled || !GetBaseOverriddenDefinition(Context, Project, Definition, Base))
		{
			// TODO: an attribute that is not handled (DefinitionAttributesQuery) may be `deprecated`, as one with a message
			bNotHandled = true;
			return;
		}
		Report(VerseLegacy::EDiagnostic::ErrSemantic_OverrideCantChangeDeprecation,
			uLang::CUTF8String("Overridden definition %s cannot be marked @deprecated because it inherits deprecation from the definition it overrides, %s.",
				GetQualifiedName(Self).AsCString(), GetQualifiedName(*Base.Get()).AsCString()));
	}

	// As ValidateExperimentalAttribute of a definition that overrides one (LSA:13493-13498)
	void ValidateExperimentalAttribute()
	{
		switch (HasAttribute(Table.ExperimentalClass))
		{
		case ESpecifier::Yes:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute, "The @experimental attribute cannot be used on overrides.");
			break;
		case ESpecifier::No:
			break;
		case ESpecifier::NotHandled:
			bNotHandled = true;
			break;
		}
	}

	// As DetectAvailableOverrides (LSA:1557-1596) of one definition of the class, which the Deferred_FinalValidation task of
	// AnalyzeClass calls of a class or an interface (LSA:6366-6371). Overridden: what the member's link is to.
	void DetectAvailableOverride(const TQueryHandle<FDefinition>& Overridden)
	{
		const TQueryHandle<FDefinition>& Class = Self.Scope.Get()->Type;
		const TQueryHandle<FDesugaredPackage>& Package = Self.Scope.Get()->Package;
		if (Class.Identity.IsZero() || Package.Identity.IsZero() || !VerseLegacy::IsAPIScope(Package.Get()->Settings.Get()->Settings._VerseScope))
		{
			return;
		}
		FAccessibilityScope ClassAccessibility;
		if (!GetAccessibilityScope(Context, Project, Class, ClassAccessibility))
		{
			// TODO: an accessibility scope that is not handled (GetAccessibilityScope)
			bNotHandled = true;
			return;
		}
		if (!ClassAccessibility.IsVisibleInDigest(/*bEpicInternal =*/false))
		{
			return;
		}

		if (!IsAvailableVersionByName(Context, Project, Definition) || !IsAvailableVersionByName(Context, Project, Overridden))
		{
			// TODO: a version read by the name `available` that may not be the one the legacy compiler has, which matches an
			// analyzed attribute by its class (IsAvailableVersionByName)
			bNotHandled = true;
			return;
		}
		if (GetOwnAvailableVersion(Context, Definition).bHasVersion)
		{
			return;
		}
		FAccessibilityScope Accessibility;
		if (!IsAccessibilityRootLinked(Context, Project, Definition) || !GetAccessibilityScope(Context, Project, Definition, Accessibility))
		{
			// TODO: GetAccessibilityScope(*Definition) (LSA:1569) is of the first definition by the links, and the scope here is
			// of the first by the candidates: a method linked with no `override`; an accessibility scope that is not handled
			bNotHandled = true;
			return;
		}
		if (!Accessibility.IsVisibleInDigest(/*bEpicInternal =*/false))
		{
			return;
		}

		const FAvailableVersion& OverrideLookupVersion = *Context.Execute(DefinitionAvailableVersionQuery, Project, Definition).Get();
		const FAvailableVersion& OverriddenLookupVersion = *Context.Execute(DefinitionAvailableVersionQuery, Project, Overridden).Get();
		const unsigned long long OverrideVersion = OverrideLookupVersion.bHasVersion ? OverrideLookupVersion.Version : 0;
		const unsigned long long OverriddenVersion = OverriddenLookupVersion.bHasVersion ? OverriddenLookupVersion.Version : 0;
		if (OverriddenVersion <= OverrideVersion)
		{
			return;
		}

		// As Overridden->_EnclosingScope.ScopeAsDefinition(): the class it is a member of
		const TQueryHandle<FScope>& OverriddenScope = Overridden.Get()->Scope;
		const TQueryHandle<FDefinition> OverriddenOwner = OverriddenScope.Identity.IsZero() ? TQueryHandle<FDefinition>() : OverriddenScope.Get()->Type;
		uLang::CUTF8String ClassName;
		uLang::CUTF8String OwnerName("its super type");
		if (!GetClassName(Context, Project, Class, ClassName) || (!OverriddenOwner.Identity.IsZero() && !GetClassName(Context, Project, OverriddenOwner, OwnerName)))
		{
			// TODO: the name of a parametric type whose signature is not handled (GetClassName)
			bNotHandled = true;
			return;
		}
		const uLang::CUTF8String TypeGate = OverrideVersion ? uLang::CUTF8String("from version (%llu.%02llu)", OverrideVersion / 100, OverrideVersion % 100)
			: uLang::CUTF8String("in every version");
		Report(VerseLegacy::EDiagnostic::ErrSemantic_AvailableOverrideEarlierThanOverridden,
			uLang::CUTF8String("`%s` overrides a member of `%s` that is gated at version (%llu.%02llu), but `%s` is available %s, so older uploads reach the override through `%s`. "
							   "Give the override an @available attribute with the gate version from which it may be reached, or gate `%s` to the same version.",
				Self.Name.AsCString(), OwnerName.AsCString(), OverriddenVersion / 100, OverriddenVersion % 100, ClassName.AsCString(), TypeGate.AsCString(), ClassName.AsCString(),
				ClassName.AsCString()));
	}
};
} // namespace

void OverrideValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Self = *Definition.Get();
	check(IsSourceMember(Self));

	FDefinitionValidation Result;
	if (Self.Kind != EDeclarationKind::Function && Self.Kind != EDeclarationKind::Data)
	{
		// No other definition overrides one
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	FOverrideValidation Validation{Context, Project, Definition, Self, *Context.Execute(BuiltInTableQuery).Get(), *Context.Execute(DefinitionAttributesQuery, Project, Definition).Get()};
	Validation.Validate();
	Result.bNotHandled = Validation.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Validation.Glitches));
}
