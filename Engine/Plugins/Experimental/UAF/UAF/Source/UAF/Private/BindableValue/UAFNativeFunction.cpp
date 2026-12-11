// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BindableValue/UAFNativeFunction.h"

#include "BindableValue/UAFBindableTypes.h"
#include "BindableValue/UAFFunctionCallPrivate.h"
#include "BindableValue/UAFObjectFieldReference.h"
#include "EngineLogs.h"
#include "Script/UAFRigVMComponent.h"
#include "Script/UAFScriptComponent.h"
#if DO_CHECK
#include "Containers/Set.h"
#include "HAL/CriticalSection.h"
#include "Misc/ScopeLock.h"
#endif
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(UAFNativeFunction)

namespace UE::UAF::Private
{
#if DO_CHECK
	// What a native call can warn about, once for each function.
	enum class ENativeWarning : int32
	{
		Unregistered = 1,
		Argument,
		MissingMember,
		Conversion,
	};

	// Logs a warning once for each function and kind, so a binding that fails on every evaluation doesn't flood the log.
	// A warning already logged costs one lookup in a set this thread keeps, and InGetMessage only runs when the warning is logged.
	static void WarnOnce(FName InFunctionId, ENativeWarning InKind, TFunctionRef<FString()> InGetMessage)
	{
		const TTuple<FName, int32> Key(InFunctionId, static_cast<int32>(InKind));
		static thread_local TSet<TTuple<FName, int32>> WarnedOnThisThread;
		if (WarnedOnThisThread.Contains(Key))
		{
			return;
		}
		WarnedOnThisThread.Add(Key);

		static FCriticalSection WarnedLock;
		static TSet<TTuple<FName, int32>> Warned;
		bool bAlreadyWarned = false;
		{
			FScopeLock Lock(&WarnedLock);
			Warned.Add(Key, &bAlreadyWarned);
		}

		if (!bAlreadyWarned)
		{
			UE_LOGF(LogAnimation, Warning, "%ls", *InGetMessage());
		}
	}

	// Warns once about a native call that failed. Builds without checks compile none of it, including the message, and the call still
	// returns false, so the bindable uses its constant.
#define UAF_NATIVE_WARN_ONCE(FunctionId, Kind, ...) WarnOnce(FunctionId, ENativeWarning::Kind, __VA_ARGS__)
#else
#define UAF_NATIVE_WARN_ONCE(FunctionId, Kind, ...)
#endif

	// Follows InPath from a value of InProperty, or of InStruct when InProperty is null, at InMemory, one member for each step.
	// A struct value is followed into its members and an object value into the object's properties.
	// Returns false when the value is neither, a step doesn't resolve or the value doesn't have its member, or an object is null.
	// bOutObjectWithoutMember tells a null object, or an object of a class without the member, which are values the call can give,
	// from a path that doesn't fit the call.
	static bool ResolveNativeMemberPath(TConstArrayView<FUAFObjectFieldReference> InPath, const FProperty* InProperty, const UScriptStruct* InStruct,
		const void* InMemory, const FProperty*& OutLeafProperty, const void*& OutLeafMemory, bool& bOutObjectWithoutMember)
	{
		bOutObjectWithoutMember = false;
		const FProperty* Property = InProperty;
		const void* Memory = InMemory;
		for (const FUAFObjectFieldReference& Step : InPath)
		{
			const FProperty* Member = Step.ResolveProperty();
			if (Member == nullptr)
			{
				return false;
			}

			const void* Container = nullptr;
			const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
			const UStruct* Struct = Property == nullptr ? InStruct : (StructProperty != nullptr ? StructProperty->Struct.Get() : nullptr);
			if (Struct != nullptr)
			{
				if (!Struct->IsChildOf(Member->GetOwnerStruct()))
				{
					return false;
				}
				Container = Memory;
			}
			else if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
			{
				// Only an object of the class that declares the member, or of a subclass, has it.
				const UObject* Object = ObjectProperty->GetObjectPropertyValue(Memory);
				const UClass* OwnerClass = Member->GetOwnerClass();
				if (Object == nullptr || OwnerClass == nullptr || !Object->IsA(OwnerClass))
				{
					bOutObjectWithoutMember = Object == nullptr || OwnerClass != nullptr;
					return false;
				}
				Container = Object;
			}
			else
			{
				return false;
			}

			Property = Member;
			Memory = Member->ContainerPtrToValuePtr<void>(Container);
		}

		OutLeafProperty = Property;
		OutLeafMemory = Memory;
		return Property != nullptr;
	}
}

