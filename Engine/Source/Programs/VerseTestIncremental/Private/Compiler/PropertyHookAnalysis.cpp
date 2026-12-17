// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/PropertyHookAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Attributable.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringView.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// Whether a string that holds Text is anywhere under Node. HasStringLiteralContaining (LSA:5986-6016) reads the analyzed
// attribute, and of it the arguments of calls alone: what it finds is a string of the source, which this finds too.
static bool HasStringContaining(const VerseInc::CAstNode& Node, const uLang::CUTF8StringView& Text)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Literal_String && static_cast<const VerseInc::CExprString&>(Node)._String.ToStringView().Contains(Text))
	{
		return true;
	}
	bool bFound = false;
	Node.VisitChildrenLambda([&Text, &bFound](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bFound = bFound || HasStringContaining(Child, Text);
	});
	return bFound;
}

// As IsNamedByAttributeText (LSA:6018-6029), of the attributes written on Node
static bool IsNamedByAttributeText(const VerseInc::CExpressionBase* Node, const uLang::CUTF8StringView& Text)
{
	if (Node == nullptr)
	{
		return false;
	}
	for (const VerseInc::SAttribute& Attribute : Node->_Attributes)
	{
		if (HasStringContaining(*Attribute._Expression, Text))
		{
			return true;
		}
	}
	return false;
}

bool HasNoPropertyChangedHook(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Class, const uLang::CUTF8String& Name, const uLang::CUTF8String& Prefix,
	const uLang::CUTF8String& Suffix)
{
	IQueryContext& Context = Analysis.Context;
	const uLang::CUTF8StringView NameView = Name.ToStringView();
	if (NameView.ByteLen() < Prefix.ByteLen() + Suffix.ByteLen() || !NameView.StartsWith(Prefix.ToStringView()) || !NameView.EndsWith(Suffix.ToStringView()))
	{
		return true;
	}
	const uLang::CUTF8String VarName(NameView.SubViewTrimBegin(Prefix.ByteLen()).SubViewTrimEnd(Suffix.ByteLen()));

	// The function is made in the class that has the `var`, if that class implements the interface, is of no external
	// package, and the `var` is not native and overrides nothing. Those are not looked at: with no `var` that an attribute
	// names the hook of, there is none.
	TArray<TQueryHandle<FDefinition>> Types;
	Types.Add(Class);
	for (int32 Index = 0; Index < Types.Num(); ++Index)
	{
		const TQueryHandle<FDefinition> Type = Types[Index];
		if (!IsSourceMember(*Type.Get()))
		{
			// A built-in class has no `var`
			continue;
		}
		for (const FTypeMember& Member : Context.Execute(TypeMembersQuery, Type).Get()->Members)
		{
			if (Member.bNotHandled)
			{
				// TODO: a member TypeMembersQuery does not handle
				return false;
			}
			if (!(Member.Name == VarName) || !Member.Definition.Get()->bVar)
			{
				continue;
			}
			const FAccessAttributes Access = GetAccessAttributes(Context, Member.Definition);
			if (Access.Name == nullptr || IsNamedByAttributeText(Access.Name, NameView) || IsNamedByAttributeText(Access.Definition, NameView))
			{
				// TODO: the function of a `var` an attribute names the hook of, and a `var` whose attributes are not read
				return false;
			}
		}

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Analysis.Project, Type).Get();
		if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
		{
			// TODO: a class whose super types are not handled (SuperTypesQuery)
			return false;
		}
		if (!SuperTypes.SuperClass.Definition.Identity.IsZero())
		{
			Types.AddUnique(SuperTypes.SuperClass.Definition);
		}
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			Types.AddUnique(SuperInterface.Definition);
		}
	}
	return true;
}
