// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/UnrealTemplate.h"
#include "Templates/NonNullPointer.h"
#include "UObject/ObjectPtr.h"
#include "UObject/Object.h"
#include "VersePropertyStateTracking.h"

namespace verse {

// Encapsulates a Verse pointer: an immutable pointer to a mutable value.
template<typename ValueType, typename Enabled = void>
struct TPtr
{
	TPtr(): Value() {}

	template<typename... Parameters>
	TPtr(Parameters... Args): Value(Forward<Parameters>(Args)...) {}

	const ValueType& Get() const
	{
		return Value;
	}

	template<typename FunctionType>
	void Mutate(UObject* Owner, FunctionType&& Function)
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Function(Value);
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}
	
	template<typename FunctionType>
	void MutateSkipPropertyNotification(UObject* Owner, FunctionType&& Function)
	{
		Function(Value);
	}

	/**
	 * Sets the stored pointer value.
	 * @param NewValue the new pointer value to store
	 * @param Owner the object holding the value as a member (required for initialization tracking)
	 */
	void Set(const ValueType& NewValue, UObject* Owner) const
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Value = NewValue;
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}

	/**
	 * Sets the stored pointer value.
	 * @param NewValue the new pointer value to store
	 * @param Owner the object holding the value as a member (required for initialization tracking)
	 */
	void Set(ValueType&& NewValue, UObject* Owner) const
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Value = MoveTemp(NewValue);
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}

private:
	
    mutable ValueType Value;
};

// we specialize TPtr<TNonNullPtr<T>> for types where T is a subclass of UObject, so that it behaves
// under the hood like TPtr<TNonNullPtr<TObjectPtr<T>>>. this specialization is necessary to ensure
// proper execution of UObject garbage collection barriers (handled by TObjectPtr<T>).
template<typename TValue>
struct TPtr<TNonNullPtr<TValue>, std::enable_if_t<std::is_convertible_v<TValue*, const UObjectBase*>>>
{
	TPtr() = default;

	using TActualPtr = TNonNullPtr<TObjectPtr<TValue>>;

	template <typename... TArgs>
	TPtr(TArgs&&... Args)
	{
		TNonNullPtr<TValue> NonNull(Forward<TArgs>(Args)...);
		Value = NonNull.IsInitialized()
			? TActualPtr{NonNull.Get()}
			: TActualPtr{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
	}

	TNonNullPtr<TValue> Get() const
	{
		return Value.IsInitialized()
			? TNonNullPtr<TValue>{Value.Get()}
			: TNonNullPtr<TValue>{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
	}

	/**
	 * Sets the stored pointer value.
	 * @param Other the new pointer value to store
	 * @param Owner the object holding the value as a member (required for initialization tracking)
	 */
	void Set(const TNonNullPtr<TValue>& Other, UObject* Owner) const
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Value = Other.IsInitialized()
			? Other.Get()
			: TActualPtr{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };
		
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}

	template<typename FunctionType>
	void Mutate(UObject* Owner, FunctionType&& Function)
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Function(Value);
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}
	
	void AddReferencedObject(FReferenceCollector& Coll,
													 const UObject* ReferencingObject = nullptr,
													 const FProperty* ReferencingProperty = nullptr)
	{
		if (Value.IsInitialized())
		{
			Coll.AddReferencedObject(Value.GetRef(), ReferencingObject, ReferencingProperty);
		}
	}

	static inline constexpr bool bIsUObjectSpecialization = true;

private:
	mutable TActualPtr Value{EDefaultConstructNonNullPtr::UnsafeDoNotUse};
};

// sanity check in case the specialization is modified later and causes a substitution error
static_assert(TPtr<TNonNullPtr<UObject>>::bIsUObjectSpecialization);

} // namespace verse