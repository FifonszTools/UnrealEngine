// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NativeBindingUtils.h"

#include "Algo/Compare.h"
#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFNativeFunction.h"
#include "BindableValue/UAFPropertyBinding.h"
#include "BindingPropertyUtils.h"
#include "Containers/Set.h"
#include "HAL/IConsoleManager.h"
#include "Param/ParamCompatibility.h"
#include "Param/ParamUtils.h"
#include "PropertyBindingPath.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"

namespace UE::UAF::UncookedOnly
{
	namespace Private
	{
		static TAutoConsoleVariable<bool> CVarHideThreadUnsafeFunctions(
			TEXT("a.UAF.NativeBindings.HideThreadUnsafeFunctions"),
			false,
			TEXT("Hide the native functions in the Object (Thread Unsafe) category from the binding picker. ")
			TEXT("Existing bindings to them still work."));

		// The class of an object type, or null for any other type.
		static const UClass* GetObjectClass(const FAnimNextParamType& InType)
		{
			return InType.GetValueType() == EPropertyBagPropertyType::Object ? Cast<UClass>(InType.GetValueTypeObject()) : nullptr;
		}

		// Whether a value of InArgumentType can be passed to an input of InInputType.
		// An object passes when its type is the input's class, or a class derived from it or that it derives from, such as a plain object
		// for a data asset input, since a native function checks the object's class when it runs and gives no result for another.
		static bool IsArgumentTypeValid(const FAnimNextParamType& InArgumentType, const FAnimNextParamType& InInputType)
		{
			if (InArgumentType == InInputType)
			{
				return true;
			}

			const UClass* ArgumentClass = GetObjectClass(InArgumentType);
			const UClass* InputClass = GetObjectClass(InInputType);
			return ArgumentClass != nullptr && InputClass != nullptr
				&& InArgumentType.GetContainerType() == InInputType.GetContainerType()
				&& (ArgumentClass->IsChildOf(InputClass) || InputClass->IsChildOf(ArgumentClass));
		}

		static FAnimNextParamType GetReturnType(const FNativeFunction& InFunction, TConstArrayView<FUAFFunctionArgument> InArguments)
		{
			if (!InFunction.ResolveDependentReturnType)
			{
				return InFunction.ReturnType;
			}

			const auto GetArgumentType = [](const FUAFFunctionArgument& InArgument) { return NativeBindingUtils::GetArgumentType(InArgument); };
			const FNativeTypeContext Context{ InArguments, GetArgumentType };
			return InFunction.ResolveDependentReturnType(Context);
		}

		static const UStruct* GetMemberOwner(const FAnimNextParamType& InType)
		{
			if (InType.GetContainerType() != EPropertyBagContainerType::None)
			{
				return nullptr;
			}

			switch (InType.GetValueType())
			{
			case EPropertyBagPropertyType::Struct:
			case EPropertyBagPropertyType::Object:
				return Cast<UStruct>(InType.GetValueTypeObject());
			default:
				return nullptr;
			}
		}

		// Whether InStruct, or a struct member of it, has a member a bindable of InTargetType can bind to.
		static bool HasBindableMember(const UStruct* InStruct, const FAnimNextParamType& InTargetType, int32 InDepth = 0)
		{
			// Deep enough for the structs functions return. Containers aren't followed, and a struct can't hold itself by value,
			// so this only cuts off members nested deeper than a binding usually reaches.
			constexpr int32 MaxMemberDepth = 4;
			if (InDepth >= MaxMemberDepth)
			{
				return false;
			}

			for (TFieldIterator<FProperty> It(InStruct); It; ++It)
			{
				const FProperty* Member = *It;
				if (Member->HasAnyPropertyFlags(CPF_EditorOnly | CPF_Deprecated))
				{
					continue;
				}

				if (NativeBindingUtils::CanBindToType(FAnimNextParamType::FromProperty(Member), InTargetType))
				{
					return true;
				}

				const FStructProperty* StructMember = CastField<FStructProperty>(Member);
				if (StructMember != nullptr && HasBindableMember(StructMember->Struct, InTargetType, InDepth + 1))
				{
					return true;
				}
			}
			return false;
		}
	}

