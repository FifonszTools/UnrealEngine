// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS
#if WITH_EDITOR

#include "CQTest.h"
#include "NativeObjectMemberBindingTestTypes.h"

#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFNativeFunction.h"
#include "BindableValue/UAFObjectFieldReference.h"
#include "BindableValue/UAFObjectMemberNativeFunctions.h"
#include "BindableValue/UAFPropertyBinding.h"
#include "BindingPropertyUtils.h"
#include "NativeBindingUtils.h"
#include "UAFAssetInstance.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::UAF::Tests::ObjectMember
{
	template<typename BindableType>
	FUAFFunctionArgument MakeArgument(FName InName, const BindableType& InBindable)
	{
		return FUAFFunctionArgument(InName, TInstancedStruct<FBindableValueBase>::Make<BindableType>(InBindable));
	}

	// A native binding to Object Property, reading InProperty of InObject.
	FUAFPropertyBinding MakeObjectPropertyBinding(UObject* InObject, FName InProperty)
	{
		const FUAFObjectFieldReference Field(FindFProperty<FProperty>(UUAFNativeObjectMemberTestObject::StaticClass(), InProperty));

		FUAFPropertyBinding Binding;
		Binding.SourceType = EUAFBindingSourceType::Native;
		Binding.NativeCall = FUAFNativeCall(UE::UAF::ObjectMember::ObjectPropertyId,
			{ MakeArgument(UE::UAF::ObjectMember::ObjectInput, FBindableObject(InObject)), MakeArgument(UE::UAF::ObjectMember::FieldInput, FBindableStruct(Field)) });
		return Binding;
	}

	// A native binding to Call Function, calling InFunction on InObject.
	FUAFPropertyBinding MakeCallFunctionBinding(UObject* InObject, FName InFunction)
	{
		FUAFObjectFunctionReference Reference;
		Reference.Function = UUAFNativeObjectMemberTestObject::StaticClass()->FindFunctionByName(InFunction);

		FUAFPropertyBinding Binding;
		Binding.SourceType = EUAFBindingSourceType::Native;
		Binding.NativeCall = FUAFNativeCall(UE::UAF::ObjectMember::CallFunctionId,
			{ MakeArgument(UE::UAF::ObjectMember::ObjectInput, FBindableObject(InObject)), MakeArgument(UE::UAF::ObjectMember::FunctionInput, FBindableStruct(Reference)) });
		return Binding;
	}
}

