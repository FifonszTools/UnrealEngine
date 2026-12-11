// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS
#if WITH_EDITOR

#include "CQTest.h"

#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFNativeFunction.h"
#include "BindableValue/UAFPropertyBinding.h"
#include "BindableValue/UAFRigVMNativeFunctions.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"
#include "NativeBindingUtils.h"
#include "RigVMCore/RigVMRegistry.h"
#include "UAFAssetInstance.h"

namespace UE::UAF::Tests::NativeFunctionLibrary
{
	template<typename BindableType>
	FUAFFunctionArgument MakeArgument(FName InName, const BindableType& InBindable)
	{
		return FUAFFunctionArgument(InName, TInstancedStruct<FBindableValueBase>::Make<BindableType>(InBindable));
	}

	FUAFPropertyBinding MakeNativeBinding(FName InFunctionId, TArray<FUAFFunctionArgument> InArguments)
	{
		FUAFPropertyBinding Binding;
		Binding.SourceType = EUAFBindingSourceType::Native;
		Binding.NativeCall = FUAFNativeCall(InFunctionId, MoveTemp(InArguments));
		return Binding;
	}

	// The seconds InBindable takes to resolve InCount times.
	template<typename BindableType>
	double TimeResolves(const BindableType& InBindable, FUAFAssetInstance& InInstance, int32 InCount)
	{
		const double Start = FPlatformTime::Seconds();
		for (int32 Index = 0; Index < InCount; ++Index)
		{
			// Volatile, so the resolve isn't optimized away.
			volatile const auto Value = InBindable.GetValue(&InInstance);
		}
		return FPlatformTime::Seconds() - Start;
	}

	// A bindable of BindableType bound to the native function InFunctionId with InArguments, whose constant is InConstant.
	template<typename BindableType, typename ValueType>
	BindableType MakeBound(FName InFunctionId, TArray<FUAFFunctionArgument> InArguments, const ValueType& InConstant)
	{
		BindableType Bindable(InConstant);
		Bindable.SetBinding(MakeNativeBinding(InFunctionId, MoveTemp(InArguments)));
		return Bindable;
	}
}

