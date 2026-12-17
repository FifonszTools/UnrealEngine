// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/UseValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AttributeValidationQueries.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UnknownIdentifierAnalysis.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - a super type that is a built-in class is handled, as SuperTypesQuery has it, and `(local:)` on a name in a type is
//     no name that is checked; not handled where a parameter has a default and where ModuleAliasQuery is not handled
// 3 - the names of the value domain of a variant of a union
// 4 - a function with a parameter that has a default is handled: the analysis of the default checks its uses
// 5 - reports a qualifier of a definition, and an entry of the `scoped{..}` of a scoped level, that is a name nothing is
//     found of
// 6 - the names of the entries of the `scoped{..}` of a scoped level
// 7 - `(local:)` on a parameter names no definition, as on a function
static constexpr uint32 GDefinitionUseValidationQueryVersion = 7;

// 1 - initial version
// 2 - reports a name of the operand that nothing is found of
// 3 - a `using` with attributes is checked: one whose `@deprecated` acknowledges its module warns of no deprecated
//     definition. Its arguments are the project and the definition of the `using`.
// 4 - a `using` in a package with a compat constraint root is checked
// 5 - reports `(local:)` on a name of the operand, of which nothing else is checked
// 6 - an operand made of literals and of operators that mean built-in functions alone has no name to check
static constexpr uint32 GUsingUseValidationQueryVersion = 6;

static void RegisterUseValidationQueries(IQuerySession& Session)
{
	AddTypeExpressionAnalysis(Session.RegisterQuery(&DefinitionUseValidationQuery, "DefinitionUseValidationQuery")
			.AddVersion(GDefinitionUseValidationQueryVersion));

	FQueryRegistration& Using = Session.RegisterQuery(&UsingUseValidationQuery, "UsingUseValidationQuery")
		.AddVersion(GUsingUseValidationQueryVersion);
	AddUsingAnalysis(Using);
	AddIdentifierLookup(Using);
	AddAccessLevelAnalysis(Using);
	AddDefinitionUseChecks(Using);
	AddUnknownIdentifierAnalysis(Using);
}
static const FQueryRegistrar GUseValidationQueriesRegistrar(&RegisterUseValidationQueries);

namespace
{
struct FDefinitionUseValidation
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const TQueryHandle<FDefinition>& Definition;
	const FDefinition& Declaration;

	FGlitchList Glitches;
	bool bNotHandled = false;

	// A use in what the definition declares: the definition is around it (_Context._EnclosingDefinitions, LSA:5477, 9862,
	// 21698, 22709, 22826)
	FDefinitionUse MakeUse()
	{
		FDefinitionUse Use{Context, Project, Declaration.Scope, &Glitches};
		Use.EnclosingDefinitions.Add(Definition);
		return Use;
	}

	// Scope with every name checked as Use. What the analysis itself reports is of the query that answers the expression.
	static void CheckNames(FTypeExpressionScope& Scope, const FDefinitionUse& Use)
	{
		Scope.Glitches = nullptr;
		Scope.UseChecks = &Use;
	}

	void ValidateTypeExpression(const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Expression)
	{
		FTypeExpression Type;
		AnalyzeTypeExpression(Context, Project, Scope, Expression, Type);
		if (Type.Kind == ETypeExpressionKind::NotHandled)
		{
			bNotHandled = true;
		}
	}

	// Expression, which TypeExpressionQuery answers of the definition
	void ValidateMemberTypeExpression(const VerseInc::CExpressionBase& Expression)
	{
		const FDefinitionUse Use = MakeUse();
		FFunctionState ClassFunction;
		FTypeExpressionScope Scope;
		if (!GetMemberScope(Context, Project, Declaration.Scope, MakeAstNodeRef(Declaration.Node, Expression), ClassFunction, Scope))
		{
			bNotHandled = true;
			return;
		}
		CheckNames(Scope, Use);
		ValidateTypeExpression(Scope, Expression);
	}

