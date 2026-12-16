// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFPropertyBinding.h"
#include "Math/SpringMath.h"
#include "Misc/OutputDeviceNull.h"
#include "StructUtils/InstancedStruct.h"
#include "UAF/AnimNodeCore/UAFAnimNodeDescUpgrade.h"
#include "UAF/AnimNodes/UAFRotationWarpingNode.h"

// A unity build merges this suite's test files into one translation unit, where an anonymous namespace
// does not keep names apart. This file's own namespace keeps its helpers apart from those of the sibling files.
namespace UE::UAF::AnimNode::Tests::RotationWarpingUpgrade
{
	namespace
	{
		constexpr float Tolerance = 1.e-4f;

		// Steering's additive gate of 80 was strict, and Rotation Warping's gate passes at equality.
		constexpr float StrictAdditiveGate = 80.0f + UE_KINDA_SMALL_NUMBER;

		// Upgrades InDesc, or returns nothing when it holds no Steering settings.
		TOptional<FUAFRotationWarpingNodeDesc> Upgrade(const FUAFRotationWarpingNodeDesc& InDesc)
		{
			const TInstancedStruct<FUAFAnimNodeDesc> Upgraded = InDesc.Upgrade({});
			if (const FUAFRotationWarpingNodeDesc* Desc = Upgraded.GetPtr<FUAFRotationWarpingNodeDesc>())
			{
				return *Desc;
			}
			return {};
		}