TEST_CLASS(FNativeObjectMemberBindingTests, "Animation.UAF.Functional.NativeBinding")
{
	TStrongObjectPtr<UUAFNativeObjectMemberTestObject> Object;

	// Resolving a native binding with constant arguments reads nothing from the instance.
	FUAFAssetInstance Instance;

	BEFORE_EACH()
	{
		Object.Reset(NewObject<UUAFNativeObjectMemberTestObject>(GetTransientPackage(), NAME_None, RF_Transient));
		Object->Health = 3.4f;
	}

	TEST_METHOD(ObjectMember_FunctionsAreRegisteredAsThreadUnsafe)
	{
		using namespace UE::UAF;

		for (const FName Id : { ObjectMember::ObjectPropertyId, ObjectMember::CallFunctionId, FName(TEXT("DataAssetProperty")) })
		{
			const FNativeFunction* Function = FNativeFunctionRegistry::Find(Id);
			ASSERT_THAT(IsNotNull(Function));
			ASSERT_THAT(AreEqual(Function->Category.ToString(), FString(TEXT("Object (Thread Unsafe)"))));
		}
	}

	TEST_METHOD(ObjectProperty_ReadsAnyObject)
	{
		using namespace UE::UAF::Tests::ObjectMember;

		FBindableFloat Health;
		Health.SetConstantValue(-1.0f);
		Health.SetBinding(MakeObjectPropertyBinding(Object.Get(), TEXT("Health")));
		ASSERT_THAT(IsNear(Health.GetValue(&Instance), 3.4f, UE_KINDA_SMALL_NUMBER));
		ASSERT_THAT(IsTrue(UE::UAF::UncookedOnly::BindingPropertyUtils::Validation::GetBindingValueType(*Health.GetBinding())
			== FAnimNextParamType::GetType<float>()));
	}

	TEST_METHOD(ObjectMember_ReadsOnlyObjectsOfTheClassThatDeclaresTheMember)
	{
		using namespace UE::UAF::Tests::ObjectMember;

		// A subclass's object has the members its base class declares, including a member of a struct property.
		const TStrongObjectPtr<UUAFNativeObjectMemberDerivedTestObject> Derived(NewObject<UUAFNativeObjectMemberDerivedTestObject>(GetTransientPackage(),
			NAME_None, RF_Transient));
		Derived->Health = 5.6f;
		Derived->Location = FVector(0.0, 8.0, 0.0);

		FBindableFloat Health;
		Health.SetConstantValue(-1.0f);
		Health.SetBinding(MakeObjectPropertyBinding(Derived.Get(), TEXT("Health")));
		ASSERT_THAT(IsNear(Health.GetValue(&Instance), 5.6f, UE_KINDA_SMALL_NUMBER));

		FUAFPropertyBinding LocationYBinding = MakeObjectPropertyBinding(Derived.Get(), TEXT("Location"));
		ASSERT_THAT(IsTrue(UE::UAF::UncookedOnly::NativeBindingUtils::SetMemberPath(LocationYBinding, { TEXT("Y") })));
		FBindableDouble LocationY;
		LocationY.SetConstantValue(-1.0);
		LocationY.SetBinding(MoveTemp(LocationYBinding));
		ASSERT_THAT(IsNear(LocationY.GetValue(&Instance), 8.0, UE_DOUBLE_KINDA_SMALL_NUMBER));

		FBindableFloat DoubleHealth;
		DoubleHealth.SetConstantValue(-1.0f);
		DoubleHealth.SetBinding(MakeCallFunctionBinding(Derived.Get(), TEXT("GetDoubleHealth")));
		ASSERT_THAT(IsNear(DoubleHealth.GetValue(&Instance), 11.2f, UE_KINDA_SMALL_NUMBER));

		// An unrelated class's members of the same names aren't read or called, so the bindables use their constants.
		const TStrongObjectPtr<UUAFNativeObjectMemberOtherTestObject> Other(NewObject<UUAFNativeObjectMemberOtherTestObject>(GetTransientPackage(),
			NAME_None, RF_Transient));
		Other->Health = 4.0f;

		FBindableFloat OtherHealth;
		OtherHealth.SetConstantValue(-1.0f);
		OtherHealth.SetBinding(MakeObjectPropertyBinding(Other.Get(), TEXT("Health")));
		ASSERT_THAT(IsNear(OtherHealth.GetValue(&Instance), -1.0f, UE_KINDA_SMALL_NUMBER));

		FBindableFloat OtherDoubleHealth;
		OtherDoubleHealth.SetConstantValue(-1.0f);
		OtherDoubleHealth.SetBinding(MakeCallFunctionBinding(Other.Get(), TEXT("GetDoubleHealth")));
		ASSERT_THAT(IsNear(OtherDoubleHealth.GetValue(&Instance), -1.0f, UE_KINDA_SMALL_NUMBER));
	}

	TEST_METHOD(CallFunction_ReadsTheReturnValue)
	{
		using namespace UE::UAF::Tests::ObjectMember;

		FBindableFloat DoubleHealth;
		DoubleHealth.SetConstantValue(-1.0f);
		DoubleHealth.SetBinding(MakeCallFunctionBinding(Object.Get(), TEXT("GetDoubleHealth")));
		ASSERT_THAT(IsNear(DoubleHealth.GetValue(&Instance), 6.8f, UE_KINDA_SMALL_NUMBER));

		// The return value converts to the bindable's type, as a function binding's does.
		FBindableDouble Rounded;
		Rounded.SetConstantValue(-1.0);
		Rounded.SetBinding(MakeCallFunctionBinding(Object.Get(), TEXT("GetRounded")));
		ASSERT_THAT(IsNear(Rounded.GetValue(&Instance), 3.0, UE_DOUBLE_KINDA_SMALL_NUMBER));

		ASSERT_THAT(IsTrue(UE::UAF::UncookedOnly::BindingPropertyUtils::Validation::GetBindingValueType(*DoubleHealth.GetBinding())
			== FAnimNextParamType::GetType<float>()));
	}

	TEST_METHOD(CallFunction_FallsBackToTheConstant)
	{
		using namespace UE::UAF;
		using namespace UE::UAF::Tests::ObjectMember;
		using namespace UE::UAF::UncookedOnly;

		// A function that takes a parameter.
		FBindableFloat Scaled;
		Scaled.SetConstantValue(-1.0f);
		Scaled.SetBinding(MakeCallFunctionBinding(Object.Get(), TEXT("Scale")));
		ASSERT_THAT(IsNear(Scaled.GetValue(&Instance), -1.0f, UE_KINDA_SMALL_NUMBER));
		ASSERT_THAT(AreEqual(BindingPropertyUtils::Validation::ValidatePropertyBinding(*Scaled.GetBinding(), FAnimNextParamType::GetType<float>(), nullptr),
			EBindingValidationResult::NativeReturnTypeUnresolved));

		// A function the object doesn't have.
		FBindableFloat Missing;
		Missing.SetConstantValue(-2.0f);
		Missing.SetBinding(MakeCallFunctionBinding(Object.Get(), TEXT("NoSuchFunction")));
		ASSERT_THAT(IsNear(Missing.GetValue(&Instance), -2.0f, UE_KINDA_SMALL_NUMBER));

		// No object.
		FBindableFloat NoObject;
		NoObject.SetConstantValue(-3.0f);
		NoObject.SetBinding(MakeCallFunctionBinding(nullptr, TEXT("GetDoubleHealth")));
		ASSERT_THAT(IsNear(NoObject.GetValue(&Instance), -3.0f, UE_KINDA_SMALL_NUMBER));
	}

	TEST_METHOD(CallFunction_CallableFunctionsHaveOnlyAReturnValue)
	{
		using namespace UE::UAF;

		const UClass* Class = UUAFNativeObjectMemberTestObject::StaticClass();
		ASSERT_THAT(IsTrue(ObjectMember::IsCallableFunction(Class->FindFunctionByName(TEXT("GetDoubleHealth")))));
		ASSERT_THAT(IsFalse(ObjectMember::IsCallableFunction(Class->FindFunctionByName(TEXT("Scale")))));
		ASSERT_THAT(IsFalse(ObjectMember::IsCallableFunction(nullptr)));
	}
};

#endif // WITH_EDITOR
#endif // WITH_DEV_AUTOMATION_TESTS
