// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "AnimNode_RL5.h"
#include "DNA3Asset.h"
#include "DNA3AssetUserData.h"
#include "DNA3Image.h"
#include "DNA3ImageBulkData.h"
#include "RL5AnimNodeFixture.h"
#include "RL5AuthoredRig.h"
#include "RL5Configuration.h"
#include "RL5MeshMapping.h"
#include "RL5Module.h"
#include "RL5Residency.h"
#include "RL5Result.h"
#include "RL5RigInstance.h"
#include "RL5RigLogic.h"
#include "RL5SharedRig.h"
#include "RL5StoredAsset.h"
#include "RL5StreamedImage.h"

#include "CoreMinimal.h"
#include "Animation/AnimCurveTypes.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimInstanceProxy.h"
#include "Animation/AnimNodeBase.h"
#include "Animation/Skeleton.h"
#include "Async/Async.h"
#include "Async/Future.h"
#include "BoneContainer.h"
#include "BoneIndices.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IMessageLogListing.h"
#include "Logging/LogVerbosity.h"
#include "Logging/MessageLog.h"
#include "Logging/TokenizedMessage.h"
#include "MessageLogModule.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/MemStack.h"
#include "Misc/UObjectToken.h"
#include "Modules/ModuleManager.h"
#include "Misc/Optional.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeLock.h"
#include "ReferenceSkeleton.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include <dna3/Fragment.h>
#include <dna3/Types.h>
#include <n2io/PersistentId.h>
#include <n2io/Unit.h>
#include <pma/ScopedPtr.h>
#include <riglogic5/modules/Joints.h>
#include <riglogic5/riglogic/Compilation.h>
#include <riglogic5/riglogic/RigLogic.h>
#include <riglogic5/types/AddressSpace.h>
#include <riglogic5/types/Status.h>

#include <initializer_list>

namespace UE::RL5Module::InstanceTests
{
	using namespace UE::RL5Module::Tests;

	// A mesh of the authored rig's joints carrying the rig's asset, and a proxy nodes are driven through directly.
	struct FMeshOfTheAuthoredRig
	{
		bool Build(FAutomationTestBase& Test, uint32 NumLODs = 1u)
		{
			Rig = AuthorRig(Test, NumLODs);
			if (!Rig.Image.IsValid())
			{
				return false;
			}
			Skeleton.Reset(NewObject<USkeleton>(GetTransientPackage(), NAME_None, RF_Transient));
			{
				FReferenceSkeletonModifier Modifier(Skeleton.Get());
				for (int32 Index = 0; Index < FAuthoredRig::NumJoints; ++Index)
				{
					const FAuthoredRig::FJoint& Joint = FAuthoredRig::Joints()[Index];
					Modifier.Add(FMeshBoneInfo(Joint.Name, Joint.Name, Index == 0 ? INDEX_NONE : Joint.Parent),
						FTransform(FQuat(Joint.MeshRotation), FVector(Joint.MeshTranslation), FVector(Joint.Scale)));
				}
			}
			Mesh.Reset(NewObject<USkeletalMesh>(GetTransientPackage(), NAME_None, RF_Transient));
			Mesh->SetSkeleton(Skeleton.Get());
			Mesh->SetRefSkeleton(Skeleton->GetReferenceSkeleton());
			Mesh->SetMorphTargetNames(FAuthoredRig::MorphTargetCurves());

			Asset.Reset(NewObject<UDNA3Asset>(GetTransientPackage(), NAME_None, RF_Transient));
			if (!Test.TestTrue(TEXT("the asset takes the authored image"), Asset->Import(Rig.Image.ToSharedRef())))
			{
				return false;
			}
			UDNA3AssetUserData* UserData = NewObject<UDNA3AssetUserData>(Mesh.Get(), NAME_None, RF_Transient);
			UserData->DNA3Asset = Asset.Get();
			Mesh->AddAssetUserData(UserData);
			UE::RL5Module::Tests::TakeRigAhead(Test, *Asset, *Mesh);

			Component.Reset(NewObject<USkeletalMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient));
			Component->SetSkinnedAssetAndUpdate(Mesh.Get(), true);
			for (int32 Bone = 0; Bone < FAuthoredRig::NumJoints; ++Bone)
			{
				Component->RequiredBones.Add(static_cast<FBoneIndexType>(Bone));
			}
			AnimInstance.Reset(NewObject<UAnimInstance>(Component.Get(), UAnimInstance::StaticClass(), NAME_None, RF_Transient));
			Proxy.Initialize(AnimInstance.Get());
			Proxy.RecalcRequiredBones(Component.Get(), Mesh.Get());
			return Test.TestTrue(TEXT("the required bones"), Proxy.GetRequiredBones().IsValid());
		}

		// A node as an anim instance brings one up, reading Source.
		void Start(FAnimNode_RL5& Node, FPoseAndCurves& Source)
		{
			Node.Source.SetLinkNode(&Source);
			const FAnimationInitializeContext Initialize(&Proxy);
			Node.Initialize_AnyThread(Initialize);
			Node.OnInitializeAnimInstance(&Proxy, AnimInstance.Get());
			const FAnimationCacheBonesContext CacheBones(&Proxy);
			Node.CacheBones_AnyThread(CacheBones);
		}

		TArray<FTransform> Evaluate(FAnimNode_RL5& Node)
		{
			TArray<FTransform> Pose;
			FPoseContext Output(&Proxy);
			Node.Evaluate_AnyThread(Output);
			for (const FCompactPoseBoneIndex Bone : Output.Pose.ForEachBoneIndex())
			{
				Pose.Add(Output.Pose[Bone]);
			}
			return Pose;
		}

		const TArray<FTransform>& ReferencePose() const
		{
			return Mesh->GetRefSkeleton().GetRefBonePose();
		}

		FAuthoredRig Rig;
		TStrongObjectPtr<USkeleton> Skeleton;
		TStrongObjectPtr<USkeletalMesh> Mesh;
		TStrongObjectPtr<UDNA3Asset> Asset;
		TStrongObjectPtr<USkeletalMeshComponent> Component;
		TStrongObjectPtr<UAnimInstance> AnimInstance;
		FTestAnimInstanceProxy Proxy;
	};

	static bool SameBits(const TArray<FTransform>& A, const TArray<FTransform>& B)
	{
		if (A.Num() != B.Num())
		{
			return false;
		}
		for (int32 Bone = 0; Bone < A.Num(); ++Bone)
		{
			if (A[Bone].GetTranslation() != B[Bone].GetTranslation() || A[Bone].GetRotation() != B[Bone].GetRotation() || A[Bone].GetScale3D() != B[Bone].GetScale3D())
			{
				return false;
			}
		}
		return true;
	}

	// The finest mesh LOD in use at a frame's end at NowSeconds, which clears the frame's telling: under an eviction delay
	// of 0, with each frame's end later than the last, the finest LOD told since the frame's end before.
	static int32 FinestLODInUseAt(FRL5Residency& Residency, double NowSeconds)
	{
		FRL5SharedRigsTestSeam::EndFrame(Residency, NowSeconds);
		return FRL5SharedRigsTestSeam::GetFinestLODAlive(Residency);
	}

	// An asset of a fragment that holds nothing but what Author adds to it.
	template <typename AuthorType>
	static UDNA3Asset* AuthorAsset(FAutomationTestBase& Test, uint32 NumLODs, AuthorType&& Author)
	{
		auto Fragment = pma::makeScoped<dna3::Fragment>(n2io::DatabaseId{0u}, n2io::AssetId{1u}, n2io::FragmentId{0u}, FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
		verify(dna3algo::setLODRanges(Fragment.get(), NumLODs).status == dna3algo::Status::Ok);
		Author(*Fragment);
		const TSharedPtr<FDNA3Image> Image = ToImage(Test, std::move(Fragment));
		UDNA3Asset* Asset = NewObject<UDNA3Asset>(GetTransientPackage(), NAME_None, RF_Transient);
		return Image.IsValid() && Test.TestTrue(TEXT("the asset takes the authored image"), Asset->Import(Image.ToSharedRef())) ? Asset : nullptr;
	}
}

// The authored rig's twist joint takes half of the turn about X its driver joint has in the source pose against
// the driver's neutral, which is no turn: literals, a quarter turn giving an eighth, a sixth giving a twelfth, none
// giving none. A delta read the other way round turns the twist joint the other way.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeADriverJointsTurnReachesItsTwistJoint,
	"RigLogic5.RL5.AnimNode.ADriverJointsTurnInTheSourcePoseTurnsItsTwistJointByHalf",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeADriverJointsTurnReachesItsTwistJoint::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	FPoseAndCurves Source;
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	if (!TestTrue(TEXT("the node is bound"), Node.IsBound()))
	{
		return false;
	}

	struct FCase
	{
		const TCHAR* What;
		FQuat DriverTurn;
		FQuat TwistTurn;
	};
	const FCase Cases[] = {
		{TEXT("a quarter turn"), FQuat(0.70710678, 0.0, 0.0, 0.70710678), FQuat(0.38268343, 0.0, 0.0, 0.92387953)},
		{TEXT("a sixth of a turn"), FQuat(0.5, 0.0, 0.0, 0.8660254), FQuat(0.25881905, 0.0, 0.0, 0.96592583)},
		{TEXT("no turn"), FQuat::Identity, FQuat::Identity},
	};
	for (const FCase& Case : Cases)
	{
		Source.Pose = Fixture.ReferencePose();
		Source.Pose[FAuthoredRig::DriverJoint].SetRotation(Case.DriverTurn);
		const TArray<FTransform> Pose = Fixture.Evaluate(Node);
		if (!TestEqual(*FString::Printf(TEXT("%s: bone count"), Case.What), Pose.Num(), FAuthoredRig::NumJoints))
		{
			return false;
		}
		const FQuat Twist = Pose[FAuthoredRig::TwistJoint].GetRotation();
		AddInfo(FString::Printf(TEXT("%s of the driver joint: the twist joint's rotation is (%.8f, %.8f, %.8f, %.8f)"), Case.What, Twist.X, Twist.Y, Twist.Z, Twist.W));
		TestTrue(*FString::Printf(TEXT("%s of the driver joint turns the twist joint by half of it"), Case.What),
			FMath::Abs(Twist.X - Case.TwistTurn.X) <= 1.0e-6 && FMath::Abs(Twist.Y - Case.TwistTurn.Y) <= 1.0e-6 &&
			FMath::Abs(Twist.Z - Case.TwistTurn.Z) <= 1.0e-6 && FMath::Abs(Twist.W - Case.TwistTurn.W) <= 1.0e-6);
		TestTrue(*FString::Printf(TEXT("%s: the driver joint, which the rig does not write, keeps the source pose"), Case.What),
			Pose[FAuthoredRig::DriverJoint].GetRotation() == Source.Pose[FAuthoredRig::DriverJoint].GetRotation());
	}
	return true;
}

// Two nodes on one mesh and one asset, each over its own controls, and a copy of one of them: every node
// evaluates in its own rig instance, so evaluations interleaved in any order give each node its own controls'
// pose, as literals of the authored rig's deltas, and a node's pose is the same bits before and after another
// node ran. A copy, or a node assigned from one, holds nothing of its original's binding; the copy's bind binds it, and
// its first evaluation makes its own instance.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeTwoNodesHoldTheirOwnInstances,
	"RigLogic5.RL5.AnimNode.TwoNodesOfOneAssetHoldTheirOwnInstances",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeTwoNodesHoldTheirOwnInstances::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	static constexpr int32 Jaw = 1;
	static constexpr int32 Brow = 2;

	FPoseAndCurves JawOpen;
	JawOpen.Pose = Fixture.ReferencePose();
	JawOpen.Curves.Emplace(FAuthoredRig::ControlCurves()[0], 1.0f);
	JawOpen.Curves.Emplace(FAuthoredRig::ControlCurves()[1], 0.0f);
	FPoseAndCurves BrowUp;
	BrowUp.Pose = Fixture.ReferencePose();
	BrowUp.Curves.Emplace(FAuthoredRig::ControlCurves()[0], 0.0f);
	BrowUp.Curves.Emplace(FAuthoredRig::ControlCurves()[1], 1.0f);

	FAnimNode_RL5 First;
	FAnimNode_RL5 Second;
	Fixture.Start(First, JawOpen);
	Fixture.Start(Second, BrowUp);
	if (!TestTrue(TEXT("each node is bound"), First.IsBound() && Second.IsBound()))
	{
		return false;
	}

	const auto TestPose = [this](const TCHAR* What, const TArray<FTransform>& Pose, double JawY, double BrowZ, double BrowScaleX)
	{
		if (!TestEqual(*FString::Printf(TEXT("%s: bone count"), What), Pose.Num(), FAuthoredRig::NumJoints))
		{
			return;
		}
		TestEqual(*FString::Printf(TEXT("%s: the jaw's translation Y"), What), Pose[Jaw].GetTranslation().Y, JawY);
		TestEqual(*FString::Printf(TEXT("%s: the brow's translation Z"), What), Pose[Brow].GetTranslation().Z, BrowZ);
		TestEqual(*FString::Printf(TEXT("%s: the brow's scale X"), What), Pose[Brow].GetScale3D().X, BrowScaleX);
	};

	const TArray<FTransform> FirstPose = Fixture.Evaluate(First);
	const TArray<FTransform> SecondPose = Fixture.Evaluate(Second);
	const TArray<FTransform> FirstAgain = Fixture.Evaluate(First);
	const TArray<FTransform> SecondAgain = Fixture.Evaluate(Second);
	TestTrue(TEXT("their first evaluations give the two nodes two rig instances"),
		FRL5SharedRigsTestSeam::GetRigInstance(First) != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Second) != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(First) != FRL5SharedRigsTestSeam::GetRigInstance(Second));
	TestPose(TEXT("the first node, the jaw's control at 1"), FirstPose, 1.5, 4.0, 1.0);
	TestPose(TEXT("the second node, the brow's control at 1"), SecondPose, 1.0, 4.25, 1.125);
	TestTrue(TEXT("the first node evaluates to the same bits after the second ran"), SameBits(FirstPose, FirstAgain));
	TestTrue(TEXT("the second node evaluates to the same bits after the first ran"), SameBits(SecondPose, SecondAgain));

	FAnimNode_RL5 Copy = First;
	TestTrue(TEXT("a copy holds nothing of its original's binding: bound to no rig, no instance"), !Copy.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Copy) == nullptr && FRL5SharedRigsTestSeam::GetRigInstance(First) != nullptr);
	FAnimNode_RL5 Assigned;
	Assigned = First;
	TestTrue(TEXT("and so does a node assigned from it"), !Assigned.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Assigned) == nullptr);
	Copy.Source.SetLinkNode(&BrowUp);
	Copy.PreUpdate(Fixture.AnimInstance.Get());
	First.PreUpdate(Fixture.AnimInstance.Get());
	TestTrue(TEXT("the copy's bind binds it and makes no instance"), FRL5SharedRigsTestSeam::GetRigInstance(Copy) == nullptr && Copy.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(First) != nullptr);
	const TArray<FTransform> CopyPose = Fixture.Evaluate(Copy);
	const TArray<FTransform> FirstAfterTheCopy = Fixture.Evaluate(First);
	TestTrue(TEXT("the copy's first evaluation gives it an instance of its own"),
		FRL5SharedRigsTestSeam::GetRigInstance(Copy) != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(First) != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Copy) != FRL5SharedRigsTestSeam::GetRigInstance(First));
	TestTrue(TEXT("the copy over the second node's controls evaluates to the second node's bits"), SameBits(CopyPose, SecondPose));
	TestTrue(TEXT("the first node evaluates to the same bits after its copy ran"), SameBits(FirstPose, FirstAfterTheCopy));
	return true;
}

// A node's binds - its anim instance's initialization and its PreUpdates - make no rig instance; its first evaluation
// behind the bind makes one, which every later evaluation and steady bind keeps, and the two evaluations are the same bits.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeMakesItsInstanceAtItsFirstEvaluation,
	"RigLogic5.RL5.AnimNode.ABindMakesNoRigInstanceAndTheFirstEvaluationBehindItMakesOne",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeMakesItsInstanceAtItsFirstEvaluation::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	Source.Curves.Emplace(FAuthoredRig::ControlCurves()[0], 1.0f);
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	Node.PreUpdate(Fixture.AnimInstance.Get());
	Node.PreUpdate(Fixture.AnimInstance.Get());
	if (!TestTrue(TEXT("bound by its initialization and two PreUpdates, the node holds no rig instance"), Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr))
	{
		return false;
	}
	const TArray<FTransform> First = Fixture.Evaluate(Node);
	const FRL5RigInstance* Made = FRL5SharedRigsTestSeam::GetRigInstance(Node);
	TestNotNull(TEXT("its first evaluation makes one"), Made);
	Node.PreUpdate(Fixture.AnimInstance.Get());
	// Asked between the two: an instance dropped by the bind and made again by the evaluation may take the freed address.
	TestTrue(TEXT("a steady bind keeps it"), Made != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Node) == Made);
	const TArray<FTransform> Second = Fixture.Evaluate(Node);
	TestTrue(TEXT("the next evaluation keeps it"), FRL5SharedRigsTestSeam::GetRigInstance(Node) == Made);
	TestTrue(TEXT("the evaluation that made it and the one behind it are the same bits, not the source pose"), SameBits(First, Second) && !SameBits(First, Fixture.ReferencePose()));
	return true;
}

// The first evaluation behind a bind logs its outcome led by the mesh the bind found and asks the proxy for no object: a
// host that pre-evaluates no linked instance evaluates the linked instance's nodes with their proxy's objects cleared.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeLogsTheMeshItsBindFound,
	"RigLogic5.RL5.AnimNode.TheFirstEvaluationLogsTheMeshItsBindFoundWithTheProxysObjectsCleared",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeLogsTheMeshItsBindFound::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;
	FBindLog Log;
	Fixture.Start(Node, Source);
	Node.PreUpdate(Fixture.AnimInstance.Get());
	Fixture.Proxy.ClearObjects();
	Fixture.Evaluate(Node);
	Fixture.Proxy.InitializeObjects(Fixture.AnimInstance.Get());
	TestTrue(TEXT("bound, the evaluation makes the node's rig instance"), Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr);
	if (TestEqual(TEXT("the evaluation logs one line"), Log.Lines.Num(), 1))
	{
		TestTrue(TEXT("led by the mesh the bind found"), Log.Lines[0].StartsWith(Fixture.Mesh->GetName() + TEXT(": RigLogic 5 node bound")));
	}
	return true;
}

