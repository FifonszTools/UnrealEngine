// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BlendSpaceRuntimeSpec.h"

#include "Animation/AnimSequence.h"
#include "Animation/BlendSpace1D.h"
#include "Animation/Skeleton.h"
#include "AnimPose.h"
#include "BlendSpaceTestFixtures.h"
#include "Engine/EngineTypes.h"
#include "Math/Transform.h"
#include "Templates/Tuple.h"
#include "Math/Vector.h"
#include "Misc/FrameNumber.h"
#include "Misc/FrameRate.h"
#include "Misc/FrameTime.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(BlendSpaceRuntimeSpec)

using namespace UE::AnimationValidation::Tests;
using namespace UE::AnimationValidation::Tests::BlendSpace;

FText UAnimationValidationSpec_BlendSpaceRuntime::GetDisplayName_Implementation() const
{
	return FText::AsCultureInvariant(TEXT("BlendSpace.Runtime"));
}

FString UAnimationValidationSpec_BlendSpaceRuntime::GetTags_Implementation() const
{
	return TEXT("[AnimationValidation][BlendSpace][Runtime]");
}

void UAnimationValidationSpec_BlendSpaceRuntime::Define()
{
	const FName RootBone("root");
	const FVector PositionA(0.0, 0.0, 0.0);
	const FVector PositionB(100.0, 0.0, 0.0);

	BeforeEach([this, PositionA, PositionB]()
	{
		SetupFixture(UBlendSpace1D::StaticClass());
		FixtureTypes::SetupPositionSampledBlendSpace(*Fixture, { PositionA, PositionB });
	});

	AfterEach([this]()
	{
		TeardownFixture();
	});

	Describe(TEXT("The pose of a 1D blend space between two one-frame sequences"), [this, RootBone, PositionA, PositionB]()
	{
		const auto RootAt = [this, RootBone](const double Input)
		{
			const FAnimPose Pose = Fixture->BlendSpace.EvaluatePose(FVector(Input, 0.0, 0.0), FFrameRate(30, 1), FFrameTime(FFrameNumber(1)));
			return UAnimPoseExtensions::GetBonePose(Pose, RootBone).GetTranslation();
		};

		It(TEXT("is the first sample's pose at its position"), [this, RootAt, PositionA]()
		{
			AssertTrue(TEXT("the root is where the first sequence holds it"), RootAt(0.0).Equals(PositionA, UE_KINDA_SMALL_NUMBER));
		});

		It(TEXT("is the second sample's pose at its position"), [this, RootAt, PositionB]()
		{
			AssertTrue(TEXT("the root is where the second sequence holds it"), RootAt(100.0).Equals(PositionB, UE_KINDA_SMALL_NUMBER));
		});

		It(TEXT("blends the two halfway between them"), [this, RootAt, PositionA, PositionB]()
		{
			AssertTrue(TEXT("the root is halfway"), RootAt(50.0).Equals((PositionA + PositionB) * 0.5, UE_KINDA_SMALL_NUMBER));
		});

		It(TEXT("clamps an input past the axis to the last sample's pose"), [this, RootAt, PositionB]()
		{
			AssertTrue(TEXT("the root is where the second sequence holds it"), RootAt(150.0).Equals(PositionB, UE_KINDA_SMALL_NUMBER));
		});

		It(TEXT("blends the two halfway between them with grid interpolation too"), [this, RootAt, PositionA, PositionB]()
		{
			Fixture->BlendSpace.UseGridInterpolation();
			Fixture->BlendSpace.Rebuild();
			AssertTrue(TEXT("the root is halfway at the middle grid point"), RootAt(50.0).Equals((PositionA + PositionB) * 0.5, UE_KINDA_SMALL_NUMBER));
		});
	});

	Describe(TEXT("The pose of a 2D blend space over three one-frame sequences"), [this, RootBone]()
	{
		It(TEXT("weights the triangle's corners by where the input sits inside it"), [this, RootBone]()
		{
			FFixture TwoDimensional(UBlendSpace::StaticClass());
			FixtureTypes::SetupEmptyBlendSpace(TwoDimensional, Shared::TestSkeleton());
			FixtureTypes::SetupPositionSampledBlendSpace(TwoDimensional, { FVector(0.0, 0.0, 0.0), FVector(100.0, 0.0, 0.0), FVector(0.0, 100.0, 0.0) });

			const FVector Input(25.0, 25.0, 0.0);
			const FAnimPose Pose = TwoDimensional.BlendSpace.EvaluatePose(Input, FFrameRate(30, 1), FFrameTime(FFrameNumber(1)));
			AssertTrue(TEXT("the root sits at the input"), UAnimPoseExtensions::GetBonePose(Pose, RootBone).GetTranslation().Equals(Input, UE_KINDA_SMALL_NUMBER));
		});

		const auto MakeSquare = [](FFixture& Square)
		{
			FixtureTypes::SetupEmptyBlendSpace(Square, Shared::TestSkeleton());
			FixtureTypes::SetupPositionSampledBlendSpace(Square, { FVector(0.0, 0.0, 0.0), FVector(100.0, 0.0, 0.0), FVector(0.0, 100.0, 0.0), FVector(100.0, 100.0, 0.0) });
		};

		It(TEXT("lands the root on the input inside the square with grid interpolation"), [this, RootBone, MakeSquare]()
		{
			FFixture Square(UBlendSpace::StaticClass());
			MakeSquare(Square);
			Square.BlendSpace.UseGridInterpolation();
			Square.BlendSpace.Rebuild();

			const FVector Input(40.0, 60.0, 0.0);
			const FAnimPose Pose = Square.BlendSpace.EvaluatePose(Input, FFrameRate(30, 1), FFrameTime(FFrameNumber(1)));
			AssertTrue(TEXT("the root sits at the input"), UAnimPoseExtensions::GetBonePose(Pose, RootBone).GetTranslation().Equals(Input, 0.01));
		});

		It(TEXT("clamps an input outside both axes to the nearest corner"), [this, RootBone, MakeSquare]()
		{
			FFixture Square(UBlendSpace::StaticClass());
			MakeSquare(Square);

			const FAnimPose Pose = Square.BlendSpace.EvaluatePose(FVector(150.0, -50.0, 0.0), FFrameRate(30, 1), FFrameTime(FFrameNumber(1)));
			AssertTrue(TEXT("the root is at the corner sample"), UAnimPoseExtensions::GetBonePose(Pose, RootBone).GetTranslation().Equals(FVector(100.0, 0.0, 0.0), 0.01));
		});
	});

	Describe(TEXT("The blend input of a wrapping axis"), [this, RootBone]()
	{
		It(TEXT("wraps an input past the axis end back into the axis"), [this, RootBone]()
		{
			Fixture->BlendSpace.Axis(0).bWrapInput = true;
			Fixture->BlendSpace.Rebuild();

			const FAnimPose Pose = Fixture->BlendSpace.EvaluatePose(FVector(130.0, 0.0, 0.0), FFrameRate(30, 1), FFrameTime(FFrameNumber(1)));
			AssertTrue(TEXT("130 on an axis of 0 to 100 plays as 30"), UAnimPoseExtensions::GetBonePose(Pose, RootBone).GetTranslation().Equals(FVector(30.0, 0.0, 0.0), 0.01));
		});
	});

	Describe(TEXT("Smoothing over ticks"), [this, RootBone]()
	{
		const auto RootOf = [this, RootBone](FBlendSpacePlayer& Player)
		{
			return UAnimPoseExtensions::GetBonePose(Fixture->BlendSpace.Pose(Player), RootBone).GetTranslation().X;
		};

		It(TEXT("starts from the first input with every input interpolation type"), [this, RootOf]()
		{
			const TPair<EFilterInterpolationType, const TCHAR*> Types[] =
			{
				{ BSIT_Average, TEXT("Averaged") },
				{ BSIT_Linear, TEXT("Linear") },
				{ BSIT_Cubic, TEXT("Cubic") },
				{ BSIT_EaseInOut, TEXT("Ease In/Out") },
				{ BSIT_ExponentialDecay, TEXT("Exponential") },
				{ BSIT_SpringDamper, TEXT("Spring Damper") },
			};
			for (const TPair<EFilterInterpolationType, const TCHAR*>& Type : Types)
			{
				BlendSpace().InterpolationParam[0].InterpolationTime = 0.5f;
				BlendSpace().InterpolationParam[0].InterpolationType = Type.Key;

				FBlendSpacePlayer Player(BlendSpace(), 0.0f);
				Player.Tick(FVector(100.0, 0.0, 0.0), 1.0f / 30.0f, true);
				AssertEqual_Float(FString::Printf(TEXT("the first tick plays the input with %s smoothing"), Type.Value), static_cast<float>(RootOf(Player)), 100.0f, 0.01f);
			}
		});

		It(TEXT("moves towards a new input over the interpolation time and arrives"), [this, RootOf]()
		{
			BlendSpace().InterpolationParam[0].InterpolationTime = 0.5f;
			BlendSpace().InterpolationParam[0].InterpolationType = BSIT_Average;

			FBlendSpacePlayer Player(BlendSpace(), 0.0f);
			for (int32 Frame = 0; Frame < 30; ++Frame)
			{
				Player.Tick(FVector(0.0, 0.0, 0.0), 1.0f / 30.0f, true);
			}

			Player.Tick(FVector(100.0, 0.0, 0.0), 1.0f / 30.0f, true);
			const double AfterOneTick = RootOf(Player);
			AssertTrue(FString::Printf(TEXT("one tick after the jump the root is between the inputs (%f)"), AfterOneTick), AfterOneTick > 0.01 && AfterOneTick < 99.99);

			for (int32 Frame = 0; Frame < 20; ++Frame)
			{
				Player.Tick(FVector(100.0, 0.0, 0.0), 1.0f / 30.0f, true);
			}
			AssertEqual_Float(TEXT("past the interpolation time the root is at the new input"), static_cast<float>(RootOf(Player)), 100.0f, 0.01f);
		});

		It(TEXT("moves sample weight at the weight speed"), [this, RootOf]()
		{
			BlendSpace().TargetWeightInterpolationSpeedPerSec = 1.0f;
			// Smoothing (on by default) eases the weights in and out; without it they move at the constant speed
			BlendSpace().bTargetWeightInterpolationEaseInOut = false;

			// Long enough for the first sample to reach full weight at one per second
			FBlendSpacePlayer Player(BlendSpace(), 0.0f);
			for (int32 Frame = 0; Frame < 12; ++Frame)
			{
				Player.Tick(FVector(0.0, 0.0, 0.0), 0.1f, true);
			}
			AssertEqual_Float(TEXT("the first sample holds the root before the jump"), static_cast<float>(RootOf(Player)), 0.0f, 0.01f);

			Player.Tick(FVector(100.0, 0.0, 0.0), 0.1f, true);
			const float SecondSampleWeight = [&Player]() -> float
			{
				float Weight = 0.0f;
				for (const FBlendSampleData& Data : Player.SampleDataCache)
				{
					if (Data.SampleDataIndex == 1)
					{
						Weight += Data.TotalWeight;
					}
				}
				return Weight;
			}();
			AssertEqual_Float(TEXT("a tenth of a second at one per second moves a tenth of the weight"), SecondSampleWeight, 0.1f, 0.001f);
			AssertEqual_Float(TEXT("the root follows the weights"), static_cast<float>(RootOf(Player)), 10.0f, 0.01f);
		});
	});

	Describe(TEXT("Playback time"), [this, RootBone]()
	{
		It(TEXT("plays two samples at the speed their rate scales negotiate"), [this]()
		{
			FFixture TwoSamples(UBlendSpace1D::StaticClass());
			FixtureTypes::SetupEmptyBlendSpace(TwoSamples, Shared::TestSkeleton());
			const FAnimSequenceHandle SequenceA = Shared::TestSequence(FName("A"));
			TwoSamples.BlendSpace
				.Sample(SequenceA, FVector(0.0, 0.0, 0.0))
				.Sample(Shared::TestSequence(FName("B")), FVector(100.0, 0.0, 0.0));
			TwoSamples.BlendSpace.Samples()[1].RateScale = 2.0f;
			TwoSamples.BlendSpace.Rebuild();

			FBlendSpacePlayer Player(*TwoSamples.BlendSpace, 0.0f);
			Player.Tick(FVector(50.0, 0.0, 0.0), 0.2f, true);

			// Half the weight plays at one sequence length per second and half at two, so the blend runs at one and a half
			const float Length = SequenceA->GetPlayLength();
			AssertEqual_Float(TEXT("the normalized time"), Player.NormalizedTime, 0.2f * 1.5f / Length, 0.001f);
		});

		It(TEXT("holds one frame of a long sequence at any time"), [this, RootBone]()
		{
			FFixture Held(UBlendSpace1D::StaticClass());
			FixtureTypes::SetupEmptyBlendSpace(Held, Shared::TestSkeleton());

			USkeleton* Skeleton = &Shared::TestSkeleton();
			TArray<FTransform> Keys;
			for (int32 Key = 0; Key <= 30; ++Key)
			{
				Keys.Add(FTransform(FVector(10.0 * Key, 0.0, 0.0)));
			}
			const FAnimSequenceHandle Moving = Held.Add<UAnimSequence>(TEXT("Seq_Moving"), Skeleton, 30).BoneTrack(RootBone, Keys);
			const FAnimSequenceHandle Still = Held.Add<UAnimSequence>(TEXT("Seq_Still"), Skeleton, 1).BoneTrack(RootBone, { FTransform(FVector(500.0, 0.0, 0.0)), FTransform(FVector(500.0, 0.0, 0.0)) });
			Held.BlendSpace.Sample(Moving, FVector(0.0, 0.0, 0.0)).Sample(Still, FVector(100.0, 0.0, 0.0));
			Held.BlendSpace.Samples()[0].bUseSingleFrameForBlending = true;
			Held.BlendSpace.Samples()[0].FrameIndexToSample = 10;
			Held.BlendSpace.Rebuild();

			for (const int32 Frame : { 1, 20 })
			{
				const FAnimPose Pose = Held.BlendSpace.EvaluatePose(FVector(0.0, 0.0, 0.0), FFrameRate(30, 1), FFrameTime(FFrameNumber(Frame)));
				AssertTrue(FString::Printf(TEXT("at frame %d the root holds frame 10"), Frame), UAnimPoseExtensions::GetBonePose(Pose, RootBone).GetTranslation().Equals(FVector(100.0, 0.0, 0.0), 0.01));
			}
		});
	});
}
