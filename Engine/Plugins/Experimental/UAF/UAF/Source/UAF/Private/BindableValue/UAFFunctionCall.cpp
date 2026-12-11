// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BindableValue/UAFFunctionCall.h"

#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFFunctionCallPrivate.h"
#include "EngineLogs.h"
#include "Misc/MemStack.h"
#include "Misc/NotNull.h"
#include "Script/UAFScriptComponent.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(UAFFunctionCall)

namespace UE::UAF::Private
{
	// The function calls evaluating on this thread, including nested and re-entrant ones.
	struct FFunctionCallDepth
	{
		int32 Depth = 0;

		// Set when a call goes deeper than FUAFFunctionCall::MaxCallDepth, and cleared when the next outermost call starts.
		bool bAborted = false;
	};
	static thread_local FFunctionCallDepth FunctionCallDepth;

	FScopedFunctionCallDepth::FScopedFunctionCallDepth(TFunctionRef<FString()> InGetDebugName)
	{
		if (FunctionCallDepth.Depth == 0)
		{
			FunctionCallDepth.bAborted = false;
		}
		++FunctionCallDepth.Depth;

		if (FunctionCallDepth.Depth > FUAFFunctionCall::MaxCallDepth && !FunctionCallDepth.bAborted)
		{
			UE_LOGF(LogAnimation, Warning, "Calling '%ls' nests function calls more than %d deep, so every enclosing call fails.",
				*InGetDebugName(), FUAFFunctionCall::MaxCallDepth);
			FunctionCallDepth.bAborted = true;
		}
	}

	FScopedFunctionCallDepth::~FScopedFunctionCallDepth()
	{
		--FunctionCallDepth.Depth;
	}

	bool FScopedFunctionCallDepth::IsAborted()
	{
		return FunctionCallDepth.bAborted;
	}

	FFunctionCallValueStorage::~FFunctionCallValueStorage()
	{
		for (const FValue& Value : Values)
		{
			if (Value.Property != nullptr)
			{
				Value.Property->DestroyValue(Value.Memory);
			}
			else
			{
				Value.Struct->DestroyStruct(Value.Memory);
			}
		}
	}

	void* FFunctionCallValueStorage::AllocateValue(TNotNull<const FProperty*> InProperty)
	{
		void* Memory = FMemStack::Get().Alloc(InProperty->GetSize(), InProperty->GetMinAlignment());
		InProperty->InitializeValue(Memory);
		Values.Add({ InProperty, nullptr, Memory });
		return Memory;
	}

	void* FFunctionCallValueStorage::AllocateStruct(TNotNull<const UScriptStruct*> InStruct)
	{
		void* Memory = FMemStack::Get().Alloc(InStruct->GetStructureSize(), InStruct->GetMinAlignment());
		InStruct->InitializeStruct(Memory);
		Values.Add({ nullptr, InStruct, Memory });
		return Memory;
	}

