// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AutoRTFM/ReturnFromOpenMode.h"
#include "CoreTypes.h"
#include "Misc/OptionalFwd.h"
#include "VerseVM/VVMVerseClass.h"
#include "Templates/NonNullPointer.h"
#include "VerseVM/VVMNativeConverter.h"

// Forward declaration
class UObject;

/** A C++ interface that can be specialized to enumerate subtyping relationships between two Verse interfaces. */
template<typename SuperInterfaceProxyType, typename SubInterfaceProxyType>
struct TIsSubinterfaceOf
{
	enum { Value = false };
};

template<typename InterfaceProxyType>
struct TIsSubinterfaceOf<InterfaceProxyType, InterfaceProxyType>
{
	enum { Value = true };
};

/** A interface instance. */
template<typename InterfaceProxyType>
struct TInterfaceInstance
{
	static constexpr AutoRTFM::EReturnFromOpenMode AutoRTFMReturnFromOpenMode = AutoRTFM::EReturnFromOpenMode::CopyConstructInClosed;

	TInterfaceInstance(EDefaultConstructNonNullPtr DefaultConstruct)
		: Object(DefaultConstruct)
	{}

	TInterfaceInstance(TNonNullPtr<UObject> InObject)
		: Object(InObject)
	{
		check(InObject->GetClass()->ImplementsInterface(InterfaceProxyType::StaticClassType::StaticClass()));
	}

	TInterfaceInstance(TYPE_OF_NULLPTR) = delete;

	TInterfaceInstance(UObject* InObject)
		: Object(InObject)
	{
		check(InObject->GetClass()->ImplementsInterface(InterfaceProxyType::StaticClassType::StaticClass()));
	}

	template<typename SourceProxyType>
	TInterfaceInstance(TInterfaceInstance<SourceProxyType> InCopyee)
		: Object(InCopyee.GetObject())
	{
		static_assert(
			TIsSubinterfaceOf<InterfaceProxyType, SourceProxyType>::Value,
			"Can't coerce from a interface that isn't a subinterface of the target interface");
	}

	InterfaceProxyType operator->() const
	{
		return InterfaceProxyType(Object);
	}

	InterfaceProxyType operator*() const
	{
		return InterfaceProxyType(Object);
	}

	operator InterfaceProxyType() const
	{
		return InterfaceProxyType(Object);
	}

	bool operator==(const TInterfaceInstance<InterfaceProxyType>& Other) const
	{
		return Object == Other.Object;
	}

	TNonNullPtr<UObject> GetObject() const { return Object; }

private:
	TNonNullPtr<UObject> Object;
};

/**
 * Specialization of TOptional for TInterfaceInstance value types
 */
template<typename InterfaceProxyType>
struct TOptional<TInterfaceInstance<InterfaceProxyType>>
{
public:
	TOptional(const TInterfaceInstance<InterfaceProxyType>& InInstance)
		: Object(InInstance.GetObject())
	{}

	TOptional()
		: Object(nullptr)
	{}
	
	/** Construct an OptionalType with an invalid value. */
	TOptional(FNullOpt)
		: TOptional()
	{
	}

	TOptional& operator=(const TOptional& Other)
	{
		Object = Other.Object;
		return *this;
	}

	TOptional& operator=(TNonNullPtr<UObject> InObject)
	{
		Object = InObject.Get();
		return *this;
	}

	void Reset()
	{
		Object = nullptr;
	}

	TNonNullPtr<UObject> Emplace(TNonNullPtr<UObject> InObject)
	{
		Object = InObject.Get();
		return InObject;
	}

	void Emplace(TInterfaceInstance<InterfaceProxyType> InObject)
	{
		Object = InObject.GetObject();
	}

	friend bool operator==(const TOptional& lhs, const TOptional& rhs)
	{
		return lhs.Object == rhs.Object;
	}

	friend bool operator!=(const TOptional& lhs, const TOptional& rhs)
	{
		return !(lhs == rhs);
	}

	friend FArchive& operator<<(FArchive& Ar, TOptional& Optional)
	{
		Ar << Optional.Object;
		return Ar;
	}

	bool IsSet() const { return Object != nullptr; }
	inline explicit operator bool() const { return Object != nullptr; }
	TInterfaceInstance<InterfaceProxyType> GetValue() const
	{
		checkf(IsSet(), TEXT("It is an error to call GetValue() on an unset TOptional. Please either check IsSet() or use Get(DefaultValue) instead."));
		return TInterfaceInstance<InterfaceProxyType>(TNonNullPtr<UObject>(Object));
	}
	TObjectPtr<UObject>& GetValueRef()
	{
		checkf(IsSet(), TEXT("It is an error to call GetValueRef() on an unset TOptional. Please check IsSet() first."));		
		return Object;
	}
	InterfaceProxyType operator->() const { return InterfaceProxyType(TNonNullPtr<UObject>(Object.Get())); }
	TInterfaceInstance<InterfaceProxyType> operator*() const { return GetValue(); }
	TInterfaceInstance<InterfaceProxyType> Get(TInterfaceInstance<InterfaceProxyType> Default) const { return IsSet() ? GetValue() : Default; }

private:
	TObjectPtr<UObject> Object;
};

#if !WITH_VERSE_BPVM || defined(__INTELLISENSE__)
namespace Verse
{
// Marshal class objects through a raw pointer.
template <typename InterfaceProxyType>
struct TToVValue<TInterfaceInstance<InterfaceProxyType>>
{
	TOptional<UObject*> Value;

	void Emplace() { Value.Emplace(); }

	TToVValue& operator=(TInterfaceInstance<InterfaceProxyType> Other)
	{
		Value = Other.GetObject();
		return *this;
	}
	TToVValue& operator=(TOptional<TInterfaceInstance<InterfaceProxyType>> Other)
	{
		if (Other.IsSet())
		{
			Value = Other.GetValue().GetObject();
		}
		else
		{
			Value.Reset();
		}
		return *this;
	}
};

template <typename InterfaceProxyType>
struct TFromVValue<TInterfaceInstance<InterfaceProxyType>> : TFromVValue<TNonNullPtr<UObject>>
{
	TInterfaceInstance<InterfaceProxyType> GetValue() { return Value; }
};

template<typename InterfaceProxyType>
inline VValue FNativeConverter::ToVValue(FAllocationContext Context, const TInterfaceInstance<InterfaceProxyType> Value)
{
	return FNativeConverter::ToVValue(Context, Value.GetObject());
}

template<typename InterfaceProxyType>
inline FOpResult FNativeConverter::FromVValue(FAllocationContext Context, const VValue Value, TFromVValue<TInterfaceInstance<InterfaceProxyType>>& OutNative)
{
	return FNativeConverter::FromVValue(Context, Value, static_cast<TFromVValue<TNonNullPtr<UObject>>&>(OutNative));
}
}
#endif
