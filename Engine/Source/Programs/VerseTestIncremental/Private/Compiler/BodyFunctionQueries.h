// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"

// A function written in a body, with the functions of that body it sees that are written before it: those its signature
// can name. One written after it is unknown there, as to the legacy analyzer, which makes each where it comes to it.
struct FBodyFunction
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDefinition> Function;

	// In the order they are written
	TOffsetArray<TQueryHandle<FDefinition>> Earlier;
};
NESS_REFLECT_STRUCT(, FBodyFunction, void, Function, Earlier);

struct FBodyFunctions
{
	static constexpr bool bUsesPackedSerializer = true;

	// In the order they are written, at any depth
	TOffsetArray<FBodyFunction> Functions;
};
NESS_REFLECT_STRUCT(, FBodyFunctions, void, Functions);

// The functions written in the body of Function, a function of a module or a method. From the syntax alone: the scopes
// and the definitions the body has, with nothing analyzed, so the signature of a function of the body reads it without the
// body.
// TODO: a function under a `for{..}` or `first{..}` that is in the scope of a function written in the body: the names
// such a form generates there take that function's signature, and nothing under it is collected
void BodyFunctionsQuery(IQueryContext& Context, TOutputHandle<FBodyFunctions> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Function);

// Those Function, a function written in a body, sees and is written after. None if it is in no body of a function.
TArray<TQueryHandle<FDefinition>> GetEarlierBodyFunctions(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Function);