// One node through the outcomes a bind has, all but that of an engine without its shared rigs: its line of the
// anim node tree's debug data names the outcome, and the log gets one line, led by the name of what the node is on
// and in the same words, at the first evaluation behind a bind whose outcome is not the last one's, and none while
// it stands; a bind makes no rig instance, and the first evaluation behind it one exactly when bound. A mesh LOD that
// passes the node's LODThreshold between two binds is in the debug line alone.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeNamesItsBindOutcome,
	"RigLogic5.RL5.AnimNode.TheDebugLineAndTheLogNameTheBindOutcome",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeNamesItsBindOutcome::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	// The authored rig stored while it passed every gate and loaded back with one word of a unit overwritten:
	// bytes the load gates take and the unit layout gate refuses. Stored ahead of the fixture, since the
	// store collects garbage.
	UE::RL5Module::Tests::FStoredAsset OfABrokenLayout;
	AddExpectedError(TEXT("the stored image fails the unit layout gate"), EAutomationExpectedErrorFlags::Contains, 1);
	{
		const UE::RL5Module::Tests::FAuthoredRig Rig = UE::RL5Module::Tests::AuthorRig(*this, 1u);
		const int32 BreakingWord = Rig.Image.IsValid() ? UE::RL5Module::Tests::FindUnitLayoutBreakingWord(*this, *Rig.Image) : INDEX_NONE;
		if (BreakingWord == INDEX_NONE || !OfABrokenLayout.Store(*this, TEXT("NodeOnABrokenLayout"), Rig.Image->GetBytes(), [](UDNA3Asset&) {},
			[BreakingWord](TArrayView<uint8> Stored) { FMemory::Memset(Stored.GetData() + BreakingWord, 0xFF, 8); }))
		{
			return false;
		}
	}

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	const USkeletalMesh* Mesh = Fixture.Mesh.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;
	FBindLog Log;
	int32 NumLogged = 0;

	// The outcome as it stands after the node's CacheBones, behind which a bind finds the mesh's user data as it now
	// stands, and two more binds through Instance, and, where Instance is the fixture's anim instance, behind two
	// evaluations through its proxy.
	const auto TestOutcome = [this, &Fixture, &Node, &Log, &NumLogged, Mesh](const TCHAR* What, const UAnimInstance* Instance, bool bBound, const FString& Line, const FString& Logged)
	{
		Node.CacheBones_AnyThread(FAnimationCacheBonesContext(&Fixture.Proxy));
		Node.PreUpdate(Instance);
		Node.PreUpdate(Instance);
		TestTrue(*FString::Printf(TEXT("%s: the node is bound exactly when it should be, and its binds make no rig instance"), What), Node.IsBound() == bBound && FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr);
		TestEqualSensitive(*FString::Printf(TEXT("%s: the debug line"), What), DebugLineOf(Node, Instance), TEXT("(") + Line + TEXT(")"));
		TestEqual(*FString::Printf(TEXT("%s: no log line from a bind"), What), Log.Lines.Num(), NumLogged);
		if (Instance != Fixture.AnimInstance.Get())
		{
			return;
		}
		Fixture.Evaluate(Node);
		Fixture.Evaluate(Node);
		TestTrue(*FString::Printf(TEXT("%s: behind its evaluations the node holds a rig instance exactly when bound"), What), (FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr) == bBound);
		if (TestEqual(*FString::Printf(TEXT("%s: one log line, however often the node binds and evaluates"), What), Log.Lines.Num(), NumLogged + 1))
		{
			TestEqualSensitive(*FString::Printf(TEXT("%s: the log line"), What), Log.Lines.Last(), Mesh->GetName() + TEXT(": RigLogic 5 node ") + Logged);
		}
		NumLogged = Log.Lines.Num();
	};
	const auto TestPassThrough = [&TestOutcome, AnimInstance](const TCHAR* What, const FString& Reason)
	{
		TestOutcome(What, AnimInstance, false, TEXT("passing the source pose through: ") + Reason, TEXT("passing the source pose through: ") + Reason);
	};

	TestEqualSensitive(TEXT("before its first bind: the debug line"), DebugLineOf(Node, AnimInstance), FString(TEXT("(passing the source pose through: not bound yet)")));

	// The authored rig writes attributes of the jaw, the brow and the twist joint, two channels and one map. The
	// log has no mesh LOD to name: it counts the rig's LODs and states the first.
	const FString Bound = TEXT("bound: rig LOD 0 of 1 writes 3 joints, 2 morph target curves, 1 animated map curves");
	const FString BoundLogged = TEXT("bound: rig LOD count 1; LOD 0 writes 3 joints, 2 morph target curves, 1 animated map curves");
	Fixture.Start(Node, Source);
	TestOutcome(TEXT("an asset on the mesh"), AnimInstance, true, Bound, BoundLogged);

	// The threshold is the last mesh LOD evaluated: LOD 1 is past a threshold of 0 and not past one of 1.
	Fixture.Component->SetPredictedLODLevel(1);
	Node.LODThreshold = 0;
	TestEqualSensitive(TEXT("a mesh LOD past the threshold: the debug line"), DebugLineOf(Node, AnimInstance), FString(TEXT("(passing the source pose through: mesh LOD 1 is past LODThreshold 0)")));
	Node.LODThreshold = 1;
	TestEqualSensitive(TEXT("a mesh LOD at the threshold, past the rig's last LOD: the debug line"), DebugLineOf(Node, AnimInstance), TEXT("(") + Bound + TEXT(")"));
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("the threshold is no bind outcome: the instance stands"), Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr);
	Fixture.Component->SetPredictedLODLevel(0);
	Node.LODThreshold = INDEX_NONE;

	// A copy holds nothing of its original's binding: the copy's evaluation behind its own bind is the one that logs.
	{
		FAnimNode_RL5 Copy = Node;
		Copy.PreUpdate(AnimInstance);
		Copy.PreUpdate(AnimInstance);
		Node.PreUpdate(AnimInstance);
		TestEqual(TEXT("a copy of a bound node: no log line from a bind"), Log.Lines.Num(), NumLogged);
		Fixture.Evaluate(Copy);
		Fixture.Evaluate(Node);
		if (TestEqual(TEXT("a copy of a bound node: one log line"), Log.Lines.Num(), NumLogged + 1))
		{
			TestEqualSensitive(TEXT("a copy of a bound node: the log line"), Log.Lines.Last(), Mesh->GetName() + TEXT(": RigLogic 5 node ") + BoundLogged);
		}
		NumLogged = Log.Lines.Num();
	}

	// A mesh carrying no DNA3 asset is also the load errors' warning, one an outcome, naming the mesh and the cure.
	FMessageLog LoadErrors(TEXT("LoadErrors"));
	const int32 NumLoadErrors = LoadErrors.NumMessages(EMessageSeverity::Warning);
	const auto TestLoadErrorsWarned = [this, &LoadErrors, Mesh](const TCHAR* What, int32 NumExpected, const TCHAR* Cure)
	{
		TestEqual(*FString::Printf(TEXT("%s: the binds and evaluations write that many warnings to the load errors"), What), LoadErrors.NumMessages(EMessageSeverity::Warning), NumExpected);
		const TArray<TSharedRef<FTokenizedMessage>>& Messages = FModuleManager::LoadModuleChecked<FMessageLogModule>(TEXT("MessageLog")).GetLogListing(TEXT("LoadErrors"))->GetFilteredMessages();
		bool bMeshToken = false;
		if (Messages.Num() != 0)
		{
			for (const TSharedRef<IMessageToken>& Token : Messages.Last()->GetMessageTokens())
			{
				bMeshToken = bMeshToken || (Token->GetType() == EMessageToken::Object && StaticCastSharedRef<FUObjectToken>(Token)->GetObject().Get() == Mesh);
			}
		}
		TestTrue(*FString::Printf(TEXT("%s: the last names the mesh and the cure"), What),
			bMeshToken && Messages.Last()->ToText().ToString().Contains(Cure));
	};

	UDNA3AssetUserData* UserData = Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>();
	UserData->DNA3Asset = nullptr;
	TestPassThrough(TEXT("user data without an asset"), TEXT("the mesh's DNA3 asset user data names no asset"));
	TestLoadErrorsWarned(TEXT("user data without an asset"), NumLoadErrors + 1,
		TEXT("names no DNA3 asset: on it the node passes the pose through. Pick the DNA3 asset in the mesh's DNA3 Data."));

	// Its own words, so the listing, which discards an entry whose text its page holds, keeps it beside the one before.
	Fixture.Mesh->RemoveUserDataOfClass(UDNA3AssetUserData::StaticClass());
	TestPassThrough(TEXT("no user data"), TEXT("no DNA3 asset user data on the mesh"));
	TestLoadErrorsWarned(TEXT("no user data"), NumLoadErrors + 2,
		TEXT("has no DNA3 Data: on it the node passes the pose through. Add DNA3 Data to the mesh's Asset User Data and pick the DNA3 asset in it."));

	// An anim instance of a component without a mesh: its binds alone.
	{
		const TStrongObjectPtr<USkeletalMeshComponent> Bare(NewObject<USkeletalMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient));
		const TStrongObjectPtr<UAnimInstance> OfBare(NewObject<UAnimInstance>(Bare.Get(), UAnimInstance::StaticClass(), NAME_None, RF_Transient));
		TestOutcome(TEXT("a component without a mesh"), OfBare.Get(), false, TEXT("passing the source pose through: the component has no skeletal mesh"), FString());
	}

	UserData = NewObject<UDNA3AssetUserData>(Fixture.Mesh.Get(), NAME_None, RF_Transient);
	Fixture.Mesh->AddAssetUserData(UserData);

	// The authored asset's twin holding the bytes with their header overwritten: the load gates refuse them.
	const FString LoadGatesRefusal = FString::Printf(TEXT(": the stored image fails the load gates (Header, IndexTable): %hs"), dna3::statusName(dna3::Status::InvalidHeader));
	const TStrongObjectPtr<UDNA3Asset> OfABrokenHeader(NewObject<UDNA3Asset>(GetTransientPackage(), NAME_None, RF_Transient));
	AddExpectedErrorPlain(OfABrokenHeader->GetPathName() + LoadGatesRefusal, EAutomationExpectedErrorFlags::Contains, 1);
	if (!LoadInPlace(*this, *OfABrokenHeader, *Fixture.Asset, BreakTheHeader))
	{
		return false;
	}
	UserData->DNA3Asset = OfABrokenHeader.Get();
	TestPassThrough(TEXT("an image the load gates refuse"), TEXT("the DNA3 asset's image did not pass its gates: the log's error line on the asset says why"));

	// Two refused images in a row are one outcome of the node: the asset between them sets another.
	UserData->DNA3Asset = Fixture.Asset.Get();
	TestOutcome(TEXT("the asset back on the mesh between two refused images"), AnimInstance, true, Bound, BoundLogged);
	UserData->DNA3Asset = OfABrokenLayout.Asset;
	TestPassThrough(TEXT("an image the unit layout gate refuses"), TEXT("the DNA3 asset's image did not pass its gates: the log's error line on the asset says why"));

	const TStrongObjectPtr<UDNA3Asset> Refused(AuthorAsset(*this, 1u, AuthorMoreControlsThanSlots));
	TSharedPtr<const FDNA3Image> RefusedImage = Refused.IsValid() ? Refused->GetImage() : nullptr;
	if (RefusedImage.IsValid())
	{
		const rl5::Result Refusal = FRL5RigLogic::Validate(RefusedImage->TryLock(), FRL5Configuration());
		TestTrue(TEXT("the library refuses a rig of more raw controls than the Control space has slots"), Refusal.status == rl5::Status::SlotCeilingExceeded);
		// This rig's refusal and the one of the image declaring no number of LODs below, each with the node's warning line.
		AddExpectedError(TEXT("the rig was refused"), EAutomationExpectedErrorFlags::Contains, 4);
		UE::RL5Module::Tests::TakeRigAhead(*this, *Refused, *Fixture.Mesh);
		UserData->DNA3Asset = Refused.Get();
		TestPassThrough(TEXT("a refused rig"), TEXT("the rig was refused: ") + UE::RL5Module::Private::DescribeResult(Refusal));

		// The same asset with its bytes replaced in place by ones whose header is overwritten: the image it
		// handed out is gone, read anew it is refused, and the rig's refusal went with the image.
		URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
		FRL5RigResult Taken;
		if (TestNotNull(TEXT("the shared rigs"), Rigs) && TestTrue(TEXT("the refused rig's verdict is kept for its image"), !(Taken = FRL5SharedRigsTestSeam::TakeRig(*Rigs, *Refused)).Rig.IsValid() && Taken.Result.status == Refusal.status))
		{
			UserData->DNA3Asset = Fixture.Asset.Get();
			const int64 NumBytes = RefusedImage->GetBytes().Num();
			RefusedImage.Reset();
			AddExpectedErrorPlain(Refused->GetPathName() + LoadGatesRefusal, EAutomationExpectedErrorFlags::Contains, 1);
			if (LoadInPlace(*this, *Refused, *Refused, BreakTheHeader))
			{
				Taken = FRL5SharedRigsTestSeam::TakeRig(*Rigs, *Refused);
				TestFalse(TEXT("the asset holding bytes the load gates refuse compiles no rig"), Taken.Rig.IsValid());
				TestTrue(TEXT("the refusal is its image's, no rig's"), !Refused->GetImage().IsValid() && static_cast<bool>(Taken.Result));
				TestEqual(TEXT("it holds as many bytes as it did"), FDNA3AssetTestSeam::GetBulkData(*Refused)->GetImageSize(), NumBytes);
			}
		}
	}

	// The library makes no rig of an image whose fragments declare no LOD count.
	const TStrongObjectPtr<UDNA3Asset> WithoutLOD(AuthorAsset(*this, 0u, [](dna3::Fragment&) {}));
	if (WithoutLOD.IsValid())
	{
		UE::RL5Module::Tests::TakeRigAhead(*this, *WithoutLOD, *Fixture.Mesh);
		UserData->DNA3Asset = WithoutLOD.Get();
		TestPassThrough(TEXT("an image declaring no LOD count"), TEXT("the rig was refused: ") + UE::RL5Module::Private::DescribeResult(rl5::Result(rl5::Status::InvalidConfiguration)));
	}

	UserData->DNA3Asset = Fixture.Asset.Get();
	TestOutcome(TEXT("the asset back on the mesh"), AnimInstance, true, Bound, BoundLogged);

	// The authored rig at the first of two LODs: each mesh LOD names its own rig LOD and what is written at
	// it, a mesh LOD past the rig's last evaluates the last, and the log states the first.
	const FAuthoredRig OfTwoLODs = AuthorRig(*this, 2u);
	const TStrongObjectPtr<UDNA3Asset> TwoLODs(NewObject<UDNA3Asset>(GetTransientPackage(), NAME_None, RF_Transient));
	if (OfTwoLODs.Image.IsValid() && TestTrue(TEXT("the asset takes the image of two LODs"), TwoLODs->Import(OfTwoLODs.Image.ToSharedRef())))
	{
		UE::RL5Module::Tests::TakeRigAhead(*this, *TwoLODs, *Fixture.Mesh);
		UserData->DNA3Asset = TwoLODs.Get();
		TestOutcome(TEXT("a rig of two LODs"), AnimInstance, true,
			TEXT("bound: rig LOD 0 of 2 writes 3 joints, 2 morph target curves, 1 animated map curves"),
			TEXT("bound: rig LOD count 2; LOD 0 writes 3 joints, 2 morph target curves, 1 animated map curves"));
		const FString Last = TEXT("(bound: rig LOD 1 of 2 writes 0 joints, 0 morph target curves, 0 animated map curves)");
		Fixture.Component->SetPredictedLODLevel(1);
		TestEqualSensitive(TEXT("a rig of two LODs, mesh LOD 1: the debug line"), DebugLineOf(Node, AnimInstance), Last);
		Fixture.Component->SetPredictedLODLevel(5);
		TestEqualSensitive(TEXT("a rig of two LODs, a mesh LOD past its last: the debug line"), DebugLineOf(Node, AnimInstance), Last);
		Fixture.Component->SetPredictedLODLevel(0);
	}
	return true;
}

// A Bind that returns at once on its key finds what a Bind read whole finds: two nodes on one anim instance, the first
// keyed, the second binding whole as an anim instance's initialization does, through the changes the key and the
// residency's generation stand for - the asset off the mesh's user data, the user data off the mesh, new user data, each
// behind the keyed node's CacheBones, a mesh LOD past the threshold and back, a morph target added to the mesh and the publish of its new mapping, a garbage
// collection, the asset's image replaced in place - have the same debug line and a rig instance or none alike behind
// each; and a keyed Bind in steady state looks no residency up.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeKeyedBindFindsTheWholeOutcome,
	"RigLogic5.RL5.AnimNode.ABindAtItsKeyFindsWhatABindReadWholeFinds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeKeyedBindFindsTheWholeOutcome::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Keyed;
	FAnimNode_RL5 Whole;
	Fixture.Start(Keyed, Source);
	Fixture.Start(Whole, Source);
	const auto TestTheSame = [this, &Fixture, &Keyed, &Whole, AnimInstance](const TCHAR* What)
	{
		Keyed.PreUpdate(AnimInstance);
		Whole.OnInitializeAnimInstance(&Fixture.Proxy, AnimInstance);
		Fixture.Evaluate(Keyed);
		Fixture.Evaluate(Whole);
		TestEqualSensitive(*FString::Printf(TEXT("%s: the keyed node's debug line is the whole one's"), What), DebugLineOf(Keyed, AnimInstance), DebugLineOf(Whole, AnimInstance));
		TestTrue(*FString::Printf(TEXT("%s: both hold a rig instance, or neither"), What), (FRL5SharedRigsTestSeam::GetRigInstance(Keyed) != nullptr) == (FRL5SharedRigsTestSeam::GetRigInstance(Whole) != nullptr));
	};

	TestTheSame(TEXT("bound"));
	TestTrue(TEXT("bound: the nodes are"), Keyed.IsBound() && Whole.IsBound());
	const uint32 NumLookups = FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs);
	Keyed.PreUpdate(AnimInstance);
	TestEqual(TEXT("a keyed Bind in steady state looks no residency up"), FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs), NumLookups);

	// A change of the mesh's user data reaches the keyed node through the bind behind its next CacheBones.
	const FAnimationCacheBonesContext CacheBones(&Fixture.Proxy);
	UDNA3AssetUserData* UserData = Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>();
	UserData->DNA3Asset = nullptr;
	Keyed.CacheBones_AnyThread(CacheBones);
	TestTheSame(TEXT("the asset off the user data"));
	Fixture.Mesh->RemoveUserDataOfClass(UDNA3AssetUserData::StaticClass());
	Keyed.CacheBones_AnyThread(CacheBones);
	TestTheSame(TEXT("the user data off the mesh"));
	UserData = NewObject<UDNA3AssetUserData>(Fixture.Mesh.Get(), NAME_None, RF_Transient);
	UserData->DNA3Asset = Fixture.Asset.Get();
	Fixture.Mesh->AddAssetUserData(UserData);
	Keyed.CacheBones_AnyThread(CacheBones);
	TestTheSame(TEXT("new user data naming the asset"));

	Keyed.LODThreshold = 0;
	Whole.LODThreshold = 0;
	Fixture.Component->SetPredictedLODLevel(1);
	{
		// A whole Bind does not wait for the eviction delay past the threshold; a keyed one does.
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		TestTheSame(TEXT("a mesh LOD past the threshold"));
	}
	Fixture.Component->SetPredictedLODLevel(0);
	TestTheSame(TEXT("the mesh LOD back at the threshold"));

	TArray<FName> MorphTargetNames(Fixture.Mesh->GetMorphTargetNames());
	MorphTargetNames.Add(FName(TEXT("AddedMorphTarget")));
	Fixture.Mesh->SetMorphTargetNames(MoveTemp(MorphTargetNames));
	TestTheSame(TEXT("a morph target added to the mesh"));
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Fixture.Asset);
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	if (!TestTrue(TEXT("the asset's rig stands"), Shared.IsValid()))
	{
		return false;
	}
	PublishedMappingOf(*this, *Shared, *Fixture.Asset, *Fixture.Mesh, ERL5NameCheck::Skip);
	TestTheSame(TEXT("the publish of the mesh's new mapping"));
	TestTrue(TEXT("behind the publish the nodes are bound"), Keyed.IsBound() && Whole.IsBound());

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestTheSame(TEXT("a garbage collection"));

	AddExpectedErrorPlain(Fixture.Asset->GetPathName() + FString::Printf(TEXT(": the stored image fails the load gates (Header, IndexTable): %hs"), dna3::statusName(dna3::Status::InvalidHeader)),
		EAutomationExpectedErrorFlags::Contains, 1);
	if (LoadInPlace(*this, *Fixture.Asset, *Fixture.Asset, BreakTheHeader))
	{
		TestTheSame(TEXT("the asset's image replaced in place"));
		TestFalse(TEXT("behind the image replaced the nodes are not bound"), Keyed.IsBound());
	}
	return true;
}

// Each residency steps its own bind generation and wakes its own nodes alone: two meshes, each carrying an asset of its
// own, a node bound on each, past its first update; the publish of one residency's pass Map has that residency's node
// look its residency up at its next Bind, and the other node none - and the other way round.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeAResidencyWakesItsOwnNodesAlone,
	"RigLogic5.RL5.AnimNode.AResidencysBindGenerationWakesItsOwnNodesAlone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeAResidencyWakesItsOwnNodesAlone::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig First;
	FMeshOfTheAuthoredRig Second;
	if (!First.Build(*this) || !Second.Build(*this))
	{
		return false;
	}
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs subsystem"), Rigs))
	{
		return false;
	}
	const TSharedPtr<FRL5Residency> FirstResidency = Rigs->GetResidency(*First.Asset);
	const TSharedPtr<FRL5Residency> SecondResidency = Rigs->GetResidency(*Second.Asset);
	if (!TestTrue(TEXT("each asset has a residency of its own"), FirstResidency.IsValid() && SecondResidency.IsValid() && FirstResidency != SecondResidency))
	{
		return false;
	}
	FPoseAndCurves FirstSource;
	FirstSource.Pose = First.ReferencePose();
	FPoseAndCurves SecondSource;
	SecondSource.Pose = Second.ReferencePose();
	FAnimNode_RL5 OnFirst;
	FAnimNode_RL5 OnSecond;
	First.Start(OnFirst, FirstSource);
	Second.Start(OnSecond, SecondSource);
	TestTrue(TEXT("both nodes are bound"), OnFirst.IsBound() && OnSecond.IsBound());

	const auto PublishAPass = [this, Rigs](FRL5Residency& Residency, const TCHAR* What)
	{
		const bool bLaunched = FRL5SharedRigsTestSeam::LaunchMapPass(Residency, 0u);
		TestTrue(*FString::Printf(TEXT("%s: its pass Map is launched and ends within half a minute, polled for"), What),
			bLaunched && WaitUntil([&Residency]() { return Residency.IsTaskComplete(); }));
		FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, FPlatformTime::Seconds());
		TestFalse(*FString::Printf(TEXT("%s: the frame's end takes and publishes the pass"), What), Residency.HasTaskInFlight());
	};
	const auto TestLookups = [this, Rigs, &First, &Second, &OnFirst, &OnSecond](const TCHAR* What, uint32 NumOnFirst, uint32 NumOnSecond)
	{
		const uint32 Before = FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs);
		OnFirst.PreUpdate(First.AnimInstance.Get());
		const uint32 BehindFirst = FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs);
		OnSecond.PreUpdate(Second.AnimInstance.Get());
		TestEqual(*FString::Printf(TEXT("%s: the residency lookups of the first mesh's node's Bind"), What), BehindFirst - Before, NumOnFirst);
		TestEqual(*FString::Printf(TEXT("%s: the residency lookups of the second mesh's node's Bind"), What), FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs) - BehindFirst, NumOnSecond);
	};
	// The initialization's key holds a LOD not real; the first update finds it real and binds on its slow path, once.
	TestLookups(TEXT("the first update behind the initialization"), 1u, 1u);
	TestLookups(TEXT("steady"), 0u, 0u);
	PublishAPass(*FirstResidency, TEXT("the first residency"));
	TestLookups(TEXT("behind the first residency's publish"), 1u, 0u);
	PublishAPass(*SecondResidency, TEXT("the second residency"));
	TestLookups(TEXT("behind the second residency's publish"), 0u, 1u);
	TestTrue(TEXT("both nodes are bound behind the publishes"), OnFirst.IsBound() && OnSecond.IsBound());
	return true;
}

// A keyed Bind leaves its key on each change it follows while the mesh keeps its asset - the threshold, the mesh LOD,
// new user data naming the asset behind the node's CacheBones, the node's CacheBones alone, the residency's bind
// generation, a morph target added to the mesh, an undo on the asset, the asset's image replaced and handed back, the
// node's re-initialization, the mesh swapped for one of the same skeleton and for one of another - and looks its
// residency up behind each, once but behind the re-initialization on a host that cannot render, where the update's bind
// finds the LOD real the initialization's left unreal; the unchanged Bind behind each looks none up.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeAKeyedBindLooksUpOnEachChangeItFollows,
	"RigLogic5.RL5.AnimNode.AKeyedBindLooksItsResidencyUpOnceOnEachChangeItFollowsAndNotOnAnUnchangedFrame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeAKeyedBindLooksUpOnEachChangeItFollows::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	FMeshOfTheAuthoredRig OfAnotherSkeleton;
	if (!Fixture.Build(*this) || !OfAnotherSkeleton.Build(*this))
	{
		return false;
	}
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs subsystem"), Rigs))
	{
		return false;
	}
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Fixture.Asset);
	const FAuthoredRig Another = AuthorRig(*this, 1u);
	if (!TestTrue(TEXT("the asset has a residency, and a second image of its rig stands"), Residency.IsValid() && Another.Image.IsValid()))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("the node is bound"), Node.IsBound());

	USkeletalMesh* Mesh = Fixture.Mesh.Get();
	UDNA3Asset* Asset = Fixture.Asset.Get();
	const TSharedRef<FDNA3Image> Original = Asset->GetImage().ToSharedRef();
	// A mesh of Skeleton's bones and the fixture's morph targets carrying the fixture's asset.
	const auto MeshOn = [Mesh, Asset](USkeleton& Skeleton)
	{
		TStrongObjectPtr<USkeletalMesh> Made(NewObject<USkeletalMesh>(GetTransientPackage(), NAME_None, RF_Transient));
		Made->SetSkeleton(&Skeleton);
		Made->SetRefSkeleton(Skeleton.GetReferenceSkeleton());
		Made->SetMorphTargetNames(Mesh->GetMorphTargetNames());
		UDNA3AssetUserData* UserData = NewObject<UDNA3AssetUserData>(Made.Get(), NAME_None, RF_Transient);
		UserData->DNA3Asset = Asset;
		Made->AddAssetUserData(UserData);
		return Made;
	};
	// Made at their swaps, behind the morph target added: a swap the capture's counts would report pins no mesh key.
	TStrongObjectPtr<USkeletalMesh> OfTheSameSkeleton;
	TStrongObjectPtr<USkeletalMesh> OnAnotherSkeleton;
	const FAnimationCacheBonesContext CacheBones(&Fixture.Proxy);
	struct FChange
	{
		const TCHAR* Name;
		TFunction<void()> Make;
		uint32 NumLookups;
	};
	const FChange Changes[] = {
		{TEXT("the threshold"), [&Node]() { Node.LODThreshold = 4; }, 1u},
		{TEXT("the mesh LOD"), [&Fixture]() { Fixture.Component->SetPredictedLODLevel(1); }, 1u},
		{TEXT("new user data naming the asset, behind the node's CacheBones"), [&Node, &CacheBones, Mesh, Asset]()
			{
				Mesh->RemoveUserDataOfClass(UDNA3AssetUserData::StaticClass());
				UDNA3AssetUserData* UserData = NewObject<UDNA3AssetUserData>(Mesh, NAME_None, RF_Transient);
				UserData->DNA3Asset = Asset;
				Mesh->AddAssetUserData(UserData);
				Node.CacheBones_AnyThread(CacheBones);
			}, 1u},
		{TEXT("the node's CacheBones"), [&Node, &CacheBones]() { Node.CacheBones_AnyThread(CacheBones); }, 1u},
		{TEXT("the residency's bind generation"), [&Residency]() { Residency->AdvanceBindGeneration(); }, 1u},
		{TEXT("a morph target added to the mesh"), [Mesh]()
			{
				TArray<FName> MorphTargetNames(Mesh->GetMorphTargetNames());
				MorphTargetNames.Add(FName(TEXT("AddedMorphTarget")));
				Mesh->SetMorphTargetNames(MoveTemp(MorphTargetNames));
			}, 1u},
		{TEXT("an undo on the asset"), [Asset]() { Asset->PostEditUndo(nullptr); }, 1u},
		{TEXT("the asset's image replaced and handed back"), [Asset, &Another, &Original]()
			{
				FDNA3AssetTestSeam::HandOut(*Asset, Another.Image.ToSharedRef());
				FDNA3AssetTestSeam::HandOut(*Asset, Original);
			}, 1u},
		{TEXT("the node's re-initialization"), [&Node, &Fixture, AnimInstance]() { Node.OnInitializeAnimInstance(&Fixture.Proxy, AnimInstance); }, FApp::CanEverRender() ? 1u : 2u},
		{TEXT("the mesh swapped for one of the same skeleton"), [&Fixture, &OfTheSameSkeleton, &MeshOn]() { OfTheSameSkeleton = MeshOn(*Fixture.Skeleton); Fixture.Component->SetSkinnedAssetAndUpdate(OfTheSameSkeleton.Get(), true); }, 1u},
		{TEXT("the mesh swapped for one of another skeleton"), [&Fixture, &OfAnotherSkeleton, &OnAnotherSkeleton, &MeshOn]() { OnAnotherSkeleton = MeshOn(*OfAnotherSkeleton.Skeleton); Fixture.Component->SetSkinnedAssetAndUpdate(OnAnotherSkeleton.Get(), true); }, 1u},
	};
	for (const FChange& Change : Changes)
	{
		const uint32 Before = FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs);
		Node.PreUpdate(AnimInstance);
		const uint32 Unchanged = FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs);
		TestEqual(*FString::Printf(TEXT("ahead of %s: the unchanged Bind's residency lookups"), Change.Name), Unchanged - Before, 0u);
		Change.Make();
		Node.PreUpdate(AnimInstance);
		TestEqual(*FString::Printf(TEXT("%s: the Bind's residency lookups"), Change.Name), FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs) - Unchanged, Change.NumLookups);
	}
	const uint32 BehindTheLast = FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs);
	Node.PreUpdate(AnimInstance);
	TestEqual(TEXT("behind the last change: the unchanged Bind's residency lookups"), FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs) - BehindTheLast, 0u);
	return true;
}

