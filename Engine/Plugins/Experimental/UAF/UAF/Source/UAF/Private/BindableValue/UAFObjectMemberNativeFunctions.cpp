// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BindableValue/UAFObjectMemberNativeFunctions.h"

#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFDataAssetProperty.h"
#include "BindableValue/UAFNativeFunction.h"
#include "BindableValue/UAFObjectFieldReference.h"
#include "HAL/UnrealMemory.h"
#include "Misc/CoreDelegates.h"
#include "Param/ParamType.h"
#include "Script/UAFScriptComponent.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(UAFObjectMemberNativeFunctions)

#define LOCTEXT_NAMESPACE "UAFObjectMemberNativeFunctions"

namespace UE::UAF::ObjectMember
{
	bool IsCallableFunction(const UFunction* InFunction)
	{
		const FProperty* ReturnProperty = InFunction != nullptr ? InFunction->GetReturnProperty() : nullptr;
		return ReturnProperty != nullptr && InFunction->NumParms == 1 && FAnimNextParamType::FromProperty(ReturnProperty).IsValid();
	}

	namespace Private
	{
		static bool InvokeObjectProperty(FNativeFunctionContext& InContext)
		{
			const UObject* Object = InContext.GetInputObject(ObjectInput);
			const FUAFObjectFieldReference* Field = InContext.GetInputStruct<FUAFObjectFieldReference>(FieldInput);
			const FProperty* Property = Field != nullptr ? Field->ResolveProperty() : nullptr;
			const UClass* OwnerClass = Property != nullptr ? Property->GetOwnerClass() : nullptr;

			// Only an object of the class that declares the property, or of a subclass, has it.
			if (Object == nullptr || OwnerClass == nullptr || !Object->IsA(OwnerClass))
			{
				return false;
			}

			// The result is read in place, while the game thread can change the object.
			InContext.SetResult(Property, Property->ContainerPtrToValuePtr<void>(Object));
			return true;
		}

		static bool InvokeCallFunction(FNativeFunctionContext& InContext)
		{
			UObject* Object = InContext.GetInputObject(ObjectInput);
			const FUAFObjectFunctionReference* FunctionReference = InContext.GetInputStruct<FUAFObjectFunctionReference>(FunctionInput);
			UFunction* Function = FunctionReference != nullptr ? FunctionReference->Function.Get() : nullptr;

			// Only an object of the class that declares the function, or of a subclass, can be called with it, and a garbage one can't.
			if (!IsValid(Object) || Function == nullptr || !IsCallableFunction(Function) || !Object->IsA(Function->GetOwnerClass()))
			{
				return false;
			}

			// The whole structure, since InitializeStruct and DestroyStruct cover it, not only the parameters.
			uint8* Parameters = static_cast<uint8*>(FMemory_Alloca_Aligned(Function->GetStructureSize(), Function->GetMinAlignment()));
			Function->InitializeStruct(Parameters);
			Object->ProcessEvent(Function, Parameters);

			const FProperty* ReturnProperty = Function->GetReturnProperty();
			void* Result = InContext.EmplaceResult(ReturnProperty);
			ReturnProperty->CopyCompleteValue(Result, ReturnProperty->ContainerPtrToValuePtr<void>(Parameters));
			Function->DestroyStruct(Parameters);
			return true;
		}

#if WITH_EDITOR
		static FAnimNextParamType ResolveObjectPropertyType(const FNativeTypeContext& InContext)
		{
			const FUAFObjectFieldReference* Field = ObjectField::FindField(InContext, FieldInput);
			const FProperty* Property = Field != nullptr ? Field->ResolveProperty() : nullptr;
			return Property != nullptr && ObjectField::CanReadProperty(InContext, ObjectInput, Property)
				? FAnimNextParamType::FromProperty(Property) : FAnimNextParamType();
		}

