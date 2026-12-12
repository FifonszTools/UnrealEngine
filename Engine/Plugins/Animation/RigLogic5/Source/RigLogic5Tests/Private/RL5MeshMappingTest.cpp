// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "RL5MeshMapping.h"
#include "RL5MeshNames.h"

#include "DNA3Asset.h"
#include "DNA3Image.h"
#include "RL5AnimNodeFixture.h"
#include "RL5AuthoredRig.h"
#include "RL5Configuration.h"
#include "RL5Residency.h"
#include "RL5RigInstance.h"
#include "RL5RigLogic.h"
#include "RL5SharedRig.h"
#include "RL5StreamedImage.h"

#include "CoreMinimal.h"
#include "Animation/AnimCurveTypes.h"
#include "Animation/MorphTarget.h"
#include "AssetCompilingManager.h"
#include "Async/Async.h"
#include "Engine/Engine.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/CoreDelegates.h"
#include "Misc/MemStack.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "UObject/UObjectGlobals.h"

#include <dna3/DNA.h>
#include <dna3/Filters.h>
#include <dna3/Fragment.h>
#include <n2io/PersistentId.h>
#include <pma/ScopedPtr.h>
#include <riglogic5/modules/AnimatedMaps.h>
#include <riglogic5/modules/BlendShapeChannels.h>
#include <riglogic5/modules/Constraints.h>
#include <riglogic5/modules/GUIToRaw.h>
#include <riglogic5/modules/Joints.h>
#include <riglogic5/modules/ML.h>
#include <riglogic5/modules/PSD.h>
#include <riglogic5/modules/RBF.h>
#include <riglogic5/modules/Swing.h>
#include <riglogic5/modules/Twist.h>
#include <riglogic5/riglogic/Modules.h>
#include <riglogic5/riglogic/RigLogic.h>
#include <riglogic5/types/AddressSpace.h>
#include <riglogic5/types/Status.h>

namespace UE::RL5Module::Tests
{
	// One joint over the first ten Transform slots, four lanes wide, so an element is not at its slot's number.
	struct FComposedJoint
	{
		static constexpr uint32 LaneStride = 4;
		static constexpr float Sentinel = -77.0f;

		FComposedJoint(uint16 Written, uint16 Read)
		{
			Joint.Written = Written;
			Joint.Read = Read;
			for (int32 Attribute = 0; Attribute < FRL5JointMapping::NumAttributes; ++Attribute)
			{
				Joint.Slots[Attribute] = static_cast<rl5::Slot>(Attribute);
			}
			for (float& Element : Delta)
			{
				Element = Sentinel;
			}
		}

		float& DeltaOf(int32 Attribute)
		{
			return Delta[rl5::address(Joint.Slots[Attribute], 0, LaneStride)];
		}

		void SetDelta(const float (&Values)[FRL5JointMapping::NumAttributes])
		{
			for (int32 Attribute = 0; Attribute < FRL5JointMapping::NumAttributes; ++Attribute)
			{
				DeltaOf(Attribute) = Values[Attribute];
			}
		}

		// The elements of the other lanes, which a single-lane host never touches.
		bool OtherLanesHoldTheSentinel() const
		{
			for (int32 Attribute = 0; Attribute < FRL5JointMapping::NumAttributes; ++Attribute)
			{
				for (uint32 Lane = 1; Lane < LaneStride; ++Lane)
				{
					if (Delta[rl5::address(Joint.Slots[Attribute], Lane, LaneStride)] != Sentinel)
					{
						return false;
					}
				}
			}
			return true;
		}

		FRL5JointMapping Joint;
		// Translation (1, 0, 0), a quarter turn about Z, scale (1, 1, 1).
		float Neutral[FRL5JointMapping::NumAttributes] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.70710678f, 0.70710678f, 1.0f, 1.0f, 1.0f};
		float Delta[FRL5JointMapping::NumAttributes * LaneStride];
	};

	// Translation (0, 2, 0), a quarter turn about X, scale (0.5, 0, 0).
	static constexpr float QuarterTurnAboutXDelta[FRL5JointMapping::NumAttributes] = {0.0f, 2.0f, 0.0f, 0.70710678f, 0.0f, 0.0f, 0.70710678f, 0.5f, 0.0f, 0.0f};

	// The bone-space transform that delta composes to over the fixture's neutral, as literals.
	static FTransform ComposedPose()
	{
		return FTransform(FQuat(0.5, 0.5, 0.5, 0.5), FVector(1.0, 2.0, 0.0), FVector(1.5, 1.0, 1.0));
	}

	// A transform no attribute of which is a neutral's, a delta's or a composed one's.
	static FTransform IncomingPose()
	{
		return FTransform(FQuat(0.0, 1.0, 0.0, 0.0), FVector(7.0, 8.0, 9.0), FVector(3.0, 4.0, 5.0));
	}

	static constexpr uint16 TranslationX = 0x001;
	static constexpr uint16 ScaleZ = 0x200;

	static TArray<FName> NamesOf(const FRL5MeshMapping::FIndexedCurve& Curve)
	{
		TArray<FName> Names;
		for (const TPair<FName, int32>& Element : ElementsOf(Curve))
		{
			Names.Add(Element.Key);
		}
		return Names;
	}
}