	// As UnionVariantTypeQuery: the value domain, which the union is around (_Context._EnclosingDefinitions, LSA:7125-7126),
	// as the scope of the use says
	void ValidateVariant()
	{
		const FDefinitionUse Use{Context, Project, Declaration.Scope, &Glitches};
		const VerseInc::CExpressionBase& ValueDomain = *static_cast<const VerseInc::CExprDefinition&>(*Declaration.Node.Get()).ValueDomain();
		FFunctionState ClassFunction;
		FTypeExpressionScope Scope;
		if (!GetMemberScope(Context, Project, Declaration.Scope, MakeAstNodeRef(Declaration.Node, ValueDomain), ClassFunction, Scope))
		{
			bNotHandled = true;
			return;
		}
		CheckNames(Scope, Use);
		ValidateTypeExpression(Scope, ValueDomain);
	}

	// As FunctionSignatureQuery
	void ValidateSignature()
	{
		const FDefinitionUse Use = MakeUse();
		FFunctionState ClassFunction;
		FTypeExpressionScope Scope;
		FFunctionSignature Signature;
		const VerseInc::CExprDefinition& Function = static_cast<const VerseInc::CExprDefinition&>(*Declaration.Node.Get());
		if (GetMemberScope(Context, Project, Declaration.Scope, Declaration.Node, ClassFunction, Scope))
		{
			CheckNames(Scope, Use);
			AnalyzeFunctionSignature(Context, Project, Scope, Function, Definition, Signature);
		}
		if (Signature.Kind != EFunctionSignatureKind::HasSignature)
		{
			bNotHandled = true;
		}
	}

