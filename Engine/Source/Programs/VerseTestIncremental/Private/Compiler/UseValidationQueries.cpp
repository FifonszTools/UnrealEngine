// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/UseValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - a super type that is a built-in class is handled, as SuperTypesQuery has it, and `(local:)` on a name in a type is
//     no name that is checked; not handled where a parameter has a default and where ModuleAliasQuery is not handled
static constexpr uint32 GDefinitionUseValidationQueryVersion = 2;

// 1 - initial version
static constexpr uint32 GUsingUseValidationQueryVersion = 1;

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
}
static const FQueryRegistrar GUseValidationQueriesRegistrar(&RegisterUseValidationQueries);

namespace
{
// Node has a definition with a value: among the parameters of a function, a default
bool HasDefault(const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition && static_cast<const VerseInc::CExprDefinition&>(Node).Value())
	{
		return true;
	}
	bool bDefault = false;
	Node.VisitChildrenLambda([&bDefault](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bDefault = bDefault || HasDefault(Child);
	});
	return bDefault;
}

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
		else if (Function.Element() && HasDefault(*Function.Element()))
		{
			// TODO: the uses in the default of a parameter, which no query analyzes yet (the TODO of AnalyzeParam, FunctionSignatureQueries.cpp)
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
		const TQueryHandle<FDefinition> ModuleDefinition = Context.Execute(ModuleDefinitionQuery, Module.Get()->Project, Module.Get()->Path);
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
		if (!RequireUsableNames(Use, *Qualifier.Node))
		{
			bNotHandled = true;
		}
	}

	void Validate()
	{
		ValidateQualifier();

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
	const TQueryHandle<FScope>& Scope;
	TQueryHandle<FDesugaredProject> Project;

	FGlitchList Glitches;
	bool bNotHandled = false;

	// No definition is around a `using` of a module or a snippet
	FDefinitionUse MakeUse()
	{
		return FDefinitionUse{Context, Project, Scope, &Glitches};
	}

	// Expression: the operand or a name of it, which the legacy analyzer analyzes as any expression (LSA:7928), each
	// identifier a use. The names are looked up as UsingQuery looks them up.
	void ValidateOperandNames(const VerseInc::CExpressionBase& Expression)
	{
		if (Expression.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// TODO: any other expression, which UsingQuery does not handle. A path is no use of a definition.
			bNotHandled = bNotHandled || Expression.GetNodeType() != VerseInc::EAstNodeType::Literal_Path;
			return;
		}
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Expression);
		if (Identifier.Qualifier())
		{
			ValidateOperandNames(*Identifier.Qualifier());
		}
		if (Identifier.Context())
		{
			ValidateOperandNames(*Identifier.Context());
		}

		const FUsingOperandName Name = AnalyzeUsingOperandName(Context, Scope, Identifier);
		if (Name.bReserved)
		{
			return;
		}
		if (Name.Lookup != EIdentifierLookupKind::Scope || Name.Resolved != EResolvedKind::Definition || !RequireUsable(MakeUse(), Identifier, Name.Definition))
		{
			// TODO: a name that is not one definition: what the legacy analyzer reports of it
			bNotHandled = true;
		}
	}

	// As the task of AnalyzeMacroCall_Using once it knows the module (LSA:7959-7984): each module from the outermost one
	// to Module is accessible from the `using`, reported on the `using`
	void RequireUsedModuleAccessible(const VerseInc::CExprMacroCall& MacroCall, const TQueryHandle<FModuleParts>& Module)
	{
		TArray<TQueryHandle<FDefinition>, TInlineAllocator<8>> PathToModule;
		for (TQueryHandle<FDefinition> Definition = Context.Execute(ModuleDefinitionQuery, Module.Get()->Project, Module.Get()->Path); !Definition.Identity.IsZero();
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

	void Validate(const VerseInc::CExprMacroCall& MacroCall, const FModuleReference& Used)
	{
		if (MacroCall.HasAttributes() || HasCompatConstraintRoot(*Scope.Get()))
		{
			// TODO: a `using` with attributes, whose `@deprecated` acknowledges the use of a deprecated module
			// (AnalyzeUsingAttributes, LSA:13273-13318; _AcknowledgedDeprecatedUsingNodes, LSA:13357-13372), and one in a
			// package whose role gives a compat constraint root, which is in no program
			bNotHandled = true;
			return;
		}
		Project = GetProject(Scope);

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
				&& !ValidateDefinitionUseOrOverride(MakeUse(), *Operand, Context.Execute(ModuleDefinitionQuery, Used.Module.Get()->Project, Used.Module.Get()->Path)))
			{
				bNotHandled = true;
			}
		}
		else
		{
			ValidateOperandNames(*Operand);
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

void UsingUseValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FScope> Scope, SAstNodeRef Using)
{
	const VerseInc::CExpressionBase* Node = Using.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::MacroCall);

	FUsingUseValidation Validation{Context, Scope};
	Validation.Validate(static_cast<const VerseInc::CExprMacroCall&>(*Node), *Context.Execute(UsingQuery, Scope, Using).Get());

	FDefinitionValidation Result;
	Result.bNotHandled = Validation.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Validation.Glitches));
}
