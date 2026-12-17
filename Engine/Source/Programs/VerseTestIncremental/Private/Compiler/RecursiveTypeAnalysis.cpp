// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/RecursiveTypeAnalysis.h"

#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

namespace
{
// As TRecursionCheckTypes: the types the check is visiting, or has found not to be made of themselves
using FRecursionCheckTypes = TArray<TQueryHandle<FType>, TInlineAllocator<16>>;

// False where Type is made of itself, and where it is not handled
bool RequireTypeIsNotRecursive(FTypeRelationContext& Relation, FRecursionCheckTypes& PathStack, FRecursionCheckTypes& NonRecursiveTypes, const TQueryHandle<FType>& Type, bool& bOutNotHandled)
{
	if (PathStack.Contains(Type))
	{
		return false;
	}
	if (NonRecursiveTypes.Contains(Type))
	{
		return true;
	}

	PathStack.Push(Type);

	const TQueryHandle<FType> NormalTypeHandle = GetNormalTypeOrVariable(Relation, Type);
	if (FindUnknownBound(Relation.Function, NormalTypeHandle) != nullptr)
	{
		bOutNotHandled = true;
		return false;
	}
	const auto Require = [&Relation, &PathStack, &NonRecursiveTypes, &bOutNotHandled](const TQueryHandle<FType>& Part)
	{
		return RequireTypeIsNotRecursive(Relation, PathStack, NonRecursiveTypes, Part, bOutNotHandled);
	};
	const FType& NormalType = *NormalTypeHandle.Get();
	switch (NormalType.Kind)
	{
	case ETypeKind::Unknown:
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Void:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Object:
	case ETypeKind::Persistable:
	case ETypeKind::Logic:
	case ETypeKind::Int:
	case ETypeKind::Rational:
	case ETypeKind::Float:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
	case ETypeKind::Path:
	case ETypeKind::Range:
	case ETypeKind::Class:
	case ETypeKind::Module:
	case ETypeKind::Enumeration:
	case ETypeKind::Union:
	case ETypeKind::Named:
		break;

	case ETypeKind::Array:
		if (!Require(NormalType.As<FArrayType>()->InnerType))
		{
			return false;
		}
		break;

	case ETypeKind::Generator:
		if (!Require(NormalType.As<FGeneratorType>()->InnerType))
		{
			return false;
		}
		break;

	case ETypeKind::Map:
	{
		const FMapType& MapType = *NormalType.As<FMapType>();
		if (!Require(MapType.KeyType) || !Require(MapType.ValueType))
		{
			return false;
		}
		break;
	}

	case ETypeKind::Pointer:
	{
		const FPointerType& PointerType = *NormalType.As<FPointerType>();
		if (!Require(PointerType.NegativeValueType) || !Require(PointerType.PositiveValueType))
		{
			return false;
		}
		break;
	}

	case ETypeKind::Reference:
	{
		const FReferenceType& ReferenceType = *NormalType.As<FReferenceType>();
		if (!Require(ReferenceType.NegativeValueType) || !Require(ReferenceType.PositiveValueType))
		{
			return false;
		}
		break;
	}

	case ETypeKind::Option:
		if (!Require(NormalType.As<FOptionType>()->ValueType))
		{
			return false;
		}
		break;

	case ETypeKind::TypeType:
	{
		const FTypeType& TypeType = *NormalType.As<FTypeType>();
		if (!Require(TypeType.NegativeType) || !Require(TypeType.PositiveType))
		{
			return false;
		}
		break;
	}

	case ETypeKind::Tuple:
		for (const TQueryHandle<FType>& ElementType : NormalType.As<FTupleType>()->Elements)
		{
			if (!Require(ElementType))
			{
				return false;
			}
		}
		break;

	case ETypeKind::Function:
	{
		const FFunctionType& FunctionType = *NormalType.As<FFunctionType>();
		if (!Require(FunctionType.ParamsType) || !Require(FunctionType.ReturnType))
		{
			return false;
		}
		break;
	}

	case ETypeKind::Variable:
	{
		const FTypeVariableType& TypeVariable = *NormalType.As<FTypeVariableType>();
		if (!Require(TypeVariable.NegativeType) || !Require(TypeVariable.PositiveType))
		{
			return false;
		}
		break;
	}

	case ETypeKind::Alias:
	case ETypeKind::Slot:
	default:
		// A flow type of no slot of the relation
		bOutNotHandled = true;
		return false;
	}

	PathStack.Pop();
	NonRecursiveTypes.Add(Type);
	return true;
}
} // namespace

bool IsRecursiveType(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type, bool& bOutRecursive)
{
	FRecursionCheckTypes PathStack;
	FRecursionCheckTypes NonRecursiveTypes;
	bool bNotHandled = false;
	bOutRecursive = !RequireTypeIsNotRecursive(Relation, PathStack, NonRecursiveTypes, Type, bNotHandled);
	return !bNotHandled;
}