// The two quarter turns do not commute and the delta translation is not along the neutral's axis, so each of
// the other readings gives another literal: the delta turned first in the parent's frame gives the rotation
// (0.5, -0.5, 0.5, 0.5), and a delta translation turned by the neutral gives the translation (-1, 0, 0).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingComposeTurnsInTheJointsFrameAndAddsTranslationAndScale,
	"RigLogic5.RL5.MeshMapping.ComposeTurnsInTheJointsFrameAndAddsTranslationAndScale",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingComposeTurnsInTheJointsFrameAndAddsTranslationAndScale::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	FComposedJoint Fixture(FRL5JointMapping::AllAttributes, 0);
	Fixture.SetDelta(QuarterTurnAboutXDelta);
	FTransform Composed = IncomingPose();
	FRL5MeshMapping::Compose(Fixture.Joint, Fixture.Neutral, Fixture.Delta, FComposedJoint::LaneStride, Composed);

	TestTrue(TEXT("the translation is the neutral's plus the delta's, unturned"), Composed.GetTranslation().Equals(FVector(1.0, 2.0, 0.0), 1.0e-6));
	TestTrue(TEXT("the scale is the neutral's plus the delta's"), Composed.GetScale3D().Equals(FVector(1.5, 1.0, 1.0), 1.0e-6));
	TestTrue(TEXT("the rotation is the neutral's after the delta's"), Composed.GetRotation().Equals(FQuat(0.5, 0.5, 0.5, 0.5), 1.0e-6));
	// The same fact without a quaternion's two signs: the delta turns Y onto Z, which the neutral's turn about Z keeps.
	TestTrue(TEXT("the joint's Y axis points along the parent's Z"), Composed.GetRotation().RotateVector(FVector::YAxisVector).Equals(FVector::ZAxisVector, 1.0e-6));
	TestTrue(TEXT("the joint's X axis points along the parent's Y"), Composed.GetRotation().RotateVector(FVector::XAxisVector).Equals(FVector::YAxisVector, 1.0e-6));

	// A joint the rig writes in part: the written attributes are composed, the others keep the incoming pose's.
	FComposedJoint Partial(TranslationX | FRL5JointMapping::Rotation | ScaleZ, 0);
	Partial.SetDelta(QuarterTurnAboutXDelta);
	FTransform PartlyComposed = IncomingPose();
	FRL5MeshMapping::Compose(Partial.Joint, Partial.Neutral, Partial.Delta, FComposedJoint::LaneStride, PartlyComposed);
	TestTrue(TEXT("written X is composed, unwritten Y and Z are the incoming pose's"), PartlyComposed.GetTranslation().Equals(FVector(1.0, 8.0, 9.0), 1.0e-6));
	TestTrue(TEXT("the written rotation is composed"), PartlyComposed.GetRotation().Equals(FQuat(0.5, 0.5, 0.5, 0.5), 1.0e-6));
	TestTrue(TEXT("written Z scale is composed, unwritten X and Y are the incoming pose's"), PartlyComposed.GetScale3D().Equals(FVector(3.0, 4.0, 1.0), 1.0e-6));

	FComposedJoint Unwritten(0, FRL5JointMapping::AllAttributes);
	Unwritten.SetDelta(QuarterTurnAboutXDelta);
	FTransform Kept = IncomingPose();
	FRL5MeshMapping::Compose(Unwritten.Joint, Unwritten.Neutral, Unwritten.Delta, FComposedJoint::LaneStride, Kept);
	TestTrue(TEXT("a joint the rig only reads keeps the incoming pose"), Kept.Equals(IncomingPose(), 0.0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingDecomposeIsTheInverseOfComposeAndWritesItsLaneAlone,
	"RigLogic5.RL5.MeshMapping.DecomposeIsTheInverseOfComposeAndWritesItsLaneAlone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingDecomposeIsTheInverseOfComposeAndWritesItsLaneAlone::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	const FTransform Pose = ComposedPose();

	FComposedJoint Fixture(FRL5JointMapping::AllAttributes, FRL5JointMapping::AllAttributes);
	FRL5MeshMapping::Decompose(Fixture.Joint, Pose, Fixture.Neutral, Fixture.Delta, FComposedJoint::LaneStride);
	for (int32 Attribute = 0; Attribute < FRL5JointMapping::NumAttributes; ++Attribute)
	{
		TestTrue(FString::Printf(TEXT("attribute %d of the delta is the one that composes to the pose"), Attribute),
			FMath::IsNearlyEqual(Fixture.DeltaOf(Attribute), QuarterTurnAboutXDelta[Attribute], 1.0e-6f));
	}
	TestTrue(TEXT("the other lanes' elements are untouched"), Fixture.OtherLanesHoldTheSentinel());

	FTransform Composed = IncomingPose();
	FRL5MeshMapping::Compose(Fixture.Joint, Fixture.Neutral, Fixture.Delta, FComposedJoint::LaneStride, Composed);
	TestTrue(TEXT("composed again it is the pose"), Composed.Equals(Pose, 1.0e-6));

	// A joint the rig reads in part: the read attributes' deltas are set, every other element is left alone.
	FComposedJoint Partial(0, TranslationX | FRL5JointMapping::Rotation | ScaleZ);
	FRL5MeshMapping::Decompose(Partial.Joint, Pose, Partial.Neutral, Partial.Delta, FComposedJoint::LaneStride);
	for (int32 Attribute = 0; Attribute < FRL5JointMapping::NumAttributes; ++Attribute)
	{
		const bool bRead = (Partial.Joint.Read & (1 << Attribute)) != 0;
		TestTrue(FString::Printf(TEXT("attribute %d of a joint read in part is %s"), Attribute, bRead ? TEXT("set") : TEXT("left alone")),
			FMath::IsNearlyEqual(Partial.DeltaOf(Attribute), bRead ? QuarterTurnAboutXDelta[Attribute] : FComposedJoint::Sentinel, 1.0e-6f));
	}
	TestTrue(TEXT("the other lanes' elements are untouched"), Partial.OtherLanesHoldTheSentinel());
	return true;
}

// The names of the authored rig at the first of two LODs are what its author wrote, object by object; the
// mapping made from them once the image is destroyed holds what the one made while it stood holds, LOD by
// LOD, and that is the authored rig's: its outputs at the first LOD, none at the second.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingAMappingIsMadeWithNoReadOfTheImage,
	"RigLogic5.RL5.MeshMapping.AMappingIsMadeWithNoReadOfTheImage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingAMappingIsMadeWithNoReadOfTheImage::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	FAnimNodeFixture Fixture;
	FAuthoredRig Authored = AuthorRig(*this, 2u);
	if (!Fixture.BuildMesh(*this, false) || !Authored.Image.IsValid())
	{
		return false;
	}
	const TSharedPtr<FRL5RigLogic> Rig = ValueOrNull(FRL5RigLogic::Create(Authored.Image->TryLock(), FRL5Configuration()));
	if (!TestTrue(TEXT("the authored rig compiles with its two LODs"), Rig.IsValid() && Rig->GetLibraryRig().lods() == 2u))
	{
		return false;
	}

	const FRL5RigNames Names = FRL5RigNames::Read(Authored.Image->TryLock(), Rig->GetLibraryRig().lods(), n2io::PersistentId());
	{
		TArray<FName> JointNames;
		TBitArray<> RootJoints(false, FAuthoredRig::NumJoints);
		for (int32 Joint = 0; Joint < FAuthoredRig::NumJoints; ++Joint)
		{
			JointNames.Add(FName(FAuthoredRig::Joints()[Joint].Name));
			RootJoints[Joint] = FAuthoredRig::Joints()[Joint].Parent == Joint;
		}
		TestTrue(TEXT("the joints, by id and bone name, and the one that is its own parent"),
			Names.Joints.Ids == TArray<n2io::PersistentId>(Authored.JointIds, FAuthoredRig::NumJoints) && Names.Joints.Names == JointNames && Names.RootJoints == RootJoints);
		if (!TestTrue(TEXT("the raw controls, by id and curve: <object>_<attribute>"),
			Names.RawControls.Ids == TArray<n2io::PersistentId>(Authored.ControlIds, FAuthoredRig::NumControls) && Names.RawControls.Names == TArray<FName>(FAuthoredRig::ControlCurves())))
		{
			return false;
		}
		TestTrue(TEXT("the animated map, by id and curve"), Names.AnimatedMaps.Ids == TArray<n2io::PersistentId>({Authored.AnimatedMapId}) && Names.AnimatedMaps.Names == TArray<FName>({FName(TEXT("head_wm_jawOpen"))}));
		TestTrue(TEXT("no mesh region"), Names.MeshRegions.Ids.IsEmpty() && Names.MeshRegions.Names.IsEmpty());
		{
			const n2io::PersistentId Mesh = Authored.MeshId;
			const FName MorphTargets[] = {FName(TEXT("head_lod0_mesh__jawOpen")), FName(TEXT("head_lod0_mesh__browUp"))};
			bool bPairs = Names.MeshChannels.Num() == FAuthoredRig::NumControls;
			for (int32 Pair = 0; bPairs && Pair < FAuthoredRig::NumControls; ++Pair)
			{
				bPairs = Names.MeshChannels[Pair].Mesh == Mesh && Names.MeshChannels[Pair].Channel == Authored.ChannelIds[Pair] && Names.MeshChannels[Pair].MorphTarget == MorphTargets[Pair];
			}
			TestTrue(TEXT("the mesh's pair with each channel by id, its morph target named <mesh>__<channel> from the mesh's and the channel's own names"), bPairs);
			TestTrue(TEXT("the mesh is active at the first LOD and not at the second"),
				Names.ActiveMeshes.Num() == 2 && Names.ActiveMeshes[0] == TArray<n2io::PersistentId>({Mesh}) && Names.ActiveMeshes[1].IsEmpty());
		}
	}

	const TSharedRef<const FRL5MeshCapture> Capture = FRL5MeshCapture::Read(*Fixture.Mesh);
	const TSharedRef<const FRL5MeshMapping> WhileTheImageStood = FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(Names, *Capture), *Capture, FRL5RigLOD());
	const TWeakPtr<FDNA3Image> Image = Authored.Image;
	Authored.Image.Reset();
	if (!TestFalse(TEXT("the image is destroyed: the rig and the names keep none"), Image.IsValid()))
	{
		return false;
	}
	const TSharedRef<const FRL5MeshMapping> Mapping = FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(Names, *Capture), *Capture, FRL5RigLOD());
	TestTrue(TEXT("made without the image, the mapping holds what the one made while it stood holds"), SameTables(*WhileTheImageStood, *Mapping));

	const FRL5MeshMappingSummary& Summary = FRL5SharedRigsTestSeam::GetSummary(*Mapping);
	TestTrue(TEXT("every object of the authored rig is mapped"),
		Summary.Joints == FAuthoredRig::NumJoints && Summary.MappedJoints == FAuthoredRig::NumJoints && Summary.MorphTargets == FAuthoredRig::NumControls && Summary.MappedMorphTargets == FAuthoredRig::NumControls
		&& Summary.AnimatedMaps == 1 && Summary.MappedAnimatedMaps == 1 && Summary.Controls == FAuthoredRig::NumControls && Summary.MappedControls == FAuthoredRig::NumControls
		&& Summary.MeshRegions == 0 && Summary.MappedMeshRegions == 0);
	TestTrue(TEXT("the control curves are the authored controls'"), NamesOf(FRL5SharedRigsTestSeam::GetControlCurves(*Mapping)).Num() == FAuthoredRig::NumControls
		&& NamesOf(FRL5SharedRigsTestSeam::GetControlCurves(*Mapping)).Contains(FAuthoredRig::ControlCurves()[0]) && NamesOf(FRL5SharedRigsTestSeam::GetControlCurves(*Mapping)).Contains(FAuthoredRig::ControlCurves()[1]));
	// The units the pairs are read from, by the stated sets of two LODs: an image of the authored rig at its chunk 1, which
	// states LODs 0 and 1, holding the first pair again in chunk 2, which states no LOD, and in chunk 3, which states LOD 1
	// alone, where the pair's mesh and channel are active.
	{
		FAuthoredRig WithPairsPast;
		auto PairsPast = AuthorRigFragment(WithPairsPast, 1u, 0u, 2u, 1u, TEXT(""));
		const dna3::MeshBlendShapeChannelMapping First = PairsPast->meshBlendShapeChannelMappings(1u).mappings()[0];
		for (const uint32 Unit : {2u, 3u})
		{
			PairsPast->meshBlendShapeChannelMappings(Unit).mappings().resize(1u);
			PairsPast->meshBlendShapeChannelMappings(Unit).mappings()[0] = First;
		}
		WithPairsPast.Image = ToImage(*this, MoveTemp(PairsPast));
		if (WithPairsPast.Image.IsValid())
		{
			const FRL5RigNames Past = FRL5RigNames::Read(WithPairsPast.Image->TryLock(), 2u, n2io::PersistentId());
			TestTrue(TEXT("read under two LODs: the pair in the chunk stating no LOD and the one in the chunk stating LOD 1 are read"),
				Past.MeshChannels.Num() == FAuthoredRig::NumControls + 2);
			const FRL5RigNames UnderOne = FRL5RigNames::Read(WithPairsPast.Image->TryLock(), 1u, n2io::PersistentId());
			TestTrue(TEXT("read under one LOD: the pair in the chunk stating no LOD is read, the one in the chunk stating LOD 1 alone is not"),
				UnderOne.MeshChannels.Num() == FAuthoredRig::NumControls + 1);
		}
	}
	// A name the image does not hold, added to those read: the second control under the first's name.
	{
		FRL5RigNames Added = Names;
		Added.RawControls.Ids.Add(Names.RawControls.Ids[1]);
		Added.RawControls.Names.Add(Names.RawControls.Names[0]);
		const TSharedRef<const FRL5MeshMapping> OfAdded = FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(Added, *Capture), *Capture, FRL5RigLOD());
		TSet<int32> Slots;
		for (const TPair<FName, int32>& Element : ElementsOf(FRL5SharedRigsTestSeam::GetControlCurves(*OfAdded)))
		{
			Slots.Add(Element.Value);
		}
		TestTrue(TEXT("two controls of one curve name: the first holds the curve, and each curve its own control's slot"),
			FRL5SharedRigsTestSeam::GetSummary(*OfAdded).Controls == FAuthoredRig::NumControls + 1 && FRL5SharedRigsTestSeam::GetSummary(*OfAdded).MappedControls == FAuthoredRig::NumControls && Slots.Num() == FAuthoredRig::NumControls);
	}
	if (TestEqual(TEXT("the mapping's LODs"), static_cast<int32>(Mapping->GetNumLODs()), 2))
	{
		const FRL5LODMapping& First = Mapping->GetLOD(FRL5RigLOD());
		uint16 Written[FAuthoredRig::NumJoints] = {};
		uint16 Read[FAuthoredRig::NumJoints] = {};
		bool bBones = true;
		for (const FRL5JointMapping& Joint : First.Joints)
		{
			const int32 Bone = Joint.Bone.GetInt();
			bBones = bBones && Bone >= 0 && Bone < FAuthoredRig::NumJoints;
			if (bBones)
			{
				Written[Bone] = Joint.Written;
				Read[Bone] = Joint.Read;
			}
		}
		TestTrue(TEXT("the first LOD: every joint is on the bone of its name"), bBones);
		for (int32 Joint = 0; Joint < FAuthoredRig::NumJoints; ++Joint)
		{
			TestEqual(*FString::Printf(TEXT("the first LOD: the attributes written of joint %d"), Joint), static_cast<int32>(Written[Joint]), static_cast<int32>(FAuthoredRig::Joints()[Joint].Written));
		}
		TestTrue(TEXT("the first LOD: the driver joint's rotation is read"), (Read[FAuthoredRig::DriverJoint] & FRL5JointMapping::Rotation) == FRL5JointMapping::Rotation);
		const TArray<FName> MorphTargets = NamesOf(First.MorphTargets);
		TestTrue(TEXT("the first LOD: the morph target curves"), MorphTargets.Num() == FAuthoredRig::NumControls
			&& MorphTargets.Contains(FAuthoredRig::MorphTargetCurves()[0]) && MorphTargets.Contains(FAuthoredRig::MorphTargetCurves()[1]));
		TestTrue(TEXT("the first LOD: the animated map curve"), NamesOf(First.AnimatedMaps) == TArray<FName>({FAuthoredRig::AnimatedMapCurve()}));

		const FRL5LODMapping& Second = Mapping->GetLOD(FRL5RigLOD{1u});
		TestTrue(TEXT("the second LOD writes and reads nothing"), Second.Joints.IsEmpty() && Second.MorphTargets.Num() == 0 && Second.AnimatedMaps.Num() == 0);
	}
	return true;
}

// The mesh regions of the authored rig with two regions of its mesh added are what their author wrote,
// by id and name, and each is on the curve CTRL_ML_ and its name: its mask weight reads that curve.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingTheMeshRegionsAreReadByIdAndName,
	"RigLogic5.RL5.MeshMapping.TheMeshRegionsOfARigAreReadByIdAndName",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingTheMeshRegionsAreReadByIdAndName::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	FAnimNodeFixture Fixture;
	n2io::PersistentId RegionIds[2];
	const FAuthoredRig Authored = AuthorRig(*this, 1u, [&RegionIds](dna3::Fragment& Fragment)
	{
		auto Regions = Fragment.meshRegions(0u);
		Regions.ids().resize(2u);
		for (n2io::LengthType Region = 0; Region < 2u; ++Region)
		{
			RegionIds[Region] = Regions.ids()[Region];
			Regions.meshIds()[Region] = Fragment.meshes(0u).ids()[0];
		}
		SetText(Regions.names()[0], TEXT("brow"));
		SetText(Regions.names()[1], TEXT("jaw"));
	});
	if (!Fixture.BuildMesh(*this, false) || !Authored.Image.IsValid())
	{
		return false;
	}
	const TSharedPtr<FRL5RigLogic> Rig = ValueOrNull(FRL5RigLogic::Create(Authored.Image->TryLock(), FRL5Configuration()));
	if (!TestTrue(TEXT("the authored rig with its mesh regions compiles"), Rig.IsValid()))
	{
		return false;
	}
	const FRL5RigNames Names = FRL5RigNames::Read(Authored.Image->TryLock(), Rig->GetLibraryRig().lods(), n2io::PersistentId());
	if (!TestTrue(TEXT("the mesh regions, by id and name"),
		Names.MeshRegions.Ids == TArray<n2io::PersistentId>(RegionIds, 2) && Names.MeshRegions.Names == TArray<FName>({FName(TEXT("CTRL_ML_brow")), FName(TEXT("CTRL_ML_jaw"))})))
	{
		return false;
	}
	const TSharedRef<const FRL5MeshCapture> Capture = FRL5MeshCapture::Read(*Fixture.Mesh);
	const TSharedRef<const FRL5MeshMapping> Mapping = FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(Names, *Capture), *Capture, FRL5RigLOD());
	TestTrue(TEXT("both regions are on curves"), FRL5SharedRigsTestSeam::GetSummary(*Mapping).MeshRegions == 2 && FRL5SharedRigsTestSeam::GetSummary(*Mapping).MappedMeshRegions == 2);
	FRL5RigNames Renamed = Names;
	Renamed.MeshRegions.Names[0] = FName(TEXT("CTRL_ML_other"));
	TestFalse(TEXT("a mapping whose mesh region is on another curve does not hold the same tables"),
		SameTables(*Mapping, *FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(Renamed, *Capture), *Capture, FRL5RigLOD())));

	// Where the library holds each region's mask weight, by the region's id.
	const TUniquePtr<FRL5RigInstance> Instance = FRL5RigInstance::Create(*Rig, 1);
	const pma::ScopedPtr<rl5::Binding> Binding = pma::makeScoped<rl5::Binding>(FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
	int32 MaskOf[2] = {INDEX_NONE, INDEX_NONE};
	for (int32 Region = 0; Region < 2; ++Region)
	{
		if (Rig->GetLibraryRig().bind(Binding.get(), rl5::AddressSpace::Mask, rl5::ConstArrayView<n2io::PersistentId>(&RegionIds[Region], 1)) && Binding->slots().size() == 1)
		{
			MaskOf[Region] = static_cast<int32>(rl5::address(Binding->slots()[0], 0, Instance->GetLibraryInstance().laneStride()));
		}
	}
	const TArrayView<float> Masks = Instance->GetValues(rl5::AddressSpace::Mask);
	if (!TestTrue(TEXT("the library holds a mask weight of each region, the two apart"),
		Masks.IsValidIndex(MaskOf[0]) && Masks.IsValidIndex(MaskOf[1]) && MaskOf[0] != MaskOf[1]))
	{
		return false;
	}
	// Whether the masks read from the one curve Name at Value hold Brow and Jaw at the two regions.
	const auto Reads = [&Mapping, &Instance, &Masks, &MaskOf](const TCHAR* Name, float Value, float Brow, float Jaw)
	{
		FMemMark MemMark(FMemStack::Get());
		FBlendedCurve Curve;
		Curve.Set(FName(Name), Value);
		Mapping->ReadMasks(Curve, Masks, Instance->GetLibraryInstance().laneStride());
		return Masks[MaskOf[0]] == Brow && Masks[MaskOf[1]] == Jaw;
	};
	TestTrue(TEXT("a region's curve is not of its name alone"), Reads(TEXT("brow"), 0.25f, 0.0f, 0.0f) && Reads(TEXT("jaw"), 0.75f, 0.0f, 0.0f));
	TestTrue(TEXT("it is CTRL_ML_ and the name: the first region's mask weight moves with the first region's curve alone"), Reads(TEXT("CTRL_ML_brow"), 0.25f, 0.25f, 0.0f));
	TestTrue(TEXT("and the second region's with the second region's alone"), Reads(TEXT("CTRL_ML_jaw"), 0.75f, 0.0f, 0.75f));
	return true;
}

