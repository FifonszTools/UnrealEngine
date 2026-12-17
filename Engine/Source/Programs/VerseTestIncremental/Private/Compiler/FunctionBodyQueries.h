// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "HAL/Platform.h"

enum class EFunctionBodyKind : uint8
{
	// A form that is not analyzed yet. Nothing is reported, and there is no tree.
	NotHandled,

	// Body is the tree. A part of the body that is an error is a CExprError in it, which the query reported.
	Analyzed,

	// The function is written with no body: there is no tree
	NoBody,
};
NESS_REFLECT_ENUM(, EFunctionBodyKind, NotHandled, Analyzed, NoBody);

// The body of a function
struct FFunctionBody
{
	static constexpr bool bUsesPackedSerializer = true;

	EFunctionBodyKind Kind = EFunctionBodyKind::NotHandled;

	// As CExprDefinition::Value after analysis: the body with the function's return type applied to it
	FAnalyzedExpression Body;
};
NESS_REFLECT_STRUCT(, FFunctionBody, void, Kind, Body);

// The body of Definition, a function of a module of Project or a method of a class, struct or interface, as the body task
// of AnalyzeFunctionDefinition of the legacy analyzer leaves it. So far of a function with a return type and no type
// variables, whose body has the nodes AnalyzeExpression analyzes; and of a function with no return type whose body is a
// `class`, `struct`, `interface`, `enum`, `union` or `module` macro that may not define there, an error.
// Its glitches are the output's metadata, an FGlitchList: those of the body, and that of a result the return type does not take.
// It reads the signature of the function, and no other body and no value: what a name of the body means is the type of
// its definition.
void FunctionBodyQuery(IQueryContext& Context, TOutputHandle<FFunctionBody> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// The right side of the Vst definition that Definition is mapped to: the clause of the body. Null if it is mapped to none.
SVstNodeRef GetRightVstNode(const VerseInc::CExprDefinition& Definition);