bool FUAFNativeCall::Call(FUAFAssetInstance& InInstance, TConstArrayView<FUAFObjectFieldReference> InMemberPath,
	const UE::UAF::FFunctionArg& InOutput) const
{
	using namespace UE::UAF;
	using namespace UE::UAF::Private;

	const FNativeFunction* Function = FNativeFunctionRegistry::Find(FunctionId);
	if (Function == nullptr)
	{
		// Validation reports it too, so one warning is enough.
		UAF_NATIVE_WARN_ONCE(FunctionId, Unregistered, [this]()
		{
			return FString::Printf(TEXT("FUAFNativeCall::Call: no native function is registered as '%s'."), *FunctionId.ToString());
		});
		return false;
	}

	const FScopedFunctionCallDepth CallDepth([this]() { return FunctionId.ToString(); });
	if (FScopedFunctionCallDepth::IsAborted())
	{
		return false;
	}

	// Every argument is resolved before the call starts, as for a RigVM function call.
	FResolvedArguments ResolvedArguments;
	for (const FUAFFunctionArgument& Argument : Arguments)
	{
		// The argument is checked quietly, so a bad argument is reported once rather than on every evaluation.
		if (!ResolvedArguments.Add(Argument, InInstance, nullptr))
		{
			UAF_NATIVE_WARN_ONCE(FunctionId, Argument, [this, &Argument]()
			{
				return FString::Printf(TEXT("FUAFNativeCall::Call: '%s' can't resolve its argument '%s'."), *FunctionId.ToString(),
					*Argument.GetName().ToString());
			});
			return false;
		}
		if (FScopedFunctionCallDepth::IsAborted())
		{
			return false;
		}
	}

	// Declared after the arguments, so it is destroyed before them and its mark is released first.
	FFunctionCallValueStorage ResultStorage;
	FNativeFunctionContext Context(ResolvedArguments.GetInputs(), ResultStorage);
	if (!Function->Invoke(Context) || !Context.HasResult() || FScopedFunctionCallDepth::IsAborted())
	{
		return false;
	}

	const FProperty* Property = Context.GetResultProperty();
	const UScriptStruct* Struct = Context.GetResultStruct();
	const void* Memory = Context.GetResultMemory();
	if (!InMemberPath.IsEmpty())
	{
		const FProperty* LeafProperty = nullptr;
		const void* LeafMemory = nullptr;
		bool bObjectWithoutMember = false;
		if (!ResolveNativeMemberPath(InMemberPath, Property, Struct, Memory, LeafProperty, LeafMemory, bObjectWithoutMember))
		{
			// An object without the member, such as a null one, is a value the call can give, which isn't a mistake in the binding.
			if (!bObjectWithoutMember)
			{
				UAF_NATIVE_WARN_ONCE(FunctionId, MissingMember, [this, InMemberPath]()
				{
					TArray<FString> Steps;
					for (const FUAFObjectFieldReference& Step : InMemberPath)
					{
						Steps.Add(Step.Property.ToString());
					}
					return FString::Printf(TEXT("FUAFNativeCall::Call: '%s' has no member '%s' to read."), *FunctionId.ToString(),
						*FString::Join(Steps, TEXT(", ")));
				});
			}
			return false;
		}
		Property = LeafProperty;
		Struct = nullptr;
		Memory = LeafMemory;
	}

	// A struct result with no property is copied as the struct the output takes, which it must be or derive from.
	if (Property == nullptr)
	{
		const FStructProperty* OutputStructProperty = CastField<FStructProperty>(InOutput.Property);
		const UScriptStruct* OutputStruct = InOutput.Struct != nullptr
			? InOutput.Struct
			: (OutputStructProperty != nullptr ? OutputStructProperty->Struct.Get() : nullptr);
		if (OutputStruct == nullptr || Struct == nullptr || !Struct->IsChildOf(OutputStruct))
		{
			return false;
		}
		OutputStruct->CopyScriptStruct(InOutput.Memory, Memory);
		return true;
	}

	// An enum output only takes a value of its own enum, as a variable binding's does.
	if (InOutput.Enum != nullptr)
	{
		const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property);
		const FByteProperty* ByteProperty = CastField<FByteProperty>(Property);
		const UEnum* ResultEnum = EnumProperty != nullptr ? EnumProperty->GetEnum() : (ByteProperty != nullptr ? ByteProperty->Enum.Get() : nullptr);
		if (ResultEnum != InOutput.Enum)
		{
			return false;
		}
	}

	constexpr bool bWarn = false;
	if (!FUAFRigVMComponent::CopyOutputArgument(InOutput, Property, Memory, bWarn))
	{
		UAF_NATIVE_WARN_ONCE(FunctionId, Conversion, [this, Property, &InOutput]()
		{
			return FString::Printf(TEXT("FUAFNativeCall::Call: '%s' gives a %s, which can't convert to %s."), *FunctionId.ToString(),
				*Property->GetClass()->GetName(), InOutput.Property != nullptr ? *InOutput.Property->GetClass()->GetName() : TEXT("the bound type"));
		});
		return false;
	}
	return true;
}