namespace UE::RL5Module::FrameEndTests
{
	using namespace UE::RL5Module::Tests;

	// A mesh carrying the authored rig of NumLODs, the rig taken, and the asset's residency.
	struct FRigOnAMesh
	{
		bool Build(FAutomationTestBase& Test, uint32 NumLODs)
		{
			Fixture.Rig = AuthorRig(Test, NumLODs);
			if (!Fixture.Rig.Image.IsValid())
			{
				return false;
			}
			const TCHAR* const Unprefixed[] = {TEXT("")};
			Fixture.BuildSkeletalMesh(Unprefixed);
			if (!Fixture.BuildAsset(Test, Fixture.Rig.Image, n2io::PersistentId(), true))
			{
				return false;
			}
			Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
			Residency = Rigs != nullptr ? Rigs->GetResidency(*Fixture.Asset) : nullptr;
			Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
			return Test.TestTrue(TEXT("the authored rig stands"), Shared.IsValid() && Shared->GetRigLogic().GetLibraryRig().lods() == NumLODs);
		}

		// The pass that maps every live holder whole from FirstLOD, launched and ended on its worker - the game
		// thread only polls - and taken by a frame end outside every world's tick.
		bool Republish(FAutomationTestBase& Test, uint32 FirstLOD)
		{
			const TSharedPtr<FRL5Residency> Polled = Residency;
			if (!Test.TestTrue(TEXT("the map pass is launched and ends on its worker"),
				FRL5SharedRigsTestSeam::LaunchMapPass(*Residency, FirstLOD) && WaitUntil([&Polled]() { return Polled->IsTaskComplete(); })))
			{
				return false;
			}
			FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, FPlatformTime::Seconds());
			return Test.TestFalse(TEXT("the frame end publishes it"), Residency->HasTaskInFlight());
		}

		FAnimNodeFixture Fixture;
		URL5SharedRigs* Rigs = nullptr;
		TSharedPtr<FRL5Residency> Residency;
		TSharedPtr<FRL5SharedRig> Shared;
	};
}

// Every type a module of the library's built-ins is registered under is one DNA3's runtime preset admits, so a reserve
// loop over the preset reaches every module with no list of the plugin's. One direction only: the preset is a
// dependency closure and admits id tables no module is registered under, and a rig holds a module only where its
// configuration creates one (GUIToRaw only with a GUI mapping).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndThePresetAdmitsEveryRegisteredType,
	"RigLogic5.RL5.FrameEnd.ThePresetAdmitsEveryTypeAModuleIsRegisteredUnder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndThePresetAdmitsEveryRegisteredType::RunTest(const FString& Parameters)
{
	const rl5::UnitType Registered[] = {rl5::modules::GUIToRaw::unitType(), rl5::modules::PSD::unitType(), rl5::modules::ML::unitType(),
		rl5::modules::RBF::unitType(), rl5::modules::Joints::unitType(), rl5::modules::Twist::unitType(), rl5::modules::Swing::unitType(),
		rl5::modules::Constraints::unitType(), rl5::modules::BlendShapeChannels::unitType(), rl5::modules::AnimatedMaps::unitType()};
	pma::ScopedPtr<rl5::Modules> Builtins{rl5::Modules::builtins(FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch))};
	if (Builtins.get() == nullptr)
	{
		AddError(TEXT("the library's built-in module table"));
		return false;
	}
	// Each listed type takes one registration out of the table and none is left: the list is the registered set.
	for (const rl5::UnitType Type : Registered)
	{
		const uint32 Before = Builtins->length();
		Builtins->remove(Type, rl5::kCPUBackend);
		TestEqual(*FString::Printf(TEXT("unit type %u is a built-in module's"), static_cast<uint32>(Type)), Builtins->length(), Before - 1u);
	}
	TestEqual(TEXT("no built-in module's type is left unlisted"), Builtins->length(), 0u);
	const n2io::UnitTypeFilter Runtime = dna3::filters::presets::runtime();
	for (const rl5::UnitType Type : Registered)
	{
		bool bAdmitted = false;
		for (std::size_t Index = 0; Index < Runtime.length; ++Index)
		{
			bAdmitted = bAdmitted || Runtime.types[Index] == Type;
		}
		TestTrue(*FString::Printf(TEXT("the runtime preset admits unit type %u, a built-in module's"), static_cast<uint32>(Type)), bAdmitted);
	}
	return true;
}

// A mapping published whole from LOD 1 evaluates a mesh LOD finer than that at LOD 1, by its own first LOD, and the
// rig's FirstLOD moves with the publish. While a pass is out the rig's non-const face is refused, and a holder replaced
// behind its launch - here by a mesh rebuilt in place - is published nothing by it: the mapping the pass made from the
// capture it listed ends in the publish's release, counted, and the next pass, which the frame end that publishes
// launches, maps the holder at that first LOD.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndAMeshLODFinerThanTheFirstEvaluatesAtTheFirst,
	"RigLogic5.RL5.FrameEnd.AMeshLODFinerThanTheMappingsFirstEvaluatesAtTheFirst",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndAMeshLODFinerThanTheFirstEvaluatesAtTheFirst::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::FrameEndTests;

	FRigOnAMesh On;
	if (!On.Build(*this, 2u))
	{
		return false;
	}
	USkeletalMesh& Mesh = *On.Fixture.Mesh;
	TestEqual(TEXT("made whole: mesh LOD 0 evaluates at rig LOD 0"), HeldMappingOf(*On.Shared, Mesh)->GetRigLOD(FRL5MeshLOD()).Value, 0u);
	const TSharedPtr<FRL5Residency> Polled = On.Residency;
	if (!TestTrue(TEXT("the map pass is launched and ends on its worker"),
		FRL5SharedRigsTestSeam::LaunchMapPass(*On.Residency, 1u) && WaitUntil([&Polled]() { return Polled->IsTaskComplete(); })))
	{
		return false;
	}
	const TOptional<FRL5FrameEnd> FrameEnd = FRL5SharedRigsTestSeam::MakeFrameEnd(*On.Rigs);
	TestTrue(TEXT("while the pass is out the rig's non-const face is refused"), FrameEnd.IsSet() && FRL5SharedRigsTestSeam::GetRigLogic(*On.Residency, FrameEnd.GetValue()) == nullptr);
	FRL5SharedRigsTestSeam::AdvanceFrameEnd(*On.Rigs, FPlatformTime::Seconds());
	const TSharedPtr<const FRL5MeshMapping> FromLOD1 = HeldMappingOf(*On.Shared, Mesh);
	if (!TestTrue(TEXT("the frame end publishes the pass, and launches nothing"), !On.Residency->HasTaskInFlight() && FromLOD1.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("the mapping's first LOD"), FromLOD1->GetFirstLOD().Value, 1u);
	TestEqual(TEXT("mesh LOD 0 evaluates at rig LOD 1"), FromLOD1->GetRigLOD(FRL5MeshLOD()).Value, 1u);
	TestEqual(TEXT("a mesh LOD past the rig's evaluates at its last"), FromLOD1->GetRigLOD(FRL5MeshLOD{5}).Value, 1u);
	TestTrue(TEXT("LOD 0, finer than the first, maps nothing"), FromLOD1->GetLOD(FRL5RigLOD()).Joints.Num() == 0 && FromLOD1->GetLOD(FRL5RigLOD()).MorphTargets.Num() == 0);
	TestEqual(TEXT("the rig's FirstLOD moved with the publish"), On.Shared->GetFirstLOD().Value, 1u);

	if (!TestTrue(TEXT("the next map pass is launched and ends on its worker"),
		FRL5SharedRigsTestSeam::LaunchMapPass(*On.Residency, 1u) && WaitUntil([&Polled]() { return Polled->IsTaskComplete(); })))
	{
		return false;
	}
	TArray<UMorphTarget*> MorphTargets = Mesh.GetMorphTargets();
	MorphTargets.Add(NewObject<UMorphTarget>(&Mesh, TEXT("added"), RF_Transient));
	Mesh.SetMorphTargets(MorphTargets);
	Mesh.InitMorphTargets(true);
	const FRL5PublishedMapping Behind = On.Shared->GetMapping(Mesh, ERL5NameCheck::Skip);
	TestTrue(TEXT("behind the launch, the mesh rebuilt in place gets its holder replaced over a capture the pass did not list, with no mapping"), !Behind.Mapping.IsValid());
	FRL5Residency::WaitForReleases();
	const FRL5ReleaseCounts Ahead = *FRL5SharedRigsTestSeam::GetTestRecord(*On.Shared);
	FRL5SharedRigsTestSeam::AdvanceFrameEnd(*On.Rigs, FPlatformTime::Seconds());
	if (!TestTrue(TEXT("the frame end that publishes the pass launches the next, of the replaced holder"), On.Residency->HasTaskInFlight()))
	{
		return false;
	}
	FRL5Residency::WaitForReleases();
	TestFalse(TEXT("the holder replaced behind the launch is published nothing"), HeldMappingOf(*On.Shared, Mesh).IsValid());
	TestEqual(TEXT("the mapping the pass made from the capture it listed ends in the publish's release, counted"),
		FRL5SharedRigsTestSeam::GetTestRecord(*On.Shared)->NumMappingsDestroyed, Ahead.NumMappingsDestroyed + 1u);
	if (!TestTrue(TEXT("the next pass ends on its worker"), WaitUntil([&Polled]() { return Polled->IsTaskComplete(); })))
	{
		return false;
	}
	FRL5SharedRigsTestSeam::AdvanceFrameEnd(*On.Rigs, FPlatformTime::Seconds());
	TestFalse(TEXT("the frame end behind it publishes the next pass, and launches nothing"), On.Residency->HasTaskInFlight());
	const TSharedPtr<const FRL5MeshMapping> Mapped = HeldMappingOf(*On.Shared, Mesh);
	TestTrue(TEXT("the next pass maps it, at the rig's first LOD"), Mapped.IsValid() && Mapped->GetFirstLOD().Value == 1u);
	return true;
}