// A steady frame binds nothing whole: a bound node's Bind, frame after frame with nothing changed, looks no residency
// up, keeps its rig instance and leaves its residency's bind generation and its asset's image generation where they were.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeASteadyFrameBindsNothingWhole,
	"RigLogic5.RL5.AnimNode.ASteadyFrameLooksNoResidencyUpAndKeepsWhatItHolds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeASteadyFrameBindsNothingWhole::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs subsystem"), Rigs))
	{
		return false;
	}
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Fixture.Asset);
	if (!TestTrue(TEXT("the asset has a residency"), Residency.IsValid()))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	Node.PreUpdate(AnimInstance);
	Fixture.Evaluate(Node);
	const FRL5RigInstance* Instance = FRL5SharedRigsTestSeam::GetRigInstance(Node);
	if (!TestTrue(TEXT("the node is bound and holds its rig instance"), Node.IsBound() && Instance != nullptr))
	{
		return false;
	}
	const uint32 NumLookups = FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs);
	const uint32 BindGeneration = FRL5SharedRigsTestSeam::GetBindGeneration(*Residency);
	const uint32 ImageGeneration = Fixture.Asset->GetImageGeneration();
	for (int32 Frame = 0; Frame < 16; ++Frame)
	{
		Node.PreUpdate(AnimInstance);
		Fixture.Evaluate(Node);
	}
	TestEqual(TEXT("sixteen steady frames look no residency up"), FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs), NumLookups);
	TestTrue(TEXT("and keep the rig instance, the residency's bind generation and the asset's image generation"),
		FRL5SharedRigsTestSeam::GetRigInstance(Node) == Instance && FRL5SharedRigsTestSeam::GetBindGeneration(*Residency) == BindGeneration
		&& Fixture.Asset->GetImageGeneration() == ImageGeneration);
	return true;
}

// User data added to a live mesh, with no initialization and no LOD change, is not found by the next frame's Bind and is
// by the Bind behind the node's next CacheBones, as the legacy node finds it: a node on the mesh with its user data
// removed passes the source pose through; the user data added back leaves it so for a frame, and its CacheBones binds it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeUserDataAddedToALiveMeshIsFoundBehindTheNextCacheBones,
	"RigLogic5.RL5.AnimNode.UserDataAddedToALiveMeshIsFoundBehindTheNextCacheBonesNotOnTheNextFrame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeUserDataAddedToALiveMeshIsFoundBehindTheNextCacheBones::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;
	const TStrongObjectPtr<UDNA3AssetUserData> UserData(Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>());
	Fixture.Mesh->RemoveUserDataOfClass(UDNA3AssetUserData::StaticClass());
	Fixture.Start(Node, Source);
	Node.PreUpdate(AnimInstance);
	if (!TestFalse(TEXT("on the mesh without its user data the node is not bound"), Node.IsBound()))
	{
		return false;
	}
	Fixture.Mesh->AddAssetUserData(UserData.Get());
	Node.PreUpdate(AnimInstance);
	TestFalse(TEXT("the user data added back: the next frame's Bind does not find it"), Node.IsBound());
	Node.CacheBones_AnyThread(FAnimationCacheBonesContext(&Fixture.Proxy));
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("the Bind behind the node's CacheBones finds it and binds the node"), Node.IsBound());
	return true;
}

// A node on the holder another node's Bind replaced takes up the new holder at its next Bind: a morph target of the
// mesh replaced by one of another name leaves the counts equal, so the keyed node's holder is current by its counts;
// a node re-initialized ahead of it reads the names and its Bind makes the mesh's holder anew, unmapped. The keyed
// node's next Bind finds what the re-initialized node's found, and behind the new holder's publish both are bound alike.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeTakesUpTheHolderAnotherNodesBindMade,
	"RigLogic5.RL5.AnimNode.ANodeOnAReplacedHolderTakesUpTheOneAnotherNodesBindMade",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeTakesUpTheHolderAnotherNodesBindMade::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Fixture.Asset);
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	if (!TestTrue(TEXT("the asset's rig stands"), Shared.IsValid()))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Keyed;
	FAnimNode_RL5 Reinitialized;
	Fixture.Start(Keyed, Source);
	Fixture.Start(Reinitialized, Source);
	Keyed.PreUpdate(AnimInstance);
	Fixture.Evaluate(Keyed);
	Fixture.Evaluate(Reinitialized);
	TArray<FName> MorphTargetNames(Fixture.Mesh->GetMorphTargetNames());
	if (!TestTrue(TEXT("both nodes are bound, on a mesh with a morph target"), Keyed.IsBound() && Reinitialized.IsBound() && MorphTargetNames.Num() > 0))
	{
		return false;
	}
	const uint32 NumLookups = FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs);
	Keyed.PreUpdate(AnimInstance);
	TestEqual(TEXT("ahead of the replacement the keyed node's Bind returns at its key"), FRL5SharedRigsTestSeam::GetNumResidencyLookups(*Rigs), NumLookups);

	MorphTargetNames[0] = FName(TEXT("ReplacedMorphTarget"));
	Fixture.Mesh->SetMorphTargetNames(MoveTemp(MorphTargetNames));
	Reinitialized.OnInitializeAnimInstance(&Fixture.Proxy, AnimInstance);
	TestFalse(TEXT("the re-initialized node's Bind takes up the mesh's new holder, unmapped"), Reinitialized.IsBound());
	Keyed.PreUpdate(AnimInstance);
	TestFalse(TEXT("the keyed node's next Bind takes it up too"), Keyed.IsBound());
	TestEqualSensitive(TEXT("the keyed node's debug line is the re-initialized node's"), DebugLineOf(Keyed, AnimInstance), DebugLineOf(Reinitialized, AnimInstance));

	PublishedMappingOf(*this, *Shared, *Fixture.Asset, *Fixture.Mesh, ERL5NameCheck::Skip);
	Keyed.PreUpdate(AnimInstance);
	Reinitialized.PreUpdate(AnimInstance);
	TestTrue(TEXT("behind the new holder's publish both nodes are bound"), Keyed.IsBound() && Reinitialized.IsBound());
	TestEqualSensitive(TEXT("behind the publish the keyed node's debug line is the re-initialized node's"), DebugLineOf(Keyed, AnimInstance), DebugLineOf(Reinitialized, AnimInstance));
	return true;
}

// A mesh cleared from the component lets the keyed node's rig and holder go at its next Bind, as a node re-initialized
// on the component finds: the key holds the mesh. The mesh set back binds both alike.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeLetsItsRigGoBehindAClearedMesh,
	"RigLogic5.RL5.AnimNode.ANodeWhoseComponentsMeshIsClearedLetsItsRigGo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeLetsItsRigGoBehindAClearedMesh::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Keyed;
	FAnimNode_RL5 Reinitialized;
	Fixture.Start(Keyed, Source);
	Fixture.Start(Reinitialized, Source);
	Keyed.PreUpdate(AnimInstance);
	Fixture.Evaluate(Keyed);
	if (!TestTrue(TEXT("the keyed node is bound and holds its rig instance"), Keyed.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Keyed) != nullptr))
	{
		return false;
	}

	Fixture.Component->SetSkinnedAssetAndUpdate(nullptr, true);
	Keyed.PreUpdate(AnimInstance);
	Reinitialized.OnInitializeAnimInstance(&Fixture.Proxy, AnimInstance);
	TestFalse(TEXT("with the mesh cleared the keyed node is not bound"), Keyed.IsBound());
	TestNull(TEXT("and holds no rig instance"), FRL5SharedRigsTestSeam::GetRigInstance(Keyed));
	TestEqualSensitive(TEXT("with the mesh cleared the keyed node's debug line is the re-initialized node's"), DebugLineOf(Keyed, AnimInstance), DebugLineOf(Reinitialized, AnimInstance));

	Fixture.Component->SetSkinnedAssetAndUpdate(Fixture.Mesh.Get(), true);
	Keyed.PreUpdate(AnimInstance);
	Reinitialized.OnInitializeAnimInstance(&Fixture.Proxy, AnimInstance);
	TestTrue(TEXT("with the mesh set back both nodes are bound"), Keyed.IsBound() && Reinitialized.IsBound());
	TestEqualSensitive(TEXT("with the mesh set back the keyed node's debug line is the re-initialized node's"), DebugLineOf(Keyed, AnimInstance), DebugLineOf(Reinitialized, AnimInstance));
	return true;
}

// A bind at a mesh LOD past the node's LODThreshold, under an eviction delay of 0, holds no rig instance: the debug line and one log line
// say so with the two numbers, and the source pose passes through bit for bit. A bind back at the threshold
// binds the node, which evaluates as it did.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodePastItsThresholdClaimsNothing,
	"RigLogic5.RL5.AnimNode.ANodePastItsThresholdClaimsNothingAndHoldsNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodePastItsThresholdClaimsNothing::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const TSharedPtr<FRL5Residency> Residency = Rigs != nullptr ? Rigs->GetResidency(*Fixture.Asset) : nullptr;
	if (!TestTrue(TEXT("the asset's residency"), Residency.IsValid()))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	Source.Curves.Add(TPair<FName, float>(FAuthoredRig::ControlCurves()[0], 1.0f));
	FAnimNode_RL5 Node;
	FBindLog Log;

	Fixture.Start(Node, Source);
	TestTrue(TEXT("at mesh LOD 0 the node is bound"), Node.IsBound());
	const TArray<FTransform> Bound = Fixture.Evaluate(Node);
	TestFalse(TEXT("bound, it changes the source pose"), SameBits(Bound, Fixture.ReferencePose()));

	Fixture.Component->SetPredictedLODLevel(1);
	Node.LODThreshold = 1;
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("at mesh LOD 1, its threshold, the node is bound"), Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr);

	const int32 NumLogged = Log.Lines.Num();
	Node.LODThreshold = 0;
	{
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		Node.PreUpdate(AnimInstance);
		Node.PreUpdate(AnimInstance);
	}
	const FString Reason = TEXT("passing the source pose through: mesh LOD 1 is past LODThreshold 0");
	TestTrue(TEXT("past the threshold: not bound, no rig instance"), !Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr);
	TestEqualSensitive(TEXT("past the threshold: the debug line"), DebugLineOf(Node, AnimInstance), TEXT("(") + Reason + TEXT(")"));
	TestTrue(TEXT("past the threshold: the source pose passes through"), SameBits(Fixture.Evaluate(Node), Fixture.ReferencePose()));
	Fixture.Evaluate(Node);
	if (TestEqual(TEXT("past the threshold: one log line, however often the node binds and evaluates"), Log.Lines.Num(), NumLogged + 1))
	{
		TestEqualSensitive(TEXT("past the threshold: the log line"), Log.Lines.Last(), Fixture.Mesh->GetName() + TEXT(": RigLogic 5 node ") + Reason);
	}
	TestTrue(TEXT("the residency of a whole image keeps the rig"), Residency->GetRig().Rig.IsValid());

	Fixture.Component->SetPredictedLODLevel(0);
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("back at the threshold: bound again"), Node.IsBound());
	TestTrue(TEXT("and the node evaluates as it did"), SameBits(Fixture.Evaluate(Node), Bound));
	return true;
}

// A mesh whose user data names no asset, or that carries none - a dedicated server loads neither - binds a node that
// told its LOD to nothing: from then it tells none, holds no rig instance, and passes the source pose through bit for
// bit. Each frame's end below is under an eviction delay of 0, so the LOD in use is the one its frame told.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeOfNoAssetClaimsNothing,
	"RigLogic5.RL5.AnimNode.ANodeOnAMeshOfNoAssetOrNoUserDataPassesTheSourcePoseThroughAndClaimsNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeOfNoAssetClaimsNothing::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const TSharedPtr<FRL5Residency> Residency = Rigs != nullptr ? Rigs->GetResidency(*Fixture.Asset) : nullptr;
	// Held by the test, so a frame's end with no LOD in use evicts no rig.
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	if (!TestTrue(TEXT("the asset's residency and its rig"), Shared.IsValid()))
	{
		return false;
	}
	const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
	const double Now = FPlatformTime::Seconds();
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	Source.Curves.Add(TPair<FName, float>(FAuthoredRig::ControlCurves()[0], 1.0f));
	FAnimNode_RL5 Node;
	FinestLODInUseAt(*Residency, Now);

	Fixture.Start(Node, Source);
	TestTrue(TEXT("on the asset's mesh the initialization binds the node and tells no LOD"), Node.IsBound() && FinestLODInUseAt(*Residency, Now + 0.5) == INDEX_NONE);
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("on the asset's mesh the node's update tells LOD 0"), Node.IsBound() && FinestLODInUseAt(*Residency, Now + 1.0) == 0);
	TestFalse(TEXT("bound, it changes the source pose"), SameBits(Fixture.Evaluate(Node), Fixture.ReferencePose()));

	UDNA3AssetUserData* UserData = Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>();
	UserData->DNA3Asset = nullptr;
	// A change of the mesh's user data reaches the node through the bind behind its next CacheBones.
	Node.CacheBones_AnyThread(FAnimationCacheBonesContext(&Fixture.Proxy));
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("user data of no asset: not bound, no rig instance, no LOD told"),
		!Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && FinestLODInUseAt(*Residency, Now + 2.0) == INDEX_NONE);
	TestTrue(TEXT("user data of no asset: the source pose passes through"), SameBits(Fixture.Evaluate(Node), Fixture.ReferencePose()));

	UserData->DNA3Asset = Fixture.Asset.Get();
	Node.CacheBones_AnyThread(FAnimationCacheBonesContext(&Fixture.Proxy));
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("the asset named again: bound and telling LOD 0"), Node.IsBound() && FinestLODInUseAt(*Residency, Now + 3.0) == 0);

	Fixture.Mesh->RemoveUserDataOfClass(UDNA3AssetUserData::StaticClass());
	Node.CacheBones_AnyThread(FAnimationCacheBonesContext(&Fixture.Proxy));
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("no user data: not bound, no rig instance, no LOD told"),
		!Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && FinestLODInUseAt(*Residency, Now + 4.0) == INDEX_NONE);
	TestTrue(TEXT("no user data: the source pose passes through"), SameBits(Fixture.Evaluate(Node), Fixture.ReferencePose()));
	return true;
}

// A node whose rig's generation has moved past its instance - here by a reserve under a frame end of a
// fragment the rig did not hold - rebinds its instance where it evaluates, with no bind ahead of it, and
// evaluates bit for bit as before: never the source pose.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeBehindItsRigsGeneration,
	"RigLogic5.RL5.AnimNode.AnInstanceBehindTheGenerationRebindsWhereItEvaluates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeBehindItsRigsGeneration::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const TSharedPtr<FRL5Residency> Residency = Rigs != nullptr ? Rigs->GetResidency(*Fixture.Asset) : nullptr;
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	const TOptional<FRL5FrameEnd> FrameEnd = Rigs != nullptr ? FRL5SharedRigsTestSeam::MakeFrameEnd(*Rigs) : TOptional<FRL5FrameEnd>();
	if (!TestTrue(TEXT("the asset's rig, and a frame end outside every world's tick"), Shared.IsValid() && FrameEnd.IsSet()))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	Source.Curves.Add(TPair<FName, float>(FAuthoredRig::ControlCurves()[0], 1.0f));
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	if (!TestTrue(TEXT("the node is bound"), Node.IsBound()))
	{
		return false;
	}
	const TArray<FTransform> Bound = Fixture.Evaluate(Node);
	TestFalse(TEXT("bound, it changes the source pose"), SameBits(Bound, Fixture.ReferencePose()));

	// Its second fragment declares one LOD, as many as the rig has: a fragment declaring more is refused.
	const TSharedPtr<FDNA3Image> Other = FDNA3ImageTestSeam::Load(AuthorLODImageBytes(*this, 0u, 2u)).Image;
	const FDNA3ImageLock<UE::DNA3Module::FFixedResidency> LockedOther = Other.IsValid() ? Other->TryLock() : FDNA3ImageLock<UE::DNA3Module::FFixedResidency>();
	if (!TestTrue(TEXT("an image of two fragments the rig does not hold"), Other.IsValid() && LockedOther->GetDNA().fragments().size() == 2u))
	{
		return false;
	}
	FRL5RigLogic* const Changed = FRL5SharedRigsTestSeam::GetRigLogic(*Residency, FrameEnd.GetValue());
	if (Changed == nullptr)
	{
		AddError(TEXT("the residency is Idle with its rig: the rig's non-const face"));
		return false;
	}
	FRL5RigLogic& Rig = *Changed;
	const uint64 Generation = Rig.GetLibraryRig().generation();
	const pma::ScopedPtr<rl5::Reservation> Reservation = pma::makeScoped<rl5::Reservation>(FDNA3ImageTestSeam::GetMemoryResources()->Get(EDNA3MemoryCategory::Scratch));
	const dna3::Fragment& Arriving = *LockedOther->GetDNA().fragments()[1];
	const rl5::CompilationId JointsOfItsOneLOD{Arriving.assetId(), Arriving.fragmentId(), 0u, rl5::modules::Joints::unitType()};
	const rl5::Result Reserved = Rig.Reserve(Arriving, TConstArrayView<rl5::CompilationId>(&JointsOfItsOneLOD, 1), Reservation.get());
	if (!TestTrue(TEXT("the reserve of a fragment the rig did not hold advances the rig's generation"), static_cast<bool>(Reserved) && Rig.GetLibraryRig().generation() != Generation))
	{
		return false;
	}
	TestTrue(TEXT("behind its rig's generation, with no bind, the node evaluates as it did"), SameBits(Fixture.Evaluate(Node), Bound));
	TestTrue(TEXT("its own instance, rebound to the rig's generation"),
		FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Node)->GetLibraryInstance().generation() == Rig.GetLibraryRig().generation());
	TestTrue(TEXT("the reservation is discarded under the frame's end it was made under"), static_cast<bool>(Rig.Discard(Reservation.get())));
	return true;
}

// A holder published with a mapping whose LOD lists are other - whole from LOD 1, where the authored rig evaluates
// nothing - between two evaluations of a node at mesh LOD 0, its Bind between them: the second evaluation caches
// its pose against the new mapping at its first LOD and answers as a node bound fresh does. A node that indexed the
// new mapping with the joints it cached from the old one reads past the new LOD 0's empty list.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeARebindRefreshesThePoseCache,
	"RigLogic5.RL5.AnimNode.ARebindRefreshesThePoseCacheAgainstTheMappingItReads",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeARebindRefreshesThePoseCache::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this, 2u))
	{
		return false;
	}
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (Rigs == nullptr)
	{
		AddError(TEXT("the engine's shared rigs subsystem"));
		return false;
	}
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Fixture.Asset);
	if (!TestTrue(TEXT("the asset's residency and its rig of two LODs"), Residency.IsValid() && Residency->GetRig().Rig.IsValid()
		&& Residency->GetRig().Rig->GetRigLogic().GetLibraryRig().lods().length() == 2u))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	Source.Curves.Add(TPair<FName, float>(FAuthoredRig::ControlCurves()[0], 1.0f));
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	TestFalse(TEXT("bound at LOD 0, it changes the source pose"), SameBits(Fixture.Evaluate(Node), Fixture.ReferencePose()));
	TestEqual(TEXT("its instance is at rig LOD 0"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr ? FRL5SharedRigsTestSeam::GetRigInstance(Node)->GetLibraryInstance().lod(0u) : MAX_uint32, 0u);

	if (!TestTrue(TEXT("the pass that maps the holders whole from LOD 1 is launched and ends on its worker"),
		FRL5SharedRigsTestSeam::LaunchMapPass(*Residency, 1u) && WaitUntil([&Residency]() { return Residency->IsTaskComplete(); })))
	{
		return false;
	}
	FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, FPlatformTime::Seconds());
	TestFalse(TEXT("the frame end publishes it"), Residency->HasTaskInFlight());

	Node.PreUpdate(Fixture.AnimInstance.Get());
	const TArray<FTransform> Republished = Fixture.Evaluate(Node);
	TestEqual(TEXT("behind its Bind, the node's instance is at the new mapping's first LOD"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr ? FRL5SharedRigsTestSeam::GetRigInstance(Node)->GetLibraryInstance().lod(0u) : MAX_uint32, 1u);
	FPoseAndCurves FreshSource;
	FreshSource.Pose = Fixture.ReferencePose();
	FreshSource.Curves.Add(TPair<FName, float>(FAuthoredRig::ControlCurves()[0], 1.0f));
	FAnimNode_RL5 Fresh;
	Fixture.Start(Fresh, FreshSource);
	TestTrue(TEXT("and it evaluates as a node bound fresh does"), SameBits(Republished, Fixture.Evaluate(Fresh)));
	return true;
}