namespace UE::UAF
{
	const FFunctionArg* FNativeFunctionContext::FindInput(FName InName) const
	{
		return Inputs.FindByPredicate([InName](const FFunctionArg& InInput)
		{
			return InInput.Name == InName;
		});
	}

	const void* FNativeFunctionContext::GetInputStructMemory(FName InName, TNotNull<const UScriptStruct*> InStruct) const
	{
		// A struct input has its struct, or a struct property, such as an FVector's, when a simple bindable holds it.
		const FFunctionArg* Input = FindInput(InName);
		const FStructProperty* StructProperty = Input != nullptr ? CastField<FStructProperty>(Input->Property) : nullptr;
		const UScriptStruct* Struct = Input == nullptr ? nullptr
			: (Input->Struct != nullptr ? Input->Struct : (StructProperty != nullptr ? StructProperty->Struct.Get() : nullptr));
		return Struct != nullptr && Struct->IsChildOf(InStruct) ? Input->Memory : nullptr;
	}

	const void* FNativeFunctionContext::GetInputValueMemory(FName InName, TNotNull<const FProperty*> InProperty) const
	{
		const FFunctionArg* Input = FindInput(InName);
		return Input != nullptr && Input->Property != nullptr && Input->Property->SameType(InProperty) ? Input->Memory : nullptr;
	}

	UObject* FNativeFunctionContext::GetInputObject(FName InName) const
	{
		const FFunctionArg* Input = FindInput(InName);
		const FObjectPropertyBase* ObjectProperty = Input != nullptr ? CastField<FObjectPropertyBase>(Input->Property) : nullptr;
		return ObjectProperty != nullptr ? ObjectProperty->GetObjectPropertyValue(Input->Memory) : nullptr;
	}

	void FNativeFunctionContext::SetResult(TNotNull<const FProperty*> InProperty, const void* InMemory)
	{
		ResultProperty = InProperty;
		ResultStruct = nullptr;
		ResultMemory = InMemory;
	}

	void FNativeFunctionContext::SetStructResult(TNotNull<const UScriptStruct*> InStruct, const void* InMemory)
	{
		ResultProperty = nullptr;
		ResultStruct = InStruct;
		ResultMemory = InMemory;
	}

	void* FNativeFunctionContext::EmplaceResult(TNotNull<const FProperty*> InProperty)
	{
		void* Memory = ValueStorage.AllocateValue(InProperty);
		SetResult(InProperty, Memory);
		return Memory;
	}