	FAnimNextParamType NativeBindingUtils::GetArgumentType(const FUAFFunctionArgument& InArgument)
	{
		const FBindableValueBase* Bindable = InArgument.GetValue().GetPtr();
		if (Bindable == nullptr)
		{
			return FAnimNextParamType();
		}

		if (const FUAFPropertyBinding* Binding = Bindable->GetBinding())
		{
			return BindingPropertyUtils::Validation::GetBindingValueType(*Binding);
		}

		return FBindableValueBase::GetBindableValueType(InArgument.GetValue());
	}

	TArray<FUAFFunctionArgument> NativeBindingUtils::MakeDefaultArguments(const FNativeFunction& InFunction)
	{
		TArray<FUAFFunctionArgument> Arguments;
		Arguments.Reserve(InFunction.Inputs.Num());
		for (const FNativeFunctionInput& Input : InFunction.Inputs)
		{
			Arguments.Emplace(Input.Name, FBindableValueBase::MakeBindableForType(Input.Type, Input.DefaultValue));
		}
		return Arguments;
	}

	bool NativeBindingUtils::RegenerateArguments(FUAFNativeCall& InOutCall)
	{
		const FNativeFunction* Function = FNativeFunctionRegistry::Find(InOutCall.GetFunctionId());
		if (Function == nullptr)
		{
			return false;
		}

		TArray<FUAFFunctionArgument> NewArguments = MakeDefaultArguments(*Function);
		for (FUAFFunctionArgument& NewArgument : NewArguments)
		{
			const FUAFFunctionArgument* OldArgument = InOutCall.GetArguments().FindByPredicate([&NewArgument](const FUAFFunctionArgument& InOld)
			{
				return InOld.GetName() == NewArgument.GetName();
			});

			if (OldArgument == nullptr || OldArgument->GetValue().GetScriptStruct() != NewArgument.GetValue().GetScriptStruct())
			{
				continue;
			}

			// A bound argument for an input that takes only a constant is what makes the call invalid, so it isn't kept.
			const FNativeFunctionInput* Input = Function->FindInput(NewArgument.GetName());
			const FBindableValueBase* OldBindable = OldArgument->GetValue().GetPtr();
			const bool bBoundConstant = Input != nullptr && Input->bConstantOnly && OldBindable != nullptr && OldBindable->HasBinding();
			const FAnimNextParamType OldType = FBindableValueBase::GetBindableValueType(OldArgument->GetValue());
			if (!bBoundConstant && OldType == FBindableValueBase::GetBindableValueType(NewArgument.GetValue()))
			{
				NewArgument = *OldArgument;
			}
		}

		if (Algo::Compare(NewArguments, InOutCall.GetArguments()))
		{
			return false;
		}

		InOutCall = FUAFNativeCall(InOutCall.GetFunctionId(), MoveTemp(NewArguments));
		return true;
	}