// A node on a mesh whose asset hands out a streamed image, the image's reads held by the test, through what
// its residency does. Its initialization's bind tells no LOD, its first update's tells LOD 0, neither issues anything,
// and the node passes the source pose through, the image being fetched; the frame's end issues the one fetch and
// launches the task behind it; a
// second node that arrives while it is in flight issues no other; a caller that asks the rig
// while the task is in flight, its reads landed, waits for the task; both nodes bind, to the one rig, behind the frame's end that reads the units. With
// neither node evaluated and a frame's end the eviction delay later, both nodes hold the rig: the rig stands however
// late the frame, its units unloaded behind it, a node evaluates at once, and nothing is fetched.
// With both nodes past their threshold, the nodes' eviction delay 0, nothing is told: the rig stands for the eviction delay and is
// released behind it. A node back at its threshold is a first use: the image is fetched again and the node
// binds behind it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeFollowsItsResidency,
	"RigLogic5.RL5.AnimNode.ANodeFollowsItsResidency",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeFollowsItsResidency::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const IConsoleVariable* EvictionDelay = IConsoleManager::Get().FindConsoleVariable(TEXT("a.RigLogic5.ResidencyEvictionDelay"));
	if (!Fixture.Build(*this))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the eviction delay"), EvictionDelay))
	{
		return false;
	}
	if (!TestTrue(TEXT("an eviction delay above 0"), EvictionDelay->GetFloat() > 0.0f))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Streamed.Get();
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed);
	if (!TestTrue(TEXT("the asset's residency"), Residency.IsValid()))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	const double Now = FPlatformTime::Seconds();
	const double Later = Now + EvictionDelay->GetFloat() + 1.0;
	const double Released = Later + EvictionDelay->GetFloat() + 1.0;
	const FString Pending = TEXT("(passing the source pose through: the DNA3 asset's rig is being made)");
	const FString Bound = TEXT("(bound: rig LOD 0 of 1 writes 3 joints, 2 morph target curves, 1 animated map curves)");
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;
	FAnimNode_RL5 Second;

	Fixture.Start(Node, Source);
	EndFrames(*Streamed, Now);
	TestTrue(TEXT("the node's initialization tells no LOD: the frame's end behind it issues nothing"), Held->NumFlushes == 0 && !Residency->HasTaskInFlight() && !Node.IsBound());
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("the node's first update issues nothing"), Held->NumFlushes == 0 && !Node.IsBound());
	TestEqualSensitive(TEXT("claimed, nothing fetched yet: the debug line"), DebugLineOf(Node, AnimInstance), Pending);
	EndFrames(*Streamed, Now);
	TestTrue(TEXT("it told its LOD: the frame's end issues the one fetch and launches the task behind it"), Held->NumFlushes == 1 && Held->NumHeld() > 0 && Residency->HasTaskInFlight());
	Fixture.Start(Second, Source);
	Node.PreUpdate(AnimInstance);
	EndFrames(*Streamed, Now);
	TestTrue(TEXT("a second node arriving while the fetch is in flight issues no other, and neither is bound"),
		Held->NumFlushes == 1 && !Node.IsBound() && !Second.IsBound());
	TestEqualSensitive(TEXT("the fetch in flight: the second node's debug line"), DebugLineOf(Second, AnimInstance), Pending);

	// The reads land: the task launched behind them stands in flight until a take.
	Held->Release([](int32) { return EStatus::Done; });
	TestTrue(TEXT("a caller with no claim that asks the rig while the task is in flight waits for the task and has it"),
		Residency->HasTaskInFlight() && FRL5SharedRigsTestSeam::TakeRig(*Rigs, *Streamed).Rig.IsValid() && !Residency->HasTaskInFlight());
	EndFrames(*Streamed, Now);
	Node.PreUpdate(AnimInstance);
	Second.PreUpdate(AnimInstance);
	TestTrue(TEXT("behind the frame's end that reads the units both bind, neither bind making an instance"),
		Node.IsBound() && Second.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Second) == nullptr && Held->NumFlushes == 1);
	TestEqualSensitive(TEXT("bound: the debug line"), DebugLineOf(Node, AnimInstance), Bound);

	EndFrames(*Streamed, Later);
	const bool bStandsExpired = Residency->GetRig().Rig.IsValid();
	const bool bHeldWithTheInlineUnitsAlone = bStandsExpired && Residency->IsRigHeld() && HoldsTheInlineUnitsAlone(Residency->GetImage()->TryLock());
	TestTrue(TEXT("neither node evaluated, a frame's end the eviction delay later: the rig stands, held by both, its units unloaded behind it, and a node evaluates at once"),
		bHeldWithTheInlineUnitsAlone
		&& Fixture.Evaluate(Node).Num() == FAuthoredRig::NumJoints && FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr
		&& &FRL5SharedRigsTestSeam::GetRigInstance(Node)->GetRigLogic() == &Residency->GetRig().Rig->GetRigLogic() && Held->NumFlushes == 1);
	EndFrames(*Streamed, Later);
	Second.PreUpdate(AnimInstance);
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("one node evaluated and the other expired, both updated: the rig stands, both are bound, nothing is fetched"),
		Residency->GetRig().Rig.IsValid() && FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && Second.IsBound() && Held->NumFlushes == 1);
	TestEqualSensitive(TEXT("the node not evaluated since is bound still: the debug line"), DebugLineOf(Second, AnimInstance), Bound);
	Fixture.Evaluate(Second);
	TestTrue(TEXT("evaluated, the two nodes hold two instances of the one rig, the residency's"),
		FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Second) != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Node) != FRL5SharedRigsTestSeam::GetRigInstance(Second)
		&& Residency->GetRig().Rig.IsValid() && &FRL5SharedRigsTestSeam::GetRigInstance(Second)->GetRigLogic() == &Residency->GetRig().Rig->GetRigLogic());

	Fixture.Component->SetPredictedLODLevel(1);
	Node.LODThreshold = 0;
	Second.LODThreshold = 0;
	{
		// The nodes' own eviction delay; the residency's stands, at the frames' ends below.
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		Node.PreUpdate(AnimInstance);
		Second.PreUpdate(AnimInstance);
	}
	TestTrue(TEXT("both nodes past their threshold: neither is bound or holds a rig instance"),
		!Node.IsBound() && !Second.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Second) == nullptr);
	TestEqualSensitive(TEXT("past the threshold: the debug line"), DebugLineOf(Node, AnimInstance),
		FString(TEXT("(passing the source pose through: mesh LOD 1 is past LODThreshold 0)")));
	EndFrames(*Streamed, Later);
	TestTrue(TEXT("ahead of the eviction delay the rig stands"), Residency->GetRig().Rig.IsValid());
	EndFrames(*Streamed, Released);
	TestTrue(TEXT("behind it the rig is released, and nothing is fetched"), !Residency->GetRig().Rig.IsValid() && Held->NumFlushes == 1);

	Fixture.Component->SetPredictedLODLevel(0);
	Node.PreUpdate(AnimInstance);
	TestFalse(TEXT("a node back at its threshold is bound to no rig"), Node.IsBound());
	TestEqualSensitive(TEXT("a first use again: the debug line"), DebugLineOf(Node, AnimInstance), Pending);
	EndFrames(*Streamed, Released);
	TestTrue(TEXT("it claimed again: the frame's end fetches the image again"), Held->NumFlushes == 2 && Held->NumHeld() > 0);
	Held->Release([](int32) { return EStatus::Done; });
	EndFrames(*Streamed, Released);
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("and the node binds behind it"), Node.IsBound());
	TestEqualSensitive(TEXT("bound again: the debug line"), DebugLineOf(Node, AnimInstance), Bound);
	return true;
}

// Through the engine: a component running the native host, ticked by its anim instance's update - the
// proxy's own pre-update - and by its animation processing, on an asset whose streamed image's reads the
// test holds. At a mesh LOD past the node's threshold the proxy's pre-update calls no PreUpdate of the
// node, and the node's update releases its binding and the rig, the evaluation
// behind it logging one line, so the residency releases the rig behind the eviction delay. The update of the frame
// the LOD is back calls the node's PreUpdate: it tells its LOD again, a first use, binds behind the fetch and the
// component has the pose it had.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeReleasesItsBindingPastItsThresholdThroughTheEngine,
	"RigLogic5.RL5.AnimNode.AComponentTickedPastItsNodesThresholdReleasesTheRigAndClaimsItAgain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeReleasesItsBindingPastItsThresholdThroughTheEngine::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FAnimNodeFixture Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const IConsoleVariable* EvictionDelay = IConsoleManager::Get().FindConsoleVariable(TEXT("a.RigLogic5.ResidencyEvictionDelay"));
	if (!Fixture.BuildMesh(*this, true))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the eviction delay"), EvictionDelay))
	{
		return false;
	}
	if (!TestTrue(TEXT("an eviction delay above 0"), EvictionDelay->GetFloat() > 0.0f))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Streamed.Get();
	FBindLog Log;
	Fixture.BuildComponent(URL5AnimInstance::StaticClass());
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed);
	if (!TestTrue(TEXT("the asset's residency"), Residency.IsValid()))
	{
		return false;
	}
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	Node.LODThreshold = 0;
	Fixture.Native()->SetControl(FAuthoredRig::ControlCurves()[0], 1.0f);
	const double Now = FPlatformTime::Seconds();
	const double Later = Now + EvictionDelay->GetFloat() + 1.0;
	const double Released = Later + EvictionDelay->GetFloat() + 1.0;
	const float DeltaSeconds = 1.0f / 30.0f;
	const FString Pending = TEXT("(passing the source pose through: the DNA3 asset's rig is being made)");
	const FString Bound = TEXT("(bound: rig LOD 0 of 1 writes 3 joints, 2 morph target curves, 1 animated map curves)");
	const FString Past = TEXT("passing the source pose through: mesh LOD 1 is past LODThreshold 0");

	Fixture.Tick();
	const TArray<FTransform> Passed = Fixture.BoneSpace;
	TestEqualSensitive(TEXT("claimed, nothing fetched yet: the debug line"), DebugLineOf(Node, AnimInstance), Pending);
	EndFrames(*Streamed, Now);
	TestTrue(TEXT("the frame's end behind the node's first bind issues the one fetch"), Held->NumFlushes == 1 && Held->NumHeld() > 0);
	Held->Release([](int32) { return EStatus::Done; });
	EndFrames(*Streamed, Now);
	{
		// The node's copy of the eviction delay, taken by this tick's Bind, is 0: its update past the threshold lets go.
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		Fixture.Tick();
	}
	const TArray<FTransform> Evaluated = Fixture.BoneSpace;
	TestEqualSensitive(TEXT("at mesh LOD 0, its threshold, the node is bound: the debug line"), DebugLineOf(Node, AnimInstance), Bound);
	TestTrue(TEXT("bound, the component's pose is not the source pose, and the units past the image's inline data were unloaded behind the rig"),
		FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && !SameBits(Evaluated, Passed) && HoldsTheInlineUnitsAlone(Residency->GetImage()->TryLock()));
	EndFrames(*Streamed, Later);

	const int32 NumLogged = Log.Lines.Num();
	Fixture.Component->SetPredictedLODLevel(1);
	AnimInstance->UpdateAnimation(DeltaSeconds, false);
	Fixture.Evaluate();
	// A PreUpdate would copy the eviction delay that stands, under which the update keeps the binding.
	TestTrue(TEXT("past the threshold the proxy's pre-update calls no PreUpdate of the node: its update releases the rig instance, and the evaluation behind it logs the one line"),
		FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && Log.Lines.Num() == NumLogged + 1);
	Fixture.Tick();
	Fixture.Tick();
	TestNull(TEXT("the evaluations past the threshold make no rig instance"), FRL5SharedRigsTestSeam::GetRigInstance(Node));
	TestEqualSensitive(TEXT("past the threshold: the debug line"), DebugLineOf(Node, AnimInstance), TEXT("(") + Past + TEXT(")"));
	if (TestEqual(TEXT("past the threshold: one log line, however often the component ticks"), Log.Lines.Num(), NumLogged + 1))
	{
		TestEqualSensitive(TEXT("past the threshold: the log line"), Log.Lines.Last(), Fixture.Mesh->GetName() + TEXT(": RigLogic 5 node ") + Past);
	}
	TestTrue(TEXT("past the threshold: the source pose passes through"), SameBits(Fixture.BoneSpace, Passed));
	EndFrames(*Streamed, Later);
	TestTrue(TEXT("ahead of the eviction delay the rig stands"), Residency->GetRig().Rig.IsValid());
	EndFrames(*Streamed, Released);
	TestTrue(TEXT("behind it the rig is released, the image holding its inline data alone still, and nothing is fetched"),
		!Residency->GetRig().Rig.IsValid() && HoldsTheInlineUnitsAlone(Residency->GetImage()->TryLock()) && Held->NumFlushes == 1);

	Fixture.Component->SetPredictedLODLevel(0);
	AnimInstance->UpdateAnimation(DeltaSeconds, false);
	TestEqualSensitive(TEXT("the update of the frame the LOD is back calls the node's PreUpdate: it tells its LOD again, a first use"), DebugLineOf(Node, AnimInstance), Pending);
	Fixture.Tick();
	TestTrue(TEXT("until the image is fetched the source pose passes through"), SameBits(Fixture.BoneSpace, Passed));
	EndFrames(*Streamed, Released);
	TestTrue(TEXT("the frame's end fetches the image again"), Held->NumFlushes == 2 && Held->NumHeld() > 0);
	Held->Release([](int32) { return EStatus::Done; });
	EndFrames(*Streamed, Released);
	Fixture.Tick();
	TestEqualSensitive(TEXT("bound again: the debug line"), DebugLineOf(Node, AnimInstance), Bound);
	TestTrue(TEXT("and the component has the pose it had"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && SameBits(Fixture.BoneSpace, Evaluated));
	return true;
}

// Through the engine, a node bound to the rig of a streamed image its asset then replaces, at a mesh LOD
// past its threshold in that same frame: no Bind releases the rig. The residency of the image replaced
// is released where the asset's residency is next asked, and stands over a frame's end while the node
// holds its rig. The component's update past the threshold - the node's copy of the eviction delay 0 - releases the
// rig, and no last reference to it: the residency pending release holds it; its evaluation behind, run on another
// thread, the game thread waiting, holds nothing. The frame's end behind that ends the residency, the rig, and the
// image on the game thread.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeReleasesNoLastReference,
	"RigLogic5.RL5.AnimNode.ANodePastItsThresholdReleasesNoLastReferenceToARigOfAResidencyPendingRelease",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeReleasesNoLastReference::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FAnimNodeFixture Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!Fixture.BuildMesh(*this, true) || !TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	const TSharedRef<FHeldByteSource::FEnd> End = Held->End;
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Streamed.Get();
	Fixture.BuildComponent(URL5AnimInstance::StaticClass());
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	Node.LODThreshold = 0;
	const double Now = FPlatformTime::Seconds();

	Fixture.Tick();
	EndFrames(*Streamed, Now);
	Held->Release([](int32) { return EStatus::Done; });
	Held = nullptr;
	EndFrames(*Streamed, Now);
	{
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		Fixture.Tick();
	}
	TWeakPtr<FRL5SharedRig> Rig;
	if (const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed))
	{
		Rig = Residency->GetRig().Rig;
	}
	if (!TestTrue(TEXT("the node is bound to the streamed image's rig"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && Rig.IsValid()))
	{
		return false;
	}

	FDNA3AssetTestSeam::HandOut(*Streamed, Fixture.Rig.Image.ToSharedRef());
	const TSharedPtr<FRL5Residency> OfTheNextImage = Rigs->GetResidency(*Streamed);
	FRL5SharedRigsTestSeam::Advance(*Rigs, Now);
	TestTrue(TEXT("the asset hands out another image: the residency of the one replaced stands over a frame's end while the node holds its rig"),
		OfTheNextImage.IsValid() && FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && Rig.IsValid() && End->Num == 0);

	Fixture.Component->SetPredictedLODLevel(1);
	AnimInstance->UpdateAnimation(1.0f / 30.0f, false);
	Fixture.Evaluate();
	TestTrue(TEXT("the update past the threshold releases the rig and no last reference to it"), FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && Rig.IsValid() && End->Num == 0);
	Async(EAsyncExecution::Thread, [&Fixture]() { Fixture.Evaluate(); }).Wait();
	TestTrue(TEXT("the evaluation past the threshold behind it, on another thread, makes nothing and ends nothing"),
		FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && Rig.IsValid() && End->Num == 0);
	FRL5SharedRigsTestSeam::Advance(*Rigs, Now);
	FRL5Residency::WaitForReleases();
	TestTrue(TEXT("the frame's end behind it ends the residency pending release: its rig on the release's worker, and its image on the game thread"),
		!Rig.IsValid() && End->Num == 1 && End->bOnTheGameThread);
	return true;
}

// Through the engine, on a whole image's rig, under an eviction delay of 0. A node that released its binding past its threshold says the mesh LOD
// the component is at, wherever past the threshold the LOD has moved since. A LODThreshold raised at an
// unchanged mesh LOD, to a number or to INDEX_NONE, is not seen there: the proxy runs the node's
// PreUpdate again only where the LOD changes toward detail, so the node passes the source pose through,
// its debug line saying the mesh LOD it released at - not the one the component is at - and when it is
// asked again, until the update of the frame the LOD moves toward detail binds it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeSeesARaisedThresholdAtTheNextLODChange,
	"RigLogic5.RL5.AnimNode.AThresholdRaisedAtAnUnchangedMeshLODIsSeenAtTheNextLODChangeTowardDetail",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeSeesARaisedThresholdAtTheNextLODChange::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FAnimNodeFixture Fixture;
	if (!Fixture.Build(*this, true))
	{
		return false;
	}
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	Node.LODThreshold = 0;
	Fixture.Native()->SetControl(FAuthoredRig::ControlCurves()[0], 1.0f);
	const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);

	Fixture.Tick();
	const TArray<FTransform> Evaluated = Fixture.BoneSpace;
	Fixture.Component->SetPredictedLODLevel(1);
	Fixture.Tick();
	const TArray<FTransform> Passed = Fixture.BoneSpace;
	TestTrue(TEXT("bound at mesh LOD 0, the node releases its binding at mesh LOD 1: the source pose passes through"), FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && !SameBits(Evaluated, Passed));
	TestEqualSensitive(TEXT("released at mesh LOD 1: the debug line"), DebugLineOf(Node, AnimInstance),
		FString(TEXT("(passing the source pose through: mesh LOD 1 is past LODThreshold 0)")));
	Fixture.Component->SetPredictedLODLevel(2);
	Fixture.Tick();
	const TArray<FTransform> PassedFurther = Fixture.BoneSpace;
	TestEqualSensitive(TEXT("the mesh LOD moved further past the threshold: the debug line says the LOD the component is at"), DebugLineOf(Node, AnimInstance),
		FString(TEXT("(passing the source pose through: mesh LOD 2 is past LODThreshold 0)")));

	Fixture.Component->SetPredictedLODLevel(1);
	Fixture.Tick();
	TestEqualSensitive(TEXT("toward detail and past the threshold still: the debug line"), DebugLineOf(Node, AnimInstance),
		FString(TEXT("(passing the source pose through: mesh LOD 1 is past LODThreshold 0)")));

	const FString HoldsNothing = TEXT("(passing the source pose through: holds nothing since mesh LOD 1; asked again at the next mesh LOD change toward detail)");
	Fixture.Component->SetPredictedLODLevel(2);
	Fixture.Tick();
	Node.LODThreshold = 2;
	Fixture.Tick();
	Fixture.Tick();
	TestTrue(TEXT("the threshold raised at an unchanged mesh LOD: no PreUpdate runs, the source pose passes through"), FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && SameBits(Fixture.BoneSpace, PassedFurther));
	TestEqualSensitive(TEXT("within the threshold at mesh LOD 2 and bound to nothing: the debug line says the mesh LOD of the let-go"), DebugLineOf(Node, AnimInstance), HoldsNothing);
	Node.LODThreshold = INDEX_NONE;
	Fixture.Tick();
	TestTrue(TEXT("the threshold set to INDEX_NONE at an unchanged mesh LOD: the source pose passes through"), FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && SameBits(Fixture.BoneSpace, PassedFurther));
	TestEqualSensitive(TEXT("no threshold and bound to nothing: the debug line names no threshold"), DebugLineOf(Node, AnimInstance), HoldsNothing);

	Fixture.Component->SetPredictedLODLevel(0);
	Fixture.Tick();
	TestEqualSensitive(TEXT("the update of the frame the mesh LOD moves toward detail binds the node: the debug line"), DebugLineOf(Node, AnimInstance),
		FString(TEXT("(bound: rig LOD 0 of 1 writes 3 joints, 2 morph target curves, 1 animated map curves)")));
	TestTrue(TEXT("and the component has the pose it had"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && SameBits(Fixture.BoneSpace, Evaluated));
	return true;
}

