// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/QueryContext.h"

struct FBuiltInTable;
class FQueryRegistration;

namespace VerseInc
{
class CExpressionBase;
}

// As EValidateTypeIsNativeContext of the legacy compiler: what the type is the type of
// TODO: Replicated, of a member of a class with `replicatable`, which is a class of a package
enum class EValidateTypeIsNativeContext : uint8
{
	// A parameter or the result of a native function
	Parameter,

	// A member of a native class
	Member,

	// A native member
	NativeMember,
};

// For a query that calls ValidateTypeIsNative. It registers with AddTypeDeclarationWords too.
void AddNativeTypeValidation(FQueryRegistration& Registration);

// As ValidateTypeIsNative of the legacy compiler: reports each class, struct or interface in Type that cannot be where a
// native definition has it, on DefineeAst. Type is taken as SemanticTypeUtils::Canonicalize makes it: a type variable is
// its upper bound, an instance of a parametric class its class.
// False if not handled: what it reported before that is to be dropped.
bool ValidateTypeIsNative(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FType>& Type,
	EValidateTypeIsNativeContext NativeContext, const VerseInc::CExpressionBase& DefineeAst, FGlitchList& Glitches);