	EBindingValidationResult NativeBindingUtils::ValidateCall(const FUAFNativeCall& InCall, FAnimNextParamType* OutReturnType)
	{
		const FNativeFunction* Function = FNativeFunctionRegistry::Find(InCall.GetFunctionId());
		if (Function == nullptr)
		{
			return EBindingValidationResult::NativeFunctionNotFound;
		}

		// One argument per input, in the inputs' order, so the editor shows them in that order.
		const TConstArrayView<FUAFFunctionArgument> Arguments = InCall.GetArguments();
		if (Arguments.Num() != Function->Inputs.Num())
		{
			return EBindingValidationResult::FunctionArgumentsInvalid;
		}

		for (int32 Index = 0; Index < Arguments.Num(); ++Index)
		{
			const FUAFFunctionArgument& Argument = Arguments[Index];
			const FNativeFunctionInput& Input = Function->Inputs[Index];
			const FBindableValueBase* Bindable = Argument.GetValue().GetPtr();
			if (Argument.GetName() != Input.Name || Bindable == nullptr
				|| !Private::IsArgumentTypeValid(FBindableValueBase::GetBindableValueType(Argument.GetValue()), Input.Type)
				|| (Input.bConstantOnly && Bindable->HasBinding()))
			{
				return EBindingValidationResult::FunctionArgumentsInvalid;
			}
		}

		const FAnimNextParamType ReturnType = Private::GetReturnType(*Function, Arguments);
		if (OutReturnType != nullptr)
		{
			*OutReturnType = ReturnType;
		}

		return ReturnType.IsValid() ? EBindingValidationResult::Valid : EBindingValidationResult::NativeReturnTypeUnresolved;
	}

	FAnimNextParamType NativeBindingUtils::GetMemberType(const FAnimNextParamType& InType, const FPropertyBindingPath& InMemberPath)
	{
		if (InMemberPath.NumSegments() == 0)
		{
			return InType;
		}

		const UStruct* Owner = Private::GetMemberOwner(InType);
		TArray<FPropertyBindingPathIndirection> Indirections;
		if (Owner == nullptr || !InMemberPath.ResolveIndirections(Owner, Indirections) || Indirections.IsEmpty())
		{
			return FAnimNextParamType();
		}

		// A cooked game has no editor-only member, so a path through one only resolves in the editor.
		for (const FPropertyBindingPathIndirection& Indirection : Indirections)
		{
			if (Indirection.GetProperty() == nullptr || Indirection.GetProperty()->HasAnyPropertyFlags(CPF_EditorOnly))
			{
				return FAnimNextParamType();
			}
		}

		return FAnimNextParamType::FromProperty(Indirections.Last().GetProperty());
	}

	bool NativeBindingUtils::SetArgument(FUAFNativeCall& InOutCall, FName InArgumentName, TInstancedStruct<FBindableValueBase> InValue)
	{
		TArray<FUAFFunctionArgument> Arguments(InOutCall.GetArguments());
		FUAFFunctionArgument* Argument = Arguments.FindByPredicate([InArgumentName](const FUAFFunctionArgument& InArgument)
		{
			return InArgument.GetName() == InArgumentName;
		});
		if (Argument == nullptr)
		{
			return false;
		}

		*Argument = FUAFFunctionArgument(InArgumentName, MoveTemp(InValue));
		InOutCall = FUAFNativeCall(InOutCall.GetFunctionId(), MoveTemp(Arguments));
		return true;
	}

	bool NativeBindingUtils::SetMemberPath(FUAFPropertyBinding& InOutBinding, TConstArrayView<FName> InMemberPath)
	{
		InOutBinding.SubPropertyPath = FPropertyBindingPath();
		for (const FName Segment : InMemberPath)
		{
			InOutBinding.SubPropertyPath.AddPathSegment(Segment);
		}
		InOutBinding.NativeMemberPath.Reset();

		FAnimNextParamType ReturnType;
		ValidateCall(InOutBinding.NativeCall, &ReturnType);
		const UStruct* Owner = Private::GetMemberOwner(ReturnType);

		// Each member is found in the type of the one before: a struct's members, or the properties of an object's class.
		TArray<FUAFObjectFieldReference> MemberPath;
		for (const FName Segment : InMemberPath)
		{
			FProperty* Member = Owner != nullptr ? FindFProperty<FProperty>(Owner, Segment) : nullptr;
			if (Member == nullptr)
			{
				return false;
			}
			MemberPath.Emplace(Member);

			const FStructProperty* StructMember = CastField<FStructProperty>(Member);
			const FObjectPropertyBase* ObjectMember = CastField<FObjectPropertyBase>(Member);
			Owner = StructMember != nullptr ? static_cast<const UStruct*>(StructMember->Struct)
				: (ObjectMember != nullptr ? ObjectMember->PropertyClass.Get() : nullptr);
		}

		InOutBinding.NativeMemberPath = MoveTemp(MemberPath);
		return true;
	}