// A component under the streaming console variable, on an asset stored in a package as its stored layout and streamed
// by its own byte source, through the engine and across the mesh LODs forced on the component, the
// debug line at each: claimed and nothing fetched, the source pose passes through; behind the frames'
// ends that fetch and read, the node is bound; past its threshold it releases its binding and the rig is released
// behind the eviction delay; back at the threshold it is a first use again, bound behind its fetch with
// the pose it had.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeFollowsItsResidencyOnAStoredPackage,
	"RigLogic5.RL5.AnimNode.AComponentUnderTheStreamingVariableFollowsItsResidencyAcrossLODChanges",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeFollowsItsResidencyOnAStoredPackage::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	const FStreamInEditor AsAGame;
	FAnimNodeFixture Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const IConsoleVariable* EvictionDelay = IConsoleManager::Get().FindConsoleVariable(TEXT("a.RigLogic5.ResidencyEvictionDelay"));
	if (!TestNotNull(TEXT("the streaming console variable"), AsAGame.Variable))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the eviction delay"), EvictionDelay))
	{
		return false;
	}
	if (!TestTrue(TEXT("an eviction delay above 0"), EvictionDelay->GetFloat() > 0.0f) || !Fixture.BuildMesh(*this, false))
	{
		return false;
	}
	FStreamedAsset Stored;
	if (!Stored.Store(*this, TEXT("NodeFollows"), Fixture.Rig.Image->GetBytes()))
	{
		return false;
	}
	Fixture.AttachAsset(*this, Stored.Asset);
	Fixture.BuildComponent(URL5AnimInstance::StaticClass());
	const TSharedPtr<const FDNA3Image> Streamed = Stored.Asset->GetImage();
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Stored.Asset);
	if (!TestTrue(TEXT("the asset hands out a streamed image, and has its residency"), Streamed.IsValid() && Streamed->IsStreamed() && Residency.IsValid()))
	{
		return false;
	}
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	Node.LODThreshold = 0;
	Fixture.Native()->SetControl(FAuthoredRig::ControlCurves()[0], 1.0f);
	const double Now = FPlatformTime::Seconds();
	const double Released = Now + EvictionDelay->GetFloat() + 1.0;
	const FString Pending = TEXT("(passing the source pose through: the DNA3 asset's rig is being made)");
	const FString Bound = TEXT("(bound: rig LOD 0 of 1 writes 3 joints, 2 morph target curves, 1 animated map curves)");
	const auto HasLanded = [&Streamed]() { return !Streamed->HasFetchInFlight(); };

	Fixture.Tick();
	const TArray<FTransform> Passed = Fixture.BoneSpace;
	TestEqualSensitive(TEXT("claimed, nothing fetched yet: the debug line"), DebugLineOf(Node, AnimInstance), Pending);
	EndFrames(*Stored.Asset, Now);
	if (!TestTrue(TEXT("the reads of the fetch the frame's end issues land"), WaitUntil(HasLanded)))
	{
		return false;
	}
	EndFrames(*Stored.Asset, Now);
	{
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		Fixture.Tick();
	}
	const TArray<FTransform> Evaluated = Fixture.BoneSpace;
	TestEqualSensitive(TEXT("at mesh LOD 0, behind the fetch and its task: the debug line"), DebugLineOf(Node, AnimInstance), Bound);
	TestTrue(TEXT("bound, the component's pose is not the source pose"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && !SameBits(Evaluated, Passed));

	Fixture.Component->SetPredictedLODLevel(1);
	Fixture.Tick();
	TestEqualSensitive(TEXT("mesh LOD 1 forced on the component, past the threshold: the debug line"), DebugLineOf(Node, AnimInstance),
		FString(TEXT("(passing the source pose through: mesh LOD 1 is past LODThreshold 0)")));
	TestTrue(TEXT("past the threshold the source pose passes through"), FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && SameBits(Fixture.BoneSpace, Passed));
	EndFrames(*Stored.Asset, Now + EvictionDelay->GetFloat());
	TestTrue(TEXT("its last update within the threshold told its LOD: at the end of that frame, the eviction delay behind the frame's end before, the rig stands"),
		Residency->GetRig().Rig.IsValid());
	EndFrames(*Stored.Asset, Released + EvictionDelay->GetFloat());
	TestFalse(TEXT("the eviction delay behind that update the rig is released"), Residency->GetRig().Rig.IsValid());

	Fixture.Component->SetPredictedLODLevel(0);
	Fixture.Tick();
	TestEqualSensitive(TEXT("mesh LOD 0 forced on the component, a first use again: the debug line"), DebugLineOf(Node, AnimInstance), Pending);
	EndFrames(*Stored.Asset, Released);
	if (!TestTrue(TEXT("the fetch's reads land again"), WaitUntil(HasLanded)))
	{
		return false;
	}
	EndFrames(*Stored.Asset, Released);
	Fixture.Tick();
	TestEqualSensitive(TEXT("bound again: the debug line"), DebugLineOf(Node, AnimInstance), Bound);
	TestTrue(TEXT("and the component has the pose it had"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && SameBits(Fixture.BoneSpace, Evaluated));
	return true;
}

// A component on a composed character streamed from its package. Under the streaming console variable, on
// an asset holding a composed character stored in a package as its stored layout, the node on a mesh of both assets' joints
// and morph targets passes the source pose through while the image is being fetched; behind the frames'
// ends that fetch and read, it is bound to the asset's shared rig and writes, at each mesh LOD, the pose and
// the curves the library's own rig under the composition computes there, bit for bit - the member at the
// LOD the composition pairs, every unit of both assets past the inline data unloaded
// behind the rig. Past its
// threshold it releases its binding: the eviction delay behind its last update within it the rig is released. Back under the threshold it is a first use again,
// bound behind its fetch, and writes at each mesh LOD what the library's rig computes.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeFollowsTheResidencyOfAComposedCharacter,
	"RigLogic5.RL5.AnimNode.AComponentOfAStreamedComposedCharacterEvaluatesEachMemberAtItsPairedLODAcrossAnUnload",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeFollowsTheResidencyOfAComposedCharacter::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	const FStreamInEditor AsAGame;
	const FComposedRig Whole = AuthorComposedRig(*this, FComposedRig::Composing | FComposedRig::Member);
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const IConsoleVariable* EvictionDelay = IConsoleManager::Get().FindConsoleVariable(TEXT("a.RigLogic5.ResidencyEvictionDelay"));
	if (!TestNotNull(TEXT("the streaming console variable"), AsAGame.Variable))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the eviction delay"), EvictionDelay))
	{
		return false;
	}
	if (!TestTrue(TEXT("an eviction delay above 0"), EvictionDelay->GetFloat() > 0.0f) || !Whole.Image.IsValid())
	{
		return false;
	}
	FAnimNodeFixture Fixture;
	const TCHAR* const Prefixes[] = {TEXT(""), TEXT("body_")};
	Fixture.BuildSkeletalMesh(Prefixes);
	FStreamedAsset Stored;
	if (!Stored.Store(*this, TEXT("ComposedNodeFollows"), Whole.Image->GetBytes(), nullptr, TConstArrayView<uint8>(), Whole.Composition))
	{
		return false;
	}
	Fixture.AttachAsset(*this, Stored.Asset);
	Fixture.BuildComponent(URL5AnimInstance::StaticClass());
	const TSharedPtr<const FDNA3Image> Streamed = Stored.Asset->GetImage();
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Stored.Asset);
	if (!TestTrue(TEXT("the loaded asset names the composition, hands out a streamed image and has its residency under the composition"),
		Stored.Asset->GetComposition() == Whole.Composition && Streamed.IsValid() && Streamed->IsStreamed() && Residency.IsValid() && Residency->GetComposition() == Whole.Composition))
	{
		return false;
	}
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	Node.LODThreshold = 1;
	// The composing asset's two controls, then the member's.
	const float ControlValues[] = {1.0f, 0.5f, 0.75f, 0.25f};
	Fixture.SetControls(ControlValues);
	const double Now = FPlatformTime::Seconds();
	const double Released = Now + EvictionDelay->GetFloat() + 1.0;
	const FString Pending = TEXT("(passing the source pose through: the DNA3 asset's rig is being made)");
	const auto HasLanded = [&Streamed]() { return !Streamed->HasFetchInFlight(); };

	Fixture.Tick();
	TestEqualSensitive(TEXT("claimed, nothing of the rig fetched yet: the debug line"), DebugLineOf(Node, AnimInstance), Pending);
	const TArray<FTransform> Passed = Fixture.BoneSpace;
	TestTrue(TEXT("the node is bound to no rig and the image, its load leaving no fetch in flight, holds the inline units alone"),
		FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && !Streamed->HasFetchInFlight() && HoldsTheInlineUnitsAlone(Streamed->TryLock()));
	EndFrames(*Stored.Asset, Now);
	if (!TestTrue(TEXT("the reads of the window's one fetch the frame's end issues land"), WaitUntil(HasLanded)))
	{
		return false;
	}
	EndFrames(*Stored.Asset, Now);

	pma::ScopedPtr<rl5::RigLogic> LibraryRig;
	{
		const TSharedPtr<FRL5SharedRig> Shared = Residency->GetRig().Rig;
		if (!TestTrue(TEXT("behind the fetch and its read the residency has the rig, with the composing asset's LODs"), Shared.IsValid() && Shared->GetRigLogic().GetLibraryRig().lods().length() == FComposedRig::NumLODs))
		{
			return false;
		}
		LibraryRig = CreateLibraryRig(Whole.Image->TryLock(), Whole.Composition, Shared->GetRigLogic());
	}
	if (!TestTrue(TEXT("the library's own rig under the composition is created over the whole image"), static_cast<bool>(LibraryRig)))
	{
		return false;
	}
	const TConstArrayView<FAuthoredRig> OfTheCharacter(Whole.Rigs, 2);
	const auto TestEvaluatesAsTheLibrary = [this, &Fixture, &Node, &LibraryRig, &OfTheCharacter, &ControlValues](const TCHAR* When)
	{
		for (uint32 LOD = 0; LOD < FComposedRig::NumLODs; ++LOD)
		{
			Fixture.SetMeshLOD(static_cast<int32>(LOD));
			Fixture.Tick();
			const FRL5RigInstance* Evaluated = FRL5SharedRigsTestSeam::GetRigInstance(Node);
			TestTrue(*FString::Printf(TEXT("%s, mesh LOD %u: the node is bound and evaluates its instance at that LOD"), When, LOD), Evaluated != nullptr && Evaluated->GetLibraryInstance().lod(0u) == LOD);
			FAnimNodeFixture::FExpected Expected;
			if (!Fixture.Expect(*this, *LibraryRig, LOD, OfTheCharacter, ControlValues, Expected))
			{
				return false;
			}
			for (FAnimNodeFixture::FExpected::FRig& Rig : Expected.Rigs)
			{
				Rig.bEvaluated = LOD == 0;
				Rig.bMeshActive = LOD == 0;
			}
			Fixture.TestIsExpected(*this, *FString::Printf(TEXT("%s, mesh LOD %u"), When, LOD), Expected);
		}
		return true;
	};
	bool bEvaluatedAhead = false;
	{
		// The node's copy of the eviction delay, taken by the last of these Binds, is 0: its evaluation past the threshold lets go.
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		bEvaluatedAhead = TestEvaluatesAsTheLibrary(TEXT("behind the first arrival"));
	}
	if (!bEvaluatedAhead)
	{
		return false;
	}

	Fixture.SetMeshLOD(2);
	Fixture.Tick();
	TestEqualSensitive(TEXT("mesh LOD 2, past the threshold: the debug line"), DebugLineOf(Node, AnimInstance),
		FString(TEXT("(passing the source pose through: mesh LOD 2 is past LODThreshold 1)")));
	TestTrue(TEXT("past the threshold the pose is the one that passed through while the image was being fetched"), FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && SameBits(Fixture.BoneSpace, Passed));
	EndFrames(*Stored.Asset, Now + EvictionDelay->GetFloat());
	TestTrue(TEXT("its last update within the threshold told its LOD: at the end of that frame, the eviction delay behind the frame's end before, the rig stands, every unit of both assets past the inline data unloaded behind it"),
		Residency->GetRig().Rig.IsValid() && HoldsTheInlineUnitsAlone(Streamed->TryLock()));
	EndFrames(*Stored.Asset, Released + EvictionDelay->GetFloat());
	TestTrue(TEXT("the eviction delay behind that update the rig is released, the image holding its inline data alone still"),
		!Residency->GetRig().Rig.IsValid() && HoldsTheInlineUnitsAlone(Streamed->TryLock()));

	Fixture.SetMeshLOD(0);
	Fixture.Tick();
	TestEqualSensitive(TEXT("back under the threshold, a first use again: the debug line"), DebugLineOf(Node, AnimInstance), Pending);
	EndFrames(*Stored.Asset, Released);
	if (!TestTrue(TEXT("the fetch's reads land again"), WaitUntil(HasLanded)))
	{
		return false;
	}
	EndFrames(*Stored.Asset, Released);
	return TestEvaluatesAsTheLibrary(TEXT("behind the second arrival"));
}

// A node on a streamed composed character across a real arrival. Claimed at mesh LOD 1, behind its frames' ends the
// rig stands whole from LOD 1 and the node writes there what the library's own rig under the composition computes,
// every unit past the inline data unloaded behind it. At mesh LOD 0 the frames' ends - a frame end's handle each -
// bring the LOD into THE SAME rig at a later generation, the units unloaded behind it again, and the node, behind the
// generation, rebinds where it evaluates and writes at LOD 0 what the library's rig computes, bit for bit. Where STATS
// is compiled, the mapping it evaluated ahead of the arrival stands behind the publishes while the node holds it, and its
// Bind behind them hands it, its last reference, to one release, which ends it, as the publishes' releases ended
// every other mapping they let go; the node's evaluation record counts and times that Bind's swap and that evaluation's
// rebind; and behind a publish it does not evaluate, its outcome past its threshold, its eviction delay 0, hands its cached
// mapping to one release likewise.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5ResidencyANodeOnAComposedCharacterAcrossAnArrival,
	"RigLogic5.RL5.Residency.ANodeOnAComposedCharacterRebindsAcrossAnArrivalAndEvaluatesAsTheLibrary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5ResidencyANodeOnAComposedCharacterAcrossAnArrival::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	const FStreamInEditor AsAGame;
	const FComposedRig Whole = AuthorComposedRig(*this, FComposedRig::Composing | FComposedRig::Member);
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the streaming console variable"), AsAGame.Variable))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	if (!Whole.Image.IsValid())
	{
		return false;
	}
	FAnimNodeFixture Fixture;
	const TCHAR* const Prefixes[] = {TEXT(""), TEXT("body_")};
	Fixture.BuildSkeletalMesh(Prefixes);
	FStreamedAsset Stored;
	if (!Stored.Store(*this, TEXT("ComposedNodeArrival"), Whole.Image->GetBytes(), nullptr, TConstArrayView<uint8>(), Whole.Composition))
	{
		return false;
	}
	Fixture.AttachAsset(*this, Stored.Asset);
	Fixture.BuildComponent(URL5AnimInstance::StaticClass(), 1);
	const TSharedPtr<const FDNA3Image> Streamed = Stored.Asset->GetImage();
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Stored.Asset);
	if (!TestTrue(TEXT("a streamed image and its residency under the composition"), Streamed.IsValid() && Streamed->IsStreamed() && Residency.IsValid()))
	{
		return false;
	}
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	const float ControlValues[] = {1.0f, 0.5f, 0.75f, 0.25f};
	Fixture.SetControls(ControlValues);
	const double Now = FPlatformTime::Seconds();
	const auto HasLanded = [&Streamed]() { return !Streamed->HasFetchInFlight(); };
	// Frames' ends with a frame end's handle, each behind the reads and the task in flight.
	const auto EndFramesWithTheirHandles = [this, Rigs, &Residency, &HasLanded, Now]()
	{
		bool bLanded = true;
		for (int32 Frame = 0; Frame < 12; ++Frame)
		{
			bLanded &= WaitUntil(HasLanded);
			Residency->WaitForTask();
			FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, Now);
		}
		return TestTrue(TEXT("the reads of every fetch of the frames' ends land"), bLanded);
	};
	const TConstArrayView<FAuthoredRig> OfTheCharacter(Whole.Rigs, 2);
	pma::ScopedPtr<rl5::RigLogic> LibraryRig;
	const auto TestEvaluatesAsTheLibraryAt = [this, &Fixture, &Node, &LibraryRig, &OfTheCharacter, &ControlValues](uint32 LOD, const TCHAR* When)
	{
		Fixture.SetMeshLOD(static_cast<int32>(LOD));
		Fixture.Tick();
		const FRL5RigInstance* Evaluated = FRL5SharedRigsTestSeam::GetRigInstance(Node);
		TestTrue(*FString::Printf(TEXT("%s, mesh LOD %u: the node is bound and evaluates its instance at that LOD"), When, LOD), Evaluated != nullptr && Evaluated->GetLibraryInstance().lod(0u) == LOD);
		FAnimNodeFixture::FExpected Expected;
		if (!Fixture.Expect(*this, *LibraryRig, LOD, OfTheCharacter, ControlValues, Expected))
		{
			return false;
		}
		for (FAnimNodeFixture::FExpected::FRig& Rig : Expected.Rigs)
		{
			Rig.bEvaluated = LOD == 0;
			Rig.bMeshActive = LOD == 0;
		}
		Fixture.TestIsExpected(*this, *FString::Printf(TEXT("%s, mesh LOD %u"), When, LOD), Expected);
		return true;
	};

	Fixture.Tick();
	if (!EndFramesWithTheirHandles())
	{
		return false;
	}
	const TSharedPtr<FRL5SharedRig> Shared = Residency->GetRig().Rig;
	if (!TestTrue(TEXT("claimed at mesh LOD 1, the rig stands whole from LOD 1, every unit past the inline data unloaded behind it"),
		Shared.IsValid() && Shared->GetFirstLOD().Value == 1u && HoldsTheInlineUnitsAlone(Streamed->TryLock())))
	{
		return false;
	}
	LibraryRig = CreateLibraryRig(Whole.Image->TryLock(), Whole.Composition, Shared->GetRigLogic());
	if (!TestTrue(TEXT("the library's own rig under the composition over the whole image"), static_cast<bool>(LibraryRig)) || !TestEvaluatesAsTheLibraryAt(1u, TEXT("ahead of the arrival")))
	{
		return false;
	}
	const uint64 Generation = Shared->GetRigLogic().GetLibraryRig().generation();
	FRL5Residency::WaitForReleases();
	const TWeakPtr<const FRL5MeshMapping> Evaluated = Shared->GetMapping(*Fixture.Mesh, ERL5NameCheck::Skip).Mapping;
	const FRL5ReleaseCounts Ahead = *FRL5SharedRigsTestSeam::GetTestRecord(*Shared);
	const uint32 PublishesAhead = FRL5SharedRigsTestSeam::GetStepRecord(*Residency).NumPublishes;
	const auto EvaluatedAhead = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);

	Fixture.SetMeshLOD(0);
	Fixture.Tick();
	if (!EndFramesWithTheirHandles())
	{
		return false;
	}
	TestTrue(TEXT("at mesh LOD 0 the frames' ends bring the LOD into THE SAME rig at a later generation, every unit past the inline data unloaded behind it"),
		Residency->GetRig().Rig == Shared && Shared->GetFirstLOD().Value == 0u && Shared->GetRigLogic().GetLibraryRig().generation() != Generation && HoldsTheInlineUnitsAlone(Streamed->TryLock()));
	// The mesh's one holder: each publish lets one mapping go, the first of them the one the node evaluates.
	FRL5Residency::WaitForReleases();
	const uint32 NumPublished = FRL5SharedRigsTestSeam::GetStepRecord(*Residency).NumPublishes - PublishesAhead;
	TestTrue(TEXT("behind the publishes, the release waited for, the mapping the node evaluated stands, the node holding it, and the release ended and counted every other mapping they let go"),
		Evaluated.IsValid() && NumPublished > 0u && FRL5SharedRigsTestSeam::GetTestRecord(*Shared)->NumMappingsDestroyed == Ahead.NumMappingsDestroyed + NumPublished - 1u);
	bool bEvaluates = false;
	{
		// The node's copy of the eviction delay, taken by this tick's Bind, is 0: its outcome past its threshold below lets go at once.
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		bEvaluates = TestEvaluatesAsTheLibraryAt(0u, TEXT("behind the arrival"));
	}
	FRL5Residency::WaitForReleases();
	const FRL5ReleaseCounts Behind = *FRL5SharedRigsTestSeam::GetTestRecord(*Shared);
	TestTrue(TEXT("the node's Bind behind the publishes hands the mapping it let go, its last reference, to one node release, which ends it and counts it"),
		!Evaluated.IsValid() && Behind.NumMappingsDestroyed == Ahead.NumMappingsDestroyed + NumPublished && Behind.NumNodeReleases == Ahead.NumNodeReleases + 1u);
	const auto EvaluatedBehind = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
	// The swap is a move and a launch, which may take less than one tick of the clock: only its bound is pinned.
	TestTrue(TEXT("that tick's Bind swapped the node's cached mapping and its evaluation rebound the instance made ahead of the arrival, once each and timed, and cached the pose behind them"),
		EvaluatedBehind.NumCreates == EvaluatedAhead.NumCreates && EvaluatedBehind.NumRebinds == EvaluatedAhead.NumRebinds + 1u && EvaluatedBehind.NumSwaps == EvaluatedAhead.NumSwaps + 1u
		&& EvaluatedBehind.NumCachePoses > EvaluatedAhead.NumCachePoses && EvaluatedBehind.RebindSeconds > EvaluatedAhead.RebindSeconds && EvaluatedBehind.SwapSeconds >= EvaluatedAhead.SwapSeconds
		&& EvaluatedBehind.CachePoseSeconds > EvaluatedAhead.CachePoseSeconds);

	// A pass Map's publish the node evaluates no frame behind leaves the node the last reference of its cached mapping,
	// which its outcome past its threshold hands to one node release; the holder, which the mesh's entry holds, is dropped.
	const TWeakPtr<const FRL5MeshMapping> Cached = Shared->GetMapping(*Fixture.Mesh, ERL5NameCheck::Skip).Mapping;
	const bool bRepublished = FRL5SharedRigsTestSeam::LaunchMapPass(*Residency, 0u) && EndFramesWithTheirHandles();
	FRL5Residency::WaitForReleases();
	const FRL5ReleaseCounts Republished = *FRL5SharedRigsTestSeam::GetTestRecord(*Shared);
	Node.LODThreshold = 0;
	Fixture.SetMeshLOD(1);
	{
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		Fixture.Tick();
	}
	FRL5Residency::WaitForReleases();
	const FRL5ReleaseCounts Unbound = *FRL5SharedRigsTestSeam::GetTestRecord(*Shared);
	TestTrue(TEXT("behind a publish the node did not evaluate, its outcome past its threshold hands its cached mapping, its last reference, to one node release, which ends and counts it"),
		bRepublished && Republished.NumMappingsDestroyed == Behind.NumMappingsDestroyed && !Node.IsBound() && !Cached.IsValid()
		&& Unbound.NumNodeReleases == Republished.NumNodeReleases + 1u && Unbound.NumMappingsDestroyed == Republished.NumMappingsDestroyed + 1u);
	return bEvaluates;
}

