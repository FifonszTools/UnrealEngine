// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The screen size below which a mesh switches to its LOD material: r.MaterialLOD.ScreenSize, or with r.MaterialLOD.Distance the screen
// size of the mesh's bounds at that distance in the reference view.

#if WITH_LOW_LEVEL_TESTS

#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInterface.h"
#include "Math/PerspectiveMatrix.h"
#include "Math/UnrealMathUtility.h"
#include "RenderMath.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests::MaterialLODScreenSize
{

// Sets a console variable for the test at the higher of its own priority and code's, under the test's tag, and gives it back its value,
// its text and its priority afterwards: unsetting the tag removes the entry the test added to the priority history, and what is still
// different is set back.
struct FScopedConsoleVariable
{
	IConsoleVariable* Variable;
	FString SavedValue;
	EConsoleVariableFlags SavedSetBy;
	EConsoleVariableFlags SetBy;
	IConsoleVariable::FSetContext Context;

	explicit FScopedConsoleVariable(IConsoleVariable* InVariable)
		: Variable(InVariable)
		, SavedValue(InVariable->GetString())
		, SavedSetBy(EConsoleVariableFlags(InVariable->GetFlags() & ECVF_SetByMask))
		, SetBy(EConsoleVariableFlags(FMath::Max<uint32>(SavedSetBy, ECVF_SetByCode)))
		, Context(SetBy, TEXT("MaterialLODScreenSizeTest"))
	{
	}

	~FScopedConsoleVariable()
	{
		Variable->Unset(SetBy, Context.Tag);
		if (Variable->GetString() != SavedValue)
		{
			Variable->Set(*SavedValue, EConsoleVariableFlags(Variable->GetFlags() & ECVF_SetByMask));
		}
		Variable->SetFlags(EConsoleVariableFlags((Variable->GetFlags() & ~ECVF_SetByMask) | SavedSetBy));
	}

	void Set(float Value)
	{
		Variable->Set(Value, Context);
	}
};

} // namespace UE::RenderAssets::Tests::MaterialLODScreenSize

TEST_CASE("RenderAssets::MaterialLOD::The screen size for a radius comes from the screen size or the distance", "[RenderAssets][MaterialLOD]")
{
	using namespace UE::RenderAssets::Tests::MaterialLODScreenSize;

	IConsoleVariable* ScreenSizeVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MaterialLOD.ScreenSize"));
	IConsoleVariable* DistanceVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MaterialLOD.Distance"));
	REQUIRE(ScreenSizeVariable != nullptr);
	REQUIRE(DistanceVariable != nullptr);
	FScopedConsoleVariable ScreenSize(ScreenSizeVariable);
	FScopedConsoleVariable Distance(DistanceVariable);

	ScreenSize.Set(0.05f);
	REQUIRE(ScreenSizeVariable->GetFloat() == 0.05f);

	SECTION("Without a distance it is the screen size, whatever the radius")
	{
		Distance.Set(0.0f);
		REQUIRE(DistanceVariable->GetFloat() == 0.0f);
		CHECK(UE::MaterialLOD::GetScreenSizeForRadius(100.0f) == 0.05f);
		CHECK(UE::MaterialLOD::GetScreenSizeForRadius(1.0f) == 0.05f);
	}

	SECTION("With a distance it is the screen size of the bounds that far away, measured to their nearest point, in the reference view")
	{
		Distance.Set(1000.0f);
		REQUIRE(DistanceVariable->GetFloat() == 1000.0f);

		// The reference view is 90 degrees wide at 16:9, so its larger projection scale is 16 / 9.
		const FMatrix ReferenceProjection = FPerspectiveMatrix(90.0f * UE_PI / 360.0f, 1920.0f, 1080.0f, 0.01f);
		CHECK(UE::MaterialLOD::GetScreenSizeForRadius(100.0f) == ComputeBoundsScreenSize(FVector4::Zero(), 100.0f, FVector4(1100.0, 0.0, 0.0, 0.0), ReferenceProjection));
		CHECK(FMath::IsNearlyEqual(UE::MaterialLOD::GetScreenSizeForRadius(100.0f), 16.0f / 9.0f * 100.0f / 1100.0f, 1e-6f));

		// A larger mesh at the same distance covers more of the screen.
		CHECK(UE::MaterialLOD::GetScreenSizeForRadius(200.0f) > UE::MaterialLOD::GetScreenSizeForRadius(100.0f));
	}
}

#endif // WITH_LOW_LEVEL_TESTS
