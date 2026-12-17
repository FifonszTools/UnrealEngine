// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

class FQueryRegistration;

// The checks of Definition, a function of Project that is a member of a module or of a class, struct or interface, that
// read `native`, `constructor` and `final` as DefinitionAttributesQuery has them, against whether the function has a body
// and a return type and its effects as they are written. Adds what it reports to Glitches, and no type or lookup
// reads it. Each is a check of a task of AnalyzeFunctionDefinition of the legacy compiler:
// - no body, not `native`, in a module (3598)
// - `native` with a body that is not the class of a parametric type (3597)
// - `converges` with a body on a function that is not `native` (3565)
// - a class, struct or interface that is not native in the type of a parameter or in the return type of a `native` function
//   (3564), which reads its signature
// - data with no value domain in the type of a parameter or in the return type of a `native` function, `F<native>():(L:=0)`,
//   whose type is that of its value (3502), once for the function, from the syntax of the signature alone
// - a constructor: `suspends` (3604); a return type, or none in an external package (3542); `native` (3101)
// - `predicts` in a package that cannot access `epic_internal`: a method of the class of a parametric type that has no
//   type variable of its own (3502), which reads its signature and that of the parametric type. Of a function with a
//   type variable FunctionSignatureQuery reports.
// - `final` with no body, not `native` (3673), of a method too
// And the checks of the uses of the function's type variables in its type, which read its signature (FunctionSignatureQuery)
// and, of each instance of a parametric class in it, the class's super types and the types of its members:
// - a type variable of a `where` that the function's type has nowhere, or in a result position alone (3503), one for each
//   variable (ValidateFunctionTypeVariablePolarityUse)
// - a type variable of a `where` in the type of a `var` member of a class the function's type has an instance of (3552), one
//   for each variable and member (ValidateFunctionTypeVariableVarUse): the legacy compiler reports the same line again for
//   each object it has of the class
// What reads the function's own syntax alone is FunctionSignatureQuery's: `suspends` with `decides`, an effect or
// `constructor` that is written twice. Whether each attribute may be used on a function, and where, is
// DefinitionAttributeGlitchesQuery's: `native` and `native_callable` against the class of a method, `constructor` outside
// a module, and `varies` or what is no effect where the effects are written.
// Not asked of a definition in a body, nor of a function that is a parameter or is in a `type{..}`.
// A check that reads something that is not handled reports nothing and it is false; the glitches are those
// of the other checks. Not handled: a function whose left side is no `Name(..)` or `Name[..]`; an attribute whose class is
// not handled, where it may be the one a check reads; `native` on a
// function marked `constructor` whose body is a class; a method of a class that is the body of such a function. Of the
// type variables: a function whose signature is not handled; a class whose super type list or a member of which is not
// handled, or that has the function itself for a member; a type variable bounded by a type with a part where it is an
// explicit type parameter or the bound is another type variable; a type with a `union` in it.
// Not checked: the use of what it overrides (ValidateDefinitionUseOrOverride), an RPC function (ValidateRpcFunction), and that the type of a function with no return
// type is not made of itself (RequireTypeIsNotRecursive): FunctionSignatureQuery has no signature of one whose body is no class.
bool CheckFunctionDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FGlitchList& Glitches);

// The version of CheckFunctionDefinition, and what it reads alone. A query that calls it registers with it and
// AddExpressionAnalysis.
void AddFunctionDefinitionCheck(FQueryRegistration& Registration);

// The checks of the uses of the type variables of Definition, a function written in a body, in its type, as
// CheckFunctionDefinition makes them of a member: what they report goes to OutGlitches. False if not handled.
[[nodiscard]] bool ValidateLocalFunctionTypeVariables(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition,
	FGlitchList& OutGlitches);
