// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/UsingAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AstSerializer.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The code of Type, as a message has it. False if not handled.
static bool GetTypeCode(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type, uLang::CUTF8String& OutCode)
{
	const TQueryHandle<FType> PrintedType = GetPrintedType(Analysis, Type);
	if (PrintedType.IsNullOrEmpty())
	{
		return false;
	}
	OutCode = AsCode(Analysis.Context, *PrintedType.Get());
	return true;
}

bool FindUsingInstanceMembers(FExpressionAnalysis& Analysis, int32 Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier,
	TArray<TQueryHandle<FDefinition>>& OutDefinitions, TArray<int32>* OutUsings)
{
	if (Qualifier.IsLocal())
	{
		return true;
	}

	IQueryContext& Context = Analysis.Context;
	const FAnalyzedExpression& Tree = Analysis.Tree;
	for (int32 Step = Scope;; Step = Tree.Scopes[Step].Parent)
	{
		// Check each of the `using` instances
		for (int32 Row = 0; Row < Tree.Usings.Num(); ++Row)
		{
			const FCollectedUsing& Using = Tree.Usings[Row];
			if (Using.Scope != Step || Using.Context == -1)
			{
				continue;
			}

			// As FindInstanceMember of the type (CClass::FindInstanceMember): AnalyzeMacroCall_Using adds no instance of a
			// type of another kind that has members
			const TQueryHandle<FType> NormalType = GetNormalType(Analysis, Tree.Nodes[Using.Context].ResultType);
			if (NormalType.Get()->Kind != ETypeKind::Class)
			{
				continue;
			}
			const TQueryHandle<FDefinition>& Class = NormalType.Get()->As<FClassType>()->Definition.Declaration;
			if (GetClassOverrideLookupKind(Context, Analysis.Project, Class, Name) != EIdentifierLookupKind::Scope)
			{
				// TODO: a name the class has through a super type list, a member or an override link that is not handled
				// (GetClassOverrideLookupKind)
				return false;
			}
			const TQueryHandle<FScope> ClassScope = Context.Execute(ScopeQuery, MakeClassScopeKey(Class));
			const TConstArrayView<TQueryHandle<FDefinition>> Members = Context.Execute(ScopeDefinitionsQuery, ClassScope, Name, FQualifier(), Analysis.Scope.Get()->Package).Get()->Definitions;
			if (!Members.IsEmpty() && !Qualifier.IsUnspecified())
			{
				// TODO: a name with a qualifier that an instance has a member of, which the qualifier may leave out
				// (CClass::FindInstanceMember with a qualifier)
				return false;
			}
			for (const TQueryHandle<FDefinition>& Member : Members)
			{
				OutDefinitions.Add(Member);
				if (OutUsings != nullptr)
				{
					OutUsings->Add(Row);
				}
			}
		}
		if (Step == -1)
		{
			break;
		}
	}
	return true;
}

bool MayNameUsingInstanceMember(FExpressionAnalysis& Analysis, int32 Scope, const uLang::CUTF8String& Name)
{
	TArray<TQueryHandle<FDefinition>> Members;
	return !FindUsingInstanceMembers(Analysis, Scope, Name, FQualifier(), Members, nullptr) || !Members.IsEmpty();
}

bool MakeUsingInstanceContext(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, const FQualifier& Qualifier, const TArray<TQueryHandle<FDefinition>>& Definitions,
	int32& OutContextNode)
{
	OutContextNode = -1;
	if (Definitions.Num() != 1)
	{
		// Of two or more the filter of those that are not accessible keeps the context of none (LSA:15036-15071)
		return true;
	}

	TArray<TQueryHandle<FDefinition>> Members;
	TArray<int32> Usings;
	if (!FindUsingInstanceMembers(Analysis, Analysis.CurrentScope, Identifier.Name, Qualifier, Members, &Usings))
	{
		return false;
	}
	const int32 Member = Members.Find(Definitions[0]);
	if (Member == INDEX_NONE)
	{
		return true;
	}
	TArray<TQueryHandle<FDefinition>> Found;
	if (!ResolveDefinitionWithLocals(Analysis, Analysis.CurrentScope, Identifier.Name, Qualifier, Found) || Found.Num() != 1)
	{
		// TODO: the one definition the filters leave of two or more: FilterByPackageVisibility keeps its context, the filter
		// of those that are not accessible does not (LSA:14958, 15036-15071)
		return false;
	}

	// If Definition has a context use it: an identifier of the instance, mapped as the name is
	FAnalyzedExpression& Tree = Analysis.Tree;
	const int32 UsingContext = Tree.Usings[Usings[Member]].Context;
	FAnalyzedIdentifier Node;
	Node.Definition = Tree.GetIdentifier(UsingContext).Definition;
	OutContextNode = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Data, GetSourceId(Analysis, *Identifier.MappedNode), true, Tree.Nodes[UsingContext].ResultType, Node);
	return true;
}