// Between a world's tick start and end no frame end is made: the end of a frame there, the public Advance and the
// compiling manager's pump leave a completed map pass untaken, its holder's mapping as it was, one line logged; the
// first end of a frame behind the tick publishes it. The subsystem's counters are called as UWorld::Tick's broadcasts
// reach them, which their registration is checked for: broadcasting the engine's delegates would tick every
// listener's world.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndNoFrameEndInsideAWorldsTick,
	"RigLogic5.RL5.FrameEnd.NoFrameEndIsMadeWhileAWorldIsInsideItsTick",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndNoFrameEndInsideAWorldsTick::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::FrameEndTests;

	FRigOnAMesh On;
	if (!On.Build(*this, 1u))
	{
		return false;
	}
	URL5SharedRigs& Rigs = *On.Rigs;
	if (!TestTrue(TEXT("the world tick counters and the end of a frame reach the subsystem"), FWorldDelegates::OnWorldTickStart.IsBoundToObject(&Rigs)
			&& FWorldDelegates::OnWorldTickEnd.IsBoundToObject(&Rigs) && FCoreDelegates::OnEndFrame.IsBoundToObject(&Rigs))
		|| !TestTrue(TEXT("outside every world's tick a frame end is made"), FRL5SharedRigsTestSeam::MakeFrameEnd(Rigs).IsSet()))
	{
		return false;
	}
	const FRL5MeshMapping* Before = HeldMappingOf(*On.Shared, *On.Fixture.Mesh).Get();
	FLoggedLines Waits(TEXT("waits for a frame's end"));

	bool bInTick = true;
	FRL5SharedRigsTestSeam::OnWorldTickStart(Rigs);
	ON_SCOPE_EXIT
	{
		if (bInTick)
		{
			FRL5SharedRigsTestSeam::OnWorldTickEnd(Rigs);
		}
	};
	TestFalse(TEXT("inside a world's tick no frame end is made"), FRL5SharedRigsTestSeam::MakeFrameEnd(Rigs).IsSet());
	const TSharedPtr<FRL5Residency> Polled = On.Residency;
	if (!TestTrue(TEXT("the map pass is launched and ends on its worker"),
		FRL5SharedRigsTestSeam::LaunchMapPass(*On.Residency, 0u) && WaitUntil([&Polled]() { return Polled->IsTaskComplete(); })))
	{
		return false;
	}
	FRL5SharedRigsTestSeam::OnEndFrame(Rigs);
	TestTrue(TEXT("the end of a frame inside the tick leaves the pass untaken and the holder's mapping as it was"), On.Residency->IsTaskComplete() && HeldMappingOf(*On.Shared, *On.Fixture.Mesh).Get() == Before);

	bInTick = false;
	FRL5SharedRigsTestSeam::OnWorldTickEnd(Rigs);
	FRL5SharedRigsTestSeam::Advance(Rigs, FPlatformTime::Seconds());
	TestTrue(TEXT("outside it the public Advance leaves it as well"), On.Residency->IsTaskComplete() && HeldMappingOf(*On.Shared, *On.Fixture.Mesh).Get() == Before);
	FAssetCompilingManager::Get().ProcessAsyncTasks(false);
	TestTrue(TEXT("and so does the compiling manager's pump"), On.Residency->IsTaskComplete() && HeldMappingOf(*On.Shared, *On.Fixture.Mesh).Get() == Before);
	TestEqual(TEXT("one line says it waits, however often"), Waits.Lines.Num(), 1);

	FRL5SharedRigsTestSeam::OnEndFrame(Rigs);
	TestTrue(TEXT("the end of a frame behind the tick publishes it"), !On.Residency->HasTaskInFlight() && HeldMappingOf(*On.Shared, *On.Fixture.Mesh).Get() != Before);
	return true;
}

// What a mapping costs, printed in microseconds (lower is better): the mesh's capture on the game thread at its first
// bind, and the map pass of one holder from its launch to its end, on a worker the game thread only polls.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndTheMappingOfAMeshIsTimed,
	"RigLogic5.RL5.FrameEnd.TheMappingOfAMeshIsTimed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndTheMappingOfAMeshIsTimed::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::FrameEndTests;

	FRigOnAMesh On;
	if (!On.Build(*this, 1u))
	{
		return false;
	}
	const double CaptureStart = FPlatformTime::Seconds();
	const TSharedRef<const FRL5MeshCapture> Capture = FRL5MeshCapture::Read(*On.Fixture.Mesh);
	const double CaptureSeconds = FPlatformTime::Seconds() - CaptureStart;
	On.Shared->GetMapping(*On.Fixture.Mesh, ERL5NameCheck::Skip);
	const double PassStart = FPlatformTime::Seconds();
	if (!On.Republish(*this, 0u))
	{
		return false;
	}
	const double PassSeconds = FPlatformTime::Seconds() - PassStart;
	// FRL5MeshNames::Resolve and FRL5MeshMapping::Create alone, the median of repeated calls: what a pass costs its worker for each holder.
	const FRL5RigNames Names = FRL5RigNames::Read(On.Fixture.Rig.Image->TryLock(), On.Shared->GetRigLogic().GetLibraryRig().lods(), n2io::PersistentId());
	TArray<double> CreateSeconds;
	for (int32 Repetition = 0; Repetition < 21; ++Repetition)
	{
		const double CreateStart = FPlatformTime::Seconds();
		FRL5MeshMapping::Create(On.Shared->GetRigLogic(), *On.Shared->GetRigLogic().GetLibraryRig().plan(), FRL5MeshNames::Resolve(Names, *Capture), *Capture, FRL5RigLOD());
		CreateSeconds.Add(FPlatformTime::Seconds() - CreateStart);
	}
	CreateSeconds.Sort();
	AddInfo(FString::Printf(TEXT("mesh capture on the game thread: %.1f us (%d bones); FRL5MeshNames::Resolve and FRL5MeshMapping::Create: %.1f us median of %d; map pass launch to publish: %.1f us"),
		CaptureSeconds * 1.0e6, Capture->BoneNames.Num(), CreateSeconds[CreateSeconds.Num() / 2] * 1.0e6, CreateSeconds.Num(), PassSeconds * 1.0e6));
	TestTrue(TEXT("the pass mapped the mesh's joints"), FRL5SharedRigsTestSeam::GetSummary(*HeldMappingOf(*On.Shared, *On.Fixture.Mesh)).MappedJoints > 0);
	return true;
}

// A mesh told with its LOD ahead of the rig is mapped on the task that makes the rig: the mesh's holder stands at the
// take, and the mesh's first mapping is made nowhere else.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndAMeshClaimedAheadOfItsRigIsMappedOnTheRigsTask,
	"RigLogic5.RL5.FrameEnd.AMeshClaimedAheadOfItsRigIsMappedOnTheRigsTask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndAMeshClaimedAheadOfItsRigIsMappedOnTheRigsTask::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	FAnimNodeFixture Fixture;
	Fixture.Rig = AuthorRig(*this, 1u);
	if (!Fixture.Rig.Image.IsValid())
	{
		return false;
	}
	const TCHAR* const Unprefixed[] = {TEXT("")};
	Fixture.BuildSkeletalMesh(Unprefixed);
	const TSharedRef<FRL5Residency> Residency = FRL5Residency::Create(Fixture.Rig.Image.ToSharedRef(), FRL5Configuration::OfPlatform(n2io::PersistentId(), nullptr), EDNA3ResidencyPolicy::OnDemand, EDNA3EvictionPolicy::Never, rl5::UnitRepresentation::Compiled, TEXT("claimed mesh"));
	FLoggedLines Mapped(TEXT("mesh mapping:"));
	Residency->KeepAlive(FRL5MeshLOD{0}, nullptr, Fixture.Mesh.Get());
	const TSharedRef<FRL5Residency> Polled = Residency;
	if (!TestTrue(TEXT("the LOD told launches the rig's task, which ends on its worker"), WaitUntil([&Polled]() { return Polled->IsTaskComplete(); })))
	{
		return false;
	}
	const int32 NumMappedOnTheTask = Mapped.Lines.Num();
	const bool bTaken = Residency->Advance(FPlatformTime::Seconds());
	const TSharedPtr<FRL5SharedRig> Shared = Residency->GetRig().Rig;
	if (!TestTrue(TEXT("the rig is taken"), bTaken && Shared.IsValid()))
	{
		return false;
	}
	const TSharedPtr<const FRL5MeshMapping> Mapping = HeldMappingOf(*Shared, *Fixture.Mesh);
	TestEqual(TEXT("the mesh was mapped once, on the task, ahead of the take"), NumMappedOnTheTask, 1);
	TestEqual(TEXT("its bind's mapping is the task's: none is made on the game thread"), Mapped.Lines.Num(), 1);
	TestTrue(TEXT("the mapping maps the mesh's joints"), FRL5SharedRigsTestSeam::GetSummary(*Mapping).MappedJoints > 0);
	return true;
}

namespace UE::RL5Module::FrameEndTests
{
	// Whether the residency's task, where one is in flight, ends within half a minute; an error names the wait where not.
	static bool WaitForTheTask(FAutomationTestBase& Test, const TSharedPtr<FRL5Residency>& Residency)
	{
		const bool bEnded = WaitUntil([&Residency]() { return !Residency->HasTaskInFlight() || Residency->IsTaskComplete(); });
		if (!bEnded)
		{
			Test.AddError(TEXT("the residency's task did not end within half a minute"));
		}
		return bEnded;
	}
}

// A mesh bound to a rig that stands - no claim named it ahead of the rig - is mapped on the residency's task: from its
// first bind its node passes the source pose through for two frames, the frame end of the first launching the pass and
// the second's publishing it, and evaluates the rig from the third; no mapping is made on the game thread, and the
// pass's is FRL5MeshMapping::Create's, table for table.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndAMeshBoundToAStandingRigIsMappedOnTheTask,
	"RigLogic5.RL5.FrameEnd.AMeshBoundToAStandingRigPassesTheSourcePoseThroughForTwoFramesAndIsMappedOnTheTask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndAMeshBoundToAStandingRigIsMappedOnTheTask::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::FrameEndTests;

	FAnimNodeFixture Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!Fixture.BuildMesh(*this, false) || !TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TSharedPtr<FRL5SharedRig> Shared = FRL5SharedRigsTestSeam::TakeRig(*Rigs, *Fixture.Asset).Rig;
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Fixture.Asset);
	if (!TestTrue(TEXT("the rig stands ahead of any node"), Shared.IsValid() && Residency.IsValid()))
	{
		return false;
	}
	UDNA3AssetUserData* UserData = NewObject<UDNA3AssetUserData>(Fixture.Mesh.Get(), NAME_None, RF_Transient);
	UserData->DNA3Asset = Fixture.Asset.Get();
	Fixture.Mesh->AddAssetUserData(UserData);
	const uint32 CreatedBefore = FRL5SharedRigsTestSeam::GetNumMappingsCreatedOnTheGameThread(Shared->GetRigLogic());
	Fixture.BuildComponent(URL5AnimInstance::StaticClass());
	TArray<bool> Bound;
	for (int32 Frame = 0; Frame < 4; ++Frame)
	{
		Fixture.Tick();
		Bound.Add(Fixture.Native()->GetRigInstance() != nullptr);
		if (!WaitForTheTask(*this, Residency))
		{
			return false;
		}
		FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, FPlatformTime::Seconds());
	}
	TestTrue(TEXT("the node passes the source pose through for two frames and evaluates the rig from the third"), Bound == TArray<bool>({false, false, true, true}));
	TestNoneOnTheGameThread(*this, TEXT("no mapping is made on the game thread"), FRL5SharedRigsTestSeam::GetNumMappingsCreatedOnTheGameThread(Shared->GetRigLogic()), CreatedBefore);
	const uint32 AheadOfTheTwin = FRL5SharedRigsTestSeam::GetNumMappingsCreatedOnTheGameThread(Shared->GetRigLogic());
	TestTrue(TEXT("the pass's mapping is FRL5MeshMapping::Create's over what it read, table for table"), IsTheTwinOfCreate(*Shared, Shared->GetMapping(*Fixture.Mesh, ERL5NameCheck::Skip)));
	TestEqual(TEXT("the twin, made on the game thread, is counted"), FRL5SharedRigsTestSeam::GetNumMappingsCreatedOnTheGameThread(Shared->GetRigLogic()), AheadOfTheTwin + 1u);
	return true;
}

