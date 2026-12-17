// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/LocalQualifierAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AvailableQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// What VerifyQualificationIsOk reports of Qualifier on the name of a definition in a control scope, which is no module
// and no type, and whether it reports something: OutReported. False if not handled.
static bool VerifyLocalQualification(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& QualifierNode, const FQualifier& Qualifier, const uLang::CUTF8String& Name,
	bool& bOutReported)
{
	IQueryContext& Context = Analysis.Context;
	bOutReported = false;
	switch (Qualifier.Type)
	{
	case FQualifier::EType::LogicalScope:
	{
		// As LogicalScopeToNominalType (LSA:21063-21082): the class a function with no return type has as its body
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, *Qualifier.Definition.Get(), ClassKind) != nullptr)
		{
			// TODO: the class of a parametric type
			return false;
		}
		ReportGlitch(Analysis.Glitches, QualifierNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier, "Qualifier could not be resolved to anything usable.");
		bOutReported = true;
		return true;
	}
	case FQualifier::EType::NominalType:
	{
		const FDefinition& Qualified = *Qualifier.Definition.Get();
		EDefinitionKind Kind = EDefinitionKind::Data;
		if (!GetDefinitionKind(Context, Qualified, Kind))
		{
			return false;
		}
		if (Kind != EDefinitionKind::Class)
		{
			// A module or an enumeration, of which nothing is reported
			return true;
		}
		if (!IsSourceMember(Qualified))
		{
			// TODO: the definitions of a built-in class
			return false;
		}

		// The qualifier is a class, a struct or an interface: whether it has a definition of the name, its own or one it
		// inherits (CClass::FindDefinitions, for no package)
		if (!ClassHasNoPropertyChangedHook(Analysis, Qualifier.Definition, Name))
		{
			// TODO: the function the legacy compiler makes in a class for a `var` of it
			return false;
		}
		const FClassDefinitions& Found = *Context.Execute(ClassDefinitionsQuery, Analysis.Project, Qualifier.Definition, Name, GetSuperTypeContextVersion(TQueryHandle<FDesugaredPackage>())).Get();
		if (Found.Kind == EClassDefinitionsKind::SuperType || Found.Kind == EClassDefinitionsKind::Member)
		{
			return false;
		}
		if (Found.Definitions.IsEmpty())
		{
			ReportGlitch(Analysis.Glitches, QualifierNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier,
				uLang::CUTF8String("Qualifier on definition is invalid; the class `%s` doesn't define `%s`.", Qualified.Name.AsCString(), Name.AsCString()));
			bOutReported = true;
		}
		return true;
	}
	case FQualifier::EType::Local:
		// TODO: `local` that is no `(local:)` of the package's version
		return false;
	case FQualifier::EType::Unknown:
	default:
		// Not a qualifier, nothing to do
		return true;
	}
}

bool AnalyzeLocalDefinitionQualifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, int32 Local)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::CExpressionBase& QualifierNode = *Identifier.Qualifier();
	const uLang::CUTF8String Name(Identifier._Symbol.GetText());

	// The qualifier is unspecified where it is an error, which is reported
	FQualifier Qualifier;
	bool bReported = false;
	if (!AnalyzeDefinitionQualifierExpression(Analysis, QualifierNode, Qualifier) || !VerifyLocalQualification(Analysis, QualifierNode, Qualifier, Name, bReported))
	{
		return false;
	}
	if (!Qualifier.IsUnspecified() && !bReported)
	{
		// TODO: a qualifier nothing is reported of: the definitions the local is then in conflict with are those the
		// qualifier has of its name (CollectConflictingDefinitions, LSA:4926)
		return false;
	}

	// The definitions the local is in conflict with are looked up with its qualifier, or with none where the qualifier is
	// an error: none either way where nothing else has the name
	for (int32 Other = 0; Other < Tree.Locals.Num(); ++Other)
	{
		if (Other != Local && Tree.Locals[Other].Definition.Get()->Name == Name)
		{
			// TODO: another local of the name
			return false;
		}
	}
	TArray<TQueryHandle<FDefinition>> Definitions;
	if (!ResolveDefinitionWithLocals(Analysis, Tree.Locals[Local].Scope, Name, FQualifier(), Definitions))
	{
		return false;
	}
	for (const TQueryHandle<FDefinition>& Definition : Definitions)
	{
		if (Definition != Tree.Locals[Local].Definition)
		{
			// TODO: a definition of the name that the scope finds
			return false;
		}
	}
	return true;
}