	void* FNativeFunctionContext::EmplaceResultOfType(const FProperty* InSimpleProperty, const FAnimNextParamType& InType)
	{
		if (InSimpleProperty != nullptr)
		{
			void* Memory = ValueStorage.AllocateValue(InSimpleProperty);
			SetResult(InSimpleProperty, Memory);
			return Memory;
		}

		const bool bIsStruct = InType.GetValueType() == EPropertyBagPropertyType::Struct
			&& InType.GetContainerType() == EPropertyBagContainerType::None;
		const UScriptStruct* Struct = bIsStruct ? Cast<UScriptStruct>(InType.GetValueTypeObject()) : nullptr;

		// EmplaceResult checks the type when it compiles, so only a corrupt type gets here.
		checkf(Struct != nullptr, TEXT("FNativeFunctionContext::EmplaceResult: %s is neither a simple bindable type nor a struct."),
			*InType.ToString());

		void* Memory = ValueStorage.AllocateStruct(Struct);
		SetStructResult(Struct, Memory);
		return Memory;
	}

#if WITH_EDITOR
	const FUAFFunctionArgument* FNativeTypeContext::FindArgument(FName InName) const
	{
		return Arguments.FindByPredicate([InName](const FUAFFunctionArgument& InArgument)
		{
			return InArgument.GetName() == InName;
		});
	}
#endif

#if WITH_EDITOR
	const FNativeFunctionInput* FNativeFunction::FindInput(FName InName) const
	{
		return Inputs.FindByPredicate([InName](const FNativeFunctionInput& InInput)
		{
			return InInput.Name == InName;
		});
	}
#endif

	FString GetNativeFunctionSection(FName InFunctionId)
	{
		FString Section;
#if WITH_EDITOR
		const FNativeFunction* Function = FNativeFunctionRegistry::Find(InFunctionId);
		const FString Category = Function != nullptr ? Function->Category.ToString() : FString();
		if (!Category.Split(TEXT("|"), &Section, nullptr))
		{
			Section = Category;
		}
#endif
		return Section.IsEmpty() ? FString(TEXT("Native")) : Section;
	}

#if WITH_EDITOR
	FText GetThreadUnsafeNativeFunctionCategory()
	{
		return NSLOCTEXT("UAFNativeFunction", "ThreadUnsafeCategory", "Object (Thread Unsafe)");
	}
#endif

	FString GetNativeCallLabel(FName InFunctionId)
	{
#if WITH_EDITOR
		if (const FNativeFunction* Function = FNativeFunctionRegistry::Find(InFunctionId))
		{
			const FString Name = Function->DisplayName.IsEmpty() ? InFunctionId.ToString() : Function->DisplayName.ToString();
			const FString Section = GetNativeFunctionSection(InFunctionId);
			return Function->OverloadGroup.IsNone() ? FString::Printf(TEXT("%s (%s)"), *Name, *Section)
				: FString::Printf(TEXT("%s (%s, %s)"), *Name, *Section, *Function->ReturnType.ToString());
		}
#endif
		return InFunctionId.ToString();
	}

	TMap<FName, FNativeFunction>& FNativeFunctionRegistry::GetFunctions()
	{
		static TMap<FName, FNativeFunction> Functions;
		return Functions;
	}

	void FNativeFunctionRegistry::Register(FNativeFunction&& InFunction)
	{
		// Bindables read the registry unsynchronized from worker threads, so it only changes on the game thread at module startup and shutdown.
		check(IsInGameThread());

		if (!ensureMsgf(!InFunction.Id.IsNone(), TEXT("A native function was registered without an id."))
			|| !ensureMsgf(static_cast<bool>(InFunction.Invoke), TEXT("Native function '%s' was registered without Invoke."),
				*InFunction.Id.ToString()))
		{
			return;
		}

		const FName Id = InFunction.Id;
		ensureMsgf(!GetFunctions().Contains(Id), TEXT("Native function '%s' is registered twice. The later registration replaces the earlier."),
			*Id.ToString());
		GetFunctions().Add(Id, MoveTemp(InFunction));
	}

	void FNativeFunctionRegistry::Unregister(FName InId)
	{
		check(IsInGameThread());
		GetFunctions().Remove(InId);
	}

	const FNativeFunction* FNativeFunctionRegistry::Find(FName InId)
	{
		return InId.IsNone() ? nullptr : GetFunctions().Find(InId);
	}

	void FNativeFunctionRegistry::ForEach(TFunctionRef<void(const FNativeFunction&)> InVisitor)
	{
		for (const TPair<FName, FNativeFunction>& Pair : GetFunctions())
		{
			InVisitor(Pair.Value);
		}
	}
}

#undef UAF_NATIVE_WARN_ONCE
