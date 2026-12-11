// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "BindableValue/UAFFunctionCall.h"
#include "Concepts/StaticStructProvider.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Internationalization/Text.h"
#include "Math/MathFwd.h"
#include "Misc/NotNull.h"
#include "Param/ParamType.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/Function.h"
#include "Templates/Models.h"
#include "Templates/Tuple.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"

#include <type_traits>
#include <utility>

#include "UAFNativeFunction.generated.h"

class FProperty;
class UObject;
class UScriptStruct;
struct FUAFObjectFieldReference;
struct FUAFAssetInstance;

namespace UE::UAF
{
	struct FFunctionArg;

	namespace Private
	{
		class FFunctionCallValueStorage;

		// The ConstantValue property of the simple bindable that holds a value of InType, or null when none does.
		[[nodiscard]] UAF_API const FProperty* FindSimpleValuePropertyForType(const FAnimNextParamType& InType);
	}
}

/** A call of a function registered with UE::UAF::FNativeFunctionRegistry, and the values for its inputs. */
USTRUCT()
struct FUAFNativeCall
{
	GENERATED_BODY()

	FUAFNativeCall() = default;

	/**
	 * Makes a call of the function registered as InFunctionId.
	 * InArguments must have one argument for each of the function's inputs, in their order.
	 * Validation reports a call whose arguments don't match, and Call fails for an input that has no argument.
	 */
	explicit FUAFNativeCall(FName InFunctionId, TArray<FUAFFunctionArgument> InArguments = {});

	[[nodiscard]] bool IsNone() const;

	[[nodiscard]] FName GetFunctionId() const;

	[[nodiscard]] TConstArrayView<FUAFFunctionArgument> GetArguments() const;

	/**
	 * Resolves every argument against InInstance and calls the function.
	 * Follows InMemberPath, one member for each step, into the result and copies what it reaches into InOutput.
	 * The copy converts the value as a function binding's return value is converted.
	 * Returns false when the function isn't registered, an argument can't be resolved, the function fails, or the path doesn't resolve.
	 * Also returns false when a step reaches an object without the member, the value can't convert, or nested calls go deeper than
	 * FUAFFunctionCall::MaxCallDepth.
	 */
	UAF_API bool Call(FUAFAssetInstance& InInstance, TConstArrayView<FUAFObjectFieldReference> InMemberPath,
		const UE::UAF::FFunctionArg& InOutput) const;

#if WITH_EDITOR
	bool operator==(const FUAFNativeCall& Other) const
	{
		return FunctionId == Other.FunctionId && Arguments == Other.Arguments;
	}
#endif

private:
	// The id the function is registered under.
	UPROPERTY(EditAnywhere, Category = "Function")
	FName FunctionId;

	// The values for the function's inputs, in their order.
	UPROPERTY(EditAnywhere, EditFixedSize, Category = "Function", meta = (EditFixedOrder))
	TArray<FUAFFunctionArgument> Arguments;
};

namespace UE::UAF
{
	namespace Private
	{
		// Whether FNativeFunctionContext::EmplaceResult can make a T: a type a simple bindable holds, a core struct a struct bindable
		// holds, or a USTRUCT.
		template<typename T>
		inline constexpr bool TIsNativeResultType =
			std::is_same_v<T, bool> || std::is_same_v<T, float> || std::is_same_v<T, double> || std::is_same_v<T, int32>
			|| std::is_same_v<T, int64> || std::is_same_v<T, uint8> || std::is_same_v<T, FName> || std::is_same_v<T, FVector>
			|| std::is_same_v<T, FQuat> || std::is_same_v<T, FTransform> || std::is_same_v<T, FRotator> || std::is_same_v<T, FVector2D>
			|| TModels_V<CStaticStructProvider, T>;
	}

	/** What a native function is given, and how it returns its result. */
	class FNativeFunctionContext
	{
	public:
		/**
		 * The input called InName, or null when the call has none.
		 * An input's value has its argument's own type.
		 * A constant input is the argument's own memory, so a function must not write an input.
		 */
		[[nodiscard]] UAF_API const FFunctionArg* FindInput(FName InName) const;

		/**
		 * The object in the input called InName.
		 * Null when there is no such input, it doesn't hold an object, or the object is null.
		 */
		[[nodiscard]] UAF_API UObject* GetInputObject(FName InName) const;