	bool FResolvedArguments::Add(const FUAFFunctionArgument& InArgument, FUAFAssetInstance& InInstance, const TCHAR* InCallerName)
	{
		const FName Name = InArgument.GetName();
		const TInstancedStruct<FBindableValueBase>& Value = InArgument.GetValue();
		const UScriptStruct* BindableStruct = Value.GetScriptStruct();

		if (BindableStruct == nullptr)
		{
			if (InCallerName != nullptr)
			{
				UE_LOGF(LogAnimation, Warning, "%ls: argument '%ls' has no value.", InCallerName, *Name.ToString());
			}
			return false;
		}

		const FBindableValueBase& Bindable = Value.Get();

		// An unbound argument's value is its constant, which outlives the call and isn't written during it, so it is read in place.
		const bool bConstant = !Bindable.HasBinding();
		const auto GetConstantMemory = [&Bindable](const FProperty* InValueProperty)
		{
			return const_cast<void*>(InValueProperty->ContainerPtrToValuePtr<void>(&Bindable));
		};

		if (const FProperty* ValueProperty = FindSimpleValueProperty(BindableStruct))
		{
			void* Memory = bConstant ? GetConstantMemory(ValueProperty) : ValueStorage.AllocateValue(ValueProperty);
			if (!bConstant)
			{
				ResolveSimpleValueToMem(Bindable, ValueProperty, Memory, &InInstance);
			}
			Inputs.Add(FFunctionArg::TypedArgument(Name, ValueProperty, Memory));
			return true;
		}

		if (BindableStruct == FBindableObject::StaticStruct())
		{
			const FProperty* ValueProperty = GetConstantValueProperty<FBindableObject>();
			void* Memory = bConstant ? GetConstantMemory(ValueProperty) : ValueStorage.AllocateValue(ValueProperty);
			if (!bConstant)
			{
				CastFieldChecked<FObjectPropertyBase>(ValueProperty)->SetObjectPropertyValue(Memory,
					static_cast<const FBindableObject&>(Bindable).GetValue(&InInstance));
			}
			Inputs.Add(FFunctionArg::TypedArgument(Name, ValueProperty, Memory));
			return true;
		}

		if (BindableStruct == FBindableEnum::StaticStruct())
		{
			const FBindableEnum& EnumBindable = static_cast<const FBindableEnum&>(Bindable);
			const FProperty* ValueProperty = GetConstantValueProperty<FBindableEnum>();
			int32* Memory = static_cast<int32*>(bConstant ? GetConstantMemory(ValueProperty) : ValueStorage.AllocateValue(ValueProperty));
			if (!bConstant)
			{
				*Memory = EnumBindable.GetValue(&InInstance);
			}

			// With no enum, the value is a plain int32 and converts like one.
			if (const UEnum* Enum = EnumBindable.GetEnumClass())
			{
				Inputs.Add(FFunctionArg::EnumArgument(Name, Enum, Memory));
			}
			else
			{
				Inputs.Add(FFunctionArg::TypedArgument(Name, ValueProperty, Memory));
			}
			return true;
		}

		if (BindableStruct == FBindableStruct::StaticStruct())
		{
			const FBindableStruct& StructBindable = static_cast<const FBindableStruct&>(Bindable);
			const UScriptStruct* Struct = StructBindable.GetValueStruct();
			if (Struct == nullptr)
			{
				if (InCallerName != nullptr)
				{
					UE_LOGF(LogAnimation, Warning, "%ls: argument '%ls' has no struct type.", InCallerName, *Name.ToString());
				}
				return false;
			}

			// A constant of another struct, or none, is converted by GetValueToMem, so only a constant of Struct's layout is read in place.
			const FInstancedStruct& Constant = StructBindable.GetConstantValue();
			if (bConstant && Constant.IsValid() && Constant.GetScriptStruct()->IsChildOf(Struct))
			{
				Inputs.Add(FFunctionArg::StructArgument(Name, Struct, const_cast<uint8*>(Constant.GetMemory())));
				return true;
			}

			void* Memory = ValueStorage.AllocateStruct(Struct);
			StructBindable.GetValueToMem(&InInstance, Struct, Memory);
			Inputs.Add(FFunctionArg::StructArgument(Name, Struct, Memory));
			return true;
		}

		if (BindableStruct == FBindableContainer::StaticStruct())
		{
			const FBindableContainer& ContainerBindable = static_cast<const FBindableContainer&>(Bindable);
			const FProperty* ValueProperty = ContainerBindable.GetValueProperty();
			if (ValueProperty == nullptr)
			{
				if (InCallerName != nullptr)
				{
					UE_LOGF(LogAnimation, Warning, "%ls: argument '%ls' has no container type.", InCallerName, *Name.ToString());
				}
				return false;
			}

			void* Memory = bConstant ? const_cast<void*>(ContainerBindable.GetConstantValueMemory()) : ValueStorage.AllocateValue(ValueProperty);
			if (!bConstant)
			{
				ContainerBindable.GetValueToMem(&InInstance, Memory);
			}
			Inputs.Add(FFunctionArg::TypedArgument(Name, ValueProperty, Memory));
			return true;
		}

		if (InCallerName != nullptr)
		{
			UE_LOGF(LogAnimation, Warning, "%ls: argument '%ls' is a %ls, which function arguments don't support.", InCallerName, *Name.ToString(),
				*BindableStruct->GetName());
		}
		return false;
	}
}

bool FUAFFunctionCall::Call(FUAFAssetInstance& InArgumentInstance, FUAFScriptComponent& InScriptComponent, TArrayView<UE::UAF::FFunctionArg> InOutputs) const
{
	using namespace UE::UAF;
	using namespace UE::UAF::Private;

	const FScopedFunctionCallDepth CallDepth([this]() { return GetDebugName(); });

	// Once a call has gone too deep, every call fails until the outermost one returns.
	if (FScopedFunctionCallDepth::IsAborted())
	{
		return false;
	}

	if (Function.IsNone())
	{
		UE_LOGF(LogAnimation, Warning, "FUAFFunctionCall::Call: no function to call.");
		return false;
	}

	// Every argument is resolved before the call starts, because resolving one can call this function again, which writes its input storage.
	FResolvedArguments ResolvedArguments;
	for (const FUAFFunctionArgument& Argument : Arguments)
	{
		// An argument whose nested call went too deep has resolved to its fallback value, which must not reach the function.
		if (!ResolvedArguments.Add(Argument, InArgumentInstance, TEXT("FUAFFunctionCall::Call")) || FScopedFunctionCallDepth::IsAborted())
		{
			return false;
		}
	}

	const bool bCalled = InScriptComponent.CallFunction(FFunctionCall::MultiArgumentFunctionCall(Function, ResolvedArguments.GetInputs(), InOutputs));

	// A call nested too deep anywhere inside this one fails it too, even when the function itself ran.
	return bCalled && !FScopedFunctionCallDepth::IsAborted();
}
