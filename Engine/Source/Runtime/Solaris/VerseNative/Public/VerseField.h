// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/UEOps.h"
#include "Templates/NonNullPointer.h"
#include "Templates/UnrealTemplate.h" // Forward
#include "VersePropertyStateTracking.h"

// Encapsulates a value of a Verse type, which is either pass-by-reference or pass-by-value depending on the value of passByRef<T>().
template<typename ValueType>
struct TVal
{
	template<typename... Parameters>
	TVal(Parameters&&... Args): Value(Forward<Parameters>(Args)...) {}

    TVal(ValueType&& InValue): Value(MoveTemp(InValue)) {}
	TVal(const ValueType& InValue): Value(InValue) {}
    TVal(const TVal<ValueType>& Copyee): Value(Copyee.Value) {}

    const ValueType* operator->() const
    {
        return &Value;
    }
	const ValueType& operator*() const
	{
		return Value;
	}

	operator const ValueType& () const
	{
		return Value;
	}
	const ValueType& Get() const
	{
		return Value;
	}

	/**
	 * Forwards comparisons to the wrapped value, both against another TVal and against anything the
	 * wrapped value is directly comparable with.
	 *
	 * These are needed because the conversion to ValueType cannot reach a comparison operator that
	 * is itself a template - deduction binds the operator's parameters to TVal before any
	 * user-defined conversion can apply, for example wrapped types whose operators come from UEOps.
	 */
	template <typename OtherType>
	[[nodiscard]] auto UEOpEquals(const TVal<OtherType>& Rhs) const -> decltype(Get() == Rhs.Get())
	{
		return Get() == Rhs.Get();
	}
	template <typename OtherType>
	[[nodiscard]] auto UEOpEquals(const OtherType& Rhs) const -> decltype(Get() == Rhs)
	{
		return Get() == Rhs;
	}

	template <typename OtherType>
	[[nodiscard]] auto UEOpLessThan(const TVal<OtherType>& Rhs) const -> decltype(Get() < Rhs.Get())
	{
		return Get() < Rhs.Get();
	}
	template <typename OtherType>
	[[nodiscard]] auto UEOpLessThan(const OtherType& Rhs) const -> decltype(Get() < Rhs)
	{
		return Get() < Rhs;
	}

	template <typename OtherType>
	[[nodiscard]] auto UEOpGreaterThan(const TVal<OtherType>& Rhs) const -> decltype(Get() > Rhs.Get())
	{
		return Get() > Rhs.Get();
	}
	template <typename OtherType>
	[[nodiscard]] auto UEOpGreaterThan(const OtherType& Rhs) const -> decltype(Get() > Rhs)
	{
		return Get() > Rhs;
	}

	// The = operator is deleted to prevent mutation of TVal. If you are initializing a TVal on a
	// newly allocated object that is not yet accessible from Verse, you may use the Init functions.
	void operator=(const TVal&) = delete;

	/**
	 * Initializes the stored value.
	 * @param InValue the value to store
	 * @param Owner the object holding the value as a member (required for initialization tracking)
	 */
	void Init(ValueType&& InValue, UObject* Owner)
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Value = MoveTemp(InValue);
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}

	/**
	 * Initializes the stored value.
	 * @param InValue the value to store
	 * @param Owner the object holding the value as a member (required for initialization tracking)
	 */
	void Init(const ValueType& InValue, UObject* Owner)
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Value = InValue;
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}

	/**
	 * Initializes the stored value.
	 * @param InValue the value to store
	 * @param Owner the object holding the value as a member (required for initialization tracking)
	 */
	void Init(const TVal<ValueType>& InValue, UObject* Owner)
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Value = InValue.Value;
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}

private:

	ValueType Value;
};

// Specialize TVal for TNonNullPtr to make dereferencing the wrapped pointer easy.
template<typename ObjectType>
struct TVal<TNonNullPtr<ObjectType>>
{
	using ValueType = TNonNullPtr<ObjectType>;

	template<typename... Parameters>
	TVal(Parameters... Args): Value(Forward<Parameters>(Args)...) {}

    TVal(ValueType&& InValue): Value(Move(InValue)) {}
	TVal(const ValueType& InValue): Value(InValue) {}
    TVal(const TVal<ValueType>& Copyee): Value(Copyee.Value) {}

    ObjectType* operator->() const
    {
        return Value.Get();
    }

	ObjectType& operator*() const
	{
		return *Value;
	}

	operator ObjectType*() const
	{
		return Value.Get();
	}

	operator const ValueType& () const
	{
		return Value;
	}
	const ValueType& Get() const
	{
		return Value;
	}
	
	void operator=(const TVal&) = delete;

	/**
	 * Initializes the stored value.
	 * @param InReference the value to store
	 * @param Owner the object holding the value as a member (required for initialization tracking)
	 */
	void Init(ObjectType* InReference, UObject* Owner)
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Value = InReference;
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}

	/**
	 * Initializes the stored value.
	 * @param InValue the value to store
	 * @param Owner the object holding the value as a member (required for initialization tracking)
	 */
	void Init(const ValueType& InValue, UObject* Owner)
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Value = InValue;
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}

	/**
	 * Initializes the stored value.
	 * @param InValue the value to store
	 * @param Owner the object holding the value as a member (required for initialization tracking)
	 */
	void Init(const TVal<ValueType>& InValue, UObject* Owner)
	{
		verse::SetPropertyValuePreInitializeInternal(Owner, this);
		Value = InValue.Value;
		verse::SetPropertyValueInitializedInternal(Owner, this);
	}

private:

	ValueType Value;
};
