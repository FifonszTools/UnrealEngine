// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/InitializerSelfAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// What IsInObjectMemberInitializer answers
enum class EObjectMemberInitializer : uint8
{
	No,
	Yes,
	NotHandled,
};

// As IsInObjectMemberInitializer (LSA:16125-16131): the analysis is in the default of an instance member of a class or an
// interface, and of no struct
static EObjectMemberInitializer IsInObjectMemberInitializer(FExpressionAnalysis& Analysis)
{
	for (const TQueryHandle<FDefinition>& DataMemberHandle : Analysis.DataMembers)
	{
		// As CDefinition::IsInstanceMember: written in a class, struct or interface, and no local of a root there
		const FDefinition& DataMember = *DataMemberHandle.Get();
		if (IsLocal(DataMember) || DataMember.Scope.Identity.IsZero() || DataMember.Scope.Get()->Kind != EScopeKind::Class)
		{
			continue;
		}
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Analysis.Context, *DataMember.Scope.Get()->Type.Get(), ClassKind) == nullptr)
		{
			// TODO: IsStruct of a class that is made of no macro
			return EObjectMemberInitializer::NotHandled;
		}
		if (ClassKind != EClassDefinitionKind::Struct)
		{
			return EObjectMemberInitializer::Yes;
		}
	}
	return EObjectMemberInitializer::No;
}

// As _Context._Self, the type of the class the root is in. Null if not handled.
static TQueryHandle<FType> GetSelfType(FExpressionAnalysis& Analysis)
{
	const FDeclaredType& Declared = *Analysis.Context.Execute(DeclaredTypeQuery, Analysis.Project, Analysis.Self).Get();
	if (Declared.Kind != ETypeExpressionKind::IsType || GetNormalType(Declared.PositiveType).Get()->Kind != ETypeKind::Class)
	{
		// TODO: the class of a parametric type, and a class that is not handled (DeclaredTypeQuery)
		return TQueryHandle<FType>();
	}
	return Declared.PositiveType;
}

bool ValidateInitializerSelfUse(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Function, const VerseInc::CExpressionBase& GlitchNode)
{
	if (!IsInitializerSelf(Analysis, *Function.Get()))
	{
		return true;
	}

	switch (IsInObjectMemberInitializer(Analysis))
	{
	case EObjectMemberInitializer::No:
		ReportGlitch(Analysis.Glitches, GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
			uLang::CUTF8String("`%s` can only be used in the initializer of a class or interface instance data member.", GetFunctionName(*Function.Get()).AsCString()));
		return true;
	case EObjectMemberInitializer::Yes:
		break;
	case EObjectMemberInitializer::NotHandled:
	default:
		return false;
	}

	if (Analysis.Self.Identity.IsZero())
	{
		return true;
	}
	const TQueryHandle<FType> SelfType = GetSelfType(Analysis);
	if (SelfType.IsNullOrEmpty())
	{
		return false;
	}
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	switch (IsPersistable(Relation, GetNormalType(Analysis, SelfType)))
	{
	case ESubtype::Yes:
		// The BPVM does not build a persistable object as a subobject of the CDO it initializes, so every copy of
		// that CDO would share the object, and its back pointer would lead to the CDO.
		ReportGlitch(Analysis.Glitches, GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
			uLang::CUTF8String("`%s` cannot be used in a `persistable` class.", GetFunctionName(*Function.Get()).AsCString()));
		return true;
	case ESubtype::No:
		return true;
	case ESubtype::NotHandled:
	default:
		// TODO: a relation that is not handled (TypeRelations.h)
		return false;
	}
}

bool ValidateInitializerSelfType(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, int32 CalleeNode, int32 ArgumentNode)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	if (Tree.Nodes[CalleeNode].GetNodeType() != VerseInc::EAstNodeType::Identifier_Function || !IsInitializerSelf(Analysis, *Tree.GetIdentifier(CalleeNode).Definition.Get())
		|| Analysis.Self.Identity.IsZero())
	{
		return true;
	}
	// ValidateInitializerSelfUse reports a use outside an object member initializer.
	switch (IsInObjectMemberInitializer(Analysis))
	{
	case EObjectMemberInitializer::No:
		return true;
	case EObjectMemberInitializer::Yes:
		break;
	case EObjectMemberInitializer::NotHandled:
	default:
		return false;
	}

	// An error has the unknown type
	const TQueryHandle<FType> ArgumentType = Tree.Nodes[ArgumentNode].ResultType;
	if (ArgumentType.IsNullOrEmpty() || IsUnknownType(Analysis, ArgumentType))
	{
		return true;
	}
	const TQueryHandle<FType> SelfType = GetSelfType(Analysis);
	if (SelfType.IsNullOrEmpty())
	{
		return false;
	}

	const FTypeType* TypeType = GetNormalType(Analysis, ArgumentType).Get()->As<FTypeType>();
	const TQueryHandle<FType> Type = TypeType ? TypeType->PositiveType : TQueryHandle<FType>();
	const FClassType* Class = TypeType ? GetNormalType(Analysis, Type).Get()->As<FClassType>() : nullptr;
	bool bIncompatible = Class == nullptr;
	if (Class != nullptr && !Class->Definition.Declaration.Identity.IsZero())
	{
		// As CClass::IsStruct: a built-in class is none
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Analysis.Context, *Class->Definition.Declaration.Get(), ClassKind) == nullptr)
		{
			// TODO: IsStruct of a class that is made of no macro
			return false;
		}
		bIncompatible = ClassKind == EClassDefinitionKind::Struct;
	}
	if (!bIncompatible)
	{
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		switch (IsSubtype(Relation, SelfType, Type))
		{
		case ESubtype::Yes:
			return true;
		case ESubtype::No:
			break;
		case ESubtype::NotHandled:
		default:
			// TODO: a relation that is not handled (TypeRelations.h)
			return false;
		}
	}

	const TQueryHandle<FType> PrintedSelfType = GetPrintedType(Analysis, SelfType);
	if (PrintedSelfType.IsNullOrEmpty())
	{
		// TODO: the code of a type that is not handled (IsCodeNotHandled)
		return false;
	}
	ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
		uLang::CUTF8String("The type argument of `%s` must be a class or interface type that `%s` is a subtype of.",
			GetFunctionName(*Tree.GetIdentifier(CalleeNode).Definition.Get()).AsCString(), AsCode(Analysis.Context, *PrintedSelfType.Get()).AsCString()));
	return true;
}