		/**
		 * The struct in the input called InName.
		 * Null when there is no such input, or it doesn't hold a T or a struct derived from T.
		 */
		template<typename T>
		[[nodiscard]] const T* GetInputStruct(FName InName) const;

		/**
		 * The value of the input called InName as a T, a type EmplaceResult can make.
		 * Null when there is no such input, or it doesn't hold a T.
		 */
		template<typename T>
		[[nodiscard]] const T* GetInputValue(FName InName) const;

		/**
		 * Makes the result the value of InProperty's type at InMemory.
		 * The memory must stay valid and unchanged until the call returns.
		 * It belongs to an object or asset the call reads, or comes from EmplaceResult.
		 * A call has one result, so a later SetResult, SetStructResult or EmplaceResult replaces it.
		 */
		UAF_API void SetResult(TNotNull<const FProperty*> InProperty, const void* InMemory);

		/** The same as SetResult, for a struct value that has no property. */
		UAF_API void SetStructResult(TNotNull<const UScriptStruct*> InStruct, const void* InMemory);

		/**
		 * Makes the result a new value of T, and returns it to fill.
		 * The value is destroyed after the call has copied it.
		 * T is a type a simple bindable holds (bool, float, double, int32, int64, uint8, FName, FVector, FQuat, FTransform) or a USTRUCT.
		 */
		template<typename T>
		T& EmplaceResult();

		/**
		 * Makes the result a new value of InProperty's type, and returns its memory to fill.
		 * The value is destroyed after the call has copied it.
		 */
		UAF_API void* EmplaceResult(TNotNull<const FProperty*> InProperty);

	private:
		friend struct ::FUAFNativeCall;

		FNativeFunctionContext(TConstArrayView<FFunctionArg> InInputs, Private::FFunctionCallValueStorage& InValueStorage);

		[[nodiscard]] bool HasResult() const;
		[[nodiscard]] const FProperty* GetResultProperty() const;
		[[nodiscard]] const UScriptStruct* GetResultStruct() const;
		[[nodiscard]] const void* GetResultMemory() const;

		// InSimpleProperty is FindSimpleValuePropertyForType's result for InType, which EmplaceResult finds once per type.
		UAF_API void* EmplaceResultOfType(const FProperty* InSimpleProperty, const FAnimNextParamType& InType);

		// The memory of the input called InName when it holds InStruct or a struct derived from it, otherwise null.
		UAF_API const void* GetInputStructMemory(FName InName, TNotNull<const UScriptStruct*> InStruct) const;

		// The memory of the input called InName when it holds a value of InProperty's type, otherwise null.
		UAF_API const void* GetInputValueMemory(FName InName, TNotNull<const FProperty*> InProperty) const;

		TConstArrayView<FFunctionArg> Inputs;
		Private::FFunctionCallValueStorage& ValueStorage;

		const FProperty* ResultProperty = nullptr;
		const UScriptStruct* ResultStruct = nullptr;
		const void* ResultMemory = nullptr;
	};

#if WITH_EDITOR
	/** An input of a native function. Only the editor reads it: a call stores its own arguments, and the function finds them by name. */
	struct FNativeFunctionInput
	{
		FName Name;

		FAnimNextParamType Type;

		/**
		 * Whether the argument must be a constant.
		 * An input that decides a dependent return type must be one, so the editor can type the call.
		 */
		bool bConstantOnly = false;

		FText Tooltip;

		/** The value a new argument starts with, as a pin default. */
		FString DefaultValue;
	};

	/** The arguments of a call being typed in the editor. */
	struct FNativeTypeContext
	{
		TConstArrayView<FUAFFunctionArgument> Arguments;

		/** The static type of an argument: its binding's source type when it is bound, otherwise its bindable's type. */
		TFunctionRef<FAnimNextParamType(const FUAFFunctionArgument&)> GetArgumentType;

		/** The argument called InName, or null when the call has none. */
		UAF_API const FUAFFunctionArgument* FindArgument(FName InName) const;

		/** The argument called InName when it is an unbound TBindable, so its constant is its value. Otherwise null. */
		template<typename TBindable>
		const TBindable* FindConstantArgument(FName InName) const;
	};
#endif