// As the Identifier_Data case of AnalyzeMacroCall_Using (LSA:7766-7847): ContextNode, the context of the `using`, is an
// identifier of data. False if not handled.
static bool AnalyzeUsingInstance(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 ContextNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const TQueryHandle<FDefinition> Instance = Tree.GetIdentifier(ContextNode).Definition;
	const TQueryHandle<FType> UsingType = Tree.Nodes[ContextNode].ResultType;
	if (IsLocalWithNoTypeYet(Analysis, *Instance.Get()))
	{
		// The variable's type is analyzed later: it is no instance of the scope, and reading it is reported by the
		// analysis of its name (LSA:7776-7781)
		return true;
	}
	if (UsingType.IsNullOrEmpty())
	{
		// TODO: a variable whose value is an error, of the unknown type
		return false;
	}
	uLang::CUTF8String UsingDesc;
	uLang::CUTF8String UsingTypeCode;
	if (!GetErrorDesc(Tree, ContextNode, UsingDesc) || !GetTypeCode(Analysis, UsingType, UsingTypeCode))
	{
		return false;
	}

	// Ensure self type is not same type or subtype of the using context type
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	if (!Analysis.Self.Identity.IsZero())
	{
		const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Analysis.Project, Analysis.Self).Get();
		if (Declared.Kind != ETypeExpressionKind::IsType || GetNormalType(Declared.PositiveType).Get()->Kind != ETypeKind::Class)
		{
			// TODO: the class of a parametric type, which is no definition, and a class that is not handled (DeclaredTypeQuery)
			return false;
		}
		switch (IsSubtype(Relation, Declared.PositiveType, UsingType))
		{
		case ESubtype::Yes:
			// The domain of the using type is entirely overlapped by the Self type and so cannot be differentiated
			ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ScopedUsingSelfSubtype,
				uLang::CUTF8String(
					"The `Self` type is `%s` which is the same type or a subtype of this local `using{%s}` which has a context variable of type `%s`. "
					"Members would not be able to be inferred since it will always be ambiguous which context to use. "
					"Remove this `using` and use `%s.[Member]` instead.",
					AsCode(Context, *Declared.PositiveType.Get()).AsCString(),
					UsingDesc.AsCString(),
					UsingTypeCode.AsCString(),
					UsingDesc.AsCString()));
			return true;
		case ESubtype::No:
			break;
		case ESubtype::NotHandled:
		default:
			return false;
		}
	}

	const int32 ContextOfContext = Tree.GetIdentifier(ContextNode).Context;
	if (ContextOfContext != -1)
	{
		// Additional context on identifier not yet supported
		uLang::CUTF8String ContextDesc;
		if (!GetErrorDesc(Tree, ContextOfContext, ContextDesc))
		{
			return false;
		}
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ScopedUsingContextUnsupported,
			uLang::CUTF8String(
				"Only simple identifiers without additional context are currently supported by a local `using` macro - `%s.%s` has additional context. For now you can assign it to another variable and put that in a `using` instead.",
				ContextDesc.AsCString(),
				UsingDesc.AsCString()));
	}

	// As CScope::AddUsingInstance (LegacySemanticScope.cpp:468-489): add to tracked using and return any conflict, an
	// instance of the scope whose type is the same type or a subtype
	const int32 Position = GetPosition(Analysis, MacroCall);
	FCollectedUsing* Using = Tree.Usings.FindByPredicate([&Analysis, Position](const FCollectedUsing& Collected) { return Collected.Scope == Analysis.CurrentScope && Collected.Position == Position; });
	if (Using == nullptr || Using->Context != -1)
	{
		// TODO: a `using` the collection made no row of, or one of another scope: one the analysis comes to another way than
		// CollectLocals walks. And one the analysis comes to twice.
		return false;
	}
	for (const FCollectedUsing& Existing : Tree.Usings)
	{
		if (Existing.Scope != Analysis.CurrentScope || Existing.Context == -1)
		{
			continue;
		}
		const TQueryHandle<FType> ExistingType = Tree.Nodes[Existing.Context].ResultType;
		switch (IsSubtype(Relation, ExistingType, UsingType))
		{
		case ESubtype::Yes:
		{
			const TQueryHandle<FDefinition> ConflictingContext = Tree.GetIdentifier(Existing.Context).Definition;
			if (ConflictingContext == Instance)
			{
				// Not added since same variable already added
				ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ScopedUsingIdentAlreadyPresent,
					uLang::CUTF8String("The `%s` variable specified by the local `using` macro is already being inferred.", UsingDesc.AsCString()));
			}
			else
			{
				// Not added since type/subtype already being inferred
				uLang::CUTF8String ExistingTypeCode;
				if (!GetTypeCode(Analysis, ExistingType, ExistingTypeCode))
				{
					return false;
				}
				ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ScopedUsingExistingSubtype,
					uLang::CUTF8String(
						"There is a previous local `using{%s}` which has the context variable type `%s` which is the same type or a subtype of this `using{%s}` which has a context variable of type `%s`. "
						"Members would not be able to be inferred since it will always be ambiguous which context to use. "
						"Remove this `using` and use `%s.[Member]` instead or remove earlier `using{}`.",
						ConflictingContext.Get()->Name.AsCString(),
						ExistingTypeCode.AsCString(),
						UsingDesc.AsCString(),
						UsingTypeCode.AsCString(),
						UsingDesc.AsCString()));
			}
			return true;
		}
		case ESubtype::No:
			break;
		case ESubtype::NotHandled:
		default:
			return false;
		}
	}

	// What a name finds through the instance from here on is by the type of the instance (CScope::ResolveDefinition)
	const TQueryHandle<FType> NormalType = GetNormalType(Analysis, UsingType);
	switch (NormalType.Get()->Kind)
	{
	case ETypeKind::Class:
		if (NormalType.Get()->As<FClassType>()->Definition.Declaration.IsNullOrEmpty())
		{
			// TODO: the members of a built-in class
			return false;
		}
		break;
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
	case ETypeKind::Array:
	case ETypeKind::Generator:
	case ETypeKind::Map:
	case ETypeKind::Option:
	case ETypeKind::Tuple:
	case ETypeKind::Function:
		// A type with no instance member (CNormalType::FindInstanceMember)
		break;
	case ETypeKind::Unknown:
	case ETypeKind::TypeType:
	case ETypeKind::Module:
	case ETypeKind::Pointer:
	case ETypeKind::Reference:
	case ETypeKind::Variable:
	case ETypeKind::Named:
	case ETypeKind::Persistable:
	case ETypeKind::Union:
	case ETypeKind::Object:
	case ETypeKind::Alias:
	case ETypeKind::Slot:
	default:
		// TODO: an instance whose type has members of another kind, or is not known
		return false;
	}
	Using->Context = ContextNode;
	return true;
}