// A LOD told with a mesh while a task that unloads alone is in flight and no rig stands reads no mesh, so the first use
// behind it maps none: the mesh gets its mapping at its bind, from the pass the next frame end launches, and that mapping is
// FRL5MeshMapping::Create's, table for table.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndAClaimMadeDuringAnUnloadWithNoRigGetsItsMappingAtBind,
	"RigLogic5.RL5.FrameEnd.AClaimMadeDuringAnUnloadOnlyTaskWithNoRigGetsItsMappingAtBind",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndAClaimMadeDuringAnUnloadWithNoRigGetsItsMappingAtBind::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::FrameEndTests;

	FAnimNodeFixture Fixture;
	Fixture.Rig = AuthorRig(*this, 1u);
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!Fixture.Rig.Image.IsValid() || !TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TCHAR* const Unprefixed[] = {TEXT("")};
	Fixture.BuildSkeletalMesh(Unprefixed);
	FHeldByteSource* Held = nullptr;
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	UDNA3Asset* Asset = MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held);
	const TSharedPtr<FRL5Residency> Residency = Asset != nullptr ? Rigs->GetResidency(*Asset) : nullptr;
	const TOptional<FRL5FrameEnd> FrameEnd = FRL5SharedRigsTestSeam::MakeFrameEnd(*Rigs);
	if (!TestTrue(TEXT("a streamed asset of the authored rig, its residency, a frame end"), Residency.IsValid() && FrameEnd.IsSet()))
	{
		return false;
	}
	AddExpectedErrorPlain(TEXT("the DNA3 asset's image did not arrive: the fetch of its units failed"), EAutomationExpectedErrorFlags::Contains, 1);
	const double Now = 100.0;
	const double Later = Now + 1000.0;
	Residency->KeepAlive(FRL5MeshLOD{0});
	Residency->Advance(Now, FrameEnd.GetPtrOrNull());
	// The first use's task, launched with the fetch, commits the failed reads and ends; its take is the miss, and the
	// frame's end behind it leaves LOD 0 untold, to lapse.
	Held->Release([](int32) { return n2io::ReadResult::Status::Failed; });
	Residency->WaitForTask();
	FRL5SharedRigsTestSeam::EndFrame(*Residency, Now, FrameEnd.GetPtrOrNull());
	const bool bUnloadLaunched = Residency->Advance(Later, FrameEnd.GetPtrOrNull()) && Residency->HasTaskInFlight() && !Residency->GetRig().Rig.IsValid();
	Residency->KeepAlive(FRL5MeshLOD{0}, nullptr, Fixture.Mesh.Get());
	if (!TestTrue(TEXT("behind a miss whose LOD lapsed, the task that unloads alone is in flight with no rig when the mesh is told"), bUnloadLaunched))
	{
		return false;
	}
	TSharedPtr<FRL5SharedRig> Shared;
	// Each frame lands the reads held ahead of its wait: the first use's task is launched with its fetch.
	for (int32 Frame = 0; Frame < 8 && !Shared.IsValid(); ++Frame)
	{
		Held->Release([](int32) { return n2io::ReadResult::Status::Done; });
		if (!WaitForTheTask(*this, Residency))
		{
			return false;
		}
		Residency->Advance(Later, FrameEnd.GetPtrOrNull());
		Shared = Residency->GetRig().Rig;
	}
	if (!TestTrue(TEXT("the telling's fetch and first use make the rig within eight frame ends"), Shared.IsValid()))
	{
		return false;
	}
	TestFalse(TEXT("the first use mapped no mesh: the telling read none"), HeldMappingOf(*Shared, *Fixture.Mesh).IsValid());
	for (int32 Frame = 0; Frame < 8 && !HeldMappingOf(*Shared, *Fixture.Mesh).IsValid(); ++Frame)
	{
		if (!WaitForTheTask(*this, Residency))
		{
			return false;
		}
		Residency->Advance(Later, FrameEnd.GetPtrOrNull());
	}
	TestTrue(TEXT("the pass the frame ends behind the bind launch maps it, as FRL5MeshMapping::Create maps it, table for table"), IsTheTwinOfCreate(*Shared, Shared->GetMapping(*Fixture.Mesh, ERL5NameCheck::Skip)));
	if (WaitForTheTask(*this, Residency))
	{
		Held->Release([](int32) { return n2io::ReadResult::Status::Done; });
	}
	return true;
}

namespace UE::RL5Module::FrameEndTests
{
	// On's mesh on a component of the native host, ticked behind frames' ends until its node evaluates the rig at
	// rig LOD 0: that instance, or null with an error.
	static const FRL5RigInstance* BindAComponent(FAutomationTestBase& Test, FRigOnAMesh& On)
	{
		On.Fixture.BuildComponent(URL5AnimInstance::StaticClass());
		for (int32 Frame = 0; Frame < 4 && On.Fixture.Native()->GetRigInstance() == nullptr; ++Frame)
		{
			On.Fixture.Tick();
			if (!WaitForTheTask(Test, On.Residency))
			{
				return nullptr;
			}
			FRL5SharedRigsTestSeam::AdvanceFrameEnd(*On.Rigs, FPlatformTime::Seconds());
		}
		const FRL5RigInstance* Made = On.Fixture.Native()->GetRigInstance();
		return Test.TestTrue(TEXT("the component's node evaluates the rig at rig LOD 0"), Made != nullptr && Made->GetLibraryInstance().lod(0u) == 0u) ? Made : nullptr;
	}
}

// A publish while a node is bound - a mapping whole from LOD 1, where the authored rig evaluates nothing - reaches the
// node at its Bind, on the game thread, never in its evaluation: an evaluation with no update behind the publish
// evaluates the mapping the node holds, at rig LOD 0, and the one behind the next update the mapping that update's
// Bind handed over, at rig LOD 1, on the same instance.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndAPublishReachesANodeAtItsBind,
	"RigLogic5.RL5.FrameEnd.APublishWhileANodeIsBoundReachesItsEvaluationThroughItsNextBindOnTheSameInstance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndAPublishReachesANodeAtItsBind::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::FrameEndTests;

	FRigOnAMesh On;
	const FRL5RigInstance* Made = On.Build(*this, 2u) ? BindAComponent(*this, On) : nullptr;
	if (Made == nullptr || !On.Republish(*this, 1u))
	{
		return false;
	}
	On.Fixture.Evaluate();
	TestTrue(TEXT("behind the publish, with no update, the evaluation reads the mapping its node holds"),
		On.Fixture.Native()->GetRigInstance() == Made && Made->GetLibraryInstance().lod(0u) == 0u);
	On.Fixture.Tick();
	TestTrue(TEXT("behind the next update the evaluation reads the mapping that update's Bind handed over, on the same instance"),
		On.Fixture.Native()->GetRigInstance() == Made && Made->GetLibraryInstance().lod(0u) == 1u);
	return true;
}

// The same publish, the component evaluated on another thread, as the engine's parallel evaluation runs it, the game
// thread waiting: that evaluation reads the mapping its node holds and keeps it alive behind the publish, and the
// next update's Bind, on the game thread, hands it to the release and the published one to the node, which the next
// evaluation on another thread reads, on the same instance.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndAWorkerReadsTheMappingItsNodeHolds,
	"RigLogic5.RL5.FrameEnd.AnEvaluationOnAWorkerBehindAPublishReadsTheMappingItsNodeHolds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndAWorkerReadsTheMappingItsNodeHolds::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::FrameEndTests;

	FRigOnAMesh On;
	const FRL5RigInstance* Made = On.Build(*this, 2u) ? BindAComponent(*this, On) : nullptr;
	if (Made == nullptr)
	{
		return false;
	}
	const TWeakPtr<const FRL5MeshMapping> Held = On.Shared->GetMapping(*On.Fixture.Mesh, ERL5NameCheck::Skip).Mapping;
	if (!On.Republish(*this, 1u))
	{
		return false;
	}
	Async(EAsyncExecution::Thread, [&On]() { On.Fixture.Evaluate(); }).Wait();
	FRL5Residency::WaitForReleases();
	TestTrue(TEXT("behind the publish the evaluation on another thread reads the mapping its node holds, which stands"),
		On.Fixture.Native()->GetRigInstance() == Made && Made->GetLibraryInstance().lod(0u) == 0u && Held.IsValid());
	On.Fixture.AnimInstance->UpdateAnimation(1.0f / 30.0f, false);
	FRL5Residency::WaitForReleases();
	TestFalse(TEXT("the update's Bind hands the mapping the node held, its last reference, to the release, which ends it"), Held.IsValid());
	Async(EAsyncExecution::Thread, [&On]() { On.Fixture.Evaluate(); }).Wait();
	TestTrue(TEXT("the next evaluation on another thread reads the published mapping, on the same instance"),
		On.Fixture.Native()->GetRigInstance() == Made && Made->GetLibraryInstance().lod(0u) == 1u);
	return true;
}

// A node evaluated on another thread with no update between, while the game thread changes the rig's table: two
// publishes, a second mesh's holder added (the table grows), the node's own holder replaced - its mesh rebuilt in place
// ahead of the evaluations - and the second mesh's holder dropped by a purge. Every evaluation reads the mapping the node
// holds, at rig LOD 0, on the same instance, and that mapping stands behind the release's wait; the next updates' Binds
// take the replaced holder, which the frame ends behind them map, and hand the node's former mapping to the release. The
// meshes change only while no evaluation runs: what is pinned is the plugin's table, not the engine's mesh.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndAWorkerReadsItsNodesMappingWhileTheTableChanges,
	"RigLogic5.RL5.FrameEnd.AnEvaluationOnAWorkerReadsTheMappingItsNodeHoldsWhileTheRigsTableGrowsIsReplacedAndIsPurged",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndAWorkerReadsItsNodesMappingWhileTheTableChanges::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::FrameEndTests;

	FRigOnAMesh On;
	const FRL5RigInstance* Made = On.Build(*this, 2u) ? BindAComponent(*this, On) : nullptr;
	if (Made == nullptr)
	{
		return false;
	}
	USkeletalMesh& Mesh = *On.Fixture.Mesh;
	const TWeakPtr<const FRL5MeshMapping> Held = HeldMappingOf(*On.Shared, Mesh);
	const TCHAR* const Unprefixed[] = {TEXT("")};
	FAnimNodeFixture Second;
	Second.BuildSkeletalMesh(Unprefixed);
	TArray<UMorphTarget*> MorphTargets = Mesh.GetMorphTargets();
	MorphTargets.Add(NewObject<UMorphTarget>(&Mesh, TEXT("added"), RF_Transient));
	Mesh.SetMorphTargets(MorphTargets);
	Mesh.InitMorphTargets(true);

	// Written by the evaluating thread alone, read behind its wait.
	TArray<uint32> EvaluatedLODs;
	bool bSameInstance = true;
	// Taken here: the anim instance hands its proxy out on the game thread alone. The proxy, and the node in it, live as
	// long as the fixture's anim instance, which outlives the wait; the evaluating thread reads the node it evaluates.
	const FAnimNode_RL5* const Node = &FNativeHost::NodeOf(*On.Fixture.Native());
	TFuture<void> Evaluating = Async(EAsyncExecution::Thread, [&On, &EvaluatedLODs, &bSameInstance, Made, Node]()
	{
		for (int32 Index = 0; Index < 256; ++Index)
		{
			On.Fixture.Evaluate();
			EvaluatedLODs.Add(Made->GetLibraryInstance().lod(0u));
			bSameInstance = bSameInstance && FRL5SharedRigsTestSeam::GetRigInstance(*Node) == Made;
		}
	});
	const bool bRepublishedOnce = On.Republish(*this, 1u);
	const bool bRepublished = bRepublishedOnce && On.Republish(*this, 1u);
	On.Shared->GetMapping(*Second.Mesh, ERL5NameCheck::Skip);
	const bool bGrown = FRL5SharedRigsTestSeam::GetNumLiveHolders(*On.Shared) == 2;
	const FRL5PublishedMapping Replaced = On.Shared->GetMapping(Mesh, ERL5NameCheck::Skip);
	Second.Mesh->MarkAsGarbage();
	On.Residency->Purge();
	const bool bPurged = FRL5SharedRigsTestSeam::GetNumLiveHolders(*On.Shared) == 1;
	Evaluating.Wait();
	FRL5Residency::WaitForReleases();
	TestTrue(TEXT("the game thread published twice, the table grew, the node's holder was replaced, unmapped, and the purge dropped the second mesh's holder"),
		bRepublished && bGrown && !Replaced.Mapping.IsValid() && bPurged);
	TestTrue(TEXT("every evaluation on the other thread read the mapping its node holds, at rig LOD 0, on the same instance, and that mapping stands"),
		EvaluatedLODs.Num() == 256 && !EvaluatedLODs.ContainsByPredicate([](uint32 LOD) { return LOD != 0u; }) && bSameInstance && Held.IsValid());
	for (int32 Frame = 0; Frame < 4 && !HeldMappingOf(*On.Shared, Mesh).IsValid(); ++Frame)
	{
		On.Fixture.Tick();
		if (!WaitForTheTask(*this, On.Residency))
		{
			return false;
		}
		FRL5SharedRigsTestSeam::AdvanceFrameEnd(*On.Rigs, FPlatformTime::Seconds());
	}
	On.Fixture.Tick();
	FRL5Residency::WaitForReleases();
	TestTrue(TEXT("the next updates' Binds take the replaced holder, mapped behind their frame ends, and hand the node's former mapping to the release, which ends it"),
		HeldMappingOf(*On.Shared, Mesh).IsValid() && On.Fixture.Native()->GetRigInstance() != nullptr && !Held.IsValid());
	return true;
}