	/**
	 * A C++ function a bindable can bind to.
	 * A function template is registered as one function per type, all in one overload group, such as Min for float and for int32.
	 * The editor offers the overloads of a group as one function, and offers the overload that gives the bound property's type.
	 * A function whose return type depends on its argument values, such as a property read by name, sets ResolveDependentReturnType.
	 * The editor shows a row for each argument of a call, unless the function registers a customization.
	 * See UE::UAF::Editor::FNativeBindingCustomizationRegistry.
	 */
	struct FNativeFunction
	{
		/** The id calls name the function by. Keep it stable: assets store it. */
		FName Id;

		/**
		 * Produces the result through the context.
		 * Returns false when there is no result, and then the bindable uses its constant.
		 * Returning true without setting a result counts as no result.
		 * Runs on any thread a bindable resolves on.
		 */
		TFunction<bool(FNativeFunctionContext&)> Invoke;

#if WITH_EDITOR
		/** The name the overloads of a function share, or none when the function has no overloads. */
		FName OverloadGroup;

		TArray<FNativeFunctionInput> Inputs;

		/** The return type, unless ResolveDependentReturnType decides it. */
		FAnimNextParamType ReturnType;

		FText DisplayName;

		FText Category;

		FText Tooltip;

		/** Whether the picker leaves the function out, such as a deprecated one. A binding to it still validates and resolves. */
		bool bHiddenFromPicker = false;

		/** Optional. The return type of a call, from its arguments. An invalid type when they don't decide it. */
		TFunction<FAnimNextParamType(const FNativeTypeContext&)> ResolveDependentReturnType;

		/** The input called InName, or null when the function has none. */
		[[nodiscard]] UAF_API const FNativeFunctionInput* FindInput(FName InName) const;
#endif
	};

	/**
	 * The native functions bindables can bind to.
	 * Functions are registered from module startup and unregistered from module shutdown, on the game thread.
	 * Bindables read the registry unsynchronized from any thread.
	 * A function a lookup returns stays valid until the next Register or Unregister.
	 * TODO: Registering at runtime, such as from hot reload or a plugin loaded while animation runs, needs the registry to be synchronized.
	 * Until then, a Register or Unregister can invalidate a function a worker thread is calling.
	 */
	struct FNativeFunctionRegistry
	{
		/** Registers InFunction under its Id. Ensures when a function is already registered under it, and replaces that function. */
		static UAF_API void Register(FNativeFunction&& InFunction);

		/** Unregisters the function registered under InId. Does nothing when there is none. */
		static UAF_API void Unregister(FName InId);

		/** The function registered under InId, or null when there is none. */
		[[nodiscard]] static UAF_API const FNativeFunction* Find(FName InId);

		static UAF_API void ForEach(TFunctionRef<void(const FNativeFunction&)> InVisitor);

	private:
		// The functions by id. Function-local, so a registration from another file's static initialization finds it constructed.
		static TMap<FName, FNativeFunction>& GetFunctions();
	};

	/** The section of the function registered as InFunctionId, the first part of its category, such as Native or RigVM. */
	[[nodiscard]] UAF_API FString GetNativeFunctionSection(FName InFunctionId);

#if WITH_EDITOR
	/** The category of the functions that read any object on the thread a binding resolves on, while the game thread can change it. */
	[[nodiscard]] UAF_API FText GetThreadUnsafeNativeFunctionCategory();
#endif

	/**
	 * What a chosen binding to the function registered as InFunctionId shows: its name and section, and an overload's type, such as
	 * Min (Native, float) and Min (RigVM, float). Outside the editor, or for a function that isn't registered, its id.
	 */
	[[nodiscard]] UAF_API FString GetNativeCallLabel(FName InFunctionId);

	/** The types a function template is registered for, one overload each. See RegisterOverloads. */
	template<typename... TTypes>
	struct TNativeOverloadTypes
	{
	};