	// As the loop of SuperTypesQuery
	void ValidateSuperTypes(const VerseInc::CExprMacroCall& MacroCall)
	{
		const FDefinitionUse Use = MakeUse();
		FFunctionState Function;
		FTypeExpressionScope Scope;
		if (!GetSuperTypeScope(Context, Project, Definition, Function, Scope))
		{
			bNotHandled = true;
			return;
		}
		CheckNames(Scope, Use);
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperTypeAst : MacroCall.Clauses()[0].Exprs())
		{
			FTypeExpression SuperType;
			AnalyzeSuperTypeExpression(Context, Project, Scope, *SuperTypeAst, SuperType);
			if (SuperType.Kind == ETypeExpressionKind::NotHandled)
			{
				bNotHandled = true;
			}
		}
	}

	// As ResolvePathToModule where AnalyzeImport calls it (LSA:7569, 22835)
	void ValidateModuleAlias()
	{
		const FModuleReference Alias = *Context.Execute(ModuleAliasQuery, Definition).Get();
		if (Alias.Kind != EModuleReferenceKind::Module)
		{
			// No module is no use; one that is not handled is not known
			bNotHandled = bNotHandled || Alias.Kind == EModuleReferenceKind::NotHandled;
			return;
		}
		const TQueryHandle<FModuleParts>& Module = Alias.Module;
		const TQueryHandle<FDefinition> ModuleDefinition = Context.Execute(ModuleDefinitionQuery, Module.Get()->Project, Module.Get()->Root, Module.Get()->Path);
		const VerseInc::CExpressionBase& Value = *static_cast<const VerseInc::CExprDefinition&>(*Declaration.Node.Get()).Value();
		const VerseInc::CExpressionBase& Path = *static_cast<const VerseInc::CExprInvocation&>(Value).GetArgument();
		if (!ValidateDefinitionUseOrOverride(MakeUse(), Path, ModuleDefinition))
		{
			bNotHandled = true;
		}
	}

	void ValidateQualifier()
	{
		const FDefinitionQualifier Qualifier = AnalyzeDefinitionQualifier(Context, Definition);
		if (!Qualifier.bNamesLookedUp)
		{
			// None that is analyzed, and `(local:)`, which names no definition.
			// TODO: a qualifier that is not handled before its names are looked up (AnalyzeDefinitionQualifier): one that no
			// query says who analyzes, one with attributes, which is analyzed all the same (AnalyzeExpressionAst), and one
			// that names the function it is of
			bNotHandled = bNotHandled || Qualifier.Kind != EIdentifierLookupKind::Scope;
			return;
		}

		if (Qualifier.Node->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const VerseInc::CExprIdentifierUnresolved& Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Qualifier.Node);
			if (!Name.Qualifier() && !Name.Context() && !IsNameTakenBeforeLookup(Context, Name) && FoundNothing(LookupIdentifier(Context, Qualifier.Scope, Name)))
			{
				// As AnalyzeIdentifier of a name nothing is found of (LSA:14959-15019): the qualifier is an error
				if (!ReportUnknownName(Context, Project, Qualifier.Scope, Name, &LookupName, Glitches))
				{
					bNotHandled = true;
				}
				return;
			}
		}

		// Each name is a use whatever the qualifier is found to be: one that is no scope is DefinitionQualifierQuery's error.
		// As _Context._EnclosingDefinitions there: an enumerator's enumeration, no type alias (LSA:22706-22708), no module (LSA:5320)
		FDefinitionUse Use{Context, Project, Qualifier.Scope, &Glitches};
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (Declaration.Kind == EDeclarationKind::Enumerator)
		{
			Use.EnclosingDefinitions.Add(Declaration.Scope.Get()->Type);
		}
		else if (Declaration.Kind != EDeclarationKind::Module
			&& !((Declaration.Kind == EDeclarationKind::TypeDefinition || Declaration.Kind == EDeclarationKind::TypeAlias) && GetDefinitionKind(Context, Declaration, Kind)
				&& Kind == EDefinitionKind::TypeAlias))
		{
			Use.EnclosingDefinitions.Add(Definition);
		}
		if (!RequireUsableQualifier(Use, *Qualifier.Node))
		{
			bNotHandled = true;
		}
	}

	// What the analysis of the entries of the `scoped{..}` of a scoped level reports, which the level is not around
	void ValidateScopedLevelModules()
	{
		if (!ReportUnknownScopedLevelModules(Context, Project, Declaration, Glitches))
		{
			bNotHandled = true;
		}

		FDefinitionUse Use{Context, Project, TQueryHandle<FScope>(), &Glitches};
		const VerseInc::CExprMacroCall* MacroCall = GetScopedLevelMacroCall(Context, Declaration, Use.Scope);
		if (MacroCall != nullptr && !RequireUsableScopedModules(Use, &LookupNameWithNoAccessFilter, *MacroCall))
		{
			bNotHandled = true;
		}
	}

	void Validate()
	{
		ValidateQualifier();
		if (IsScopedLevelDefinition(Context, Declaration))
		{
			ValidateScopedLevelModules();
		}

		const FScope& Scope = *Declaration.Scope.Get();
		if (Scope.Kind == EScopeKind::Class)
		{
			const FTypeMember* Member = Context.Execute(TypeMembersQuery, Scope.Type).Get()->Members.FindByPredicate([this](const FTypeMember& Other) { return Other.Definition == Definition; });
			if (Member == nullptr || Member->bNotHandled)
			{
				// Whether the legacy analyzer makes the member is not known
				bNotHandled = true;
				return;
			}
		}

		const VerseInc::CExpressionBase& Node = *Declaration.Node.Get();
		if (Declaration.Kind == EDeclarationKind::UnionVariant)
		{
			ValidateVariant();
			return;
		}
		if (Declaration.Kind == EDeclarationKind::Data)
		{
			// As DataDefinitionTypeQuery, which makes no definition of an extension field
			const VerseInc::CExpressionBase* ValueDomain = static_cast<const VerseInc::CExprDefinition&>(Node).ValueDomain().Get();
			if (GetDataMemberName(Declaration) != nullptr && ValueDomain != nullptr)
			{
				ValidateMemberTypeExpression(*ValueDomain);
			}
			return;
		}
		if (Declaration.Kind == EDeclarationKind::Function)
		{
			ValidateSignature();
		}

		EDefinitionKind Kind = EDefinitionKind::Data;
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (const VerseInc::CExpressionBase* Aliased = GetAliasedExpression(Context, Declaration))
		{
			// As DeclaredTypeQuery
			ValidateMemberTypeExpression(*Aliased);
		}
		else if (const VerseInc::CExprMacroCall* MacroCall = GetClassMacroCall(Context, Declaration, ClassKind))
		{
			// The super types of a struct are never analyzed (LSA:6237)
			if (ClassKind != EClassDefinitionKind::Struct && MacroCall->Clauses().Num() > 1)
			{
				ValidateSuperTypes(*MacroCall);
			}
		}
		else if (Declaration.Kind == EDeclarationKind::Import && GetDefinitionKind(Context, Declaration, Kind) && Kind == EDefinitionKind::ModuleAlias)
		{
			ValidateModuleAlias();
		}
	}
};

