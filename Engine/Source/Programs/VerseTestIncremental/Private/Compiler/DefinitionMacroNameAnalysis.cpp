// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DefinitionMacroNameAnalysis.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypePositionValueQueries.h"
#include "Compiler/TypeQueries.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

void AnalyzeDefinitionMacroNameInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope,
	const VerseInc::CExprMacroCall& MacroCall, FTypeExpression& Result)
{
	check(Result.Kind == ETypeExpressionKind::NotHandled);
	const VerseInc::CExpressionBase& Name = *MacroCall.Name();
	if (Name.GetNodeType() != VerseInc::EAstNodeType::Definition || MacroCall.HasAttributes())
	{
		return;
	}
	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Name);
	if (Scope.bAttribute || Scope.bSuperType || Scope.Function != nullptr || !IsModuleOrSnippet(*Scope.Scope.Get())
		|| !IsDeclarationInType(Context, Scope.Scope, MakeAstNodeRef(Scope.Root, Definition)))
	{
		// TODO: a definition that no query lists as one of its scope: in a class, in a signature, and a function
		return;
	}

	// The data's type is what its value domain denotes. What the value domain reports is the data's to report.
	FGlitchList Glitches;
	FTypeExpressionScope NameScope = Scope;
	NameScope.Glitches = &Glitches;
	NameScope.UseChecks = nullptr;
	NameScope.Values = nullptr;
	NameScope.MapKeys = nullptr;
	FTypeExpression NameType;
	AnalyzeDefinitionInTypePosition(Context, Project, NameScope, Definition, NameType);
	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	if (NameType.Kind == ETypeExpressionKind::NotType)
	{
		// A value that is no type and no function is no macro
		ReportGlitch(Scope, Name, VerseLegacy::EDiagnostic::ErrSemantic_UnrecognizedMacro, "Macro name must be an identifier");
	}
	else if (NameType.Kind != ETypeExpressionKind::IsType || NameType.PositiveType != UnknownType)
	{
		// TODO: data whose type is a type of types, which is a macro (AnalyzeTypeMacroCall), and data whose type has the
		// unknown type in it
		return;
	}

	// The macro call is an error, and its clauses are not analyzed
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = UnknownType;
	Result.PositiveType = UnknownType;
	Result.Definition = TQueryHandle<FDefinition>();
}