// What a holder held when the rig's table replaces or drops it ends in the release, never on the game thread: a mapping
// published and taken by no node, then its mesh rebuilt in place and looked up, ends with its capture in one release,
// which counts it; so does the mapping of a collected mesh's holder, dropped by the purge.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5FrameEndWhatAReplacedOrDroppedHolderHeldEndsInTheRelease,
	"RigLogic5.RL5.FrameEnd.TheMappingAReplacedOrDroppedHolderHeldEndsInTheRelease",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5FrameEndWhatAReplacedOrDroppedHolderHeldEndsInTheRelease::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::FrameEndTests;

	FRigOnAMesh On;
	if (!On.Build(*this, 1u))
	{
		return false;
	}
	USkeletalMesh& Mesh = *On.Fixture.Mesh;
	const TCHAR* const Unprefixed[] = {TEXT("")};
	FAnimNodeFixture Collected;
	Collected.BuildSkeletalMesh(Unprefixed);
	On.Shared->GetMapping(Mesh, ERL5NameCheck::Skip);
	On.Shared->GetMapping(*Collected.Mesh, ERL5NameCheck::Skip);
	if (!On.Republish(*this, 0u))
	{
		return false;
	}
	FRL5Residency::WaitForReleases();
	const TWeakPtr<const FRL5MeshMapping> Replaced = HeldMappingOf(*On.Shared, Mesh);
	const TWeakPtr<const FRL5MeshMapping> Dropped = HeldMappingOf(*On.Shared, *Collected.Mesh);
	const FRL5ReleaseCounts Ahead = *FRL5SharedRigsTestSeam::GetTestRecord(*On.Shared);
	if (!TestTrue(TEXT("both meshes' mappings published, taken by no node"), Replaced.IsValid() && Dropped.IsValid()))
	{
		return false;
	}

	TArray<UMorphTarget*> MorphTargets = Mesh.GetMorphTargets();
	MorphTargets.Add(NewObject<UMorphTarget>(&Mesh, TEXT("added"), RF_Transient));
	Mesh.SetMorphTargets(MorphTargets);
	Mesh.InitMorphTargets(true);
	const bool bUnmapped = !On.Shared->GetMapping(Mesh, ERL5NameCheck::Skip).Mapping.IsValid();
	FRL5Residency::WaitForReleases();
	const FRL5ReleaseCounts BehindTheReplace = *FRL5SharedRigsTestSeam::GetTestRecord(*On.Shared);
	TestTrue(TEXT("the mesh rebuilt in place replaces its holder, unmapped; the mapping it held ends in one release, counted"),
		bUnmapped && !Replaced.IsValid() && BehindTheReplace.NumMappingsDestroyed == Ahead.NumMappingsDestroyed + 1u && BehindTheReplace.NumNodeReleases == Ahead.NumNodeReleases + 1u);

	Collected.Mesh.Reset();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	On.Residency->Purge();
	FRL5Residency::WaitForReleases();
	const FRL5ReleaseCounts BehindThePurge = *FRL5SharedRigsTestSeam::GetTestRecord(*On.Shared);
	TestTrue(TEXT("the collected mesh's holder is dropped; the mapping it held ends in one release, counted"),
		FRL5SharedRigsTestSeam::GetNumLiveHolders(*On.Shared) == 1 && !Dropped.IsValid()
		&& BehindThePurge.NumMappingsDestroyed == BehindTheReplace.NumMappingsDestroyed + 1u && BehindThePurge.NumNodeReleases == BehindTheReplace.NumNodeReleases + 1u);
	return true;
}

// Compose bit for bit at every mask a joint's written attributes can take - each translation element, the rotation as
// one, each scale element: 128 masks - against the transform spelled out here from the same floats in the same order
// (single-precision adds, the neutral's quaternion times the delta's); Decompose of it at the same mask read gives the
// deltas back.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingComposeIsBitForBitAtEveryMask,
	"RigLogic5.RL5.MeshMapping.ComposeWritesEachOfTheJointsMasksBitForBitAndDecomposeGivesItsDeltasBack",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingComposeIsBitForBitAtEveryMask::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	const auto SameBytes = [](const FTransform& A, const FTransform& B)
	{
		const FVector AT = A.GetTranslation();
		const FVector BT = B.GetTranslation();
		const FQuat AR = A.GetRotation();
		const FQuat BR = B.GetRotation();
		const FVector AS = A.GetScale3D();
		const FVector BS = B.GetScale3D();
		return FMemory::Memcmp(&AT, &BT, sizeof(FVector)) == 0 && FMemory::Memcmp(&AR, &BR, sizeof(FQuat)) == 0 && FMemory::Memcmp(&AS, &BS, sizeof(FVector)) == 0;
	};
	int32 NumComposed = 0;
	int32 NumDecomposed = 0;
	for (uint32 Mask = 0; Mask < 128u; ++Mask)
	{
		const bool bRotation = (Mask & 0x08u) != 0;
		const uint16 Written = static_cast<uint16>((Mask & 0x07u) | (bRotation ? FRL5JointMapping::Rotation : 0u) | ((Mask & 0x70u) << 3));
		FComposedJoint Fixture(Written, 0);
		Fixture.SetDelta(QuarterTurnAboutXDelta);
		const float* N = Fixture.Neutral;
		const auto D = [&Fixture](int32 Attribute) { return Fixture.DeltaOf(Attribute); };
		FTransform Expected = IncomingPose();
		if (Written == FRL5JointMapping::AllAttributes)
		{
			Expected = FTransform(FQuat(N[3], N[4], N[5], N[6]) * FQuat(D(3), D(4), D(5), D(6)), FVector(N[0] + D(0), N[1] + D(1), N[2] + D(2)), FVector(N[7] + D(7), N[8] + D(8), N[9] + D(9)));
		}
		else
		{
			FVector Translation = Expected.GetTranslation();
			FVector Scale = Expected.GetScale3D();
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				Translation[Axis] = (Written & (1 << Axis)) != 0 ? N[Axis] + D(Axis) : Translation[Axis];
				Scale[Axis] = (Written & (1 << (FRL5JointMapping::FirstScaleAttribute + Axis))) != 0 ? N[FRL5JointMapping::FirstScaleAttribute + Axis] + D(FRL5JointMapping::FirstScaleAttribute + Axis) : Scale[Axis];
			}
			Expected.SetTranslation(Translation);
			if (bRotation)
			{
				Expected.SetRotation(FQuat(N[3], N[4], N[5], N[6]) * FQuat(D(3), D(4), D(5), D(6)));
			}
			Expected.SetScale3D(Scale);
		}
		FTransform Composed = IncomingPose();
		FRL5MeshMapping::Compose(Fixture.Joint, Fixture.Neutral, Fixture.Delta, FComposedJoint::LaneStride, Composed);
		NumComposed += SameBytes(Composed, Expected) ? 1 : 0;

		FComposedJoint Read(0, Written);
		FRL5MeshMapping::Decompose(Read.Joint, Composed, Read.Neutral, Read.Delta, FComposedJoint::LaneStride);
		bool bBack = Read.OtherLanesHoldTheSentinel();
		for (int32 Attribute = 0; Attribute < FRL5JointMapping::NumAttributes; ++Attribute)
		{
			const bool bRead = (Written & (1 << Attribute)) != 0;
			bBack = bBack && FMath::IsNearlyEqual(Read.DeltaOf(Attribute), bRead ? QuarterTurnAboutXDelta[Attribute] : FComposedJoint::Sentinel, 1.0e-6f);
		}
		NumDecomposed += bBack ? 1 : 0;
	}
	TestEqual(TEXT("at every one of the 128 masks Compose writes the spelled-out transform byte for byte"), NumComposed, 128);
	TestEqual(TEXT("at every one of the 128 masks Decompose of it gives the read deltas back and leaves every other element"), NumDecomposed, 128);
	return true;
}

// The names' read asks a name column once a (fragment, unit) whose table defines an object, not once an object, and
// forms a name for each joint, animated map, raw control, mesh region and pair alone: a mesh's and a channel's own
// names are read into their pairs' morph targets. The rig at two LODs at chunk 1, which states both, with a second joint
// at chunk 0, which states LOD 0, where the root is active: joints at chunks 0 and 1, the mesh, the channels, the
// animated map and the raw controls at chunk 1, no mesh region. A second read adds to the record.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingTheNamesReadAsksAColumnOnceATable,
	"RigLogic5.RL5.MeshMapping.TheNamesReadAsksANameColumnOnceATableAndFormsANameAJointMapControlRegionAndPair",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingTheNamesReadAsksAColumnOnceATable::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	FAuthoredRig Authored;
	auto Fragment = AuthorRigFragment(Authored, 1u, 0u, 2u, 1u, TEXT(""));
	AuthorJointUnderTheRoot(*Fragment, Authored, 0u, TEXT("fine_joint"));
	Authored.Image = ToImage(*this, std::move(Fragment));
	if (!Authored.Image.IsValid())
	{
		return false;
	}
	FRL5RigNames::FReadCounts Counts;
	const FRL5RigNames Names = FRL5RigNames::Read(Authored.Image->TryLock(), 2u, n2io::PersistentId(), &Counts);
	if (!TestTrue(TEXT("every joint, animated map, raw control and pair is read"), Names.Joints.Ids.Num() == FAuthoredRig::NumJoints + 1 && Names.AnimatedMaps.Ids.Num() == 1
		&& Names.RawControls.Ids.Num() == FAuthoredRig::NumControls && Names.MeshRegions.Ids.IsEmpty() && Names.MeshChannels.Num() == FAuthoredRig::NumControls))
	{
		return false;
	}
	const uint32 NumTables = 6u;
	const uint32 NumNames = static_cast<uint32>(FAuthoredRig::NumJoints + 1 + 1 + FAuthoredRig::NumControls + FAuthoredRig::NumControls);
	TestEqual(TEXT("one name column a table holding an object: two of the joints, one each of the meshes, the channels, the animated maps and the raw controls"), Counts.NumNameColumns, NumTables);
	TestEqual(TEXT("one name formed a joint, animated map, raw control and pair"), Counts.NumNamesFormed, NumNames);
	const FRL5RigNames Again = FRL5RigNames::Read(Authored.Image->TryLock(), 2u, n2io::PersistentId(), &Counts);
	TestTrue(TEXT("a second read adds as many, its names the first's"), Counts.NumNameColumns == 2u * NumTables && Counts.NumNamesFormed == 2u * NumNames
		&& Again.Joints.Names == Names.Joints.Names && Again.RawControls.Names == Names.RawControls.Names && Again.MeshChannels.Num() == Names.MeshChannels.Num());
	return true;
}