TEST_CLASS(FNativeMathLibraryTests, "Animation.UAF.Functional.NativeBinding.Native")
{
	// Resolving a native binding with constant arguments reads nothing from the instance.
	FUAFAssetInstance Instance;

	TEST_METHOD(Scalar_ClampForFloatAndIntAndWrap)
	{
		using namespace UE::UAF::Tests::NativeFunctionLibrary;

		const FBindableFloat Clamped = MakeBound<FBindableFloat>(TEXT("Clamp_Float"), { MakeArgument(TEXT("Value"), FBindableFloat(5.0f)),
			MakeArgument(TEXT("Min"), FBindableFloat(0.0f)), MakeArgument(TEXT("Max"), FBindableFloat(2.0f)) }, -1.0f);
		ASSERT_THAT(IsNear(Clamped.GetValue(&Instance), 2.0f, UE_KINDA_SMALL_NUMBER));

		const FBindableInt32 ClampedInt = MakeBound<FBindableInt32>(TEXT("Clamp_Int32"), { MakeArgument(TEXT("Value"), FBindableInt32(-7)),
			MakeArgument(TEXT("Min"), FBindableInt32(0)), MakeArgument(TEXT("Max"), FBindableInt32(5)) }, -1);
		ASSERT_THAT(AreEqual(ClampedInt.GetValue(&Instance), 0));

		const FBindableFloat Wrapped = MakeBound<FBindableFloat>(TEXT("Wrap_Float"), { MakeArgument(TEXT("Value"), FBindableFloat(7.0f)),
			MakeArgument(TEXT("Min"), FBindableFloat(0.0f)), MakeArgument(TEXT("Max"), FBindableFloat(5.0f)) }, -1.0f);
		ASSERT_THAT(IsNear(Wrapped.GetValue(&Instance), FMath::Wrap(7.0f, 0.0f, 5.0f), UE_KINDA_SMALL_NUMBER));

		// Guarded where FMath isn't: a zero divisor gives zero, and a huge angle unwinds at once.
		const FBindableFloat Remainder = MakeBound<FBindableFloat>(TEXT("Fmod_Float"),
			{ MakeArgument(TEXT("A"), FBindableFloat(5.0f)), MakeArgument(TEXT("B"), FBindableFloat(0.0f)) }, -1.0f);
		ASSERT_THAT(IsNear(Remainder.GetValue(&Instance), 0.0f, UE_KINDA_SMALL_NUMBER));
		const FBindableDouble Unwound = MakeBound<FBindableDouble>(TEXT("UnwindDegrees_Double"),
			{ MakeArgument(TEXT("Angle"), FBindableDouble(1.0e12 + 90.0)) }, -1.0);
		ASSERT_THAT(IsNear(Unwound.GetValue(&Instance), FMath::Fmod(1.0e12 + 90.0, 360.0), 1.0e-3));
	}

	TEST_METHOD(Vector_DotAndCross)
	{
		using namespace UE::UAF::Tests::NativeFunctionLibrary;

		const FBindableDouble Dot = MakeBound<FBindableDouble>(TEXT("Dot_Vector"), { MakeArgument(TEXT("A"), FBindableVector(FVector(1.0, 2.0, 3.0))),
			MakeArgument(TEXT("B"), FBindableVector(FVector(4.0, 5.0, 6.0))) }, -1.0);
		ASSERT_THAT(IsNear(Dot.GetValue(&Instance), 32.0, UE_DOUBLE_KINDA_SMALL_NUMBER));

		const FBindableVector Cross = MakeBound<FBindableVector>(TEXT("Cross_Vector"),
			{ MakeArgument(TEXT("A"), FBindableVector(FVector::XAxisVector)),
			MakeArgument(TEXT("B"), FBindableVector(FVector::YAxisVector)) }, FVector::ZeroVector);
		ASSERT_THAT(IsTrue(Cross.GetValue(&Instance).Equals(FVector::ZAxisVector)));

		// Guarded where FMath isn't: a zero target projects onto nothing, and an axis that isn't unit length is normalized.
		const FBindableVector Projected = MakeBound<FBindableVector>(TEXT("ProjectOnTo_Vector"),
			{ MakeArgument(TEXT("Vector"), FBindableVector(FVector::OneVector)), MakeArgument(TEXT("Target"), FBindableVector(FVector::ZeroVector)) },
			FVector(-1.0));
		ASSERT_THAT(IsTrue(Projected.GetValue(&Instance).Equals(FVector::ZeroVector)));
		const FBindableVector Rotated = MakeBound<FBindableVector>(TEXT("RotateAngleAxis_Vector"),
			{ MakeArgument(TEXT("Vector"), FBindableVector(FVector::XAxisVector)), MakeArgument(TEXT("AngleDegrees"), FBindableDouble(90.0)),
				MakeArgument(TEXT("Axis"), FBindableVector(FVector(0.0, 0.0, 5.0))) }, FVector::ZeroVector);
		ASSERT_THAT(IsTrue(Rotated.GetValue(&Instance).Equals(FVector::YAxisVector, UE_KINDA_SMALL_NUMBER)));
	}

	TEST_METHOD(Rotation_QuatSlerpAndRotatorRotateVector)
	{
		using namespace UE::UAF::Tests::NativeFunctionLibrary;

		const FQuat Quarter(FVector::ZAxisVector, UE_HALF_PI);
		const FBindableQuat Slerped = MakeBound<FBindableQuat>(TEXT("Slerp_Quat"), { MakeArgument(TEXT("A"), FBindableQuat(FQuat::Identity)),
			MakeArgument(TEXT("B"), FBindableQuat(Quarter)), MakeArgument(TEXT("Alpha"), FBindableDouble(0.5)) }, FQuat::Identity);
		ASSERT_THAT(IsTrue(Slerped.GetValue(&Instance).Equals(FQuat::Slerp(FQuat::Identity, Quarter, 0.5))));

		// A rotator is held by a struct bindable.
		const FBindableVector Rotated = MakeBound<FBindableVector>(TEXT("RotateVector_Rotator"),
			{ MakeArgument(TEXT("Rotator"), FBindableStruct(FRotator(0.0, 90.0, 0.0))),
				MakeArgument(TEXT("Vector"), FBindableVector(FVector::XAxisVector)) },
			FVector::ZeroVector);
		ASSERT_THAT(IsTrue(Rotated.GetValue(&Instance).Equals(FVector::YAxisVector, UE_KINDA_SMALL_NUMBER)));
	}

	TEST_METHOD(Transform_TransformPosition)
	{
		using namespace UE::UAF::Tests::NativeFunctionLibrary;

		const FTransform Transform(FQuat(FVector::ZAxisVector, UE_HALF_PI), FVector(10.0, 0.0, 0.0));
		const FBindableVector Position = MakeBound<FBindableVector>(TEXT("TransformPosition_Transform"),
			{ MakeArgument(TEXT("Transform"), FBindableTransform(Transform)), MakeArgument(TEXT("Position"), FBindableVector(FVector::XAxisVector)) },
			FVector::ZeroVector);
		ASSERT_THAT(IsTrue(Position.GetValue(&Instance).Equals(Transform.TransformPosition(FVector::XAxisVector))));
	}

	TEST_METHOD(RemapAndEase_TakeSeveralInputs)
	{
		using namespace UE::UAF::Tests::NativeFunctionLibrary;

		const FBindableFloat Mapped = MakeBound<FBindableFloat>(TEXT("MapRangeClamped_Float"), { MakeArgument(TEXT("Value"), FBindableFloat(5.0f)),
			MakeArgument(TEXT("InRangeA"), FBindableFloat(0.0f)), MakeArgument(TEXT("InRangeB"), FBindableFloat(10.0f)),
			MakeArgument(TEXT("OutRangeA"), FBindableFloat(100.0f)), MakeArgument(TEXT("OutRangeB"), FBindableFloat(200.0f)) }, -1.0f);
		ASSERT_THAT(IsNear(Mapped.GetValue(&Instance), 150.0f, UE_KINDA_SMALL_NUMBER));

		const FBindableFloat Eased = MakeBound<FBindableFloat>(TEXT("EaseInOut_Float"), { MakeArgument(TEXT("A"), FBindableFloat(0.0f)),
			MakeArgument(TEXT("B"), FBindableFloat(10.0f)), MakeArgument(TEXT("Alpha"), FBindableFloat(0.25f)),
			MakeArgument(TEXT("Exponent"), FBindableFloat(2.0f)) },
			-1.0f);
		ASSERT_THAT(IsNear(Eased.GetValue(&Instance), FMath::InterpEaseInOut(0.0f, 10.0f, 0.25f, 2.0f), UE_KINDA_SMALL_NUMBER));
	}

	TEST_METHOD(OverloadGroup_KeepsIdsAndOffersTheExactOverload)
	{
		using namespace UE::UAF;

		// The ids assets already store don't change.
		for (const FName Id : { FName(TEXT("Min_Float")), FName(TEXT("Min_Double")), FName(TEXT("Min_Int32")), FName(TEXT("Min_Int64")) })
		{
			const FNativeFunction* Function = FNativeFunctionRegistry::Find(Id);
			ASSERT_THAT(IsNotNull(Function));
			ASSERT_THAT(AreEqual(Function->OverloadGroup, FName(TEXT("Min"))));
			ASSERT_THAT(AreEqual(Function->Category.ToString(), FString(TEXT("Native|Math|Basic"))));
		}

		// A float bindable is offered Min's float overload, which hides the overloads it would convert from.
		TArray<const FNativeFunction*> Functions;
		UncookedOnly::NativeBindingUtils::GetFunctionsForType(FAnimNextParamType::GetType<float>(), Functions);
		ASSERT_THAT(IsTrue(Functions.Contains(FNativeFunctionRegistry::Find(TEXT("Min_Float")))));
		ASSERT_THAT(IsFalse(Functions.Contains(FNativeFunctionRegistry::Find(TEXT("Min_Double")))));
	}
};