// What a LOD window holds, on the mesh: a composed character whose member is stored finer than every LOD its
// composition pairs it at - no LOD of the character evaluates the member's objects, so neither its window nor the
// whole character's rig holds a slot of them - streamed and claimed at each LOD, coarsest first, puts on every bone
// and every curve, bit for bit, what the same character whole puts there: a node writes what its rig's LOD evaluates
// and nothing else.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5ResidencyAWindowedComposedCharacterIsTheWholeOneOnTheMesh,
	"RigLogic5.RL5.Residency.OnTheMeshAWindowedComposedCharacterIsBitForBitTheWholeOneAtEachLOD",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5ResidencyAWindowedComposedCharacterIsTheWholeOneOnTheMesh::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	const n2io::UnitId MemberLODs[FComposedRig::NumLODs] = {3u, 4u};
	const FComposedRig Whole = AuthorComposedRig(*this, FComposedRig::Composing | FComposedRig::Member, 0u, MemberLODs);
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs"), Rigs) || !Whole.Image.IsValid())
	{
		return false;
	}
	const TCHAR* const Prefixes[] = {TEXT(""), TEXT("body_")};
	const float ControlValues[] = {1.0f, 0.5f, 0.75f, 0.25f};
	FAnimNodeFixture WholeOne;
	WholeOne.BuildSkeletalMesh(Prefixes);
	if (!WholeOne.BuildAsset(*this, Whole.Image, Whole.Composition, true))
	{
		return false;
	}
	WholeOne.BuildComponent(URL5AnimInstance::StaticClass(), 1);
	WholeOne.SetControls(ControlValues);
	const TSharedPtr<FRL5SharedRig> WholeShared = FRL5SharedRigsTestSeam::TakeRig(*Rigs, *WholeOne.Asset).Rig;

	const FStreamInEditor AsAGame;
	FAnimNodeFixture Windowed;
	Windowed.BuildSkeletalMesh(Prefixes);
	FStreamedAsset Stored;
	if (!TestTrue(TEXT("the streaming console variable and the whole character's rig"), AsAGame.Variable != nullptr && WholeShared.IsValid())
		|| !Stored.Store(*this, TEXT("ComposedOnTheMesh"), Whole.Image->GetBytes(), nullptr, TConstArrayView<uint8>(), Whole.Composition))
	{
		return false;
	}
	Windowed.AttachAsset(*this, Stored.Asset);
	Windowed.BuildComponent(URL5AnimInstance::StaticClass(), 1);
	Windowed.SetControls(ControlValues);
	const TSharedPtr<const FDNA3Image> Streamed = Stored.Asset->GetImage();
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Stored.Asset);
	if (!TestTrue(TEXT("a streamed image and its residency under the composition"), Streamed.IsValid() && Streamed->IsStreamed() && Residency.IsValid()))
	{
		return false;
	}
	const double Now = FPlatformTime::Seconds();
	const auto HasLanded = [&Streamed]() { return !Streamed->HasFetchInFlight(); };
	// Frames' ends with a frame end's handle, each behind the reads and the task in flight.
	const auto EndFramesWithTheirHandles = [this, Rigs, &Residency, &HasLanded, Now]()
	{
		bool bLanded = true;
		for (int32 Frame = 0; Frame < 12; ++Frame)
		{
			bLanded &= WaitUntil(HasLanded);
			Residency->WaitForTask();
			FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, Now);
		}
		return TestTrue(TEXT("the reads of every fetch of the frames' ends land"), bLanded);
	};
	// Both components at LOD, each node bound at it: every bone and every curve of the windowed one, bit for bit, the whole one's.
	const auto TestIsTheWholeOneAt = [this, &Windowed, &WholeOne](uint32 LOD)
	{
		bool bSame = Windowed.BoneSpace.Num() == WholeOne.BoneSpace.Num() && Windowed.BoneSpace.Num() > 0;
		for (FAnimNodeFixture* Fixture : {&Windowed, &WholeOne})
		{
			Fixture->SetMeshLOD(static_cast<int32>(LOD));
			Fixture->Tick();
			const FRL5RigInstance* Evaluated = Fixture->Native()->GetRigInstance();
			bSame &= Evaluated != nullptr && Evaluated->GetLibraryInstance().lod(0u) == LOD;
		}
		int32 NumCurves = 0;
		bSame &= Windowed.HoldsThePoseAndCurvesOf(WholeOne, NumCurves);
		TestTrue(*FString::Printf(TEXT("mesh LOD %u: both nodes are bound at that LOD, and every bone and every curve of the windowed character is, bit for bit, the whole one's"), LOD),
			bSame);
	};

	Windowed.Tick();
	if (!EndFramesWithTheirHandles())
	{
		return false;
	}
	const TSharedPtr<FRL5SharedRig> Shared = Residency->GetRig().Rig;
	// The member's objects are stored at a chunk whose set holds neither LOD the composition pairs: the library leaves
	// that chunk out of every rig of the character, the whole one's included.
	if (!TestTrue(TEXT("claimed at mesh LOD 1, the windowed rig stands from LOD 1 and the member's objects bind neither to it nor to the whole rig"),
		Shared.IsValid() && Shared->GetFirstLOD().Value == 1u && OutputsByIdAt(Shared->GetRigLogic(), Whole.Rigs[1], 1u).Num() == 0 && OutputsByIdAt(WholeShared->GetRigLogic(), Whole.Rigs[1], 1u).Num() == 0))
	{
		return false;
	}
	TestIsTheWholeOneAt(1u);

	Windowed.SetMeshLOD(0);
	Windowed.Tick();
	if (!EndFramesWithTheirHandles())
	{
		return false;
	}
	TestTrue(TEXT("at mesh LOD 0 the LOD arrives into the same rig, to which the member's objects do not bind still"),
		Residency->GetRig().Rig == Shared && Shared->GetFirstLOD().Value == 0u && OutputsByIdAt(Shared->GetRigLogic(), Whole.Rigs[1], 0u).Num() == 0);
	TestIsTheWholeOneAt(0u);
	return true;
}

// Through the engine: a component bound to the rig of a streamed image, then updated and not evaluated for
// longer than the eviction delay. Its node's updates keep its LOD in use and it keeps its rig: the residency's rig
// stands, held, with the inline data of the image alone resident, and nothing is fetched. The first evaluation behind
// them writes the pose the component had, at once.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeEvaluatedAgainBehindAnExpiry,
	"RigLogic5.RL5.AnimNode.ANodeEvaluatedAgainBehindAnExpiryEvaluatesAtOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeEvaluatedAgainBehindAnExpiry::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FAnimNodeFixture Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!Fixture.BuildMesh(*this, true) || !TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Streamed.Get();
	Fixture.BuildComponent(URL5AnimInstance::StaticClass());
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed);
	if (!TestTrue(TEXT("the asset's residency"), Residency.IsValid()))
	{
		return false;
	}
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	Fixture.Native()->SetControl(FAuthoredRig::ControlCurves()[0], 1.0f);
	const double Now = FPlatformTime::Seconds();
	const double Late = Now + 1000.0;
	const FString Bound = TEXT("(bound: rig LOD 0 of 1 writes 3 joints, 2 morph target curves, 1 animated map curves)");

	Fixture.Tick();
	const TArray<FTransform> Passed = Fixture.BoneSpace;
	EndFrames(*Streamed, Now);
	Held->Release([](int32) { return EStatus::Done; });
	EndFrames(*Streamed, Now);
	Fixture.Tick();
	const TArray<FTransform> Evaluated = Fixture.BoneSpace;
	if (!TestTrue(TEXT("the node is bound and the component's pose is not the source pose"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && !SameBits(Evaluated, Passed)))
	{
		return false;
	}
	EndFrames(*Streamed, Now);

	bool bKeeps = true;
	for (int32 Frame = 0; Frame < 3; ++Frame)
	{
		AnimInstance->UpdateAnimation(1.0f / 30.0f, false);
		EndFrames(*Streamed, Late + Frame);
		const bool bStands = Residency->GetRig().Rig.IsValid();
		bKeeps &= FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && bStands && Residency->IsRigHeld();
	}
	TestTrue(TEXT("updated and not evaluated past the eviction delay, the node keeps its rig and the residency's stands, held"), bKeeps);
	TestTrue(TEXT("the inline data of the image alone is resident, and nothing was fetched"), HoldsTheInlineUnitsAlone(Residency->GetImage()->TryLock()) && Held->NumFlushes == 1);
	TestEqualSensitive(TEXT("updated and not evaluated: the debug line"), DebugLineOf(Node, AnimInstance), Bound);

	Fixture.Tick();
	TestTrue(TEXT("the first evaluation behind the updates writes the pose the component had, at once"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && SameBits(Fixture.BoneSpace, Evaluated));
	EndFrames(*Streamed, Late + 3.0);
	TestTrue(TEXT("and nothing is fetched for it"), Held->NumFlushes == 1 && HoldsTheInlineUnitsAlone(Residency->GetImage()->TryLock()));
	Held->Release([](int32) { return EStatus::Done; });
	return true;
}

// A node that holds no rig: the fetch its LOD asked for failed, and the node was updated and not evaluated since. Its
// updates keep its LOD in use, so it drives the retry: none within the retry delay behind the miss, one at the first
// frame's end past it. Its first evaluation behind that retry passes the source pose through one frame fewer than a
// node's first arrival - the frame's end that takes the rig alone, the fetch already out - where each read lands and
// the task ends within its frame.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeUpdatedWithNoRigDrivesTheRetry,
	"RigLogic5.RL5.AnimNode.ANodeUpdatedAndNotEvaluatedWithNoRigDrivesTheRetryOfAFailedFetch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeUpdatedWithNoRigDrivesTheRetry::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const IConsoleVariable* EvictionDelay = IConsoleManager::Get().FindConsoleVariable(TEXT("a.RigLogic5.ResidencyEvictionDelay"));
	if (!Fixture.Build(*this))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the eviction delay"), EvictionDelay))
	{
		return false;
	}
	if (!TestTrue(TEXT("an eviction delay above 0"), EvictionDelay->GetFloat() > 0.0f))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Streamed.Get();
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed);
	if (!TestTrue(TEXT("the asset's residency"), Residency.IsValid()))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	const double Now = FPlatformTime::Seconds();
	const double Expired = Now + EvictionDelay->GetFloat();
	const FString Pending = TEXT("(passing the source pose through: the DNA3 asset's rig is being made)");
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;

	// The frames of source pose from a node's evaluation to its bind: each frame evaluates the node, lands
	// the reads held, waits for the task, ends, and updates the node.
	const auto ArrivalFrames = [&Fixture, Rigs, AnimInstance](FAnimNode_RL5& Arriving, FHeldByteSource& Reads, FRL5Residency& Of, double NowSeconds, bool& bOutSourcePose)
	{
		int32 NumFrames = 0;
		bOutSourcePose = true;
		while (!Arriving.IsBound() && NumFrames < 16)
		{
			bOutSourcePose &= SameBits(Fixture.Evaluate(Arriving), Fixture.ReferencePose());
			if (Reads.NumHeld() > 0)
			{
				Reads.Release([](int32) { return EStatus::Done; });
			}
			Of.WaitForTask();
			FRL5SharedRigsTestSeam::Advance(*Rigs, NowSeconds);
			Arriving.PreUpdate(AnimInstance);
			++NumFrames;
		}
		return NumFrames;
	};

	// The node's ask: its first update, behind the initialization that tells no LOD.
	Fixture.Start(Node, Source);
	Node.PreUpdate(AnimInstance);
	TestEqualSensitive(TEXT("claimed, nothing fetched yet: the debug line"), DebugLineOf(Node, AnimInstance), Pending);
	bool bFirstSourcePose = false;
	const int32 NumFirstFrames = ArrivalFrames(Node, *Held, *Residency, Now, bFirstSourcePose);
	TestTrue(TEXT("a first arrival: the source pose passes through until the node is bound, behind one fetch"), bFirstSourcePose && Node.IsBound() && Held->NumFlushes == 1);
	TestEqual(TEXT("a first arrival: frames of source pose"), NumFirstFrames, 2);

	FHeldByteSource* HeldAgain = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Other(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, HeldAgain));
	if (!TestTrue(TEXT("a second asset hands out the image streamed from a held source of its own"), Other.IsValid()))
	{
		return false;
	}
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Other.Get();
	const TSharedPtr<FRL5Residency> OfTheOther = Rigs->GetResidency(*Other);
	if (!TestTrue(TEXT("the second asset's residency"), OfTheOther.IsValid()))
	{
		return false;
	}
	AddExpectedErrorPlain(Other->GetPathName() + TEXT(": the DNA3 asset's image did not arrive: the fetch of its units failed"), EAutomationExpectedErrorFlags::Contains, 1);
	FAnimNode_RL5 Idle;
	Fixture.Start(Idle, Source);
	Idle.PreUpdate(AnimInstance);
	EndFrames(*Other, Now);
	HeldAgain->Release([](int32) { return EStatus::Failed; });
	EndFrames(*Other, Now);
	Idle.PreUpdate(AnimInstance);
	EndFrames(*Other, Expired);
	TestEqual(TEXT("updated, not evaluated, within the retry delay behind the miss: no retry"), HeldAgain->NumFlushes, 1);
	Idle.PreUpdate(AnimInstance);
	EndFrames(*Other, Expired + 1000.0);
	TestTrue(TEXT("updated and not evaluated, its LOD in use: the frame's end past the retry delay issues the retry of the fetch that failed, its reads held"),
		!Idle.IsBound() && !OfTheOther->GetRig().Rig.IsValid() && OfTheOther->GetRig().Fetch == ERL5ImageFetch::Failed && HeldAgain->NumFlushes == 2 && HeldAgain->NumHeld() > 0);
	TestEqualSensitive(TEXT("behind the miss with no rig: the debug line"), DebugLineOf(Idle, AnimInstance), FString(TEXT("(passing the source pose through: the DNA3 asset's image did not arrive)")));
	bool bSecondSourcePose = false;
	const int32 NumSecondFrames = ArrivalFrames(Idle, *HeldAgain, *OfTheOther, Expired + 1000.0, bSecondSourcePose);
	TestTrue(TEXT("its first evaluation behind the retry's issue: the source pose until the node is bound, behind no further fetch"),
		bSecondSourcePose && Idle.IsBound() && HeldAgain->NumFlushes == 2);
	TestEqual(TEXT("behind the retry its update drove: one frame fewer of source pose than a first arrival's, the fetch already out"), NumSecondFrames, NumFirstFrames - 1);
	// No read is left unanswered: the images end with their assets.
	TestTrue(TEXT("and no fetch is in flight behind either arrival"), Held->NumHeld() == 0 && HeldAgain->NumHeld() == 0);
	Held->Release([](int32) { return EStatus::Done; });
	HeldAgain->Release([](int32) { return EStatus::Done; });
	return true;
}

// Through the engine, a node whose LOD lapsed while it held its rig - not updated for the eviction delay - then
// updated at a mesh LOD past its threshold, the proxy calling no PreUpdate there. The lapse released no rig: the node
// holds it. The update releases the rig, and no last reference to it: the residency holds it still, and evicts it at
// the next frame's end, on the game thread, as no LOD has been told since.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeBehindALapseTheRigGoesAtTheNextFrameEnd,
	"RigLogic5.RL5.AnimNode.ANodePastItsThresholdBehindALapseReleasesNoLastReferenceAndTheRigGoesAtTheNextFrameEnd",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeBehindALapseTheRigGoesAtTheNextFrameEnd::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FAnimNodeFixture Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!Fixture.BuildMesh(*this, true) || !TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Streamed.Get();
	Fixture.BuildComponent(URL5AnimInstance::StaticClass());
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	Node.LODThreshold = 0;
	const double Now = FPlatformTime::Seconds();
	const double Late = Now + 1000.0;

	Fixture.Tick();
	EndFrames(*Streamed, Now);
	Held->Release([](int32) { return EStatus::Done; });
	EndFrames(*Streamed, Now);
	{
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		Fixture.Tick();
	}
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed);
	TWeakPtr<FRL5SharedRig> Rig;
	if (Residency.IsValid())
	{
		Rig = Residency->GetRig().Rig;
	}
	if (!TestTrue(TEXT("the node is bound to the streamed image's rig"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && Rig.IsValid()))
	{
		return false;
	}
	EndFrames(*Streamed, Now);
	EndFrames(*Streamed, Late);
	const bool bStandsExpired = Residency->GetRig().Rig.IsValid();
	TestTrue(TEXT("not updated past the eviction delay, its LOD lapsed: the frames' ends evict no rig, the node holds it"),
		FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && Rig.IsValid() && bStandsExpired && Residency->IsRigHeld());

	Fixture.Component->SetPredictedLODLevel(1);
	AnimInstance->UpdateAnimation(1.0f / 30.0f, false);
	Fixture.Evaluate();
	TestTrue(TEXT("the update past the threshold releases the rig and no last reference to it"),
		FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && Rig.IsValid() && !Residency->IsRigHeld());
	EndFrames(*Streamed, Late);
	FRL5Residency::WaitForReleases();
	TestTrue(TEXT("the end of that update's frame evicts the rig, no LOD told since the lapse, and it ends on the release's worker"),
		!Rig.IsValid() && !Residency->GetRig().Rig.IsValid());
	Held->Release([](int32) { return EStatus::Done; });
	return true;
}

// A node updated and evaluated less often than the eviction delay. The rig its LOD asked for arrives between
// two of its updates, held by nothing, and frames end past the delay with no update: the rig nobody has taken is
// kept while its asker's component lives, the node binds at its next update, and one fetch is all that was issued.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeUpdatedLessOftenThanTheEvictionDelay,
	"RigLogic5.RL5.AnimNode.ANodeUpdatedLessOftenThanTheEvictionDelayBindsAtItsNextUpdate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeUpdatedLessOftenThanTheEvictionDelay::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const IConsoleVariable* EvictionDelay = IConsoleManager::Get().FindConsoleVariable(TEXT("a.RigLogic5.ResidencyEvictionDelay"));
	const double Delay = EvictionDelay != nullptr ? EvictionDelay->GetFloat() : 0.0;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	if (!TestTrue(TEXT("an eviction delay above 0"), Delay > 0.0))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Streamed.Get();
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	const double Now = FPlatformTime::Seconds();
	const double Interval = Delay + 1.0;
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;

	Fixture.Start(Node, Source);
	Node.PreUpdate(AnimInstance);
	Fixture.Evaluate(Node);
	EndFrames(*Streamed, Now);
	const bool bIssued = Held->NumFlushes == 1 && Held->NumHeld() > 0;
	Held->Release([](int32) { return EStatus::Done; });
	EndFrames(*Streamed, Now);
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed);
	const bool bArrived = Residency.IsValid() && Residency->GetRig().Rig.IsValid();
	if (!TestTrue(TEXT("the rig the node's LOD asked for arrives between two of its updates, held by nothing"),
		bIssued && bArrived && !Residency->IsRigHeld() && !Node.IsBound()))
	{
		return false;
	}
	EndFrames(*Streamed, Now + Interval - 0.5);
	Node.PreUpdate(AnimInstance);
	TestTrue(TEXT("its next update, the interval behind the one before and past the eviction delay: the node is bound"), Node.IsBound());
	TestEqual(TEXT("fetches issued since the node first told its LOD"), Held->NumFlushes, 1);
	return true;
}

// A node bound behind the frame's end that takes the unload the Advance of its rig's take launched, every unit of its streamed
// image having landed and that task having given the memory of the units past the inline data back, evaluates
// the pose a node over the whole image does, bit for bit, and again behind the next frame's end. Under the stomp
// allocator a read of a unit given back faults.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeEvaluatesAsBeforeWithItsImagesUnitsUnloaded,
	"RigLogic5.RL5.AnimNode.ANodeEvaluatesAsBeforeWithItsImagesUnitsUnloaded",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeEvaluatesAsBeforeWithItsImagesUnitsUnloaded::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!Fixture.Build(*this) || !TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	const double Now = FPlatformTime::Seconds();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	Source.Curves.Add(TPair<FName, float>(FAuthoredRig::ControlCurves()[0], 1.0f));
	// Bound to the whole image's rig, taken ahead: every unit resident.
	FAnimNode_RL5 OfTheWholeImage;
	Fixture.Start(OfTheWholeImage, Source);
	const bool bBoundToTheWholeImage = OfTheWholeImage.IsBound();
	const auto Whole = Fixture.Evaluate(OfTheWholeImage);
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Streamed.Get();
	FAnimNode_RL5 Node;

	Fixture.Start(Node, Source);
	Node.PreUpdate(Fixture.AnimInstance.Get());
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed);
	if (!TestTrue(TEXT("the asset's residency"), Residency.IsValid()))
	{
		return false;
	}
	// The frame's end behind the node's first update issues the fetch and launches the first use's task behind it: the
	// units landed are read through the locked image the ended task hands back, ahead of the take.
	FRL5SharedRigsTestSeam::Advance(*Rigs, Now);
	Held->Release([](int32) { return EStatus::Done; });
	Residency->WaitForTask();
	const TArray<FUnitState> Units = Residency->IsTaskComplete() ? UnitsOf(FRL5SharedRigsTestSeam::GetLockedOfTheEndedTask(*Residency)) : TArray<FUnitState>();
	const bool bEveryUnitLanded = Units.Num() > 0 && NumWithStatus(Units, n2io::UnitStatus::Ready) == Units.Num();
	FRL5SharedRigsTestSeam::Advance(*Rigs, Now);
	// The take's Advance launched the task that unloads alone; the frame's end behind it takes it.
	Residency->WaitForTask();
	FRL5SharedRigsTestSeam::Advance(*Rigs, Now);
	Node.PreUpdate(Fixture.AnimInstance.Get());
	const bool bBoundUnloaded = Node.IsBound() && HoldsTheInlineUnitsAlone(Residency->GetImage()->TryLock());
	const auto Unloaded = Fixture.Evaluate(Node);
	FRL5SharedRigsTestSeam::Advance(*Rigs, Now);
	const auto Behind = Fixture.Evaluate(Node);
	TestTrue(TEXT("bound to the whole image's rig, the node changes the source pose"), bBoundToTheWholeImage && !SameBits(Whole, Fixture.ReferencePose()));
	TestTrue(TEXT("every unit landed, the node binds behind the unload's take with the units past the inline data unloaded by the task, and evaluates the whole image's pose bit for bit"),
		bEveryUnitLanded && bBoundUnloaded && SameBits(Unloaded, Whole));
	TestTrue(TEXT("and so it does behind the next frame's end"), SameBits(Behind, Whole));
	return true;
}

// A node bound at mesh LOD 0 that crosses its LODThreshold and comes back within the eviction delay frees nothing and makes
// nothing: past the threshold its updates and evaluations keep its instance and pass the source pose through bit for bit,
// no release runs, and back within the threshold it evaluates, on the same instance, as it did. Through the engine: an
// evaluation reads the threshold at its proxy's LOD, which the proxy's own update takes from the component.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeCrossingItsThresholdKeepsItsInstance,
	"RigLogic5.RL5.AnimNode.ANodeCrossingItsLODThresholdAndBackKeepsItsInstance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeCrossingItsThresholdKeepsItsInstance::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FAnimNodeFixture Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const TSharedPtr<FRL5Residency> Residency = Fixture.Build(*this, true) && Rigs != nullptr ? Rigs->GetResidency(*Fixture.Asset) : nullptr;
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	if (!TestTrue(TEXT("the asset's rig"), Shared.IsValid()))
	{
		return false;
	}
	// Far longer than the test runs.
	const FSetByCode Grace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 1000);
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	Fixture.Native()->SetControl(FAuthoredRig::ControlCurves()[0], 1.0f);
	// The source pose as the component hands it out: the reference pose, each rotation normalized.
	TArray<FTransform> SourcePose = Fixture.Mesh->GetRefSkeleton().GetRefBonePose();
	for (FTransform& Transform : SourcePose)
	{
		Transform.NormalizeRotation();
	}
	Fixture.Tick();
	const TArray<FTransform> Bound = Fixture.BoneSpace;
	const FRL5RigInstance* Made = FRL5SharedRigsTestSeam::GetRigInstance(Node);
	if (!TestTrue(TEXT("bound at mesh LOD 0, the node evaluates its instance and changes the source pose"), Made != nullptr && !SameBits(Bound, SourcePose)))
	{
		return false;
	}
	FRL5Residency::WaitForReleases();
	const uint32 NumReleasesAhead = FRL5SharedRigsTestSeam::GetTestRecord(*Shared)->NumNodeReleases;
	const uint32 NumCreatesAhead = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node).NumCreates;

	Node.LODThreshold = 0;
	Fixture.Component->SetPredictedLODLevel(1);
	Fixture.Tick();
	const TArray<FTransform> Past = Fixture.BoneSpace;
	Fixture.Tick();
	TestTrue(TEXT("past the threshold the node keeps its instance"), FRL5SharedRigsTestSeam::GetRigInstance(Node) == Made);
	TestTrue(TEXT("past the threshold the source pose passes through"), SameBits(Past, SourcePose));
	TestEqualSensitive(TEXT("past the threshold: the debug line"), DebugLineOf(Node, AnimInstance), FString(TEXT("(passing the source pose through: mesh LOD 1 is past LODThreshold 0)")));

	Fixture.Component->SetPredictedLODLevel(0);
	Fixture.Tick();
	TestTrue(TEXT("back within the threshold the node evaluates as it did"), SameBits(Fixture.BoneSpace, Bound));
	TestTrue(TEXT("on the same instance"), FRL5SharedRigsTestSeam::GetRigInstance(Node) == Made);
	FRL5Residency::WaitForReleases();
	TestEqual(TEXT("across the crossing and back no release runs"), FRL5SharedRigsTestSeam::GetTestRecord(*Shared)->NumNodeReleases, NumReleasesAhead);
	TestEqual(TEXT("and no instance is made"), FRL5SharedRigsTestSeam::GetEvaluationRecord(Node).NumCreates, NumCreatesAhead);
	return true;
}

