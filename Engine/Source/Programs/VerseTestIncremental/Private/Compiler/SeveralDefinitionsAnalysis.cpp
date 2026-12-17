// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/SeveralDefinitionsAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "Algo/Count.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

bool IsTypeDefinitionKind(EDefinitionKind Kind)
{
	return Kind == EDefinitionKind::Class || Kind == EDefinitionKind::Enumeration || Kind == EDefinitionKind::TypeAlias || Kind == EDefinitionKind::TypeVariable
		|| Kind == EDefinitionKind::Union;
}

bool GetSeveralDefinitionKinds(IQueryContext& Context, TConstArrayView<TQueryHandle<FDefinition>> Definitions, TArray<EDefinitionKind>& OutKinds, bool bTypeVariables)
{
	OutKinds.Reset();
	for (const TQueryHandle<FDefinition>& Handle : Definitions)
	{
		const FDefinition& Definition = *Handle.Get();
		EDefinitionKind Kind = EDefinitionKind::Data;
		const bool bFunctionMember = IsFunctionMember(Definition) && !(bTypeVariables && Definition.Kind == EDeclarationKind::TypeVariable);
		if (IsLocal(Definition) || bFunctionMember || !GetDefinitionKind(Context, Definition, Kind))
		{
			return false;
		}
		OutKinds.Add(Kind);
	}
	return true;
}

bool HasAliasAmongTypes(TConstArrayView<EDefinitionKind> Kinds)
{
	return Algo::CountIf(Kinds, &IsTypeDefinitionKind) >= 2 && Kinds.Contains(EDefinitionKind::TypeAlias);
}

TArray<int32> GetTypeNameCandidates(TConstArrayView<EDefinitionKind> Kinds)
{
	TArray<int32> Types;
	TArray<int32> NonModules;
	bool bAreAllDefinitionsFunctions = true;
	for (int32 Index = 0; Index < Kinds.Num(); ++Index)
	{
		if (IsTypeDefinitionKind(Kinds[Index]))
		{
			Types.Add(Index);
		}
		else if (Kinds[Index] != EDefinitionKind::Function)
		{
			bAreAllDefinitionsFunctions = false;
		}
		if (Kinds[Index] != EDefinitionKind::Module)
		{
			NonModules.Add(Index);
		}
	}
	if (HasAliasAmongTypes(Kinds))
	{
		return Types;
	}
	if (Types.Num() > 1)
	{
		return TArray<int32>();
	}
	if (bAreAllDefinitionsFunctions)
	{
		return Types;
	}
	return NonModules.Num() == 1 ? NonModules : TArray<int32>();
}

// Whether Type is, or is made of, an instance of a parametric type
static bool HoldsParametricInstance(IQueryContext& Context, const TQueryHandle<FType>& Type)
{
	const TQueryHandle<FType> NormalType = GetNormalType(Type);
	if (const FClassType* Class = NormalType.Get()->As<FClassType>())
	{
		return !Class->TypeVariableSubstitutions.IsEmpty();
	}

	bool bHolds = false;
	TransformType(Context, NormalType, ETypePolarity::Positive, [&Context, &bHolds](const TQueryHandle<FType>& Part, ETypePolarity)
	{
		bHolds = bHolds || HoldsParametricInstance(Context, Part);
		return TQueryHandle<FType>();
	});
	return bHolds;
}

bool RemoveAliasesOfSameType(IQueryContext& Context, TArray<TQueryHandle<FDefinition>>& Definitions, TArray<EDefinitionKind>& Kinds, TConstArrayView<TQueryHandle<FType>> NormalTypes)
{
	for (int32 Candidate = 0; Candidate < Definitions.Num(); ++Candidate)
	{
		if (!IsTypeDefinitionKind(Kinds[Candidate]) || !HoldsParametricInstance(Context, NormalTypes[Candidate]))
		{
			continue;
		}
		for (int32 Other = Candidate + 1; Other < Definitions.Num(); ++Other)
		{
			if (IsTypeDefinitionKind(Kinds[Other]) && NormalTypes[Other] == NormalTypes[Candidate])
			{
				// TODO: two definitions that name one instance of a parametric type, or one type made of it: the legacy
				// compiler compares the objects of the types, and makes an object for each instantiation
				return false;
			}
		}
	}

	const auto DefinitionToResolveForSameType = [&](const TQueryHandle<FType>& NormalType)
	{
		int32 FirstAlias = INDEX_NONE;
		for (int32 Candidate = 0; Candidate < Definitions.Num(); ++Candidate)
		{
			if (!IsTypeDefinitionKind(Kinds[Candidate]) || NormalTypes[Candidate] != NormalType)
			{
				continue;
			}
			if (Kinds[Candidate] != EDefinitionKind::TypeAlias)
			{
				return Candidate;
			}
			if (FirstAlias == INDEX_NONE)
			{
				FirstAlias = Candidate;
			}
		}
		return FirstAlias;
	};

	TArray<TQueryHandle<FDefinition>> ResultDefinitions;
	TArray<EDefinitionKind> ResultKinds;
	for (int32 Candidate = 0; Candidate < Definitions.Num(); ++Candidate)
	{
		if (!IsTypeDefinitionKind(Kinds[Candidate]) || DefinitionToResolveForSameType(NormalTypes[Candidate]) == Candidate)
		{
			ResultDefinitions.Add(Definitions[Candidate]);
			ResultKinds.Add(Kinds[Candidate]);
		}
	}
	Definitions = MoveTemp(ResultDefinitions);
	Kinds = MoveTemp(ResultKinds);
	return true;
}