// A mapping binds each object it addresses once, however many pairs name a channel, and walks each LOD's plan once:
// the authored rig's names with every pair named three times bind what the names bind and map what they map, and a
// joint with no bone is not bound.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingEachObjectIsBoundOnceAndEachLODsPlanIsWalkedOnce,
	"RigLogic5.RL5.MeshMapping.EachObjectIsBoundOnceAndEachLODsPlanIsWalkedOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingEachObjectIsBoundOnceAndEachLODsPlanIsWalkedOnce::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	FAnimNodeFixture Fixture;
	FAuthoredRig Authored = AuthorRig(*this, 2u);
	if (!Fixture.BuildMesh(*this, false) || !Authored.Image.IsValid())
	{
		return false;
	}
	const TSharedPtr<FRL5RigLogic> Rig = ValueOrNull(FRL5RigLogic::Create(Authored.Image->TryLock(), FRL5Configuration()));
	if (!TestTrue(TEXT("the authored rig compiles with its two LODs"), Rig.IsValid() && Rig->GetLibraryRig().lods() == 2u))
	{
		return false;
	}
	const FRL5RigNames Names = FRL5RigNames::Read(Authored.Image->TryLock(), 2u, n2io::PersistentId());
	const TSharedRef<const FRL5MeshCapture> Capture = FRL5MeshCapture::Read(*Fixture.Mesh);
	// The objects the authored rig's names address: every joint on a bone, two channels, one animated map, two raw
	// controls, no mesh region.
	const int32 NumObjects = FAuthoredRig::NumJoints + 2 + 1 + FAuthoredRig::NumControls;

	FRL5MeshMapping::FCreateCounts Counts;
	const TSharedRef<const FRL5MeshMapping> Mapping = FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(Names, *Capture), *Capture, FRL5RigLOD(), &Counts);
	TestEqual(TEXT("one bind an object"), static_cast<int32>(Counts.NumBinds), NumObjects);
	TestEqual(TEXT("one plan walk a LOD"), static_cast<int32>(Counts.NumPlanWalks), 2);

	FRL5RigNames Repeated = Names;
	for (int32 Repeat = 0; Repeat < 2; ++Repeat)
	{
		Repeated.MeshChannels.Append(Names.MeshChannels);
	}
	FRL5MeshMapping::FCreateCounts OfRepeated;
	const TSharedRef<const FRL5MeshMapping> RepeatedMapping = FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(Repeated, *Capture), *Capture, FRL5RigLOD(), &OfRepeated);
	TestEqual(TEXT("each pair named three times: each channel is bound once still"), static_cast<int32>(OfRepeated.NumBinds), NumObjects);
	TestEqual(TEXT("each pair named three times: one plan walk a LOD"), static_cast<int32>(OfRepeated.NumPlanWalks), 2);
	// The repeat triples the pairs read, which SameTables compares: the morph target tables and their mapped number are compared.
	TestTrue(TEXT("each pair named three times: each LOD's morph targets and the number mapped are the names' own"),
		ElementsOf(Mapping->GetLOD(FRL5RigLOD()).MorphTargets) == ElementsOf(RepeatedMapping->GetLOD(FRL5RigLOD()).MorphTargets)
		&& ElementsOf(Mapping->GetLOD(FRL5RigLOD{1u}).MorphTargets) == ElementsOf(RepeatedMapping->GetLOD(FRL5RigLOD{1u}).MorphTargets)
		&& FRL5SharedRigsTestSeam::GetSummary(*Mapping).MappedMorphTargets == FRL5SharedRigsTestSeam::GetSummary(*RepeatedMapping).MappedMorphTargets);
	TestEqual(TEXT("each pair named three times: every pair is counted, the first of a curve mapped"), FRL5SharedRigsTestSeam::GetSummary(*RepeatedMapping).MorphTargets, 3 * FAuthoredRig::NumControls);

	// From the second LOD: the first is walked still, for the slots a step of any LOD writes. A record adds to itself.
	FRL5MeshMapping::FCreateCounts FromTheSecond = Counts;
	FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(Names, *Capture), *Capture, FRL5RigLOD{1u}, &FromTheSecond);
	TestEqual(TEXT("from the second LOD: the binds add to the record's"), static_cast<int32>(FromTheSecond.NumBinds), 2 * NumObjects);
	TestEqual(TEXT("from the second LOD: every LOD is walked once"), static_cast<int32>(FromTheSecond.NumPlanWalks), 4);

	FRL5RigNames WithoutABone = Names;
	WithoutABone.Joints.Names[FAuthoredRig::DriverJoint] = FName(TEXT("no_bone_of_this_name"));
	FRL5MeshMapping::FCreateCounts OfWithoutABone;
	const TSharedRef<const FRL5MeshMapping> WithoutABoneMapping = FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(WithoutABone, *Capture), *Capture, FRL5RigLOD(), &OfWithoutABone);
	TestEqual(TEXT("a joint on no bone is not bound"), static_cast<int32>(OfWithoutABone.NumBinds), NumObjects - 1);
	TestEqual(TEXT("a joint on no bone is not mapped"), FRL5SharedRigsTestSeam::GetSummary(*WithoutABoneMapping).MappedJoints, FAuthoredRig::NumJoints - 1);
	return true;
}

// The authored rig's names resolved on its mesh, by value: a joint is on the bone of its name and the joint that is its
// own parent alone holds the root bit, a pair is on the morph target "<mesh>__<channel>", a raw control on its curve.
// A joint no bone names, a pair whose morph target the mesh lacks and a raw control of no curve are left out of the
// matches, the rest in the names' order, and counted among the objects the names define; the pairs' mesh stays.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingResolveMatchesEachNameToTheMesh,
	"RigLogic5.RL5.MeshMapping.ResolveMatchesEachNameToTheMeshAndCountsThoseItLeavesOut",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingResolveMatchesEachNameToTheMesh::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	FAnimNodeFixture Fixture;
	FAuthoredRig Authored = AuthorRig(*this, 2u);
	if (!Fixture.BuildMesh(*this, false) || !Authored.Image.IsValid())
	{
		return false;
	}
	const FRL5RigNames Names = FRL5RigNames::Read(Authored.Image->TryLock(), 2u, n2io::PersistentId());
	const TSharedRef<const FRL5MeshCapture> Capture = FRL5MeshCapture::Read(*Fixture.Mesh);
	const FRL5MeshNames Resolved = FRL5MeshNames::Resolve(Names, *Capture);
	if (!TestTrue(TEXT("every joint on a bone, every pair on a morph target, every raw control and the animated map on a curve"),
		Resolved.Joints.Num() == FAuthoredRig::NumJoints && Resolved.MorphTargets.Num() == FAuthoredRig::NumControls
		&& Resolved.RawControls.Num() == FAuthoredRig::NumControls && Resolved.AnimatedMaps.Num() == 1 && Resolved.MeshRegions.IsEmpty()))
	{
		return false;
	}
	const FRL5MeshNames::FJoint& Driver = Resolved.Joints[FAuthoredRig::DriverJoint];
	TestTrue(TEXT("the driver joint, by id, is on the bone named driver and holds no root bit"),
		Driver.Id == Authored.JointIds[FAuthoredRig::DriverJoint] && Capture->BoneNames.IsValidIndex(Driver.Bone) && Capture->BoneNames[Driver.Bone] == FName(TEXT("driver")) && !Driver.bRoot);
	TestTrue(TEXT("the joint that is its own parent holds the root bit"), Resolved.Joints[0].Id == Authored.JointIds[0] && Resolved.Joints[0].bRoot);
	const FRL5MeshNames::FMorphTarget& BrowUp = Resolved.MorphTargets[1];
	TestTrue(TEXT("the second pair's channel is on the morph target head_lod0_mesh__browUp of the pairs' one mesh"),
		BrowUp.Channel == Authored.ChannelIds[1] && BrowUp.Mesh == 0 && Capture->MorphTargets.IsValidIndex(BrowUp.MorphTarget) && Capture->MorphTargets[BrowUp.MorphTarget] == FAuthoredRig::MorphTargetCurves()[1]);
	TestTrue(TEXT("the first raw control is on its curve"), Resolved.RawControls[0].Id == Authored.ControlIds[0] && Resolved.RawControls[0].Curve == FAuthoredRig::ControlCurves()[0]);
	TestTrue(TEXT("the pairs' one mesh is active at the first LOD and not at the second"),
		Resolved.PairMeshes == TArray<n2io::PersistentId>({Authored.MeshId}) && Resolved.ActiveMeshes.Num() == 2
		&& Resolved.ActiveMeshes[0].Num() == 1 && Resolved.ActiveMeshes[0][0] && Resolved.ActiveMeshes[1].Num() == 1 && !Resolved.ActiveMeshes[1][0]);

	FRL5RigNames Unmatched = Names;
	Unmatched.Joints.Names[FAuthoredRig::DriverJoint] = FName(TEXT("no_bone_of_this_name"));
	Unmatched.MeshChannels[0].MorphTarget = FName(TEXT("no_morph_target_of_this_name"));
	Unmatched.RawControls.Names[0] = FName();
	const FRL5MeshNames Left = FRL5MeshNames::Resolve(Unmatched, *Capture);
	TestTrue(TEXT("every object the names define is counted, those left out included"),
		Left.Defined.Joints == FAuthoredRig::NumJoints && Left.Defined.Pairs == FAuthoredRig::NumControls && Left.Defined.AnimatedMaps == 1
		&& Left.Defined.RawControls == FAuthoredRig::NumControls && Left.Defined.MeshRegions == 0);
	if (!TestTrue(TEXT("the joint, the pair and the raw control are left out, the rest in the names' order"),
		Left.Joints.Num() == FAuthoredRig::NumJoints - 1 && Left.Joints[FAuthoredRig::DriverJoint].Id == Authored.JointIds[FAuthoredRig::TwistJoint]
		&& Left.MorphTargets.Num() == 1 && Left.MorphTargets[0].Channel == Authored.ChannelIds[1]
		&& Left.RawControls.Num() == 1 && Left.RawControls[0].Id == Authored.ControlIds[1]))
	{
		return false;
	}
	TestTrue(TEXT("a pair left out keeps its mesh among the pairs' meshes"), Left.PairMeshes == Resolved.PairMeshes && Left.MorphTargets[0].Mesh == 0);
	return true;
}

// The UMorphTarget array, a copy of the mesh's morph target name list, reordered behind the list as a copy that lags it
// stands: the capture, its index map and its names check follow the name list, so each channel is on the morph target
// the engine's index map gives for its name.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingTheCaptureFollowsTheMorphTargetNameListNotTheObjectArray,
	"RigLogic5.RL5.MeshMapping.TheCaptureFollowsTheMorphTargetNameListNotTheObjectArray",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingTheCaptureFollowsTheMorphTargetNameListNotTheObjectArray::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	FAnimNodeFixture Fixture;
	FAuthoredRig Authored = AuthorRig(*this, 2u);
	if (!Fixture.BuildMesh(*this, false) || !Authored.Image.IsValid())
	{
		return false;
	}
	const TSharedRef<const FRL5MeshCapture> Before = FRL5MeshCapture::Read(*Fixture.Mesh);
	TArray<TObjectPtr<UMorphTarget>>& Objects = Fixture.Mesh->GetMorphTargets();
	if (!TestTrue(TEXT("the mesh holds the two morph targets"), Objects.Num() == FAuthoredRig::NumControls && Fixture.Mesh->GetNumMorphTargets() == FAuthoredRig::NumControls))
	{
		return false;
	}
	Objects.Swap(0, 1);
	const TConstArrayView<FName> Names = Fixture.Mesh->GetMorphTargetNames();
	if (!TestTrue(TEXT("the object array disagrees with the name list it copies"),
		Objects[0] != nullptr && Objects[0]->GetFName() == Names[1] && Names[0] == FAuthoredRig::MorphTargetCurves()[0]))
	{
		return false;
	}
	TestTrue(TEXT("a capture of the names stays current while the object array alone changes"), Before->IsCurrent(*Fixture.Mesh, ERL5NameCheck::Compare));

	const TSharedRef<const FRL5MeshCapture> Capture = FRL5MeshCapture::Read(*Fixture.Mesh);
	TestTrue(TEXT("the capture's morph targets are the name list, element for element"), Capture->MorphTargets == TArray<FName>(Names));
	const FRL5MeshNames Resolved = FRL5MeshNames::Resolve(FRL5RigNames::Read(Authored.Image->TryLock(), 2u, n2io::PersistentId()), *Capture);
	if (!TestEqual(TEXT("every pair on a morph target"), Resolved.MorphTargets.Num(), FAuthoredRig::NumControls))
	{
		return false;
	}
	for (int32 Channel = 0; Channel < FAuthoredRig::NumControls; ++Channel)
	{
		const FRL5MeshNames::FMorphTarget& Matched = Resolved.MorphTargets[Channel];
		const FName Curve = FAuthoredRig::MorphTargetCurves()[Channel];
		TestTrue(*FString::Printf(TEXT("channel %d is on the index the engine's index map gives %s, which names it"), Channel, *Curve.ToString()),
			Matched.Channel == Authored.ChannelIds[Channel] && Matched.MorphTarget == Fixture.Mesh->FindMorphTargetIndex(Curve)
			&& Capture->MorphTargets.IsValidIndex(Matched.MorphTarget) && Capture->MorphTargets[Matched.MorphTarget] == Curve);
	}
	return true;
}