// Through the engine: a node that stays past its LODThreshold longer than the eviction delay behind its last evaluation
// within it releases its binding once, at its first update behind the delay - its instance, rig and mapping, one line
// logged, no release run as its rig still lists the mapping - and nothing more however often it is updated and evaluated there; ahead of the delay it
// holds its instance, and an evaluation past the threshold behind the delay lets nothing go. The delay is the node's copy,
// taken by its last Bind: the update of the frame the mesh LOD moves toward detail, here with no evaluation behind it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodePastItsThresholdLetsGoBehindTheEvictionDelay,
	"RigLogic5.RL5.AnimNode.ANodePastItsLODThresholdLetsGoBehindTheEvictionDelay",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodePastItsThresholdLetsGoBehindTheEvictionDelay::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FAnimNodeFixture Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const TSharedPtr<FRL5Residency> Residency = Fixture.Build(*this, true) && Rigs != nullptr ? Rigs->GetResidency(*Fixture.Asset) : nullptr;
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	if (!TestTrue(TEXT("the asset's rig"), Shared.IsValid()))
	{
		return false;
	}
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	Fixture.Native()->SetControl(FAuthoredRig::ControlCurves()[0], 1.0f);
	FBindLog Log;
	bool bHeldAhead = false;
	TArray<FTransform> Passed;
	{
		// Far longer than the test runs.
		const FSetByCode Grace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 1000);
		Fixture.Tick();
		const FRL5RigInstance* Made = FRL5SharedRigsTestSeam::GetRigInstance(Node);
		Node.LODThreshold = 0;
		Fixture.Component->SetPredictedLODLevel(1);
		Fixture.Tick();
		Fixture.Tick();
		Passed = Fixture.BoneSpace;
		bHeldAhead = Made != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Node) == Made && Node.IsBound();
	}
	const FRL5RigInstance* Held = FRL5SharedRigsTestSeam::GetRigInstance(Node);
	const int32 NumLogged = Log.Lines.Num();
	FRL5Residency::WaitForReleases();
	const uint32 NumReleasesAhead = FRL5SharedRigsTestSeam::GetTestRecord(*Shared)->NumNodeReleases;
	{
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		Fixture.Component->SetPredictedLODLevel(0);
		AnimInstance->UpdateAnimation(1.0f / 30.0f, false);
	}
	Fixture.Component->SetPredictedLODLevel(1);
	Fixture.Evaluate();
	const bool bHeldByTheEvaluation = Held != nullptr && FRL5SharedRigsTestSeam::GetRigInstance(Node) == Held && Node.IsBound();
	AnimInstance->UpdateAnimation(1.0f / 30.0f, false);
	Fixture.Evaluate();
	const bool bReleasedByTheUpdate = FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr && !Node.IsBound();
	Fixture.Tick();
	const TArray<FTransform> Behind = Fixture.BoneSpace;
	Fixture.Tick();

	TestTrue(TEXT("ahead of the eviction delay the node past its threshold holds its instance"), bHeldAhead);
	TestTrue(TEXT("its evaluation past the threshold behind the delay lets nothing go"), bHeldByTheEvaluation);
	TestTrue(TEXT("its first update behind the delay releases its binding"), bReleasedByTheUpdate);
	TestTrue(TEXT("and the source pose passes through, as ahead of the release"), SameBits(Behind, Passed));
	TestNull(TEXT("updates and evaluations past the threshold behind it hold no instance"), FRL5SharedRigsTestSeam::GetRigInstance(Node));
	if (TestEqual(TEXT("one line logged for the release, however often the component ticks"), Log.Lines.Num(), NumLogged + 1))
	{
		TestEqualSensitive(TEXT("the log line"), Log.Lines.Last(), Fixture.Mesh->GetName() + TEXT(": RigLogic 5 node passing the source pose through: mesh LOD 1 is past LODThreshold 0"));
	}
	FRL5Residency::WaitForReleases();
	TestEqual(TEXT("the let-go launches no release: the rig still lists the mapping the node held"), FRL5SharedRigsTestSeam::GetTestRecord(*Shared)->NumNodeReleases, NumReleasesAhead);
	return true;
}

// Each joint attribute the rig writes replaces the incoming pose's value: a source pose whose every written attribute is
// moved - none of them read by the rig - evaluates to the same pose, bit for bit, as the reference pose does.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeAWrittenAttributeReplacesTheIncomingPose,
	"RigLogic5.RL5.AnimNode.AWrittenAttributeReplacesTheIncomingPose",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeAWrittenAttributeReplacesTheIncomingPose::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	const TSharedPtr<FRL5Residency> Residency = Fixture.Build(*this) && Rigs != nullptr ? Rigs->GetResidency(*Fixture.Asset) : nullptr;
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	const TSharedPtr<const FRL5MeshMapping> Mapping = Shared.IsValid() ? PublishedMappingOf(*this, *Shared, *Fixture.Asset, *Fixture.Mesh, ERL5NameCheck::Skip) : nullptr;
	if (!TestTrue(TEXT("the mesh's mapping"), Mapping.IsValid()))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	Source.Curves.Add(TPair<FName, float>(FAuthoredRig::ControlCurves()[0], 1.0f));
	TArray<FTransform> Moved = Source.Pose;
	int32 NumMoved = 0;
	for (const FRL5JointMapping& Joint : Mapping->GetLOD(FRL5RigLOD()).Joints)
	{
		if (Joint.Written == 0 || !Moved.IsValidIndex(Joint.Bone.GetInt()))
		{
			continue;
		}
		FTransform& Bone = Moved[Joint.Bone.GetInt()];
		FVector Translation = Bone.GetTranslation();
		FVector Scale = Bone.GetScale3D();
		for (int32 Element = 0; Element < 3; ++Element)
		{
			Translation[Element] += (Joint.Written & (1u << Element)) != 0 ? 1.5 : 0.0;
			Scale[Element] *= (Joint.Written & (1u << (FRL5JointMapping::FirstScaleAttribute + Element))) != 0 ? 2.0 : 1.0;
		}
		Bone.SetTranslation(Translation);
		Bone.SetScale3D(Scale);
		if ((Joint.Written & FRL5JointMapping::Rotation) != 0)
		{
			Bone.SetRotation(Bone.GetRotation() * FQuat(FVector::XAxisVector, 0.3));
		}
		++NumMoved;
	}
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	const TArray<FTransform> FromTheReference = Fixture.Evaluate(Node);
	Source.Pose = Moved;
	const TArray<FTransform> FromTheMoved = Fixture.Evaluate(Node);
	TestTrue(TEXT("the rig writes attributes of some joints, and the moved source pose is another"), NumMoved > 0 && !SameBits(Moved, Fixture.ReferencePose()));
	TestTrue(TEXT("bound, the node changes the source pose"), !SameBits(FromTheReference, Fixture.ReferencePose()));
	TestTrue(TEXT("the moved source evaluates to the same pose, bit for bit: every written attribute replaces what came in"), SameBits(FromTheMoved, FromTheReference));
	return true;
}

// A copy of a node holds no binding: unbound, no instance, no rig LOD; its own first bind makes one, and a node
// assigned from another keeps the binding it holds.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeACopiedNodeHoldsNoBinding,
	"RigLogic5.RL5.AnimNode.ACopiedNodeHoldsNoBinding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeACopiedNodeHoldsNoBinding::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	Fixture.Evaluate(Node);
	if (!TestTrue(TEXT("the node is bound, evaluates at rig LOD 0 and holds its instance"),
		Node.IsBound() && Node.GetRigLOD() == 0 && FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr))
	{
		return false;
	}
	FAnimNode_RL5 Copy = Node;
	TestTrue(TEXT("its copy holds no binding: unbound, no instance, no rig LOD"),
		!FRL5SharedRigsTestSeam::HasBinding(Copy) && !Copy.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Copy) == nullptr && Copy.GetRigLOD() == INDEX_NONE);
	Copy.Source.SetLinkNode(&Source);
	Copy.PreUpdate(Fixture.AnimInstance.Get());
	Fixture.Evaluate(Copy);
	TestTrue(TEXT("the copy's first bind makes a binding of its own, and its evaluation an instance of its own"),
		FRL5SharedRigsTestSeam::HasBinding(Copy) && Copy.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Copy) != nullptr
		&& FRL5SharedRigsTestSeam::GetRigInstance(Copy) != FRL5SharedRigsTestSeam::GetRigInstance(Node));
	const FRL5RigInstance* CopysOwn = FRL5SharedRigsTestSeam::GetRigInstance(Copy);
	Copy = Node;
	TestTrue(TEXT("assigned from the node, the copy keeps the binding it holds"), Copy.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Copy) == CopysOwn);
	return true;
}

// The bind that takes a rig starts the eviction delay: a node bound and not yet evaluated whose mesh LOD passes its
// threshold keeps its binding through its updates there until the delay its last bind within the threshold copied runs
// out behind the bind that took the rig.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeABoundNodeNotYetEvaluatedKeepsItsBinding,
	"RigLogic5.RL5.AnimNode.ANodeBoundAndNotYetEvaluatedKeepsItsBindingPastItsThresholdForTheEvictionDelayOfItsLastBindWithinIt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeABoundNodeNotYetEvaluatedKeepsItsBinding::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FAnimNodeFixture Fixture;
	if (!Fixture.Build(*this, true))
	{
		return false;
	}
	FAnimNode_RL5& Node = FNativeHost::NodeOf(*Fixture.Native());
	UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	if (!TestTrue(TEXT("bound by its anim instance's initialization and never evaluated"), Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr))
	{
		return false;
	}
	Node.LODThreshold = 0;
	{
		// Far longer than the test runs, copied by the bind of the update within the threshold.
		const FSetByCode Grace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 1000);
		AnimInstance->UpdateAnimation(1.0f / 30.0f, false);
		Fixture.Component->SetPredictedLODLevel(1);
		// The graph's update past the threshold runs in the component's processing, which evaluates nothing there.
		Fixture.Tick();
		Fixture.Tick();
	}
	TestTrue(TEXT("past its threshold within the eviction delay behind the bind that took the rig, its updates keep the binding"), Node.IsBound());
	{
		// No bind runs past the threshold: the update within it copies the delay.
		const FSetByCode NoGrace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 0);
		Fixture.Component->SetPredictedLODLevel(0);
		AnimInstance->UpdateAnimation(1.0f / 30.0f, false);
		TestTrue(TEXT("within the threshold its update keeps the binding"), Node.IsBound());
		Fixture.Component->SetPredictedLODLevel(1);
		Fixture.Tick();
		TestEqual(TEXT("the update reads the mesh LOD past the threshold"), AnimInstance->GetLODLevel(), 1);
		TestEqual(TEXT("the eviction delay reads no delay"), FRL5Residency::GetEvictionDelaySeconds(), 0.0f);
	}
	TestTrue(TEXT("behind the delay its update lets the binding go"), !Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) == nullptr);
	return true;
}

// A bind whose outcome turns to a refused rig writes one warning to the editor's load errors, behind tokens of the mesh
// and the asset; a steady bind writes none, and the evaluation behind it logs the refusal as a warning.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeARefusedRigWritesOneMessage,
	"RigLogic5.RL5.AnimNode.ARefusedRigWritesOneMessageWithTheMeshsToken",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeARefusedRigWritesOneMessage::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	const TStrongObjectPtr<UDNA3Asset> Refused(AuthorAsset(*this, 1u, AuthorMoreControlsThanSlots));
	if (!TestTrue(TEXT("an asset of a rig the library refuses"), Refused.IsValid()))
	{
		return false;
	}
	// The rig's refusal, and the node's line at its evaluation.
	AddExpectedError(TEXT("the rig was refused"), EAutomationExpectedErrorFlags::Contains, 2);
	TakeRigAhead(*this, *Refused, *Fixture.Mesh);
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Refused.Get();
	FMessageLog LoadErrors(TEXT("LoadErrors"));
	const int32 NumBefore = LoadErrors.NumMessages(EMessageSeverity::Warning);
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Node;
	FBindLog Log;
	Fixture.Start(Node, Source);
	Node.PreUpdate(Fixture.AnimInstance.Get());
	Node.PreUpdate(Fixture.AnimInstance.Get());
	TestEqual(TEXT("the binds write one message to the load errors"), LoadErrors.NumMessages(EMessageSeverity::Warning), NumBefore + 1);
	const TArray<TSharedRef<FTokenizedMessage>>& Messages = FModuleManager::LoadModuleChecked<FMessageLogModule>(TEXT("MessageLog")).GetLogListing(TEXT("LoadErrors"))->GetFilteredMessages();
	bool bMeshToken = false;
	bool bAssetToken = false;
	if (Messages.Num() != 0)
	{
		for (const TSharedRef<IMessageToken>& Token : Messages.Last()->GetMessageTokens())
		{
			const UObject* Named = Token->GetType() == EMessageToken::Object ? StaticCastSharedRef<FUObjectToken>(Token)->GetObject().Get() : nullptr;
			bMeshToken = bMeshToken || Named == Fixture.Mesh.Get();
			bAssetToken = bAssetToken || Named == Refused.Get();
		}
	}
	TestTrue(TEXT("the message holds the mesh's token and the asset's"), bMeshToken && bAssetToken);
	Fixture.Evaluate(Node);
	TestTrue(TEXT("the evaluation logs the refusal once, a warning, led by the mesh"),
		Log.Lines.Num() == 1 && Log.Lines[0].StartsWith(Fixture.Mesh->GetName() + TEXT(": RigLogic 5 node passing the source pose through: the rig was refused")));
	return true;
}

// A node destroyed while bound lets go of what it holds as its release does: a publish its node evaluated no frame
// behind leaves the node the last reference of its cached mapping, which the node's destruction hands to one node
// release, which ends it on the release's worker and counts it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeADestroyedNodeReleasesItsMapping,
	"RigLogic5.RL5.AnimNode.ANodeDestroyedWhileBoundEndsItsMappingOffTheGameThread",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeADestroyedNodeReleasesItsMapping::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TSharedPtr<FRL5Residency> Residency = Fixture.Build(*this) ? Rigs->GetResidency(*Fixture.Asset) : nullptr;
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	if (!TestTrue(TEXT("the asset's rig"), Shared.IsValid()))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	TOptional<FAnimNode_RL5> Node;
	Node.Emplace();
	Fixture.Start(Node.GetValue(), Source);
	Fixture.Evaluate(Node.GetValue());
	const TWeakPtr<const FRL5MeshMapping> Cached = Shared->GetMapping(*Fixture.Mesh, ERL5NameCheck::Skip).Mapping;
	if (!TestTrue(TEXT("the node is bound and evaluates the mesh's mapping"), Node->IsBound() && Cached.IsValid())
		|| !TestTrue(TEXT("a pass that maps the mesh again is launched and ends on its worker"),
			FRL5SharedRigsTestSeam::LaunchMapPass(*Residency, 0u) && WaitUntil([&Residency]() { return Residency->IsTaskComplete(); })))
	{
		return false;
	}
	FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, FPlatformTime::Seconds());
	FRL5Residency::WaitForReleases();
	const FRL5ReleaseCounts Ahead = *FRL5SharedRigsTestSeam::GetTestRecord(*Shared);
	if (!TestTrue(TEXT("the frame end publishes another mapping, and the node's is held by the node alone"),
		Cached.IsValid() && Shared->GetMapping(*Fixture.Mesh, ERL5NameCheck::Skip).Mapping != Cached.Pin()))
	{
		return false;
	}
	Node.Reset();
	FRL5Residency::WaitForReleases();
	const FRL5ReleaseCounts Behind = *FRL5SharedRigsTestSeam::GetTestRecord(*Shared);
	TestTrue(TEXT("the node's destruction hands its cached mapping, its last reference, to one node release, which ends it and counts it"),
		!Cached.IsValid() && Behind.NumNodeReleases == Ahead.NumNodeReleases + 1u && Behind.NumMappingsDestroyed == Ahead.NumMappingsDestroyed + 1u);
	return true;
}

#if STATS
// The first evaluation behind a bind makes the node's instance; a steady evaluation behind it allocates nothing from
// the plugin's memory resources: each category's live and peak bytes stand where they stood through 100 of them.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeASteadyEvaluationAllocatesNothing,
	"RigLogic5.RL5.AnimNode.ASteadyEvaluationAllocatesNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeASteadyEvaluationAllocatesNothing::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	if (!Fixture.Build(*this))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	Source.Curves.Emplace(FAuthoredRig::ControlCurves()[0], 1.0f);
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	Fixture.Evaluate(Node);
	Fixture.Evaluate(Node);
	if (!TestTrue(TEXT("the node is bound and holds its instance"), Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr))
	{
		return false;
	}
	FRL5Residency::WaitForReleases();
	const TSharedRef<FDNA3MemoryResources>& Resources = FDNA3ImageTestSeam::GetMemoryResources();
	TArray<FDNA3MemoryResource::FCount> Ahead;
	for (int32 Category = 0; Category < static_cast<int32>(EDNA3MemoryCategory::Num); ++Category)
	{
		FDNA3MemoryResource* Resource = Resources->Get(static_cast<EDNA3MemoryCategory>(Category));
		Resource->ResetPeak();
		Ahead.Add(Resource->GetCount());
	}
	for (int32 Each = 0; Each < 100; ++Each)
	{
		Fixture.Evaluate(Node);
	}
	for (int32 Category = 0; Category < static_cast<int32>(EDNA3MemoryCategory::Num); ++Category)
	{
		const FDNA3MemoryResource::FCount Behind = Resources->Get(static_cast<EDNA3MemoryCategory>(Category))->GetCount();
		TestTrue(*FString::Printf(TEXT("memory category %d: the live and peak bytes stand where they stood"), Category),
			Behind.LiveBytes == Ahead[Category].LiveBytes && Behind.PeakBytes == Ahead[Category].PeakBytes);
	}
	return true;
}
#endif


// Two nodes on one mesh, both told LOD 0, its streamed first use ending between their binds: the first's bind, ahead of
// the take, passes the source pose through this frame and binds in the next; the second's bind takes the rig, and its
// evaluation evaluates the rig this frame; neither evaluates a LOD it did not tell.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeTheBindThatTakesAFirstUseEvaluatesItThisFrame,
	"RigLogic5.RL5.AnimNode.TheBindThatTakesAFirstUseEvaluatesItThisFrameAndABindAheadOfTheTakeInTheNext",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeTheBindThatTakesAFirstUseEvaluatesItThisFrame::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!Fixture.Build(*this))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	Fixture.Mesh->GetAssetUserData<UDNA3AssetUserData>()->DNA3Asset = Streamed.Get();
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed);
	if (!TestTrue(TEXT("the asset's residency"), Residency.IsValid()))
	{
		return false;
	}
	const UAnimInstance* AnimInstance = Fixture.AnimInstance.Get();
	FPoseAndCurves Source;
	Source.Pose = Fixture.ReferencePose();
	FAnimNode_RL5 Ahead;
	FAnimNode_RL5 Taking;
	// The asks: each node's first update, behind its initialization that tells no LOD.
	Fixture.Start(Ahead, Source);
	Fixture.Start(Taking, Source);
	Ahead.PreUpdate(AnimInstance);
	Taking.PreUpdate(AnimInstance);
	FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, FPlatformTime::Seconds());
	if (!TestTrue(TEXT("the frame's end behind both asks launches the one first use"), Residency->HasTaskInFlight() && Held->NumFlushes == 1))
	{
		return false;
	}

	// The frame: the first bind ahead of the task's end, the second behind it.
	Ahead.PreUpdate(AnimInstance);
	Held->Release([](int32) { return EStatus::Done; });
	if (!TestTrue(TEXT("the task ends on its worker"), WaitUntil([&Residency]() { return Residency->IsTaskComplete(); })))
	{
		return false;
	}
	Taking.PreUpdate(AnimInstance);
	Fixture.Evaluate(Ahead);
	Fixture.Evaluate(Taking);
	TestTrue(TEXT("the bind behind the task's end takes the rig: one first use, no task in flight"),
		FRL5SharedRigsTestSeam::GetStepRecord(*Residency).NumFirstUses == 1u && !Residency->HasTaskInFlight() && Residency->GetRig().Rig.IsValid());
	const FRL5RigInstance* OfTaking = FRL5SharedRigsTestSeam::GetRigInstance(Taking);
	if (!TestNotNull(TEXT("the taking node evaluates the rig this frame"), OfTaking))
	{
		return false;
	}
	TestTrue(TEXT("at the LOD it told"), OfTaking->GetLibraryInstance().lod(0u) == 0u);
	TestNull(TEXT("the node bound ahead of the take passes the source pose through this frame, with no instance"), FRL5SharedRigsTestSeam::GetRigInstance(Ahead));

	// The next frame.
	FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, FPlatformTime::Seconds());
	Ahead.PreUpdate(AnimInstance);
	Taking.PreUpdate(AnimInstance);
	Fixture.Evaluate(Ahead);
	Fixture.Evaluate(Taking);
	const FRL5RigInstance* OfAhead = FRL5SharedRigsTestSeam::GetRigInstance(Ahead);
	TestTrue(TEXT("in the next frame the node bound ahead of the take evaluates the rig, at the LOD it told"), OfAhead != nullptr && OfAhead->GetLibraryInstance().lod(0u) == 0u);
	TestTrue(TEXT("and the taking node's LOD stands"), FRL5SharedRigsTestSeam::GetRigInstance(Taking) == OfTaking && OfTaking->GetLibraryInstance().lod(0u) == 0u);
	return true;
}