		static FAnimNextParamType ResolveCallFunctionType(const FNativeTypeContext& InContext)
		{
			const FBindableStruct* Constant = InContext.FindConstantArgument<FBindableStruct>(FunctionInput);
			const FUAFObjectFunctionReference* FunctionReference = Constant != nullptr
				? Constant->GetConstantValue().GetPtr<const FUAFObjectFunctionReference>()
				: nullptr;
			const UFunction* Function = FunctionReference != nullptr ? FunctionReference->Function.Get() : nullptr;
			if (Function == nullptr || !IsCallableFunction(Function))
			{
				return FAnimNextParamType();
			}

			// The call is only made on objects of the class that declares the function, or of a subclass.
			const UClass* OwnerClass = Function->GetOwnerClass();
			const UClass* Class = ObjectField::ResolveClass(InContext, ObjectInput, OwnerClass);
			return Class != nullptr && Class->IsChildOf(OwnerClass) ? FAnimNextParamType::FromProperty(Function->GetReturnProperty())
				: FAnimNextParamType();
		}
#endif

		static void RegisterObjectMemberNativeFunctions()
		{
#if WITH_EDITOR
			const FAnimNextParamType ObjectType = FAnimNextParamType::GetType<TObjectPtr<UObject>>();
#endif
			{
				FNativeFunction Function;
				Function.Id = ObjectPropertyId;
				Function.Invoke = &InvokeObjectProperty;
#if WITH_EDITOR
				Function.Inputs = { { ObjectInput, ObjectType }, { FieldInput, FAnimNextParamType::GetType<FUAFObjectFieldReference>() } };

				// The field decides the type of the call, so it must be a constant the editor can read.
				Function.Inputs[1].bConstantOnly = true;
				Function.Inputs[0].Tooltip = LOCTEXT("ObjectPropertyObjectTooltip", "The object to read the property of.");
				Function.Inputs[1].Tooltip = LOCTEXT("ObjectPropertyFieldTooltip", "The property to read, and the class that has it.");
				Function.DisplayName = LOCTEXT("ObjectPropertyName", "Object Property");
				Function.Category = GetThreadUnsafeNativeFunctionCategory();
				Function.Tooltip = LOCTEXT("ObjectPropertyTooltip",
					"Reads a property of any object, on the thread the binding resolves on. The game thread can change the object meanwhile, so use it only for objects that don't change while the animation runs.");
				Function.ResolveDependentReturnType = &ResolveObjectPropertyType;
#endif
				FNativeFunctionRegistry::Register(MoveTemp(Function));
			}
			{
				FNativeFunction Function;
				Function.Id = CallFunctionId;
				Function.Invoke = &InvokeCallFunction;
#if WITH_EDITOR
				Function.Inputs = { { ObjectInput, ObjectType }, { FunctionInput, FAnimNextParamType::GetType<FUAFObjectFunctionReference>() } };

				// The function decides the type of the call, so it must be a constant the editor can read.
				Function.Inputs[1].bConstantOnly = true;
				Function.Inputs[0].Tooltip = LOCTEXT("CallFunctionObjectTooltip", "The object to call the function on.");
				Function.Inputs[1].Tooltip = LOCTEXT("CallFunctionFunctionTooltip", "The function to call, and the class that has it.");
				Function.DisplayName = LOCTEXT("CallFunctionName", "Call Function");
				Function.Category = GetThreadUnsafeNativeFunctionCategory();
				Function.Tooltip = LOCTEXT("CallFunctionTooltip",
					"Calls a function of any object whose only parameter is its return value, on the thread the binding resolves on. The function must be safe to call off the game thread.");
				Function.ResolveDependentReturnType = &ResolveCallFunctionType;
#endif
				FNativeFunctionRegistry::Register(MoveTemp(Function));
			}
		}

		static void UnregisterObjectMemberNativeFunctions()
		{
			FNativeFunctionRegistry::Unregister(ObjectPropertyId);
			FNativeFunctionRegistry::Unregister(CallFunctionId);
		}

		// Registered after the engine initializes, which commandlets reach too, and unregistered as it exits. Not while the module's statics
		// are made, which can be after a delayed registration phase, when the module's structs aren't registered yet.
		static const FDelegateHandle GRegisterObjectMemberNativeFunctions = FCoreDelegates::GetOnPostEngineInit().AddLambda([]()
		{
			RegisterObjectMemberNativeFunctions();
			FCoreDelegates::OnEnginePreExit.AddStatic(&UnregisterObjectMemberNativeFunctions);
		});
	}
}

#undef LOCTEXT_NAMESPACE