// One channel on three meshes and a mesh whose pair names no morph target: the channel is bound once and its slot is
// each mesh's morph target's, the pair with no morph target is left out, and the joints are on the bones of their names.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingAChannelOnThreeMeshesIsBoundOnceForEachMeshsMorphTarget,
	"RigLogic5.RL5.MeshMapping.AChannelOnThreeMeshesIsBoundOnceForEachMeshsMorphTarget",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingAChannelOnThreeMeshesIsBoundOnceForEachMeshsMorphTarget::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	n2io::PersistentId MeshIds[3];
	FAuthoredRig Authored = AuthorRig(*this, 2u, [&MeshIds](dna3::Fragment& Fragment)
	{
		auto Meshes = Fragment.meshes(0u);
		Meshes.ids().resize(3u);
		SetText(Meshes.names()[1], TEXT("teeth_lod0_mesh"));
		SetText(Meshes.names()[2], TEXT("eye_lod0_mesh"));
		for (n2io::LengthType Mesh = 0; Mesh < 3u; ++Mesh)
		{
			MeshIds[Mesh] = Meshes.ids()[Mesh];
		}
		auto Channels = Fragment.blendShapeChannels(0u);
		const n2io::PersistentId JawOpen = Channels.ids()[0];
		const n2io::PersistentId BrowUp = Channels.ids()[1];
		auto Pairs = Fragment.meshBlendShapeChannelMappings(0u).mappings();
		Pairs.resize(5u);
		Pairs[2] = dna3::MeshBlendShapeChannelMapping{MeshIds[1], JawOpen};
		Pairs[3] = dna3::MeshBlendShapeChannelMapping{MeshIds[2], JawOpen};
		Pairs[4] = dna3::MeshBlendShapeChannelMapping{MeshIds[2], BrowUp};
	});
	if (!Authored.Image.IsValid())
	{
		return false;
	}
	FAnimNodeFixture Fixture;
	const TCHAR* const Unprefixed[] = {TEXT("")};
	const FName MoreMorphTargets[] = {FName(TEXT("teeth_lod0_mesh__jawOpen")), FName(TEXT("eye_lod0_mesh__jawOpen"))};
	Fixture.BuildSkeletalMesh(Unprefixed, MoreMorphTargets);
	const TSharedPtr<FRL5RigLogic> Rig = ValueOrNull(FRL5RigLogic::Create(Authored.Image->TryLock(), FRL5Configuration()));
	if (!TestTrue(TEXT("the authored rig with three meshes compiles with its two LODs"), Rig.IsValid() && Rig->GetLibraryRig().lods() == 2u))
	{
		return false;
	}
	const FRL5RigNames Names = FRL5RigNames::Read(Authored.Image->TryLock(), 2u, n2io::PersistentId());
	if (!TestTrue(TEXT("the five pairs are read and the three meshes are active at the first LOD alone"),
		Names.MeshChannels.Num() == 5 && Names.ActiveMeshes.Num() == 2 && Names.ActiveMeshes[0].Num() == 3 && Names.ActiveMeshes[1].IsEmpty()
		&& Names.MeshChannels[4].MorphTarget == FName(TEXT("eye_lod0_mesh__browUp"))))
	{
		return false;
	}

	FRL5MeshMapping::FCreateCounts Counts;
	const TSharedRef<const FRL5MeshCapture> Capture = FRL5MeshCapture::Read(*Fixture.Mesh);
	const TSharedRef<const FRL5MeshMapping> Mapping = FRL5MeshMapping::Create(*Rig, *Rig->GetLibraryRig().plan(), FRL5MeshNames::Resolve(Names, *Capture), *Capture, FRL5RigLOD(), &Counts);
	TestEqual(TEXT("each channel is bound once, the one on three meshes included"), static_cast<int32>(Counts.NumBinds), FAuthoredRig::NumJoints + 2 + 1 + FAuthoredRig::NumControls);
	TestEqual(TEXT("one plan walk a LOD"), static_cast<int32>(Counts.NumPlanWalks), 2);
	const FRL5MeshMappingSummary& Summary = FRL5SharedRigsTestSeam::GetSummary(*Mapping);
	TestTrue(TEXT("five pairs, four on morph targets"), Summary.MorphTargets == 5 && Summary.MappedMorphTargets == 4);

	// Where the library holds the two channels' weights and the jaw's translation, bound here one by one.
	const rl5::RigLogic& Library = Rig->GetLibraryRig();
	const pma::ScopedPtr<rl5::Binding> Binding = pma::makeScoped<rl5::Binding>(FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
	int32 ChannelSlots[FAuthoredRig::NumControls] = {INDEX_NONE, INDEX_NONE};
	for (int32 Channel = 0; Channel < FAuthoredRig::NumControls; ++Channel)
	{
		if (Library.bind(Binding.get(), rl5::AddressSpace::BlendShapeWeight, rl5::ConstArrayView<n2io::PersistentId>(&Authored.ChannelIds[Channel], 1)) && Binding->slots().size() == 1)
		{
			ChannelSlots[Channel] = static_cast<int32>(Binding->slots()[0]);
		}
	}
	const rl5::JointAttribute TranslationXOnly[] = {rl5::JointAttribute::TranslationX};
	const n2io::PersistentId Jaw = Authored.JointIds[1];
	int32 JawSlot = INDEX_NONE;
	if (Library.bind(Binding.get(), rl5::AddressSpace::Transform, rl5::ConstArrayView<n2io::PersistentId>(&Jaw, 1), rl5::ConstArrayView<rl5::JointAttribute>(TranslationXOnly, 1)) && Binding->slots().size() == 1)
	{
		JawSlot = static_cast<int32>(Binding->slots()[0]);
	}
	if (!TestTrue(TEXT("the library holds the two channels apart and the jaw"), ChannelSlots[0] != INDEX_NONE && ChannelSlots[1] != INDEX_NONE && ChannelSlots[0] != ChannelSlots[1] && JawSlot != INDEX_NONE))
	{
		return false;
	}

	const FRL5LODMapping& First = Mapping->GetLOD(FRL5RigLOD());
	TMap<FName, int32> MorphTargets;
	for (const TPair<FName, int32>& Element : ElementsOf(First.MorphTargets))
	{
		MorphTargets.Add(Element.Key, Element.Value);
	}
	TestEqual(TEXT("the first LOD: four morph targets"), MorphTargets.Num(), 4);
	const auto SlotOfCurve = [&MorphTargets](const TCHAR* Curve)
	{
		const int32* Slot = MorphTargets.Find(FName(Curve));
		return Slot != nullptr ? *Slot : INDEX_NONE;
	};
	TestTrue(TEXT("the first LOD: the channel on three meshes is each mesh's morph target's slot"),
		SlotOfCurve(TEXT("head_lod0_mesh__jawOpen")) == ChannelSlots[0] && SlotOfCurve(TEXT("teeth_lod0_mesh__jawOpen")) == ChannelSlots[0]
		&& SlotOfCurve(TEXT("eye_lod0_mesh__jawOpen")) == ChannelSlots[0]);
	TestTrue(TEXT("the first LOD: the other channel is its one mesh's morph target's slot"), SlotOfCurve(TEXT("head_lod0_mesh__browUp")) == ChannelSlots[1]);
	TestFalse(TEXT("the first LOD: the pair that names no morph target maps none"), MorphTargets.Contains(FName(TEXT("eye_lod0_mesh__browUp"))));
	const FRL5JointMapping* OnTheJaw = First.Joints.FindByPredicate([](const FRL5JointMapping& Joint) { return Joint.Bone.GetInt() == 1; });
	TestTrue(TEXT("the first LOD: the jaw joint is on bone 1, at its own slots, writing what its author wrote"),
		OnTheJaw != nullptr && static_cast<int32>(OnTheJaw->Slots[0]) == JawSlot && OnTheJaw->Written == FAuthoredRig::Joints()[1].Written);
	const FRL5LODMapping& Second = Mapping->GetLOD(FRL5RigLOD{1u});
	TestTrue(TEXT("the second LOD: no mesh is active, no morph target is mapped"), Second.MorphTargets.Num() == 0);
	return true;
}

// One curve on two meshes of equal names, the first active at LOD 0 alone and listed first, the second at LOD 1 alone:
// mapped from the record, each LOD holds the morph targets the names of its own mesh's pair alone map.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5MeshMappingACurveOnTheMeshesOfTwoLODsIsMappedAtEachFromThePairOfItsActiveMesh,
	"RigLogic5.RL5.MeshMapping.ACurveOnTheMeshesOfTwoLODsIsMappedAtEachFromThePairOfItsActiveMesh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5MeshMappingACurveOnTheMeshesOfTwoLODsIsMappedAtEachFromThePairOfItsActiveMesh::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::Tests;

	// The rig's objects at unit 1, which states LODs 0 and 1: both LODs write the channels' slots.
	FAnimNodeFixture Fixture;
	if (!Fixture.BuildMesh(*this, false, 2u, 1u))
	{
		return false;
	}
	const TSharedPtr<FRL5RigLogic> Rig = ValueOrNull(FRL5RigLogic::Create(Fixture.Rig.Image->TryLock(), FRL5Configuration()));
	if (!TestTrue(TEXT("the authored rig compiles with its two LODs"), Rig.IsValid() && Rig->GetLibraryRig().lods() == 2u))
	{
		return false;
	}
	const rl5::EvaluationPlan& Plan = *Rig->GetLibraryRig().plan();
	const TSharedRef<const FRL5MeshCapture> Capture = FRL5MeshCapture::Read(*Fixture.Mesh);
	const FRL5MeshNames Whole = FRL5MeshNames::Resolve(FRL5RigNames::Read(Fixture.Rig.Image->TryLock(), 2u, n2io::PersistentId()), *Capture);
	if (!TestTrue(TEXT("one pair mesh, the two pairs on it"), Whole.PairMeshes.Num() == 1 && Whole.MorphTargets.Num() == FAuthoredRig::NumControls && Whole.ActiveMeshes.Num() == 2))
	{
		return false;
	}

	FRL5MeshNames TwoLODs = Whole;
	const n2io::PersistentId First = Whole.PairMeshes[0];
	TwoLODs.PairMeshes.Add(n2io::PersistentId(First.hi, First.lo + 1u));
	TwoLODs.ActiveMeshes[0] = TBitArray<>(false, 2);
	TwoLODs.ActiveMeshes[0][0] = true;
	TwoLODs.ActiveMeshes[1] = TBitArray<>(false, 2);
	TwoLODs.ActiveMeshes[1][1] = true;
	FRL5MeshNames::FMorphTarget OnTheOther = Whole.MorphTargets[0];
	OnTheOther.Mesh = 1;
	TwoLODs.MorphTargets.Add(OnTheOther);
	++TwoLODs.Defined.Pairs;
	FRL5MeshNames FineOnly = TwoLODs;
	FineOnly.MorphTargets.RemoveAt(FineOnly.MorphTargets.Num() - 1);
	FRL5MeshNames CoarseOnly = TwoLODs;
	CoarseOnly.MorphTargets.RemoveAt(0);

	constexpr uint64 RigDigest = 0x5EEDull;
	const FRL5RecordVerdict Parsed = FRL5MeshNames::FromCooked(TwoLODs.ToCooked(RigDigest, *Capture), RigDigest, *Capture, 2u);
	if (!TestTrue(TEXT("the record of the names of two meshes parses"), Parsed.HasValue()))
	{
		return false;
	}
	const TSharedRef<const FRL5MeshMapping> ByRecord = FRL5MeshMapping::Create(*Rig, Plan, *Parsed.GetValue(), *Capture, FRL5RigLOD{0u});
	const TSharedRef<const FRL5MeshMapping> OfFine = FRL5MeshMapping::Create(*Rig, Plan, FineOnly, *Capture, FRL5RigLOD{0u});
	const TSharedRef<const FRL5MeshMapping> OfCoarse = FRL5MeshMapping::Create(*Rig, Plan, CoarseOnly, *Capture, FRL5RigLOD{0u});
	const FName Curve = Capture->MorphTargets[Whole.MorphTargets[0].MorphTarget];
	if (!TestTrue(TEXT("the coarse pair alone maps the curve at LOD 1"), ElementsOf(OfCoarse->GetLOD(FRL5RigLOD{1u}).MorphTargets).ContainsByPredicate([Curve](const TPair<FName, int32>& Element) { return Element.Key == Curve; })))
	{
		return false;
	}
	TestTrue(TEXT("LOD 0 holds the morph targets of the fine pairs alone"), ElementsOf(ByRecord->GetLOD(FRL5RigLOD{0u}).MorphTargets) == ElementsOf(OfFine->GetLOD(FRL5RigLOD{0u}).MorphTargets));
	TestTrue(TEXT("LOD 1 holds the morph targets of the coarse pair alone"), ElementsOf(ByRecord->GetLOD(FRL5RigLOD{1u}).MorphTargets) == ElementsOf(OfCoarse->GetLOD(FRL5RigLOD{1u}).MorphTargets));
	TestEqual(TEXT("the curves mapped are counted once each"), FRL5SharedRigsTestSeam::GetSummary(*ByRecord).MappedMorphTargets, FAuthoredRig::NumControls);
	return true;
}

#endif