	namespace Private
	{
		// The name an overload's id ends with, such as Float in Min_Float. Assets store the ids, so the names must not change.
		template<typename T>
		FString GetOverloadTypeName()
		{
			static_assert(TIsNativeResultType<T>, "An overload's type must be one a simple bindable holds, or a USTRUCT.");
			if constexpr (std::is_same_v<T, bool>)
			{
				return TEXT("Bool");
			}
			else if constexpr (std::is_same_v<T, float>)
			{
				return TEXT("Float");
			}
			else if constexpr (std::is_same_v<T, double>)
			{
				return TEXT("Double");
			}
			else if constexpr (std::is_same_v<T, int32>)
			{
				return TEXT("Int32");
			}
			else if constexpr (std::is_same_v<T, int64>)
			{
				return TEXT("Int64");
			}
			else if constexpr (std::is_same_v<T, uint8>)
			{
				return TEXT("Byte");
			}
			else if constexpr (std::is_same_v<T, FName>)
			{
				return TEXT("Name");
			}
			else if constexpr (std::is_same_v<T, FVector>)
			{
				return TEXT("Vector");
			}
			else if constexpr (std::is_same_v<T, FQuat>)
			{
				return TEXT("Quat");
			}
			else if constexpr (std::is_same_v<T, FTransform>)
			{
				return TEXT("Transform");
			}
			else if constexpr (std::is_same_v<T, FRotator>)
			{
				return TEXT("Rotator");
			}
			else if constexpr (std::is_same_v<T, FVector2D>)
			{
				return TEXT("Vector2D");
			}
			else
			{
				return T::StaticStruct()->GetName();
			}
		}

		template<typename T>
		FName MakeOverloadId(FName InGroup)
		{
			return FName(*FString::Printf(TEXT("%s_%s"), *InGroup.ToString(), *GetOverloadTypeName<T>()));
		}

		// The parameters and result of a callable that isn't generic, such as a lambda without auto parameters.
		template<typename TCallable>
		struct TNativeCallableTraits : TNativeCallableTraits<decltype(&TCallable::operator())>
		{
		};

		template<typename TClass, typename TResult, typename... TParams>
		struct TNativeCallableTraits<TResult(TClass::*)(TParams...) const>
		{
			using FResult = std::decay_t<TResult>;

			static constexpr int32 NumParams = sizeof...(TParams);

			// Calls InCallable with the inputs InInputNames, in order, and makes its return value the result.
			template<typename TCallable, std::size_t... Indices>
			static bool Invoke(const TCallable& InCallable, TConstArrayView<FName> InInputNames, FNativeFunctionContext& InContext,
				std::index_sequence<Indices...>)
			{
				const TTuple<const std::decay_t<TParams>*...> Inputs(InContext.GetInputValue<std::decay_t<TParams>>(InInputNames[Indices])...);
				if (!(true && ... && (Inputs.template Get<Indices>() != nullptr)))
				{
					return false;
				}
				InContext.EmplaceResult<FResult>() = InCallable(*Inputs.template Get<Indices>()...);
				return true;
			}

#if WITH_EDITOR
			static void AddInputs(FNativeFunction& OutFunction, TConstArrayView<FName> InInputNames)
			{
				const FAnimNextParamType Types[] = { FAnimNextParamType::GetType<std::decay_t<TParams>>()... };
				for (int32 Index = 0; Index < NumParams; ++Index)
				{
					FNativeFunctionInput& Input = OutFunction.Inputs.AddDefaulted_GetRef();
					Input.Name = InInputNames[Index];
					Input.Type = Types[Index];
				}
			}
#endif
		};
	}

	/**
	 * Registers a function template as one function for each of TTypes, all in the overload group InGroup.
	 * An overload's id is the group's name and its type's name, such as Min_Float. Keep both stable: assets store the ids.
	 * InMakeFunction.template operator()<T>() returns the overload of type T as a callable that isn't generic, such as a lambda.
	 * Its parameters are the inputs InInputNames, in their order, and its return value is the result, all of types EmplaceResult can make.
	 * InShared holds what every overload shares, such as the display name, category and tooltip the editor shows.
	 * Returns the ids it registered, so the caller can unregister them.
	 */
	template<typename... TTypes, typename TMakeFunction>
	TArray<FName> RegisterOverloads(TNativeOverloadTypes<TTypes...>, FName InGroup, TConstArrayView<FName> InInputNames,
		const FNativeFunction& InShared, const TMakeFunction& InMakeFunction)
	{
		TArray<FName> Ids;
		const auto RegisterOverload = [InGroup, InInputNames, &InShared, &InMakeFunction, &Ids]<typename T>()
		{
			auto Callable = InMakeFunction.template operator()<T>();
			using FTraits = Private::TNativeCallableTraits<decltype(Callable)>;
			checkf(InInputNames.Num() == FTraits::NumParams, TEXT("'%s' names %d inputs for %d parameters."), *InGroup.ToString(), InInputNames.Num(),
				FTraits::NumParams);

			FNativeFunction Function = InShared;
			Function.Id = Private::MakeOverloadId<T>(InGroup);
			Function.Invoke = [Callable, InputNames = TArray<FName>(InInputNames)](FNativeFunctionContext& InContext)
			{
				return FTraits::Invoke(Callable, InputNames, InContext, std::make_index_sequence<FTraits::NumParams>());
			};
#if WITH_EDITOR
			Function.OverloadGroup = InGroup;
			if (Function.DisplayName.IsEmpty())
			{
				Function.DisplayName = FText::FromString(FName::NameToDisplayString(InGroup.ToString(), false));
			}
			Function.ReturnType = FAnimNextParamType::GetType<typename FTraits::FResult>();
			FTraits::AddInputs(Function, InInputNames);
#endif
			Ids.Add(Function.Id);
			FNativeFunctionRegistry::Register(MoveTemp(Function));
		};
		(RegisterOverload.template operator()<TTypes>(), ...);
		return Ids;
	}