// A second mesh told while a streamed first use is out, then the take at a telling: the first use maps the mesh it was
// handed, timed in the step record's MappingsSeconds; the second mesh's holder stands unmapped, the telling that took
// launches no task, and the frame's end behind it launches the pass Map that maps the second mesh.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeAMeshToldWhileTheFirstUseIsOutIsMappedByTheFrameEndsPassMap,
	"RigLogic5.RL5.AnimNode.AMeshToldWhileTheFirstUseIsOutStandsUnmappedAtATellingsTakeAndTheFrameEndsPassMapMapsIt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeAMeshToldWhileTheFirstUseIsOutIsMappedByTheFrameEndsPassMap::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;
	using EStatus = n2io::ReadResult::Status;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	FMeshOfTheAuthoredRig Other;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!Fixture.Build(*this) || !Other.Build(*this))
	{
		return false;
	}
	if (!TestNotNull(TEXT("the shared rigs"), Rigs))
	{
		return false;
	}
	const TArray<uint8> Bytes(Fixture.Rig.Image->GetBytes());
	FHeldByteSource* Held = nullptr;
	const TStrongObjectPtr<UDNA3Asset> Streamed(MakeHeldAsset(Fixture.Rig.Image.ToSharedRef(), Bytes, Held));
	if (!TestTrue(TEXT("an asset hands out the image streamed from the held source"), Streamed.IsValid()))
	{
		return false;
	}
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Streamed);
	if (!TestTrue(TEXT("the asset's residency"), Residency.IsValid()))
	{
		return false;
	}
	const double Now = FPlatformTime::Seconds();
	Residency->KeepAlive(FRL5MeshLOD{0}, Fixture.Component.Get(), Fixture.Mesh.Get());
	FRL5SharedRigsTestSeam::EndFrame(*Residency, Now);
	if (!TestTrue(TEXT("the frame's end launches the first use, handed the first mesh"), Residency->HasTaskInFlight() && Held->NumHeld() > 0))
	{
		return false;
	}
	Residency->KeepAlive(FRL5MeshLOD{0}, Other.Component.Get(), Other.Mesh.Get());
	Held->Release([](int32) { return EStatus::Done; });
	if (!TestTrue(TEXT("the task ends on its worker"), WaitUntil([&Residency]() { return Residency->IsTaskComplete(); })))
	{
		return false;
	}
	Residency->KeepAlive(FRL5MeshLOD{0});
	const TSharedPtr<FRL5SharedRig> Shared = Residency->GetRig().Rig;
	if (!TestTrue(TEXT("the telling behind the task's end takes the rig and launches no task"), Shared.IsValid() && !Residency->HasTaskInFlight()))
	{
		return false;
	}
	TestTrue(TEXT("the first use mapped the mesh it was handed, and the second mesh's holder stands unmapped"),
		Shared->GetMapping(*Fixture.Mesh, ERL5NameCheck::Skip).Mapping.IsValid() && !Shared->GetMapping(*Other.Mesh, ERL5NameCheck::Skip).Mapping.IsValid());
	TestTrue(TEXT("the first use's mappings are timed apart, a part of FirstUseSeconds"),
		FRL5SharedRigsTestSeam::GetStepRecord(*Residency).MappingsSeconds >= 0.0 && FRL5SharedRigsTestSeam::GetStepRecord(*Residency).MappingsSeconds <= FRL5SharedRigsTestSeam::GetStepRecord(*Residency).FirstUseSeconds);
	TestEqual(TEXT("and none was made on the game thread"), FRL5SharedRigsTestSeam::GetNumMappingsCreatedOnTheGameThread(Shared->GetRigLogic()), 0u);
	Residency->KeepAlive(FRL5MeshLOD{0});
	FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, Now);
	const bool bMapEnded = Residency->HasTaskInFlight() && WaitUntil([&Residency]() { return Residency->IsTaskComplete(); });
	Residency->KeepAlive(FRL5MeshLOD{0});
	FRL5SharedRigsTestSeam::AdvanceFrameEnd(*Rigs, Now);
	const TSharedPtr<FRL5SharedRig> Mapped = Residency->GetRig().Rig;
	TestTrue(TEXT("the frame's end behind the take launches the pass Map, whose take maps the second mesh"),
		bMapEnded && Mapped.IsValid() && Mapped->GetMapping(*Other.Mesh, ERL5NameCheck::Skip).Mapping.IsValid());
	return true;
}
// A bound node evaluated K times records K evaluations, each of its four stages - the input fill, the library call, the
// pose write, the curve write - timed above 0 over them and no longer in sum than the test's own clock around them, and
// K times the joints and curves its LOD's lists write: the mapping's joints with a written attribute, all on the required
// bones here, and its morph target and animated map curves.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeTheEvaluationRecordTimesTheStages,
	"RigLogic5.RL5.AnimNode.TheEvaluationRecordTimesTheFourStagesOfEveryEvaluationAndCountsWhatItWrote",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeTheEvaluationRecordTimesTheStages::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	// Enough evaluations that a stage shorter than one step of the clock reads above 0 in sum.
	constexpr uint32 NumEvaluations = 256;
	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs"), Rigs) || !Fixture.Build(*this))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Curves.Emplace(FAuthoredRig::ControlCurves()[0], 1.0f);
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	Fixture.Evaluate(Node);
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Fixture.Asset);
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	if (!TestTrue(TEXT("the node is bound and its first evaluation made its instance"), Node.IsBound() && FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr)
		|| !TestTrue(TEXT("the asset's rig"), Shared.IsValid()))
	{
		return false;
	}
	const TSharedPtr<const FRL5MeshMapping> Mapping = Shared->GetMapping(*Fixture.Mesh, ERL5NameCheck::Skip).Mapping;
	if (!TestTrue(TEXT("the mesh's mapping"), Mapping.IsValid()))
	{
		return false;
	}
	const FRL5LODMapping& LOD = Mapping->GetLOD(FRL5RigLOD());
	uint64 NumWrittenJoints = 0;
	for (const FRL5JointMapping& Joint : LOD.Joints)
	{
		NumWrittenJoints += Joint.Written != 0 ? 1u : 0u;
	}
	const auto Ahead = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
	TestEqual(TEXT("the first evaluation is one evaluation"), Ahead.NumEvaluations, 1u);
	TestTrue(TEXT("the authored rig writes joints and curves at LOD 0"), NumWrittenJoints > 0u && LOD.MorphTargets.Num() > 0 && LOD.AnimatedMaps.Num() > 0);

	const uint64 StartCycles = FPlatformTime::Cycles64();
	for (uint32 Evaluation = 0; Evaluation < NumEvaluations; ++Evaluation)
	{
		Fixture.Evaluate(Node);
	}
	const double ClockSeconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles);
	const auto Behind = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);

	const double ReadInputs = Behind.ReadInputsSeconds - Ahead.ReadInputsSeconds;
	const double EvaluateRig = Behind.EvaluateRigSeconds - Ahead.EvaluateRigSeconds;
	const double WritePose = Behind.WritePoseSeconds - Ahead.WritePoseSeconds;
	const double WriteCurves = Behind.WriteCurvesSeconds - Ahead.WriteCurvesSeconds;
	AddInfo(FString::Printf(TEXT("over %u evaluations: input fill %.9f s, library call %.9f s, pose write %.9f s, curve write %.9f s, the test's clock %.9f s"),
		NumEvaluations, ReadInputs, EvaluateRig, WritePose, WriteCurves, ClockSeconds));
	TestEqual(TEXT("K evaluations are K in the record"), Behind.NumEvaluations - Ahead.NumEvaluations, NumEvaluations);
	TestTrue(TEXT("the input fill is timed"), ReadInputs > 0.0);
	TestTrue(TEXT("the library call is timed"), EvaluateRig > 0.0);
	TestTrue(TEXT("the pose write is timed"), WritePose > 0.0);
	TestTrue(TEXT("the curve write is timed"), WriteCurves > 0.0);
	// The stages are disjoint spans of the one clock inside the test's span: one nanosecond holds the rounding of
	// their seconds summed apart.
	TestTrue(TEXT("the four stages in sum are no longer than the test's clock around them"), ReadInputs + EvaluateRig + WritePose + WriteCurves <= ClockSeconds + 1.0e-9);
	TestEqual(TEXT("the joints written are K times the LOD's written joints"), Behind.NumWrittenJoints - Ahead.NumWrittenJoints, NumEvaluations * NumWrittenJoints);
	TestEqual(TEXT("the morph target curves written are K times the LOD's"), Behind.NumWrittenMorphTargetCurves - Ahead.NumWrittenMorphTargetCurves, uint64{NumEvaluations} * LOD.MorphTargets.Num());
	TestEqual(TEXT("the animated map curves written are K times the LOD's"), Behind.NumWrittenAnimatedMapCurves - Ahead.NumWrittenAnimatedMapCurves, uint64{NumEvaluations} * LOD.AnimatedMaps.Num());
	TestTrue(TEXT("and no evaluation rebinds, makes an instance or caches the pose again"),
		Behind.NumRebinds == Ahead.NumRebinds && Behind.NumCreates == Ahead.NumCreates && Behind.NumCachePoses == Ahead.NumCachePoses);
	return true;
}

// A node passing the source pose through records no evaluation and no stage time: with no asset, past its LODThreshold
// (its instance kept), and over an additive pose.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeAPassThroughRecordsNoEvaluation,
	"RigLogic5.RL5.AnimNode.ANodePassingTheSourcePoseThroughRecordsNoEvaluationAndNoStageTime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeAPassThroughRecordsNoEvaluation::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	// The record's type is the binding's, which a test does not name: it reads the record through the seam alone.
	const auto NoStages = [](const auto& A)
	{
		return A.NumEvaluations == 0u && A.ReadInputsSeconds == 0.0 && A.EvaluateRigSeconds == 0.0 && A.WritePoseSeconds == 0.0 && A.WriteCurvesSeconds == 0.0
			&& A.NumWrittenJoints == 0u && A.NumWrittenMorphTargetCurves == 0u && A.NumWrittenAnimatedMapCurves == 0u;
	};
	const auto SameStages = [](const auto& A, const auto& B)
	{
		return A.NumEvaluations == B.NumEvaluations && A.ReadInputsSeconds == B.ReadInputsSeconds && A.EvaluateRigSeconds == B.EvaluateRigSeconds
			&& A.WritePoseSeconds == B.WritePoseSeconds && A.WriteCurvesSeconds == B.WriteCurvesSeconds && A.NumWrittenJoints == B.NumWrittenJoints
			&& A.NumWrittenMorphTargetCurves == B.NumWrittenMorphTargetCurves && A.NumWrittenAnimatedMapCurves == B.NumWrittenAnimatedMapCurves;
	};
	{
		FAnimNodeFixture NoAsset;
		if (!NoAsset.Build(*this, false))
		{
			return false;
		}
		const FAnimNode_RL5& Node = FNativeHost::NodeOf(*NoAsset.Native());
		NoAsset.Tick();
		NoAsset.Tick();
		TestTrue(TEXT("with no asset: no evaluation, no stage time"), !Node.IsBound() && NoStages(FRL5SharedRigsTestSeam::GetEvaluationRecord(Node)));
	}
	{
		FAnimNodeFixture Past;
		if (!Past.Build(*this, true))
		{
			return false;
		}
		// Far longer than the test runs.
		const FSetByCode Grace(TEXT("a.RigLogic5.ResidencyEvictionDelay"), 1000);
		FAnimNode_RL5& Node = FNativeHost::NodeOf(*Past.Native());
		Past.Tick();
		const auto Bound = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
		if (!TestTrue(TEXT("within its threshold the node evaluates"), FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && Bound.NumEvaluations > 0u))
		{
			return false;
		}
		Node.LODThreshold = 0;
		Past.Component->SetPredictedLODLevel(1);
		Past.Tick();
		Past.Tick();
		TestTrue(TEXT("past its threshold, its instance kept: no evaluation, no stage time"),
			FRL5SharedRigsTestSeam::GetRigInstance(Node) != nullptr && SameStages(FRL5SharedRigsTestSeam::GetEvaluationRecord(Node), Bound));
	}
	{
		FMemMark MemMark(FMemStack::Get());
		FMeshOfTheAuthoredRig Fixture;
		if (!Fixture.Build(*this))
		{
			return false;
		}
		FPoseAndCurves Source;
		FAnimNode_RL5 Node;
		Fixture.Start(Node, Source);
		AddExpectedMessagePlain(TEXT("RigLogic 5 node passing the source pose through: the pose it evaluates is additive"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		FPoseContext Additive(&Fixture.Proxy, true);
		Node.Evaluate_AnyThread(Additive);
		TestTrue(TEXT("over an additive pose: no evaluation, no stage time"), Node.IsBound() && NoStages(FRL5SharedRigsTestSeam::GetEvaluationRecord(Node)));
	}
	return true;
}

// The cached pose's one guard: a cached pose whose listed joints reach the rig's last Transform slot evaluates; one
// whose joints reach one slot further, past the rig's values and so past its instance's, passes the source pose through
// by the guard's ensure, evaluates nothing and stays stale, the guard tried again at the next evaluation.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeTheCachedPosesGuard,
	"RigLogic5.RL5.AnimNode.ACachedPoseWhoseJointsReachPastTheRigsValuesPassesTheSourcePoseThroughAndEvaluatesNothing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeTheCachedPosesGuard::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs"), Rigs) || !Fixture.Build(*this))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Curves.Emplace(FAuthoredRig::ControlCurves()[0], 1.0f);
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	const TArray<FTransform> Evaluated = Fixture.Evaluate(Node);
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Fixture.Asset);
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	if (!TestTrue(TEXT("the node is bound, evaluated once, and changes the source pose"),
		Shared.IsValid() && FRL5SharedRigsTestSeam::GetEvaluationRecord(Node).NumEvaluations == 1u && !SameBits(Evaluated, Fixture.ReferencePose())))
	{
		return false;
	}
	const int32 NumNeutral = Shared->GetRigLogic().GetValues(rl5::AddressSpace::Transform).Num();
	// The first written joint's span ending at LastSlot.
	const auto PlaceAWrittenJointAt = [&Node](int32 LastSlot)
	{
		bool bPlaced = false;
		return FRL5SharedRigsTestSeam::RewriteTheBoundJoints(Node, [LastSlot, &bPlaced](TArray<FRL5JointMapping>& Joints)
		{
			for (FRL5JointMapping& Joint : Joints)
			{
				if (!bPlaced && Joint.Written != 0)
				{
					Joint.Base = static_cast<rl5::Slot>(LastSlot - (FRL5JointMapping::NumAttributes - 1));
					bPlaced = true;
				}
			}
		}) && bPlaced;
	};
	if (!TestTrue(TEXT("the rig's Transform values"), NumNeutral >= FRL5JointMapping::NumAttributes)
		|| !TestTrue(TEXT("a written joint placed at the rig's last Transform slot"), PlaceAWrittenJointAt(NumNeutral - 1)))
	{
		return false;
	}
	const auto AtTheLast = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
	Fixture.Evaluate(Node);
	const auto Inside = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
	TestTrue(TEXT("at the rig's last slot the pose is cached again and evaluated: the bound is the values' own"),
		Inside.NumCachePoses == AtTheLast.NumCachePoses + 1u && Inside.NumEvaluations == AtTheLast.NumEvaluations + 1u);

	if (!TestTrue(TEXT("a written joint placed one slot past the rig's values"), PlaceAWrittenJointAt(NumNeutral)))
	{
		return false;
	}
	ExpectEnsure(*this, TEXT("bHeld"), FString::Printf(TEXT("a RigLogic 5 pose's joints reach Transform slot %d, past the rig's %d values"), NumNeutral, NumNeutral));
	const TArray<FTransform> Past = Fixture.Evaluate(Node);
	const auto Refused = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
	TestTrue(TEXT("past the rig's values the source pose passes through, bit for bit"), SameBits(Past, Fixture.ReferencePose()));
	TestTrue(TEXT("the guard refused the cached pose and nothing was evaluated"),
		Refused.NumCachePoses == Inside.NumCachePoses + 1u && Refused.NumEvaluations == Inside.NumEvaluations && Refused.NumWrittenJoints == Inside.NumWrittenJoints
		&& Refused.ReadInputsSeconds == Inside.ReadInputsSeconds && Refused.EvaluateRigSeconds == Inside.EvaluateRigSeconds);
	const TArray<FTransform> Again = Fixture.Evaluate(Node);
	const auto RefusedAgain = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
	TestTrue(TEXT("the pose stays stale: the next evaluation tries the guard again, passes the source pose through and evaluates nothing"),
		SameBits(Again, Fixture.ReferencePose()) && RefusedAgain.NumCachePoses == Refused.NumCachePoses + 1u && RefusedAgain.NumEvaluations == Refused.NumEvaluations);
	return true;
}

namespace UE::RL5Module::InstanceTests
{
	// Source with every joint of Joints composed in turn, in their order, by the per-joint rule written out here.
	static TArray<FTransform> ComposedJointByJoint(TConstArrayView<FRL5JointMapping> Joints, const TArray<FTransform>& Source, TConstArrayView<float> Neutral, TConstArrayView<float> Delta, uint32 LaneStride)
	{
		TArray<FTransform> Pose = Source;
		for (const FRL5JointMapping& Joint : Joints)
		{
			const auto N = [&Neutral, &Joint](int32 Attribute) { return Neutral[Joint.Base + Attribute]; };
			const auto D = [&Delta, &Joint, LaneStride](int32 Attribute) { return Delta[static_cast<int32>(rl5::address(static_cast<rl5::Slot>(Joint.Base + Attribute), 0, LaneStride))]; };
			FTransform& Transform = Pose[Joint.Bone.GetInt()];
			FVector Translation = Transform.GetTranslation();
			FVector Scale = Transform.GetScale3D();
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				if ((Joint.Written & (1 << Axis)) != 0)
				{
					Translation[Axis] = N(Axis) + D(Axis);
				}
				const int32 ScaleAttribute = FRL5JointMapping::FirstScaleAttribute + Axis;
				if ((Joint.Written & (1 << ScaleAttribute)) != 0)
				{
					Scale[Axis] = N(ScaleAttribute) + D(ScaleAttribute);
				}
			}
			Transform.SetTranslation(Translation);
			Transform.SetScale3D(Scale);
			if ((Joint.Written & FRL5JointMapping::Rotation) != 0)
			{
				Transform.SetRotation(FQuat(N(3), N(4), N(5), N(6)) * FQuat(D(3), D(4), D(5), D(6)));
			}
		}
		return Pose;
	}
}

// The node's pose write against a composition joint by joint in the mapping's order, bit for bit, over the authored rig's
// bound joints rewritten to masks of every kind - all attributes, translation only, rotation only, none - and to a second
// joint on one bone, of another mask and another joint's span: before its bone's own joint, then behind it, so a write
// that takes a bone's two joints out of the mapping's order is told apart. Each rewrite is a mapping the next evaluation
// caches its joints from, once, ahead of its write, and only then: its pose is the whole rewrite's, never part of the last.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRL5AnimNodeThePoseWriteIsTheMappingsJointByJoint,
	"RigLogic5.RL5.AnimNode.ThePoseWriteIsTheMappingsCompositionJointByJointInItsOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FRL5AnimNodeThePoseWriteIsTheMappingsJointByJoint::RunTest(const FString& Parameters)
{
	using namespace UE::RL5Module::InstanceTests;

	FMemMark MemMark(FMemStack::Get());
	FMeshOfTheAuthoredRig Fixture;
	URL5SharedRigs* Rigs = GEngine->GetEngineSubsystem<URL5SharedRigs>();
	if (!TestNotNull(TEXT("the shared rigs"), Rigs) || !Fixture.Build(*this))
	{
		return false;
	}
	FPoseAndCurves Source;
	Source.Curves.Emplace(FAuthoredRig::ControlCurves()[0], 0.5f);
	Source.Curves.Emplace(FAuthoredRig::ControlCurves()[1], 0.25f);
	FAnimNode_RL5 Node;
	Fixture.Start(Node, Source);
	Fixture.Evaluate(Node);
	const TSharedPtr<FRL5Residency> Residency = Rigs->GetResidency(*Fixture.Asset);
	const TSharedPtr<FRL5SharedRig> Shared = Residency.IsValid() ? Residency->GetRig().Rig : nullptr;
	if (!TestTrue(TEXT("the node is bound and evaluated once"), Shared.IsValid() && FRL5SharedRigsTestSeam::GetEvaluationRecord(Node).NumEvaluations == 1u))
	{
		return false;
	}

	constexpr int32 Jaw = 1;
	constexpr int32 Brow = 2;
	constexpr int32 Twist = 4;
	// The mapping's own joints, each rewrite made from them.
	TArray<FRL5JointMapping> Mapped;
	const auto TestWritesJointByJoint = [this, &Fixture, &Node, &Shared, &Mapped](const TCHAR* What, uint16 JawMask, uint16 BrowMask, uint16 TwistMask, int32 SecondOn, int32 SpanOf, uint16 SecondMask, bool bSecondFirst)
	{
		TArray<FRL5JointMapping> Rewritten;
		const bool bRewritten = FRL5SharedRigsTestSeam::RewriteTheBoundJoints(Node, [&](TArray<FRL5JointMapping>& Joints)
		{
			if (Mapped.IsEmpty())
			{
				Mapped = Joints;
			}
			Joints = Mapped;
			FRL5JointMapping Second;
			for (FRL5JointMapping& Joint : Joints)
			{
				const int32 Bone = Joint.Bone.GetInt();
				Joint.Written = Bone == Jaw ? JawMask : Bone == Brow ? BrowMask : Bone == Twist ? TwistMask : uint16{0};
				Second.Base = Bone == SpanOf ? Joint.Base : Second.Base;
			}
			Second.Bone = FMeshPoseBoneIndex(SecondOn);
			Second.Written = SecondMask;
			Joints.Insert(Second, bSecondFirst ? 0 : Joints.Num());
			Rewritten = Joints;
		});
		const auto Before = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
		const TArray<FTransform> Written = Fixture.Evaluate(Node);
		const auto After = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
		const FRL5RigInstance* Instance = FRL5SharedRigsTestSeam::GetRigInstance(Node);
		if (!TestTrue(FString::Printf(TEXT("%s: the bound joints are rewritten"), What), bRewritten) || !TestNotNull(*FString::Printf(TEXT("%s: the node holds its instance"), What), Instance))
		{
			return;
		}
		TestTrue(FString::Printf(TEXT("%s: the evaluation caches the rewritten joints once, then writes the four written ones"), What),
			After.NumCachePoses == Before.NumCachePoses + 1u && After.NumEvaluations == Before.NumEvaluations + 1u && After.NumWrittenJoints == Before.NumWrittenJoints + 4u);
		const TConstArrayView<float> Neutral = Shared->GetRigLogic().GetValues(rl5::AddressSpace::Transform);
		const TConstArrayView<float> Delta = Instance->GetValues(rl5::AddressSpace::Transform);
		const uint32 LaneStride = Instance->GetLibraryInstance().laneStride();
		const TArray<FTransform> Expected = ComposedJointByJoint(Rewritten, Fixture.ReferencePose(), Neutral, Delta, LaneStride);
		TestTrue(FString::Printf(TEXT("%s: the pose is the joint by joint composition in the mapping's order, bit for bit"), What), SameBits(Written, Expected));

		// The bone's two joints the other way round: a pose of its own, so the order of the two is what the pin above sees.
		TArray<FRL5JointMapping> Swapped = Rewritten;
		const int32 SecondAt = bSecondFirst ? 0 : Swapped.Num() - 1;
		const FRL5JointMapping Second = Swapped[SecondAt];
		Swapped.RemoveAt(SecondAt);
		Swapped.Insert(Second, bSecondFirst ? Swapped.Num() : 0);
		TestFalse(FString::Printf(TEXT("%s: the bone's two joints composed the other way round give another pose"), What),
			SameBits(ComposedJointByJoint(Swapped, Fixture.ReferencePose(), Neutral, Delta, LaneStride), Expected));

		const TArray<FTransform> Again = Fixture.Evaluate(Node);
		const auto Steady = FRL5SharedRigsTestSeam::GetEvaluationRecord(Node);
		TestTrue(FString::Printf(TEXT("%s: the next evaluation caches nothing and writes the same pose"), What),
			Steady.NumCachePoses == After.NumCachePoses && Steady.NumEvaluations == After.NumEvaluations + 1u && SameBits(Again, Written));
	};
	// A mask-only order would take the jaw's second joint, a mask below all attributes, ahead of its first.
	TestWritesJointByJoint(TEXT("the jaw's second joint behind its first"), FRL5JointMapping::AllAttributes, FRL5JointMapping::Translation, FRL5JointMapping::Rotation,
		Jaw, Brow, static_cast<uint16>(0x001 | FRL5JointMapping::Scale), false);
	// A mask-only order would take the twist's own joint, translation only, ahead of the second one, all attributes.
	TestWritesJointByJoint(TEXT("the twist's second joint ahead of its first"), FRL5JointMapping::Rotation, FRL5JointMapping::AllAttributes, FRL5JointMapping::Translation,
		Twist, Jaw, FRL5JointMapping::AllAttributes, true);
	return true;
}

#endif
