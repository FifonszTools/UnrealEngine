// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "ComponentVisualizers/IconStackLayout.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FIconStackArcConstrainedViewportTest, "Entity.InteractiveVisualizers.IconStack.Arc.ConstrainedViewport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FIconStackArcConstrainedViewportTest::RunTest(const FString& Parameters)
{
	using namespace UE::InteractiveVisualizers::Entity::IconStackLayout;

	FInputs Inputs;
	Inputs.ViewRect = FBox2D(FVector2D(101.0, 57.0), FVector2D(157.0, 113.0));
	Inputs.Origin = FVector2D(102.0, 58.0);
	Inputs.RootName = TEXT("A constrained root label");
	Inputs.BackName = TEXT("< Parent");
	TArray<FItem> Items;
	Items.SetNum(4);
	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		Items[Index].Name = FString::Printf(TEXT("Item %d with a long label"), Index);
	}
	Inputs.Items = Items;

	FLayout Layout;
	BuildArc(Inputs, Layout);
	const auto IsInsideView = [&Inputs](const FBox2D& Rect)
	{
		return Rect.bIsValid
			&& Rect.Min.X >= Inputs.ViewRect.Min.X - KINDA_SMALL_NUMBER
			&& Rect.Min.Y >= Inputs.ViewRect.Min.Y - KINDA_SMALL_NUMBER
			&& Rect.Max.X <= Inputs.ViewRect.Max.X + KINDA_SMALL_NUMBER
			&& Rect.Max.Y <= Inputs.ViewRect.Max.Y + KINDA_SMALL_NUMBER;
	};
	TestTrue(TEXT("Arc bounds use the offset viewport"), IsInsideView(Layout.Bounds));
	TestTrue(TEXT("Root label fits the viewport edge"), IsInsideView(Layout.RootRect));
	TestTrue(TEXT("Back label fits the viewport edge"), IsInsideView(Layout.BackRect));
	TestTrue(TEXT("Back remains hit-testable"), Layout.BackRect.bIsValid && FindTarget(Layout, Layout.BackRect.GetCenter()).Kind == ETargetKind::Back);
	TestTrue(TEXT("Too-large arc collapses to one fallback target"), Layout.Placed.Num() == 1 && Layout.NumMore == Items.Num());
	if (Layout.Placed.Num() == 1)
	{
		TestTrue(TEXT("The fallback button opens the list"), FindTarget(Layout, Layout.Placed[0].IconRect.GetCenter()).Kind == ETargetKind::More);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FIconStackListConstrainedViewportTest, "Entity.InteractiveVisualizers.IconStack.List.ConstrainedViewport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FIconStackListConstrainedViewportTest::RunTest(const FString& Parameters)
{
	using namespace UE::InteractiveVisualizers::Entity::IconStackLayout;

	FInputs Inputs;
	Inputs.ViewRect = FBox2D(FVector2D(100.0, 40.0), FVector2D(360.0, 210.0));
	Inputs.Origin = FVector2D(120.0, 198.0);
	Inputs.RootName = TEXT("A root near the edge");
	Inputs.BackName = TEXT("< Back to parent");
	TArray<FItem> Items;
	Items.SetNum(24);
	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		Items[Index].Name = FString::Printf(TEXT("Item %d with a label"), Index);
	}
	Inputs.Items = Items;

	FLayout Layout;
	BuildList(Inputs, Layout);
	const auto IsInsideView = [&Inputs](const FBox2D& Rect)
	{
		return Rect.bIsValid
			&& Rect.Min.X >= Inputs.ViewRect.Min.X - KINDA_SMALL_NUMBER
			&& Rect.Min.Y >= Inputs.ViewRect.Min.Y - KINDA_SMALL_NUMBER
			&& Rect.Max.X <= Inputs.ViewRect.Max.X + KINDA_SMALL_NUMBER
			&& Rect.Max.Y <= Inputs.ViewRect.Max.Y + KINDA_SMALL_NUMBER;
	};
	TestTrue(TEXT("List bounds use the offset viewport"), IsInsideView(Layout.Bounds));
	TestTrue(TEXT("List panel fits the viewport edge"), IsInsideView(Layout.PanelRect));
	TestTrue(TEXT("Root label fits the viewport edge"), IsInsideView(Layout.RootRect));
	TestTrue(TEXT("Back label fits the viewport edge"), IsInsideView(Layout.BackRect));
	TestTrue(TEXT("Back remains hit-testable"), FindTarget(Layout, Layout.BackRect.GetCenter()).Kind == ETargetKind::Back);
	TestTrue(TEXT("Constrained list reports omitted items"), Layout.NumLeft > 0);
	TestTrue(TEXT("Overflow retains the Outliner fallback"), Layout.Footer.Contains(TEXT("pick them in the Outliner")));

	Inputs.Items = TConstArrayView<FItem>();
	Inputs.bOpenedFromArc = true;
	BuildList(Inputs, Layout);
	TestTrue(TEXT("Empty list has valid layout bounds"), Layout.Bounds.bIsValid);
	TestTrue(TEXT("Empty list back target remains available"), Layout.FewerRect.bIsValid && FindTarget(Layout, Layout.FewerRect.GetCenter()).Kind == ETargetKind::Fewer);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