	/** Unregisters the overloads RegisterOverloads registered for TTypes in the overload group InGroup. */
	template<typename... TTypes>
	void UnregisterOverloads(TNativeOverloadTypes<TTypes...>, FName InGroup)
	{
		(FNativeFunctionRegistry::Unregister(Private::MakeOverloadId<TTypes>(InGroup)), ...);
	}
}

inline FUAFNativeCall::FUAFNativeCall(FName InFunctionId, TArray<FUAFFunctionArgument> InArguments)
	: FunctionId(InFunctionId)
	, Arguments(MoveTemp(InArguments))
{
}

inline bool FUAFNativeCall::IsNone() const
{
	return FunctionId.IsNone();
}

inline FName FUAFNativeCall::GetFunctionId() const
{
	return FunctionId;
}

inline TConstArrayView<FUAFFunctionArgument> FUAFNativeCall::GetArguments() const
{
	return Arguments;
}

namespace UE::UAF
{
	inline FNativeFunctionContext::FNativeFunctionContext(TConstArrayView<FFunctionArg> InInputs, Private::FFunctionCallValueStorage& InValueStorage)
		: Inputs(InInputs)
		, ValueStorage(InValueStorage)
	{
	}

	template<typename T>
	const T* FNativeFunctionContext::GetInputStruct(FName InName) const
	{
		return static_cast<const T*>(GetInputStructMemory(InName, TBaseStructure<T>::Get()));
	}

	template<typename T>
	const T* FNativeFunctionContext::GetInputValue(FName InName) const
	{
		// Found once per type, as EmplaceResult finds it.
		static const FProperty* const SimpleProperty = Private::FindSimpleValuePropertyForType(FAnimNextParamType::GetType<T>());
		if (SimpleProperty != nullptr)
		{
			return static_cast<const T*>(GetInputValueMemory(InName, SimpleProperty));
		}

		// Any other type is a struct, held by a struct bindable.
		if constexpr (std::is_class_v<T> && !std::is_same_v<T, FName>)
		{
			return GetInputStruct<T>(InName);
		}
		else
		{
			return nullptr;
		}
	}

	template<typename T>
	T& FNativeFunctionContext::EmplaceResult()
	{
		static_assert(Private::TIsNativeResultType<T>, "EmplaceResult needs a type a simple bindable holds, or a USTRUCT.");

		// Found once per type, since searching the simple bindables on every evaluation would repeat the same search.
		static const FProperty* const SimpleProperty = Private::FindSimpleValuePropertyForType(FAnimNextParamType::GetType<T>());
		return *static_cast<T*>(EmplaceResultOfType(SimpleProperty, FAnimNextParamType::GetType<T>()));
	}

	inline bool FNativeFunctionContext::HasResult() const
	{
		return ResultMemory != nullptr;
	}

	inline const FProperty* FNativeFunctionContext::GetResultProperty() const
	{
		return ResultProperty;
	}

	inline const UScriptStruct* FNativeFunctionContext::GetResultStruct() const
	{
		return ResultStruct;
	}

	inline const void* FNativeFunctionContext::GetResultMemory() const
	{
		return ResultMemory;
	}

#if WITH_EDITOR
	template<typename TBindable>
	const TBindable* FNativeTypeContext::FindConstantArgument(FName InName) const
	{
		const FUAFFunctionArgument* Argument = FindArgument(InName);
		const TBindable* Bindable = Argument != nullptr ? Argument->GetValue().template GetPtr<const TBindable>() : nullptr;
		return Bindable != nullptr && !Bindable->HasBinding() ? Bindable : nullptr;
	}
#endif
}
