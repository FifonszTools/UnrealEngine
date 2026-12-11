// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

#include "GaussianSplat.h"
#include "GaussianSplatBuilder.h"
#include "GaussianSplatCluster.h"
#include "GaussianSplatComponent.h"
#include "GaussianSplatEditMasks.h"
#include "GaussianSplatEditSession.h"
#include "GaussianSplatFormats.h"

#include "ConvexVolume.h"
#include "Math/Box.h"
#include "Math/Ray.h"
#include "Math/Sphere.h"
#include "Math/Transform.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

namespace GaussianSplat::EditMaskTests
{
	// 200 splats along +X, splat N at (N, 0, 0) with SH value N. With 64-splat clusters LOD0 has clusters of 64, 64, 64 and 8.
	constexpr int32 NumLineSplats = 200;

	TStrongObjectPtr<UGaussianSplat> MakeLineAsset()
	{
		FGaussianSplatBuilder Builder;
		Builder.BaseData.SetNum(NumLineSplats);
		Builder.SHData.SetNum(NumLineSplats);
		for (int32 Index = 0; Index < NumLineSplats; ++Index)
		{
			Builder.BaseData[Index].Position = FVector3f(float(Index), 0.0f, 0.0f);
			Builder.BaseData[Index].Scale = FVector3f(0.01f);
			Builder.SHData[Index] = FVector3f(float(Index));
		}
		Builder.CalculateBounds();

		TStrongObjectPtr<UGaussianSplat> Asset(NewObject<UGaussianSplat>(GetTransientPackage(), NAME_None, RF_Transient));
		// The float format builds directly instead of going through the derived data cache
		Asset->SetUseQuantizedFormat(false);
		Asset->SetData(Builder);
		return Asset;
	}

	TStrongObjectPtr<UGaussianSplatComponent> MakeComponent(UGaussianSplat* Asset)
	{
		TStrongObjectPtr<UGaussianSplatComponent> Component(NewObject<UGaussianSplatComponent>(GetTransientPackage(), NAME_None, RF_Transient));
		Component->Asset = Asset;
		return Component;
	}

	// A line asset with a session editing it, drawn by a component showing its source preview
	struct FEditFixture
	{
		TStrongObjectPtr<UGaussianSplat> Asset;
		TStrongObjectPtr<UGaussianSplat> SourcePreview;
		TStrongObjectPtr<UGaussianSplatComponent> Component;
		TStrongObjectPtr<UGaussianSplatEditSession> Session;
	};

	// Rebuilds Asset with clusters of up to ClusterSize splats, as editing the property in the details panel does
	void SetMaxSplatsPerCluster(UGaussianSplat& Asset, int32 ClusterSize)
	{
		FIntProperty* Property = FindFProperty<FIntProperty>(UGaussianSplat::StaticClass(), TEXT("MaxSplatsPerCluster"));
		Asset.PreEditChange(Property);
		Property->SetPropertyValue_InContainer(&Asset, ClusterSize);
		FPropertyChangedEvent Event(Property);
		Asset.PostEditChangeProperty(Event);
	}

	FEditFixture MakeEditFixture(int32 ClusterSize = 64)
	{
		FEditFixture Fixture;
		Fixture.Asset = MakeLineAsset();
		if (ClusterSize != 64)
		{
			SetMaxSplatsPerCluster(*Fixture.Asset, ClusterSize);
		}
		Fixture.SourcePreview.Reset(Fixture.Asset->CreateSourcePreview(Fixture.Asset->GetSHDegree()));
		Fixture.Component = MakeComponent(Fixture.SourcePreview.Get());
		Fixture.Session.Reset(NewObject<UGaussianSplatEditSession>(GetTransientPackage(), NAME_None, RF_Transient));
		Fixture.Session->Initialize(Fixture.Asset.Get(), Fixture.Component.Get());
		Fixture.Session->SetSourcePreview(Fixture.SourcePreview.Get());
		return Fixture;
	}