struct FUsingUseValidation
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;

	// As of UsingQuery
	const TQueryHandle<FScope>& Scope;

	FGlitchList Glitches;
	bool bNotHandled = false;

	// As _AcknowledgedDeprecatedUsingNodes has the `using`
	bool bAcknowledgesDeprecated = false;

	// No definition is around a `using` of a module or a snippet. Each use that is checked is in the operand.
	FDefinitionUse MakeUse()
	{
		FDefinitionUse Use{Context, Project, Scope, &Glitches};
		Use.bAcknowledgedDeprecatedUsing = bAcknowledgesDeprecated;
		return Use;
	}

	// Qualifier is a name that means a module
	bool IsModuleName(const VerseInc::CExpressionBase& Qualifier)
	{
		if (Qualifier.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			return false;
		}
		const FUsingOperandName Name = AnalyzeUsingOperandName(Context, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Qualifier));
		EDefinitionKind Kind = EDefinitionKind::Data;
		return !Name.bReserved && Name.Lookup == EIdentifierLookupKind::Scope && Name.Resolved == EResolvedKind::Definition
			&& GetDefinitionKind(Context, *Name.Definition.Get(), Kind) && Kind == EDefinitionKind::Module;
	}

	// Expression: the operand or a name of it, which the legacy analyzer analyzes as any expression (LSA:7928), each
	// identifier a use. The names are looked up as UsingQuery looks them up.
	// False if Expression is an error of which nothing else is analyzed.
	bool ValidateOperandNames(const VerseInc::CExpressionBase& Expression)
	{
		if (Expression.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// TODO: any other expression, which UsingQuery does not handle. A path is no use of a definition, and an
			// expression of literals and built-in operators has no name.
			bNotHandled = bNotHandled || (Expression.GetNodeType() != VerseInc::EAstNodeType::Literal_Path && !IsUsingOperandMadeOfLiterals(Context, Scope, Expression));
			return true;
		}
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Expression);
		if (Identifier.Qualifier())
		{
			if (IsLocalQualifier(Context, Scope, *Identifier.Qualifier()))
			{
				// No function is around a `using` of a module or a snippet: the qualifier is an error, and so is the name,
				// before what is on the left of its dot is analyzed (LSA:14347-14350)
				AnalyzeQualifier(Context, Scope, *Identifier.Qualifier(), &LookupUsingOperandName, &Glitches);
				return false;
			}
			if (!ValidateOperandNames(*Identifier.Qualifier()))
			{
				return false;
			}
		}
		if (Identifier.Context() && !ValidateOperandNames(*Identifier.Context()))
		{
			return false;
		}

		const FUsingOperandName Name = AnalyzeUsingOperandName(Context, Scope, Identifier);
		if (Name.bReserved)
		{
			return true;
		}
		if (Name.Lookup == EIdentifierLookupKind::Scope && Name.Resolved == EResolvedKind::Nothing && !Identifier.Context()
			&& (!Identifier.Qualifier() || IsModuleName(*Identifier.Qualifier())))
		{
			// As AnalyzeIdentifier of a name nothing is found of, in the module of its qualifier if it has one (LSA:14959-15019)
			bNotHandled = bNotHandled || !ReportUnknownName(Context, Project, Scope, Identifier, &LookupUsingOperandName, Glitches);
			return true;
		}
		if (Name.Lookup != EIdentifierLookupKind::Scope || Name.Resolved != EResolvedKind::Definition || !RequireUsable(MakeUse(), Identifier, Name.Definition))
		{
			// TODO: a name that is not one definition: what the legacy analyzer reports of it
			bNotHandled = true;
		}
		return true;
	}

	// As the task of AnalyzeMacroCall_Using once it knows the module (LSA:7959-7984): each module from the outermost one
	// to Module is accessible from the `using`, reported on the `using`
	void RequireUsedModuleAccessible(const VerseInc::CExprMacroCall& MacroCall, const TQueryHandle<FModuleParts>& Module)
	{
		TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> PathToModule;
		for (TQueryHandle<FDefinition> Definition = Context.Execute(ModuleDefinitionQuery, Module.Get()->Project, Module.Get()->Root, Module.Get()->Path); !Definition.Identity.IsZero();
			Definition = GetEnclosingDefinition(Context, Project, *Definition.Get()))
		{
			PathToModule.Add(Definition);
		}
		for (int32 Index = PathToModule.Num() - 1; Index >= 0; --Index)
		{
			bool bAccessible = false;
			if (!RequireAccessible(MakeUse(), MacroCall, PathToModule[Index], &bAccessible))
			{
				bNotHandled = true;
				break;
			}
			if (!bAccessible)
			{
				break;
			}
		}
	}

	void Validate(const TQueryHandle<FDefinition>& Using, const VerseInc::CExprMacroCall& MacroCall, const FModuleReference& Used)
	{
		if (MacroCall.HasAttributes())
		{
			// As AnalyzeUsingAttributes, whose `@deprecated` acknowledges the use of a deprecated module (LSA:13273-13318)
			const FUsingAttributeValidation& Attributes = *Context.Execute(UsingAttributeGlitchesQuery, Project, Using).Get();
			if (Attributes.bNotHandled)
			{
				// TODO: attributes that are not handled: whether they acknowledge the module is not known
				bNotHandled = true;
				return;
			}
			bAcknowledgesDeprecated = Attributes.bAcknowledgesDeprecated;
		}

		EModuleReferenceKind OperandKind = EModuleReferenceKind::NotHandled;
		const VerseInc::CExpressionBase* Operand = GetUsingOperand(MacroCall, OperandKind);
		if (Operand == nullptr)
		{
			// The `using` has no operand that is analyzed
			return;
		}
		if (Operand->GetNodeType() == VerseInc::EAstNodeType::Literal_Path)
		{
			// As ResolvePathToModule (LSA:7569), of the module UsingQuery found there
			if (Used.Kind == EModuleReferenceKind::Module
				&& !ValidateDefinitionUseOrOverride(MakeUse(), *Operand, Context.Execute(ModuleDefinitionQuery, Used.Module.Get()->Project, Used.Module.Get()->Root, Used.Module.Get()->Path)))
			{
				bNotHandled = true;
			}
		}
		else
		{
			(void)ValidateOperandNames(*Operand);
		}

		if (Used.Kind == EModuleReferenceKind::Module)
		{
			RequireUsedModuleAccessible(MacroCall, Used.Module);
		}
		else if (Used.Kind == EModuleReferenceKind::NotHandled)
		{
			bNotHandled = true;
		}
	}
};
} // namespace

void DefinitionUseValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(IsSourceMember(Declaration));

	FDefinitionUseValidation Validation{Context, Project, Definition, Declaration};
	Validation.Validate();

	FDefinitionValidation Result;
	Result.bNotHandled = Validation.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Validation.Glitches));
}

void UsingUseValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Using)
{
	const FDefinition& Declaration = *Using.Get();
	check(Declaration.Kind == EDeclarationKind::Using && IsModuleOrSnippet(*Declaration.Scope.Get()));
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::MacroCall);

	// As UsingScopesQuery asks UsingQuery
	const TQueryHandle<FScope> Scope = Context.Execute(ScopeQuery, MakeScopeSeenFromKey(Declaration.Scope, Declaration.Node));
	FUsingUseValidation Validation{Context, Project, Scope};
	Validation.Validate(Using, static_cast<const VerseInc::CExprMacroCall&>(*Node), *Context.Execute(UsingQuery, Scope, Declaration.Node).Get());

	FDefinitionValidation Result;
	Result.bNotHandled = Validation.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Validation.Glitches));
}