TEST_CLASS(FRigVMNativeFunctionTests, "Animation.UAF.Functional.NativeBinding.RigVM")
{
	// Resolving a native binding with constant arguments reads nothing from the instance.
	FUAFAssetInstance Instance;

	TEST_METHOD(FloatMin_CostsLittleMoreThanNativeMin)
	{
		using namespace UE::UAF;
		using namespace UE::UAF::Tests::NativeFunctionLibrary;

		const FName RigVMId(TEXT("RigVM_MathFloatMin"));
		ASSERT_THAT(IsNotNull(FNativeFunctionRegistry::Find(RigVMId)));

		FBindableFloat NativeMin;
		NativeMin.SetConstantValue(-1.0f);
		NativeMin.SetBinding(MakeNativeBinding(TEXT("Min_Float"),
			{ MakeArgument(TEXT("A"), FBindableFloat(3.0f)), MakeArgument(TEXT("B"), FBindableFloat(2.0f)) }));
		FBindableFloat RigVMMinBindable;
		RigVMMinBindable.SetConstantValue(-1.0f);
		RigVMMinBindable.SetBinding(MakeNativeBinding(RigVMId,
			{ MakeArgument(TEXT("A"), FBindableFloat(3.0f)), MakeArgument(TEXT("B"), FBindableFloat(2.0f)) }));
		ASSERT_THAT(IsNear(RigVMMinBindable.GetValue(&Instance), 2.0f, UE_KINDA_SMALL_NUMBER));
		ASSERT_THAT(IsNear(NativeMin.GetValue(&Instance), 2.0f, UE_KINDA_SMALL_NUMBER));

		constexpr int32 Count = 200000;
		TimeResolves(NativeMin, Instance, Count / 10);
		TimeResolves(RigVMMinBindable, Instance, Count / 10);
		const double NativeSeconds = TimeResolves(NativeMin, Instance, Count);
		const double RigVMSeconds = TimeResolves(RigVMMinBindable, Instance, Count);
		UE_LOGF(LogTemp, Display, "UAF native binding cost: Native Min %.1f ns, RigVM Min %.1f ns per resolve (%.2fx).",
			NativeSeconds * 1e9 / Count, RigVMSeconds * 1e9 / Count, RigVMSeconds / NativeSeconds);
	}

	TEST_METHOD(RemapAndVectorAdd_CallTheUnits)
	{
		using namespace UE::UAF::Tests::NativeFunctionLibrary;

		const FBindableFloat Remapped = MakeBound<FBindableFloat>(TEXT("RigVM_MathFloatRemap"), { MakeArgument(TEXT("Value"), FBindableFloat(15.0f)),
			MakeArgument(TEXT("SourceMinimum"), FBindableFloat(0.0f)), MakeArgument(TEXT("SourceMaximum"), FBindableFloat(10.0f)),
			MakeArgument(TEXT("TargetMinimum"), FBindableFloat(0.0f)), MakeArgument(TEXT("TargetMaximum"), FBindableFloat(1.0f)),
			MakeArgument(TEXT("bClamp"), FBindableBool(true)) }, -1.0f);
		ASSERT_THAT(IsNear(Remapped.GetValue(&Instance), 1.0f, UE_KINDA_SMALL_NUMBER));

		const FBindableVector Sum = MakeBound<FBindableVector>(TEXT("RigVM_MathVectorAdd"),
			{ MakeArgument(TEXT("A"), FBindableVector(FVector(1.0, 2.0, 3.0))),
			MakeArgument(TEXT("B"), FBindableVector(FVector(4.0, 5.0, 6.0))) }, FVector::ZeroVector);
		ASSERT_THAT(IsTrue(Sum.GetValue(&Instance).Equals(FVector(5.0, 7.0, 9.0))));
	}

	TEST_METHOD(Template_IsAnOverloadGroupInItsCategory)
	{
		using namespace UE::UAF;

		const FNativeFunction* FloatMin = FNativeFunctionRegistry::Find(TEXT("RigVM_MathFloatMin"));
		const FNativeFunction* IntMin = FNativeFunctionRegistry::Find(TEXT("RigVM_MathIntMin"));
		ASSERT_THAT(IsNotNull(FloatMin));
		ASSERT_THAT(IsNotNull(IntMin));
		ASSERT_THAT(IsFalse(FloatMin->OverloadGroup.IsNone()));
		ASSERT_THAT(AreEqual(FloatMin->OverloadGroup, IntMin->OverloadGroup));
		ASSERT_THAT(IsTrue(FloatMin->Category.ToString().StartsWith(TEXT("RigVM|Math"))));
	}

	TEST_METHOD(StatefulUnits_AreRejected)
	{
		using namespace UE::UAF;

		// Units that keep state between calls, in members that aren't pins, can't be bound, and neither can the excluded units: a debug
		// drawing unit, and one that reads the execute context.
		for (const TCHAR* StatefulUnit : { TEXT("FRigVMFunction_AccumulateFloatAdd::Execute"), TEXT("FRigVMFunction_RandomFloat::Execute"),
			TEXT("FRigVMFunction_VisualDebugVectorNoSpace::Execute"), TEXT("FRigVMFunction_GetDeltaTime::Execute"),
			TEXT("FRigVMFunction_FramesToSeconds::Execute") })
		{
			const FRigVMFunction* Function = FRigVMRegistry::Get().FindFunction(StatefulUnit);
			ASSERT_THAT(IsNotNull(Function));
			FNativeFunction NativeFunction;
			ASSERT_THAT(IsFalse(RigVMNativeFunctions::MakeNativeFunction(*Function, NativeFunction)));
			ASSERT_THAT(IsNull(FNativeFunctionRegistry::Find(RigVMNativeFunctions::GetFunctionId(*Function))));
		}

		// What the rule registers, by the category the picker lists it in, and how much of it the picker hides, such as deprecated units.
		TMap<FString, TPair<int32, int32>> Counts;
		int32 NumRegistered = 0;
		FNativeFunctionRegistry::ForEach([&Counts, &NumRegistered](const FNativeFunction& InFunction)
		{
			if (InFunction.Id.ToString().StartsWith(TEXT("RigVM_")))
			{
				TPair<int32, int32>& CategoryCounts = Counts.FindOrAdd(InFunction.Category.ToString());
				(InFunction.bHiddenFromPicker ? CategoryCounts.Value : CategoryCounts.Key)++;
				++NumRegistered;
			}
		});
		Counts.KeySort(TLess<FString>());
		for (const TPair<FString, TPair<int32, int32>>& Category : Counts)
		{
			UE_LOGF(LogTemp, Display, "UAF RigVM functions: %ls offers %d, hides %d.", *Category.Key, Category.Value.Key, Category.Value.Value);
		}
		UE_LOGF(LogTemp, Display, "UAF RigVM functions: registers %d of %d.", NumRegistered, FRigVMRegistry::Get().GetFunctions().Num());
	}
};

