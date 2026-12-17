// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeApplicationAnalysis.h"

#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseScope.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "HAL/Platform.h"
#include "Misc/ScopeExit.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

namespace
{
struct FTypeApplication
{
	FTypeRelationContext& Relation;

	// The scope of the expression whose type it is
	TQueryHandle<FScope> Scope;

	// The normal types the transform is in, none of which is gone into again
	TArray<TQueryHandle<FType>, TInlineAllocator<8>> VisitedTypes;

	bool bHandled = true;

	// As SemanticTypeUtils::Transform (LegacySemanticTypes.cpp:1240-1364) of NormalType, the normal type of a part: of a
	// flow type it is its child's
	TQueryHandle<FType> Transform(const TQueryHandle<FType>& NormalType, ETypePolarity TypePolarity, TQueryHandle<FType> (FTypeApplication::*F)(const TQueryHandle<FType>&, ETypePolarity))
	{
		if (NormalType.Get()->Kind == ETypeKind::Slot)
		{
			// TODO: a flow type that is of no slot of the analysis, whose child Transform goes into: no analysis makes one
			bHandled = false;
			return {};
		}
		return TransformType(Relation.Context, NormalType, TypePolarity, [this, F](const TQueryHandle<FType>& Part, ETypePolarity PartPolarity) { return (this->*F)(Part, PartPolarity); });
	}

	// As AsIdentityType (LSA:23924-23950). Null where nothing changes.
	TQueryHandle<FType> AsIdentityType(const TQueryHandle<FType>& Arg, ETypePolarity TypePolarity)
	{
		const TQueryHandle<FType> ArgNormalType = GetNormalTypeOrVariable(Relation, Arg);
		if (VisitedTypes.Contains(ArgNormalType))
		{
			return {};
		}
		VisitedTypes.Push(ArgNormalType);
		ON_SCOPE_EXIT { VisitedTypes.Pop(); };

		const TQueryHandle<FDesugaredPackage>& Package = Scope.Get()->Package;
		if (VerseLegacy::VerseFN::UploadedAtFNVersion::TypeAppliedToVoidIsTrue(Relation.UploadedAtFNVersion)
			|| (!Package.Identity.IsZero() && VerseLegacy::IsAPIScope(Package.Get()->Settings.Get()->Settings._VerseScope)))
		{
			if (ArgNormalType.Get()->Kind == ETypeKind::Void)
			{
				// As AssertConstrain
				if (Constrain(Relation, Arg, Relation.Context.Execute(GlobalTypeQuery, ETypeKind::Void)) != ESubtype::Yes)
				{
					bHandled = false;
					return {};
				}
				return Relation.Context.Execute(GlobalTypeQuery, ETypeKind::True);
			}
		}
		return Transform(ArgNormalType, TypePolarity, &FTypeApplication::AsIdentityType);
	}

	// As ApplyTypeToType (LSA:23966-24000). Null where nothing changes.
	TQueryHandle<FType> ApplyTypeToType(const TQueryHandle<FType>& Arg, ETypePolarity TypePolarity)
	{
		const TQueryHandle<FType> ArgNormalType = GetNormalTypeOrVariable(Relation, Arg);
		if (VisitedTypes.Contains(ArgNormalType))
		{
			return {};
		}
		VisitedTypes.Push(ArgNormalType);
		ON_SCOPE_EXIT { VisitedTypes.Pop(); };

		if (const FTypeType* ArgTypeType = ArgNormalType.Get()->As<FTypeType>())
		{
			bool bChanged = false;
			TQueryHandle<FType> ArgNegativeType = ArgTypeType->NegativeType;
			if (const TQueryHandle<FType> NewArgNegativeType = AsIdentityType(ArgNegativeType, FlipPolarity(TypePolarity)); !NewArgNegativeType.IsNullOrEmpty())
			{
				ArgNegativeType = NewArgNegativeType;
				bChanged = true;
			}
			TQueryHandle<FType> ArgPositiveType = ArgTypeType->PositiveType;
			if (const TQueryHandle<FType> NewArgPositiveType = AsIdentityType(ArgPositiveType, TypePolarity); !NewArgPositiveType.IsNullOrEmpty())
			{
				ArgPositiveType = NewArgPositiveType;
				bChanged = true;
			}
			if (bChanged)
			{
				return Relation.Context.Execute(TypeTypeQuery, ArgNegativeType, ArgPositiveType, ArgTypeType->Constraints);
			}
			return {};
		}
		return Transform(ArgNormalType, TypePolarity, &FTypeApplication::ApplyTypeToType);
	}
};
} // namespace

bool ApplyTypeToType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type, TQueryHandle<FType>& OutType)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	return ApplyTypeToType(Relation, Analysis.Scope, Type, OutType);
}

bool ApplyTypeToType(FTypeRelationContext& Relation, const TQueryHandle<FScope>& Scope, const TQueryHandle<FType>& Type, TQueryHandle<FType>& OutType)
{
	FTypeApplication Application{Relation, Scope};
	const TQueryHandle<FType> NewType = Application.ApplyTypeToType(Type, ETypePolarity::Positive);
	OutType = NewType.IsNullOrEmpty() ? Type : NewType;
	return Application.bHandled;
}