uLang::CUTF8String FormatDefinitionPairs(TConstArrayView<TQueryHandle<FDefinition>> Definitions, const char* Conjunction)
{
	uLang::CUTF8StringBuilder StringBuilder;
	for (int32 DefinitionIndex = 0; DefinitionIndex < Definitions.Num(); ++DefinitionIndex)
	{
		if (DefinitionIndex != 0)
		{
			StringBuilder.Append(Definitions.Num() > 2 ? ", " : " ");
			if (DefinitionIndex + 1 == Definitions.Num())
			{
				StringBuilder.Append(Conjunction);
			}
		}
		StringBuilder.Append(GetQualifiedName(*Definitions[DefinitionIndex].Get()));
	}
	return StringBuilder.MoveToString();
}

// As DescribeAmbiguousDefinition (LSA:12804-12846) of Type, a type of the source of the kind Kind. False if not handled.
static bool DescribeAmbiguousType(IQueryContext& Context, const TQueryHandle<FDefinition>& Type, EDefinitionKind Kind, uLang::CUTF8StringBuilder& Text)
{
	const FDefinition& Described = *Type.Get();
	if (!IsSourceMember(Described) || Described.Scope.Get()->Package.Identity.IsZero())
	{
		// TODO: a built-in type, which is of no package
		return false;
	}
	if (Kind == EDefinitionKind::Class)
	{
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, Described, ClassKind) == nullptr)
		{
			// TODO: a class whose definition has no class macro (GetClassMacroCall)
			return false;
		}

		// As ClassKindAsCString
		switch (ClassKind)
		{
		case EClassDefinitionKind::Class: Text.Append("class"); break;
		case EClassDefinitionKind::Struct: Text.Append("struct"); break;
		case EClassDefinitionKind::Interface: Text.Append("interface"); break;
		default: return false;
		}
	}
	else
	{
		Text.Append(ToString(Kind));
	}
	Text.Append(" ");
	Text.Append(GetQualifiedName(Described));
	Text.Append(" in package ");
	Text.Append(Described.Scope.Get()->Package.Get()->Settings.Get()->Name);
	return true;
}

bool GetTypeAmongFunctionsMessage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope,
	TConstArrayView<TQueryHandle<FDefinition>> Definitions, const TQueryHandle<FDefinition>& Type, EDefinitionKind Kind, uLang::CUTF8String& OutMessage)
{
	OutMessage = uLang::CUTF8String();

	// If using this overloaded identifier as a type, then none of the other functions can be accessible
	TArray<TQueryHandle<FDefinition>> AccessibleDefinitions;
	for (const TQueryHandle<FDefinition>& Definition : Definitions)
	{
		if (Definition == Type)
		{
			continue;
		}
		const EAccessible Accessible = IsAccessibleFrom(Context, Project, Definition, Scope);
		if (Accessible == EAccessible::NotHandled)
		{
			return false;
		}
		if (Accessible == EAccessible::Yes)
		{
			AccessibleDefinitions.Add(Definition);
		}
	}
	if (AccessibleDefinitions.IsEmpty())
	{
		return true;
	}

	uLang::CUTF8StringBuilder TypeText;
	if (!DescribeAmbiguousType(Context, Type, Kind, TypeText))
	{
		return false;
	}
	OutMessage = uLang::CUTF8String("The type %s is ambiguous with the following functions: %s", TypeText.AsCString(), FormatDefinitionPairs(AccessibleDefinitions, "or ").AsCString());
	return true;
}