bool AnalyzeMacroCall_Using(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	if (Clause.Exprs().Num() != 1)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "`using` clause must contain a single path.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	if (!IsControlScope(Analysis))
	{
		if (IsModuleOrSnippet(*Analysis.Scope.Get()))
		{
			// TODO: a `using` in the value of a definition of a module or of a snippet, which that scope then uses
			// (LSA:7885-7988): with the members of a scope that are no definition
			return false;
		}
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_InvalidContextForUsing);
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}

	if (MacroCall.HasAttributes())
	{
		AppendAttributesNotAllowedError(Analysis, MacroCall, static_cast<const VerseInc::CExpressionBase&>(MacroCall).GetErrorDesc());
	}

	// Specified `using` in a local scope
	FExprCtx ContextExprCtx = ExprCtx.WithResultIsDotted();
	ContextExprCtx.bInUsingContext = true;
	int32 ContextNode = -1;
	if (!AnalyzeExpression(Analysis, *Clause.Exprs()[0], ContextExprCtx, ContextNode))
	{
		return false;
	}

	const VerseInc::EAstNodeType ContextType = Tree.Nodes[ContextNode].GetNodeType();
	if (ContextType == VerseInc::EAstNodeType::Identifier_Data)
	{
		if (!AnalyzeUsingInstance(Analysis, MacroCall, ContextNode))
		{
			return false;
		}
	}
	else if (ContextType == VerseInc::EAstNodeType::Invoke_ReferenceToValue)
	{
		// If `var` variable then this could be a CExprReferenceToValue -> CExprPointerToReference -> CExprIdentifierData
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ScopedUsingContextUnsupported,
			"Local scope `using` only currently supports non `var` variable identifiers as the context.");
	}
	else if (ContextType == VerseInc::EAstNodeType::Literal_Path)
	{
		// Specifying a module path context for a limited local scope
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ScopedUsingContextUnsupported,
			"Local scope `using` only supports local variable identifiers as the context - module paths are only supported in module scope. Move this to a module scope.");
	}
	else if (ContextType == VerseInc::EAstNodeType::Identifier_Module || ContextType == VerseInc::EAstNodeType::Identifier_ModuleAlias)
	{
		// Specifying a module identifier context for a limited local scope
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ScopedUsingContextUnsupported,
			"Local scope `using` only supports local variable identifiers as the context - module identifiers are only supported in module scope. Move this to a module scope.");
	}
	else
	{
		// Error on any other context expression
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ScopedUsingContextUnsupported,
			"Local scope `using` only supports local variable identifiers as the context.");
	}

	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Definition_Using, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>(Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Void)),
		MakeArrayView(&ContextNode, 1));
	return true;
}