TEST_CLASS(FNativeFunctionPickerTests, "Animation.UAF.Functional.NativeBinding.Picker")
{
	TEST_METHOD(HideThreadUnsafeFunctions_HidesTheObjectCategoryOnly)
	{
		using namespace UE::UAF;

		IConsoleVariable* HideThreadUnsafe = IConsoleManager::Get().FindConsoleVariable(TEXT("a.UAF.NativeBindings.HideThreadUnsafeFunctions"));
		ASSERT_THAT(IsNotNull(HideThreadUnsafe));

		// Set at the priority it already has, so the test doesn't raise it for the rest of the session.
		const bool bPreviousHideThreadUnsafe = HideThreadUnsafe->GetBool();
		ON_SCOPE_EXIT
		{
			HideThreadUnsafe->SetWithCurrentPriority(bPreviousHideThreadUnsafe);
		};

		const FNativeFunction* DataAssetProperty = FNativeFunctionRegistry::Find(TEXT("DataAssetProperty"));
		const FNativeFunction* Min = FNativeFunctionRegistry::Find(TEXT("Min_Float"));
		ASSERT_THAT(IsNotNull(DataAssetProperty));
		ASSERT_THAT(IsNotNull(Min));
		ASSERT_THAT(IsTrue(DataAssetProperty->Category.EqualTo(GetThreadUnsafeNativeFunctionCategory())));

		HideThreadUnsafe->SetWithCurrentPriority(false);
		TArray<const FNativeFunction*> Shown;
		UncookedOnly::NativeBindingUtils::GetFunctionsForType(FAnimNextParamType(), Shown);
		ASSERT_THAT(IsTrue(Shown.Contains(DataAssetProperty)));
		ASSERT_THAT(IsTrue(Shown.Contains(Min)));

		HideThreadUnsafe->SetWithCurrentPriority(true);
		TArray<const FNativeFunction*> Hidden;
		UncookedOnly::NativeBindingUtils::GetFunctionsForType(FAnimNextParamType(), Hidden);
		ASSERT_THAT(IsTrue(Hidden.Contains(Min)));
		const FString ThreadUnsafeSection = GetThreadUnsafeNativeFunctionCategory().ToString();
		for (const FNativeFunction* Function : Hidden)
		{
			ASSERT_THAT(AreNotEqual(GetNativeFunctionSection(Function->Id), ThreadUnsafeSection));
		}
	}
};

#endif // WITH_EDITOR
#endif // WITH_DEV_AUTOMATION_TESTS