	bool NativeBindingUtils::IsMemberPathResolved(const FUAFPropertyBinding& InBinding)
	{
		const TConstArrayView<FPropertyBindingPathSegment> Segments = InBinding.SubPropertyPath.GetSegments();
		if (Segments.Num() != InBinding.NativeMemberPath.Num())
		{
			return false;
		}

		for (int32 Index = 0; Index < Segments.Num(); ++Index)
		{
			const FProperty* Member = InBinding.NativeMemberPath[Index].ResolveProperty();
			if (Member == nullptr || Member->GetFName() != Segments[Index].GetName() || Segments[Index].GetArrayIndex() != INDEX_NONE)
			{
				return false;
			}
		}
		return true;
	}

	bool NativeBindingUtils::CanBindToType(const FAnimNextParamType& InSourceType, const FAnimNextParamType& InTargetType)
	{
		return !InTargetType.IsValid()
			|| (InSourceType.IsValid() && FParamUtils::GetCompatibility(InTargetType, InSourceType).IsCompatibleWithDataLoss());
	}

	void NativeBindingUtils::GetFunctionsForType(const FAnimNextParamType& InTargetType, TArray<const FNativeFunction*>& OutFunctions)
	{
		// The groups with an overload whose return type is exactly the target type.
		TSet<FName> GroupsWithExactOverload;

		const int32 FirstFunction = OutFunctions.Num();
		const FString HiddenSection = Private::CVarHideThreadUnsafeFunctions.GetValueOnGameThread()
			? GetThreadUnsafeNativeFunctionCategory().ToString() : FString();
		FNativeFunctionRegistry::ForEach([&InTargetType, &OutFunctions, &GroupsWithExactOverload, &HiddenSection](const FNativeFunction& InFunction)
		{
			if (InFunction.bHiddenFromPicker || (!HiddenSection.IsEmpty() && GetNativeFunctionSection(InFunction.Id) == HiddenSection))
			{
				return;
			}

			// The type depends on arguments that aren't set until the function is picked.
			if (InFunction.ResolveDependentReturnType)
			{
				OutFunctions.Add(&InFunction);
				return;
			}

			const bool bExact = InTargetType.IsValid() && FParamUtils::GetCompatibility(InTargetType, InFunction.ReturnType).IsEqual();
			if (bExact && !InFunction.OverloadGroup.IsNone())
			{
				GroupsWithExactOverload.Add(InFunction.OverloadGroup);
			}

			const UStruct* Struct = Private::GetMemberOwner(InFunction.ReturnType);
			if (CanBindToType(InFunction.ReturnType, InTargetType) || (Struct != nullptr && Private::HasBindableMember(Struct, InTargetType)))
			{
				OutFunctions.Add(&InFunction);
			}
		});

		// An exact overload is the one the target wants, so the group's converting overloads would only add noise.
		for (int32 Index = OutFunctions.Num() - 1; Index >= FirstFunction; --Index)
		{
			const FNativeFunction& Function = *OutFunctions[Index];
			if (GroupsWithExactOverload.Contains(Function.OverloadGroup) && !FParamUtils::GetCompatibility(InTargetType,
				Function.ReturnType).IsEqual())
			{
				OutFunctions.RemoveAt(Index);
			}
		}
	}

	FText NativeBindingUtils::GetDisplayName(const FNativeFunction& InFunction)
	{
		const FText DisplayName = InFunction.DisplayName.IsEmpty() ? FText::FromName(InFunction.Id) : InFunction.DisplayName;
		return InFunction.OverloadGroup.IsNone()
			? DisplayName
			: FText::Format(INVTEXT("{0} ({1})"), DisplayName, FText::FromString(InFunction.ReturnType.ToString()));
	}
}
