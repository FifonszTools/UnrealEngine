// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "IKRigScriptingTestUtils.h"
#include "Animation/AnimSequence.h"
#include "RetargetEditor/IKRetargetBatchOperation.h"
#include "UObject/StrongObjectPtr.h"

// The batch retarget clears the additive settings of each copy before it retargets the copy, and restores them after.
// Both writes go through UAnimSequence::SetAdditiveSettings, which compresses again (UE-412814).

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FIKRetargetAdditiveSettingsRoundTripTest, "Animation.IKRig.BatchRetarget.AdditiveSettingsRoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FIKRetargetAdditiveSettingsRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::IKRigEditor::Tests;

	FTestCharacter Source;
	FTestCharacter Target;
	TStrongObjectPtr<UAnimSequence> BaseSequence(MakeSequence(Source.Skeleton.Get()));
	TStrongObjectPtr<UAnimSequence> Sequence(MakeSequence(Source.Skeleton.Get()));

	// The setter starts a compression. The prepare step below then changes the settings, usually while that compression is in flight
	Sequence->SetAdditiveSettings(AAT_LocalSpaceBase, ABPT_AnimFrame, 1, BaseSequence.Get());

	FAdditiveRetargetSettings Settings;
	Settings.PrepareForRetarget(Sequence.Get());
	TestEqual(TEXT("Prepare clears AdditiveAnimType"), static_cast<int32>(Sequence->AdditiveAnimType.GetValue()), static_cast<int32>(AAT_None));
	TestEqual(TEXT("Prepare clears RefPoseType"), static_cast<int32>(Sequence->RefPoseType.GetValue()), static_cast<int32>(ABPT_None));
	TestEqual(TEXT("Prepare clears RefFrameIndex"), Sequence->RefFrameIndex, 0);
	TestNull(TEXT("Prepare clears RefPoseSeq"), Sequence->RefPoseSeq.Get());

	// The batch moves the copy to the target skeleton before it restores the settings, so the base sequence is then on
	// another skeleton. The restore must keep it.
	Sequence->SetSkeleton(Target.Skeleton.Get());
	Settings.RestoreOnAsset();
	TestEqual(TEXT("Restore sets AdditiveAnimType"), static_cast<int32>(Sequence->AdditiveAnimType.GetValue()), static_cast<int32>(AAT_LocalSpaceBase));
	TestEqual(TEXT("Restore sets RefPoseType"), static_cast<int32>(Sequence->RefPoseType.GetValue()), static_cast<int32>(ABPT_AnimFrame));
	TestEqual(TEXT("Restore sets RefFrameIndex"), Sequence->RefFrameIndex, 1);
	TestTrue(TEXT("Restore keeps the base sequence on the source skeleton"), Sequence->RefPoseSeq.Get() == BaseSequence.Get());

	// The base sequence on the source skeleton still compresses, through the skeleton remapping
	Sequence->WaitOnExistingCompression();
	TestTrue(TEXT("The restored sequence has valid compressed data"), Sequence->IsCompressedDataValid());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