		// A desc loaded from Steering's saved values, as the struct and property redirects deliver them.
		FUAFRotationWarpingNodeDesc LoadAsSteering(float InHalfLife, float InSteeringGate, float InAdditiveGate)
		{
			FUAFRotationWarpingNodeDesc Desc;
			Desc.ProceduralTargetTime_DEPRECATED = InHalfLife;
			Desc.DisableSteeringBelowSpeed_DEPRECATED = InSteeringGate;
			Desc.DisableAdditiveBelowSpeed_DEPRECATED = InAdditiveGate;
			return Desc;
		}
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRotationWarping_UpgradeConvertsSteeringSettings, "Animation.UAF.AnimNode.RotationWarping.Upgrade.ConvertsSteeringSettings", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	// Steering's half-life becomes a smoothing time, and its whole-node gate becomes both speed gates.
	// The upgrade clears what it converted, so the replacement saves as plain Rotation Warping.
	bool FRotationWarping_UpgradeConvertsSteeringSettings::RunTest(const FString& InParameters)
	{
		FUAFRotationWarpingNodeDesc Old = LoadAsSteering(0.5f, 50.0f, -1.0f);
		Old.Alpha.SetConstantValue(0.4f);
		Old.TurnPredictionTime.SetConstantValue(0.3f);
		Old.NodeName = TEXT("Steer");

		const TOptional<FUAFRotationWarpingNodeDesc> Upgraded = Upgrade(Old);
		if (!TestTrue(TEXT("Steering settings upgrade"), Upgraded.IsSet()))
		{
			return true;
		}

		TestEqual(TEXT("The half-life becomes a smoothing time"), Upgraded->SpringSmoothingTime.GetConstantValue(), SpringMath::HalfLifeToSmoothingTime(0.5f), Tolerance);
		TestEqual(TEXT("Scaling takes the steering gate"), Upgraded->DisableScalingBelowSpeed.GetConstantValue(), 50.0f);
		TestEqual(TEXT("The spring takes the steering gate"), Upgraded->DisableSpringBelowSpeed.GetConstantValue(), 50.0f);
		TestEqual(TEXT("Settings that need no converting stay"), Upgraded->TurnPredictionTime.GetConstantValue(), 0.3f);
		TestEqual(TEXT("The alpha stays"), Upgraded->Alpha.GetConstantValue(), 0.4f);
		TestTrue(TEXT("The node name stays"), Upgraded->NodeName == FName(TEXT("Steer")));
		TestFalse(TEXT("The upgraded desc has nothing left to convert"), Upgrade(*Upgraded).IsSet());

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRotationWarping_UpgradeFillsInSteeringDefaults, "Animation.UAF.AnimNode.RotationWarping.Upgrade.FillsInSteeringDefaults", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	// Steering saved only the settings that differ from its defaults, so the ones it left out are Steering's defaults.
	// A desc with none of them is either Rotation Warping or Steering at its defaults, which Rotation Warping's defaults match.
	bool FRotationWarping_UpgradeFillsInSteeringDefaults::RunTest(const FString& InParameters)
	{
		{
			FUAFRotationWarpingNodeDesc Old;
			Old.DisableSteeringBelowSpeed_DEPRECATED = 50.0f;

			const TOptional<FUAFRotationWarpingNodeDesc> Upgraded = Upgrade(Old);
			if (TestTrue(TEXT("One saved Steering setting upgrades the desc"), Upgraded.IsSet()))
			{
				TestEqual(TEXT("A missing half-life is Steering's 0.2 seconds"), Upgraded->SpringSmoothingTime.GetConstantValue(), SpringMath::HalfLifeToSmoothingTime(0.2f), Tolerance);
				TestEqual(TEXT("A missing additive gate is Steering's -1, so the spring takes the steering gate"), Upgraded->DisableSpringBelowSpeed.GetConstantValue(), 50.0f);
			}
		}

		{
			FUAFRotationWarpingNodeDesc Old;
			Old.ProceduralTargetTime_DEPRECATED = 0.5f;

			const TOptional<FUAFRotationWarpingNodeDesc> Upgraded = Upgrade(Old);
			if (TestTrue(TEXT("A saved half-life upgrades the desc"), Upgraded.IsSet()))
			{
				TestEqual(TEXT("A missing steering gate is Steering's 1 cm/s for scaling"), Upgraded->DisableScalingBelowSpeed.GetConstantValue(), 1.0f);
				TestEqual(TEXT("A missing steering gate is Steering's 1 cm/s for the spring"), Upgraded->DisableSpringBelowSpeed.GetConstantValue(), 1.0f);
			}
		}

		{
			const FUAFRotationWarpingNodeDesc Current;
			TestFalse(TEXT("A desc with no Steering settings does not upgrade"), Upgrade(Current).IsSet());

			const FUAFRotationWarpingNodeDesc Defaults;
			TestEqual(TEXT("Steering's default scaling gate matches"), Defaults.DisableScalingBelowSpeed.GetConstantValue(), 1.0f);
			TestEqual(TEXT("Steering's default spring gate matches"), Defaults.DisableSpringBelowSpeed.GetConstantValue(), 1.0f);
			TestEqual(TEXT("Steering's default prediction time matches"), Defaults.TurnPredictionTime.GetConstantValue(), 0.2f);
			TestEqual(TEXT("Steering's default turn threshold matches"), Defaults.DisableScalingBelowTurn.GetConstantValue(), 1.0f);
			TestTrue(TEXT("The spring has no turn gate, as Steering's had none"), Defaults.DisableSpringBelowTurn.GetConstantValue() <= 0.0f);
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRotationWarping_UpgradeSpringTakesTheHigherSpeedGate, "Animation.UAF.AnimNode.RotationWarping.Upgrade.SpringTakesTheHigherSpeedGate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	// Steering's spring needed the speed to pass both of its gates.
	bool FRotationWarping_UpgradeSpringTakesTheHigherSpeedGate::RunTest(const FString& InParameters)
	{
		const auto SpringGate = [](float InSteeringGate, float InAdditiveGate)
		{
			const TOptional<FUAFRotationWarpingNodeDesc> Upgraded = Upgrade(LoadAsSteering(0.2f, InSteeringGate, InAdditiveGate));
			return Upgraded.IsSet() ? Upgraded->DisableSpringBelowSpeed.GetConstantValue() : -1.0f;
		};

		TestEqual(TEXT("A negative additive gate never closed, so the steering gate is the spring's"), SpringGate(50.0f, -1.0f), 50.0f);
		TestEqual(TEXT("A lower additive gate leaves the steering gate"), SpringGate(50.0f, 20.0f), 50.0f);
		TestEqual(TEXT("A higher additive gate wins, still strict"), SpringGate(50.0f, 80.0f), StrictAdditiveGate);
		TestTrue(TEXT("An additive gate tied with the steering gate stays strict"), SpringGate(80.0f, 80.0f) > 80.0f);
		TestTrue(TEXT("A large additive gate, where the small step rounds away, stays strict"), SpringGate(50.0f, 2048.0f) > 2048.0f);

		// The additive gate was strict, so at 0 it still stopped the spring while the character stood still.
		const float StandingGate = SpringGate(0.0f, 0.0f);
		TestTrue(TEXT("Gates at 0 still stop the spring at rest"), StandingGate > 0.0f && StandingGate < 0.01f);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRotationWarping_UpgradeCarriesBindingsOver, "Animation.UAF.AnimNode.RotationWarping.Upgrade.CarriesBindingsOver", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	// A bound setting keeps its binding, and its constant fallback converts as an unbound one would.
	bool FRotationWarping_UpgradeCarriesBindingsOver::RunTest(const FString& InParameters)
	{
		{
			// A binding saved with Steering's default constant leaves the constant out.
			FUAFRotationWarpingNodeDesc Old;
			Old.ProceduralTargetTime_DEPRECATED.SetBinding(FUAFPropertyBinding());

			const TOptional<FUAFRotationWarpingNodeDesc> Upgraded = Upgrade(Old);
			if (TestTrue(TEXT("A bound half-life upgrades the desc"), Upgraded.IsSet()))
			{
				TestTrue(TEXT("The smoothing time keeps the binding"), Upgraded->SpringSmoothingTime.HasBinding());
				TestEqual(TEXT("Its fallback is Steering's default, converted"), Upgraded->SpringSmoothingTime.GetConstantValue(), SpringMath::HalfLifeToSmoothingTime(0.2f), Tolerance);
			}
		}

		{
			FUAFRotationWarpingNodeDesc Old = LoadAsSteering(0.2f, 50.0f, 80.0f);
			Old.DisableAdditiveBelowSpeed_DEPRECATED.SetBinding(FUAFPropertyBinding());

			// The bound additive gate can now resolve below the steering gate, which the spring no longer also applies.
			AddExpectedMessage(TEXT("no longer also applies the other gate"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

			const TOptional<FUAFRotationWarpingNodeDesc> Upgraded = Upgrade(Old);
			if (TestTrue(TEXT("A bound additive gate upgrades the desc"), Upgraded.IsSet()))
			{
				TestTrue(TEXT("The spring gate keeps the additive gate's binding"), Upgraded->DisableSpringBelowSpeed.HasBinding());
				TestEqual(TEXT("Its fallback is the higher constant"), Upgraded->DisableSpringBelowSpeed.GetConstantValue(), StrictAdditiveGate);
				TestFalse(TEXT("Scaling keeps the unbound steering gate"), Upgraded->DisableScalingBelowSpeed.HasBinding());
			}
		}

		{
			FUAFRotationWarpingNodeDesc Old = LoadAsSteering(0.2f, 50.0f, -1.0f);
			Old.DisableSteeringBelowSpeed_DEPRECATED.SetBinding(FUAFPropertyBinding());

			const TOptional<FUAFRotationWarpingNodeDesc> Upgraded = Upgrade(Old);
			if (TestTrue(TEXT("A bound steering gate upgrades the desc"), Upgraded.IsSet()))
			{
				TestTrue(TEXT("Scaling keeps the steering gate's binding"), Upgraded->DisableScalingBelowSpeed.HasBinding());
				TestTrue(TEXT("So does the spring, past a negative additive gate"), Upgraded->DisableSpringBelowSpeed.HasBinding());
			}
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRotationWarping_UpgradeRunsFromTheTreeWalk, "Animation.UAF.AnimNode.RotationWarping.Upgrade.RunsFromTheTreeWalk", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	// The walk every stored tree runs on load replaces the desc once, and a second load changes nothing.
	bool FRotationWarping_UpgradeRunsFromTheTreeWalk::RunTest(const FString& InParameters)
	{
		TInstancedStruct<FUAFAnimNodeDesc> Tree = TInstancedStruct<FUAFAnimNodeDesc>::Make<FUAFRotationWarpingNodeDesc>(LoadAsSteering(0.5f, 50.0f, 80.0f));

		TestTrue(TEXT("The walk reports a change"), UpgradeDescTree(Tree));
		if (const FUAFRotationWarpingNodeDesc* Upgraded = Tree.GetPtr<FUAFRotationWarpingNodeDesc>())
		{
			TestEqual(TEXT("The walk stored the converted spring gate"), Upgraded->DisableSpringBelowSpeed.GetConstantValue(), StrictAdditiveGate);
		}
		else
		{
			AddError(TEXT("The walk replaced Rotation Warping with another type"));
		}

		TestFalse(TEXT("A second walk changes nothing"), UpgradeDescTree(Tree));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRotationWarping_UpgradeReadsSteeringsPropertyNames, "Animation.UAF.AnimNode.RotationWarping.Upgrade.ReadsSteeringsPropertyNames", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	// Steering's saved names load into Rotation Warping, through a property redirect or a _DEPRECATED property.
	bool FRotationWarping_UpgradeReadsSteeringsPropertyNames::RunTest(const FString& InParameters)
	{
		const TCHAR* SteeringText = TEXT("(ProceduralTargetTime=(ConstantValue=0.500000),AnimatedTargetTime=(ConstantValue=0.300000),RootMotionAngleThresholdDegrees=(ConstantValue=2.000000),DisableSteeringBelowSpeed=(ConstantValue=50.000000),DisableAdditiveBelowSpeed=(ConstantValue=80.000000))");

		FUAFRotationWarpingNodeDesc Loaded;
		FOutputDeviceNull Errors;
		const TCHAR* End = FUAFRotationWarpingNodeDesc::StaticStruct()->ImportText(SteeringText, &Loaded, nullptr, PPF_None, &Errors, FUAFRotationWarpingNodeDesc::StaticStruct()->GetName());
		if (!TestNotNull(TEXT("Steering's text imports"), End))
		{
			return true;
		}

		TestEqual(TEXT("Animated Target Time loads as Turn Prediction Time"), Loaded.TurnPredictionTime.GetConstantValue(), 0.3f);
		TestEqual(TEXT("Root Motion Angle Threshold Degrees loads as Disable Scaling Below Turn"), Loaded.DisableScalingBelowTurn.GetConstantValue(), 2.0f);

		const TOptional<FUAFRotationWarpingNodeDesc> Upgraded = Upgrade(Loaded);
		if (TestTrue(TEXT("The deprecated settings loaded, so the desc upgrades"), Upgraded.IsSet()))
		{
			TestEqual(TEXT("The half-life converts"), Upgraded->SpringSmoothingTime.GetConstantValue(), SpringMath::HalfLifeToSmoothingTime(0.5f), Tolerance);
			TestEqual(TEXT("The scaling gate converts"), Upgraded->DisableScalingBelowSpeed.GetConstantValue(), 50.0f);
			TestEqual(TEXT("The spring gate converts"), Upgraded->DisableSpringBelowSpeed.GetConstantValue(), StrictAdditiveGate);
		}

		// A pin default or a paste names Steering's struct, which the struct redirect resolves.
		{
			const FString InstancedText = FString(TEXT("/Script/UAFAnimNode.UAFSteeringNodeDesc")) + SteeringText;
			const TCHAR* Buffer = *InstancedText;
			FInstancedStruct Instanced;
			TestTrue(TEXT("Steering's instanced text imports"), Instanced.ImportTextItem(Buffer, PPF_None, nullptr, &Errors));

			const FUAFRotationWarpingNodeDesc* Imported = Instanced.GetPtr<FUAFRotationWarpingNodeDesc>();
			if (TestNotNull(TEXT("Steering's struct imports as Rotation Warping"), Imported))
			{
				const TOptional<FUAFRotationWarpingNodeDesc> UpgradedInstance = Upgrade(*Imported);
				if (TestTrue(TEXT("The imported desc upgrades"), UpgradedInstance.IsSet()))
				{
					TestEqual(TEXT("The imported spring gate converts"), UpgradedInstance->DisableSpringBelowSpeed.GetConstantValue(), StrictAdditiveGate);
				}
			}
		}

		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