	// Axis-aligned box volume with outward-facing planes, as FConvexVolume expects
	FConvexVolume MakeBoxVolume(const FVector& Min, const FVector& Max)
	{
		TArray<FPlane, TInlineAllocator<6>> Planes;
		Planes.Add(FPlane(FVector(1.0, 0.0, 0.0), Max.X));
		Planes.Add(FPlane(FVector(-1.0, 0.0, 0.0), -Min.X));
		Planes.Add(FPlane(FVector(0.0, 1.0, 0.0), Max.Y));
		Planes.Add(FPlane(FVector(0.0, -1.0, 0.0), -Min.Y));
		Planes.Add(FPlane(FVector(0.0, 0.0, 1.0), Max.Z));
		Planes.Add(FPlane(FVector(0.0, 0.0, -1.0), -Min.Z));
		return FConvexVolume(Planes);
	}

	// Selects line splats with X in [MinX, MaxX]
	FConvexVolume MakeLineRange(double MinX, double MaxX)
	{
		return MakeBoxVolume(FVector(MinX, -1.0, -1.0), FVector(MaxX, 1.0, 1.0));
	}

	// Tests that the LOD0 runtime splats of a line asset are exactly its splats whose bit in HiddenMask is clear, in order
	bool TestLOD0IsVisibleSplats(FAutomationTestBase& Test, const UGaussianSplat& Asset, TConstArrayView<uint64> HiddenMask)
	{
		const FGaussianSplatFormatFloat* Runtime = Asset.GetRuntimeData<FGaussianSplatFormatFloat>();
		if (Runtime == nullptr)
		{
			Test.AddError(TEXT("Asset has no float runtime data"));
			return false;
		}

		TArray<FGaussianSplatFormat::FDataRange> LevelTable;
		if (!Test.TestTrue(TEXT("Runtime data has a level table"), Runtime->BuildLevelTable(LevelTable)))
		{
			return false;
		}

		const FGaussianSplatFormat::FDataRange& LOD0 = LevelTable[0];
		const uint32 LOD0End = LOD0.SplatOffset + LOD0.SplatCount;
		const int32 SHDimension = Runtime->GetSHDimension();
		uint32 RuntimeIndex = LOD0.SplatOffset;
		for (int32 SplatIndex = 0; SplatIndex < NumLineSplats; ++SplatIndex)
		{
			if (EditMasks::TestBit(HiddenMask, uint32(SplatIndex)))
			{
				continue;
			}

			if (RuntimeIndex >= LOD0End)
			{
				Test.AddError(FString::Printf(TEXT("LOD0 ends before visible splat %d"), SplatIndex));
				return false;
			}

			if (Runtime->BaseData[RuntimeIndex].Position.X != float(SplatIndex) || Runtime->SHData[int64(RuntimeIndex) * SHDimension].X != float(SplatIndex))
			{
				Test.AddError(FString::Printf(TEXT("LOD0 splat %u is not visible splat %d"), RuntimeIndex, SplatIndex));
				return false;
			}
			++RuntimeIndex;
		}

		return Test.TestEqual(TEXT("LOD0 holds only visible splats"), RuntimeIndex, LOD0End);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskBitsTest, "GaussianSplat.EditMasks.Bits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskBitsTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMasks;

	TestEqual(TEXT("CreateBitMask(0)"), CreateBitMask(0), uint64(0));
	TestEqual(TEXT("CreateBitMask(1)"), CreateBitMask(1), uint64(1));
	TestEqual(TEXT("CreateBitMask(63)"), CreateBitMask(63), ~uint64(0) >> 1);
	TestEqual(TEXT("CreateBitMask(64)"), CreateBitMask(64), ~uint64(0));
	TestEqual(TEXT("CreateBitMask clamps"), CreateBitMask(100), ~uint64(0));

	const uint64 Masks[] = { 0x8000000000000001ull, 0x0000000000000005ull };
	TestTrue(TEXT("First bit"), TestBit(Masks, 0));
	TestFalse(TEXT("Clear bit"), TestBit(Masks, 1));
	TestTrue(TEXT("Last bit of a word"), TestBit(Masks, 63));
	TestTrue(TEXT("Bit in the second word"), TestBit(Masks, 66));
	TestFalse(TEXT("Bit past the end"), TestBit(Masks, 128));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskClustersTest, "GaussianSplat.EditMasks.EditableClusters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskClustersTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const TStrongObjectPtr<UGaussianSplat> Asset = MakeLineAsset();
	const TConstArrayView<FGaussianSplatCluster> Clusters = GaussianSplat::EditMasks::GetEditableLOD0Clusters(*Asset);
	if (!TestEqual(TEXT("LOD0 cluster count"), Clusters.Num(), 4))
	{
		return false;
	}

	TestEqual(TEXT("First cluster size"), Clusters[0].SplatCount, 64u);
	TestEqual(TEXT("Last cluster size"), Clusters[3].SplatCount, 8u);
	TestEqual(TEXT("Last cluster offset"), Clusters[3].SplatOffset - Clusters[0].SplatOffset, 192u);

	Asset->SetHiddenSplatMask({ 0x3FF });
	TestTrue(TEXT("No editable clusters in runtime data without the hidden splats"), GaussianSplat::EditMasks::GetEditableLOD0Clusters(*Asset).IsEmpty());

	const TStrongObjectPtr<UGaussianSplat> SourcePreview(Asset->CreateSourcePreview(Asset->GetSHDegree()));
	TestFalse(TEXT("Editable clusters in the source preview of an asset with hidden splats"), GaussianSplat::EditMasks::GetEditableLOD0Clusters(*SourcePreview).IsEmpty());

	const TStrongObjectPtr<UGaussianSplat> EmptyAsset(NewObject<UGaussianSplat>(GetTransientPackage(), NAME_None, RF_Transient));
	TestTrue(TEXT("No editable clusters without data"), GaussianSplat::EditMasks::GetEditableLOD0Clusters(*EmptyAsset).IsEmpty());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskSourcePreviewTest, "GaussianSplat.EditMasks.SourcePreview",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskSourcePreviewTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const TStrongObjectPtr<UGaussianSplat> Asset = MakeLineAsset();
	const TStrongObjectPtr<UGaussianSplat> UnmaskedPreview(Asset->CreateSourcePreview(Asset->GetSHDegree()));
	TestLOD0IsVisibleSplats(*this, *UnmaskedPreview, {});

	const uint32 RevisionBeforeMask = Asset->GetSourceDataRevision();
	const TArray<uint64> HiddenMask = { 0x3FF, uint64(1) << (100 - 64), 0, 0 };
	Asset->SetHiddenSplatMask(TArray<uint64>(HiddenMask));
	TestEqual(TEXT("A hidden mask change keeps the source data revision"), Asset->GetSourceDataRevision(), RevisionBeforeMask);
	TestLOD0IsVisibleSplats(*this, *Asset, HiddenMask);

	const TStrongObjectPtr<UGaussianSplat> MaskedPreview(Asset->CreateSourcePreview(Asset->GetSHDegree()));
	TestEqual(TEXT("Source preview keeps the source splat count"), MaskedPreview->GetNumSplats(), NumLineSplats);
	TestLOD0IsVisibleSplats(*this, *MaskedPreview, {});

	Asset->SetUseQuantizedFormat(true);
	TestNotEqual(TEXT("A build setting change raises the source data revision"), Asset->GetSourceDataRevision(), RevisionBeforeMask);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskConvexTest, "GaussianSplat.EditMasks.SelectByConvexVolume",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskConvexTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const FEditFixture Fixture = MakeEditFixture();
	UGaussianSplatEditSession* Session = Fixture.Session.Get();

	const UGaussianSplatComponent* Component = Fixture.Component.Get();
	Component->ConsumeEditPreviewChanged();
	Session->SelectByConvexVolume(MakeLineRange(-1.0, 63.5), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Whole first cluster"), Session->GetNumSelectedSplats(), int64(64));
	TestTrue(TEXT("Selection marks the component's edits changed"), Component->ConsumeEditPreviewChanged());

	Session->SelectByConvexVolume(MakeLineRange(10.5, 20.5), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Replace with part of a cluster"), Session->GetNumSelectedSplats(), int64(10));

	Session->SelectByConvexVolume(MakeLineRange(100.5, 101.5), EGaussianSplatSelectionMode::Add);
	TestEqual(TEXT("Add in another cluster"), Session->GetNumSelectedSplats(), int64(11));

	Session->SelectByConvexVolume(MakeLineRange(15.5, 16.5), EGaussianSplatSelectionMode::Subtract);
	TestEqual(TEXT("Subtract"), Session->GetNumSelectedSplats(), int64(10));

	Session->SelectByConvexVolume(MakeLineRange(-1.0, 300.0), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Everything, including the partial last cluster"), Session->GetNumSelectedSplats(), int64(NumLineSplats));

	Session->InvertSelection();
	TestFalse(TEXT("Invert of everything is empty"), Session->HasSelectedSplats());

	Session->SelectByConvexVolume(MakeLineRange(10.5, 20.5), EGaussianSplatSelectionMode::Replace);
	TestTrue(TEXT("Selection before the empty hit"), Session->HasSelectedSplats());
	Session->SelectByConvexVolume(MakeLineRange(500.0, 600.0), EGaussianSplatSelectionMode::Replace);
	TestFalse(TEXT("Replace with an empty hit clears"), Session->HasSelectedSplats());

	// Two splats either side of a word boundary
	Session->SelectByConvexVolume(MakeLineRange(62.5, 64.5), EGaussianSplatSelectionMode::Replace);
	TArray<FGaussianSplatEditMask> Mask;
	GaussianSplat::EditMasks::BuildEditMask(*Session, Mask);
	if (TestEqual(TEXT("One entry per 64 splats"), Mask.Num(), 4))
	{
		TestEqual(TEXT("Splat 63"), Mask[0].Selected, uint64(1) << 63);
		TestEqual(TEXT("Splat 64"), Mask[1].Selected, uint64(1));
	}

	Session->SetSourcePreview(nullptr);
	Session->SelectByConvexVolume(MakeLineRange(-1.0, 300.0), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Selection is unchanged without a source preview"), Session->GetNumSelectedSplats(), int64(2));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskSphereTest, "GaussianSplat.EditMasks.SelectBySphere",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskSphereTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const FEditFixture Fixture = MakeEditFixture();
	UGaussianSplatEditSession* Session = Fixture.Session.Get();

	Session->SelectBySphere(FSphere(FVector(50.0, 0.0, 0.0), 5.2), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Splats 45 to 55"), Session->GetNumSelectedSplats(), int64(11));

	Session->SelectBySphere(FSphere(FVector(32.0, 0.0, 0.0), 100.0), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Cluster fully inside the sphere"), Session->GetNumSelectedSplats(), int64(133));

	Session->SelectBySphere(FSphere(FVector(32.0, 0.0, 0.0), 2.5), EGaussianSplatSelectionMode::Subtract);
	TestEqual(TEXT("Subtract"), Session->GetNumSelectedSplats(), int64(128));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskTransformTest, "GaussianSplat.EditMasks.ComponentTransform",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskTransformTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const FEditFixture Fixture = MakeEditFixture();
	UGaussianSplatEditSession* Session = Fixture.Session.Get();
	UGaussianSplatComponent* Component = Fixture.Component.Get();

	// Splat N is at world X = 100 + 2N
	const FTransform LocalToWorld(FQuat::Identity, FVector(100.0, 0.0, 0.0), FVector(2.0));
	Component->SetWorldTransform(LocalToWorld);
	if (!TestTrue(TEXT("Component transform applied"), Component->GetComponentTransform().Equals(LocalToWorld)))
	{
		return false;
	}

	Session->SelectByConvexVolume(MakeBoxVolume(FVector(119.5, -1.0, -1.0), FVector(140.5, 1.0, 1.0)), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Convex volume, splats 10 to 20"), Session->GetNumSelectedSplats(), int64(11));

	Session->SelectBySphere(FSphere(FVector(200.0, 0.0, 0.0), 10.5), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Sphere, splats 45 to 55"), Session->GetNumSelectedSplats(), int64(11));

	FVector Hit;
	if (TestTrue(TEXT("Line trace hits"), Session->LineTraceSplat(FRay(FVector(200.0, -100.0, 0.0), FVector(0.0, 1.0, 0.0)), 1.0f, Hit)))
	{
		TestTrue(TEXT("Line trace hit is splat 50 in world space"), Hit.Equals(FVector(200.0, 0.0, 0.0), 0.001));
	}

	// Mirroring flips the plane orientation during the local transform
	Component->SetWorldTransform(FTransform(FQuat::Identity, FVector::ZeroVector, FVector(-1.0, 1.0, 1.0)));
	Session->SelectByConvexVolume(MakeBoxVolume(FVector(-20.5, -1.0, -1.0), FVector(-9.5, 1.0, 1.0)), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Mirrored convex volume, splats 10 to 20"), Session->GetNumSelectedSplats(), int64(11));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskHideUnhideTest, "GaussianSplat.EditMasks.HideAndUnhide",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskHideUnhideTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const FEditFixture Fixture = MakeEditFixture();
	UGaussianSplatEditSession* Session = Fixture.Session.Get();

	Session->SelectByConvexVolume(MakeLineRange(-1.0, 9.5), EGaussianSplatSelectionMode::Replace);
	const UGaussianSplatComponent* Component = Fixture.Component.Get();
	Component->ConsumeEditPreviewChanged();
	Session->HideSelected();
	TestTrue(TEXT("Hiding marks the component's edits changed"), Component->ConsumeEditPreviewChanged());
	TestFalse(TEXT("Hiding clears the selection"), Session->HasSelectedSplats());
	TestEqual(TEXT("Pending hides"), Session->GetNumPendingHides(), int64(10));
	TestTrue(TEXT("Hiding leaves changes pending"), Session->HasPendingChanges());
	TestFalse(TEXT("The asset is unchanged until Apply"), Fixture.Asset->HasHiddenSplats());

	Session->SelectByConvexVolume(MakeLineRange(-1.0, 20.5), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Hidden splats are not selectable"), Session->GetNumSelectedSplats(), int64(11));
	TestTrue(TEXT("Selection has visible splats"), Session->HasSelectedVisibleSplats());

	Session->InvertSelection();
	TestEqual(TEXT("Invert skips hidden splats"), Session->GetNumSelectedSplats(), int64(NumLineSplats - 10 - 11));

	TArray<FGaussianSplatEditMask> Mask;
	GaussianSplat::EditMasks::BuildEditMask(*Session, Mask);
	if (TestEqual(TEXT("One entry per 64 splats"), Mask.Num(), 4))
	{
		TestEqual(TEXT("Mask 0 working hidden"), Mask[0].WorkingHidden, uint64(0x3FF));
		TestEqual(TEXT("Mask 0 selected"), Mask[0].Selected, ~uint64(0) << 21);
		TestEqual(TEXT("Last mask selected"), Mask[3].Selected, uint64(0xFF));
		TestEqual(TEXT("Last mask working hidden"), Mask[3].WorkingHidden, uint64(0));
	}

	FVector Hit;
	if (TestTrue(TEXT("Line trace hits the first visible splat"), Session->LineTraceSplat(FRay(FVector(-10.0, 0.0, 0.0), FVector(1.0, 0.0, 0.0)), 1.0f, Hit)))
	{
		TestTrue(TEXT("Line trace hit is splat 10"), Hit.Equals(FVector(10.0, 0.0, 0.0), 0.001));
	}
	TestFalse(TEXT("Line trace ignores a hidden splat"), Session->LineTraceSplat(FRay(FVector(5.0, -100.0, 0.0), FVector(0.0, 1.0, 0.0)), 1.0f, Hit));

	Session->ResetVisibility();
	TestFalse(TEXT("Reset leaves nothing hidden"), Session->HasWorkingHiddenSplats());
	TestFalse(TEXT("Hide then reset leaves nothing pending"), Session->HasPendingChanges());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskApplyTest, "GaussianSplat.EditMasks.ApplyRevertReset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskApplyTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const FEditFixture Fixture = MakeEditFixture();
	UGaussianSplatEditSession* Session = Fixture.Session.Get();
	UGaussianSplat* Asset = Fixture.Asset.Get();

	Session->SelectByConvexVolume(MakeLineRange(-1.0, 9.5), EGaussianSplatSelectionMode::Replace);
	Session->HideSelected();
	Session->SelectByConvexVolume(MakeLineRange(-1.0, 20.5), EGaussianSplatSelectionMode::Replace);

	const UGaussianSplatComponent* Component = Fixture.Component.Get();
	Component->ConsumeEditPreviewChanged();
	Session->Apply();
	TestTrue(TEXT("Apply marks the component's edits changed"), Component->ConsumeEditPreviewChanged());
	TestFalse(TEXT("Apply leaves nothing pending"), Session->HasPendingChanges());
	TestFalse(TEXT("Apply clears the selection"), Session->HasSelectedSplats());
	TestEqual(TEXT("Applied hidden count"), Asset->GetNumHiddenSplats(), 10);
	TestTrue(TEXT("Working mask matches the applied mask"), Session->HasWorkingHiddenSplats());
	TestLOD0IsVisibleSplats(*this, *Asset, Asset->GetHiddenSplatMask());

	Session->SelectByConvexVolume(MakeLineRange(-1.0, 20.5), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Applied-hidden splats are not selectable"), Session->GetNumSelectedSplats(), int64(11));

	TArray<FGaussianSplatEditMask> Mask;
	GaussianSplat::EditMasks::BuildEditMask(*Session, Mask);
	if (TestFalse(TEXT("Masks after Apply"), Mask.IsEmpty()))
	{
		TestEqual(TEXT("Mask 0 working hidden"), Mask[0].WorkingHidden, uint64(0x3FF));
		TestEqual(TEXT("Mask 0 selected in editor order"), Mask[0].Selected, uint64(0x1FFC00));
	}

	Session->HideSelected();
	TestEqual(TEXT("Hiding after Apply is pending"), Session->GetNumPendingHides(), int64(11));
	TestEqual(TEXT("Asset unchanged until Apply"), Asset->GetNumHiddenSplats(), 10);

	Session->Revert();
	TestFalse(TEXT("Revert leaves nothing pending"), Session->HasPendingChanges());
	TestTrue(TEXT("Revert restores the applied mask"), Session->HasWorkingHiddenSplats());

	Session->ResetVisibility();
	TestFalse(TEXT("Reset shows every splat in the working mask"), Session->HasWorkingHiddenSplats());
	TestEqual(TEXT("Reset is pending"), Session->GetNumPendingUnhides(), int64(10));
	TestEqual(TEXT("Reset leaves the asset unchanged"), Asset->GetNumHiddenSplats(), 10);

	Session->Apply();
	TestFalse(TEXT("Applying a reset clears the asset's mask"), Asset->HasHiddenSplats());
	TestFalse(TEXT("Nothing pending after applying a reset"), Session->HasPendingChanges());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskOutsideChangeTest, "GaussianSplat.EditMasks.OutsideChange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskOutsideChangeTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const FEditFixture Fixture = MakeEditFixture();
	UGaussianSplatEditSession* Session = Fixture.Session.Get();

	Session->SelectByConvexVolume(MakeLineRange(-1.0, 9.5), EGaussianSplatSelectionMode::Replace);
	Session->HideSelected();

	Fixture.Asset->SetHiddenSplatMask({ 0, 0, 0, uint64(1) << 7 });
	TestFalse(TEXT("An outside mask change discards the pending changes"), Session->HasPendingChanges());
	TestTrue(TEXT("The working mask follows the asset's mask"), GaussianSplat::EditMasks::TestBit(Session->GetWorkingHiddenMask(), 199));
	TestFalse(TEXT("Discarded hides are gone"), GaussianSplat::EditMasks::TestBit(Session->GetWorkingHiddenMask(), 0));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskPreviewTest, "GaussianSplat.EditMasks.PreviewComponent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskPreviewTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const FEditFixture Fixture = MakeEditFixture();
	UGaussianSplatEditSession* Session = Fixture.Session.Get();
	TestTrue(TEXT("Component draws the session"), Fixture.Component->GetEditSession() == Session);

	Session->SelectByConvexVolume(MakeLineRange(-1.0, 9.5), EGaussianSplatSelectionMode::Replace);
	TestEqual(TEXT("Selects from the source asset"), Session->GetNumSelectedSplats(), int64(10));

	Session->HideSelected();
	Session->Apply();
	TestTrue(TEXT("Applies to the source asset"), Fixture.Asset->HasHiddenSplats());
	TestFalse(TEXT("Source preview is unchanged"), Fixture.SourcePreview->HasHiddenSplats());
	TestFalse(TEXT("Source preview stays editable"), GaussianSplat::EditMasks::GetEditableLOD0Clusters(*Fixture.SourcePreview).IsEmpty());

	Session->Shutdown();
	TestTrue(TEXT("Shutdown detaches the component"), Fixture.Component->GetEditSession() == nullptr);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskHiddenMaskTest, "GaussianSplat.EditMasks.HiddenMask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskHiddenMaskTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const TStrongObjectPtr<UGaussianSplat> Asset = MakeLineAsset();

	Asset->SetHiddenSplatMask({ ~uint64(0), ~uint64(0), ~uint64(0), ~uint64(0), ~uint64(0) });
	if (TestEqual(TEXT("Extra words are dropped"), Asset->GetHiddenSplatMask().Num(), 4))
	{
		TestEqual(TEXT("Bits past the splat count are cleared"), Asset->GetHiddenSplatMask()[3], uint64(0xFF));
	}

	Asset->SetHiddenSplatMask({ 0, 0, 0, 0 });
	TestFalse(TEXT("An all-zero mask is stored as empty"), Asset->HasHiddenSplats());

	Asset->SetHiddenSplatMask({ 1 });
	FGaussianSplatBuilder Builder;
	Builder.BaseData.SetNum(1);
	Builder.SHData.SetNum(1);
	Builder.CalculateBounds();
	Asset->SetData(Builder);
	TestFalse(TEXT("SetData clears the hidden mask"), Asset->HasHiddenSplats());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskFilteredBuildTest, "GaussianSplat.EditMasks.FilteredBuild",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskFilteredBuildTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;

	const TStrongObjectPtr<UGaussianSplat> Asset = MakeLineAsset();
	const FString UnmaskedKey = Asset->BuildDerivedDataKeyForAutomationTest();
	TestLOD0IsVisibleSplats(*this, *Asset, {});

	// Splats 0 to 9, and splat 199 in the partial last word
	const TArray<uint64> HiddenMask = { 0x3FF, 0, 0, uint64(1) << 7 };
	Asset->SetHiddenSplatMask(TArray<uint64>(HiddenMask));
	TestEqual(TEXT("Hidden splat count"), Asset->GetNumHiddenSplats(), 11);
	TestEqual(TEXT("Source splat count is unchanged"), Asset->GetNumSplats(), NumLineSplats);
	TestEqual(TEXT("Finest LOD splat count excludes hidden splats"), Asset->GetNumFinestLODSplats(), NumLineSplats - 11);
	TestLOD0IsVisibleSplats(*this, *Asset, HiddenMask);
	TestNotEqual(TEXT("A hidden mask changes the key"), Asset->BuildDerivedDataKeyForAutomationTest(), UnmaskedKey);

	Asset->SetHiddenSplatMask({ 0, 0, 0, 0 });
	TestEqual(TEXT("An all-zero mask gives the unmasked key"), Asset->BuildDerivedDataKeyForAutomationTest(), UnmaskedKey);
	TestLOD0IsVisibleSplats(*this, *Asset, {});

	Asset->SetHiddenSplatMask({ ~uint64(0), ~uint64(0), ~uint64(0), ~uint64(0) });
	const FGaussianSplatFormat* Runtime = Asset->GetRuntimeData<FGaussianSplatFormat>();
	TestTrue(TEXT("Hiding every splat builds empty runtime data"), Runtime != nullptr && Runtime->GetNumSplats() == 0);
	TestEqual(TEXT("Finest LOD splat count is 0 when every splat is hidden"), Asset->GetNumFinestLODSplats(), 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FGaussianSplatEditMaskClusterSizeTest, "GaussianSplat.EditMasks.ClusterSize",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FGaussianSplatEditMaskClusterSizeTest::RunTest(const FString& Parameters)
{
	using namespace GaussianSplat::EditMaskTests;
	using namespace GaussianSplat::EditMasks;

	// Clusters that do not line up with mask words, and clusters that span several words
	for (const int32 ClusterSize : { 48, 128 })
	{
		auto Name = [ClusterSize](const TCHAR* What)
		{
			return FString::Printf(TEXT("%d-splat clusters: %s"), ClusterSize, What);
		};

		const FEditFixture Fixture = MakeEditFixture(ClusterSize);
		UGaussianSplatEditSession* Session = Fixture.Session.Get();

		const TConstArrayView<FGaussianSplatCluster> Clusters = GetEditableLOD0Clusters(*Fixture.SourcePreview);
		if (!TestFalse(*Name(TEXT("Source preview is editable")), Clusters.IsEmpty()))
		{
			continue;
		}
		TestEqual(*Name(TEXT("Cluster size")), Clusters[0].SplatCount, uint32(ClusterSize));

		Session->SelectBySphere(FSphere(FVector(50.0, 0.0, 0.0), 5.2), EGaussianSplatSelectionMode::Replace);
		TestEqual(*Name(TEXT("Sphere, splats 45 to 55")), Session->GetNumSelectedSplats(), int64(11));

		Session->SelectByConvexVolume(MakeLineRange(40.5, 140.5), EGaussianSplatSelectionMode::Replace);
		TestEqual(*Name(TEXT("Convex volume, splats 41 to 140")), Session->GetNumSelectedSplats(), int64(100));

		Session->SelectByConvexVolume(MakeLineRange(62.5, 64.5), EGaussianSplatSelectionMode::Subtract);
		TestEqual(*Name(TEXT("Subtract splats 63 and 64")), Session->GetNumSelectedSplats(), int64(98));

		const uint64 Mask0 = CreateBitMask(63) & ~CreateBitMask(41);
		const uint64 Mask1 = ~uint64(1);
		const uint64 Mask2 = CreateBitMask(13);

		TArray<FGaussianSplatEditMask> Mask;
		BuildEditMask(*Session, Mask);
		if (TestEqual(*Name(TEXT("One entry per 64 splats")), Mask.Num(), 4))
		{
			TestEqual(*Name(TEXT("Mask 0 selected")), Mask[0].Selected, Mask0);
			TestEqual(*Name(TEXT("Mask 1 selected")), Mask[1].Selected, Mask1);
			TestEqual(*Name(TEXT("Mask 2 selected")), Mask[2].Selected, Mask2);
			TestEqual(*Name(TEXT("Mask 3 selected")), Mask[3].Selected, uint64(0));
		}

		Session->HideSelected();
		TestEqual(*Name(TEXT("Pending hides")), Session->GetNumPendingHides(), int64(98));

		BuildEditMask(*Session, Mask);
		if (TestEqual(*Name(TEXT("One entry per 64 splats after hiding")), Mask.Num(), 4))
		{
			TestEqual(*Name(TEXT("Mask 0 working hidden")), Mask[0].WorkingHidden, Mask0);
			TestEqual(*Name(TEXT("Mask 1 working hidden")), Mask[1].WorkingHidden, Mask1);
			TestEqual(*Name(TEXT("Mask 2 working hidden")), Mask[2].WorkingHidden, Mask2);
		}

		FVector Hit;
		if (TestTrue(*Name(TEXT("Line trace hits")), Session->LineTraceSplat(FRay(FVector(150.0, -100.0, 0.0), FVector(0.0, 1.0, 0.0)), 1.0f, Hit)))
		{
			TestTrue(*Name(TEXT("Line trace hit is splat 150")), Hit.Equals(FVector(150.0, 0.0, 0.0), 0.001));
		}
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA
