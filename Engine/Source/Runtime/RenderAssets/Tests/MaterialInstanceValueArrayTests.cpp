// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// CompareValueArraysByExpressionGUID, which UMaterialInstance::Equivalent and the building instance parameters use.

#if WITH_LOW_LEVEL_TESTS

#include "Materials/MaterialInstance.h"
#include "Misc/Guid.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests::MaterialInstanceValueArrays
{

static FScalarParameterValue MakeScalar(const TCHAR* Name, const FGuid& ExpressionGuid, float Value, int32 LayerIndex = INDEX_NONE)
{
	FScalarParameterValue Parameter;
	Parameter.ParameterInfo = FMaterialParameterInfo(FName(Name), LayerIndex == INDEX_NONE ? GlobalParameter : LayerParameter, LayerIndex);
#if WITH_EDITORONLY_DATA
	Parameter.ExpressionGUID = ExpressionGuid;
#endif
	Parameter.ParameterValue = Value;
	return Parameter;
}

TEST_CASE("RenderAssets::MaterialInstanceValueArrays::Equal sets compare equal in any order when entries share a GUID", "[RenderAssets][MaterialInstance]")
{
	// Layer parameters of one expression share its GUID, so the GUID alone does not give the sort a fixed order.
	const FGuid Shared = FGuid::NewGuid();
	const FGuid Other = FGuid::NewGuid();
	const TArray<FScalarParameterValue> A = { MakeScalar(TEXT("Roughness"), Shared, 0.25f, 0), MakeScalar(TEXT("Roughness"), Shared, 0.5f, 1), MakeScalar(TEXT("Tint"), Other, 1.f) };
	const TArray<FScalarParameterValue> B = { MakeScalar(TEXT("Roughness"), Shared, 0.5f, 1), MakeScalar(TEXT("Roughness"), Shared, 0.25f, 0), MakeScalar(TEXT("Tint"), Other, 1.f) };
	const TArray<FScalarParameterValue> C = { MakeScalar(TEXT("Tint"), Other, 1.f), MakeScalar(TEXT("Roughness"), Shared, 0.25f, 0), MakeScalar(TEXT("Roughness"), Shared, 0.5f, 1) };

	CHECK(CompareValueArraysByExpressionGUID(A, B));
	CHECK(CompareValueArraysByExpressionGUID(B, A));
	CHECK(CompareValueArraysByExpressionGUID(A, C));
	CHECK(CompareValueArraysByExpressionGUID(B, C));
}

TEST_CASE("RenderAssets::MaterialInstanceValueArrays::Different sets still compare different", "[RenderAssets][MaterialInstance]")
{
	const FGuid Shared = FGuid::NewGuid();
	const TArray<FScalarParameterValue> A = { MakeScalar(TEXT("Roughness"), Shared, 0.25f, 0), MakeScalar(TEXT("Roughness"), Shared, 0.5f, 1) };
	// The same values on swapped layers
	const TArray<FScalarParameterValue> SwappedLayers = { MakeScalar(TEXT("Roughness"), Shared, 0.25f, 1), MakeScalar(TEXT("Roughness"), Shared, 0.5f, 0) };
	const TArray<FScalarParameterValue> OtherValue = { MakeScalar(TEXT("Roughness"), Shared, 0.25f, 0), MakeScalar(TEXT("Roughness"), Shared, 0.75f, 1) };
	const TArray<FScalarParameterValue> OtherName = { MakeScalar(TEXT("Roughness"), Shared, 0.25f, 0), MakeScalar(TEXT("Metallic"), Shared, 0.5f, 1) };
	const TArray<FScalarParameterValue> Shorter = { MakeScalar(TEXT("Roughness"), Shared, 0.25f, 0) };

	CHECK(CompareValueArraysByExpressionGUID(A, A));
	CHECK_FALSE(CompareValueArraysByExpressionGUID(A, SwappedLayers));
	CHECK_FALSE(CompareValueArraysByExpressionGUID(A, OtherValue));
	CHECK_FALSE(CompareValueArraysByExpressionGUID(A, OtherName));
	CHECK_FALSE(CompareValueArraysByExpressionGUID(A, Shorter));
	CHECK(CompareValueArraysByExpressionGUID(TArray<FScalarParameterValue>(), TArray<FScalarParameterValue>()));
}

} // namespace UE::RenderAssets::Tests::MaterialInstanceValueArrays

#endif // WITH_LOW_LEVEL_TESTS
