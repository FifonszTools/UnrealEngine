// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/DynamicallyTypedValue.h"
#include "VerseRuntimeType.h"
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "VerseVM/VVMExecutionContext.h"
#include "VerseVM/VVMValuePrinting.h"
#include "VerseVM/VVMWriteBarrier.h"
#include "VerseString.h"
#include "VerseVM/VVMNativeConverter.h"
#include "VerseVM/VVMNativeType.h"
#endif

// Forward declarations.
class FProperty;
namespace UE
{
	namespace Verse
	{
		struct FRuntimeType;
	}
}
namespace Verse
{
struct VCell;
}
struct FVerseFunction;

// A Verse value with a dynamic type. Used for type-erased VNI signatures.
struct FVerseValue
{
	FVerseValue() = delete;
	enum class EConstruct { UninitializedValue };
	explicit FVerseValue(EConstruct)
	{
		// call this constructor if subsequent code will never call anything on this object other than
		// `GetDiagnosticString` and `IsInitialized`.
		//
		// otherwise, this constructor can be called if subsequent code initializes the Verse value
		// wrapped by this object prior to reading from this object.
		//
		// otherwise, the program will encounter UB (crashes, wrong output, ...).
	}

	explicit operator bool() const { return IsInitialized(); }

#if !WITH_VERSE_VM_LAYOUT
	bool IsInitialized() const
	{
		return &Value.GetType() != &UE::FDynamicallyTypedValue::NullType();
	}

	// For an owner's FinishDestroy. The value's type may contain struct types, at any depth, that are unreachable
	// in the same GC as the owner, and the purge frees unreachable objects in no particular order, so the value
	// must be destructed before the owner's destructor runs.
	void FinishDestroy()
	{
		Value.SetToNull();
	}

	template<typename ValueType>
	explicit FVerseValue(const ValueType& InValue)
	{
		using namespace UE::Verse;
		FRuntimeType& Type = TRuntimeTypeTraits<ValueType>::GetType();
		Value.InitializeAsType(Type);
		Type.DestroyValue(Value.GetDataPointer());
		Type.InitializeValueFromCopy(Value.GetDataPointer(), &InValue);
	}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	explicit FVerseValue(Verse::VValue InValue)
	{
		Verse::FAllocationContext Context = Verse::FAllocationContextPromise{};
		UE_AUTORTFM_OPEN
		{
			Value.InitializeFromVValue(Context, InValue);
		};
	}

	Verse::VValue GetValue() const
	{
		if (!IsInitialized())
		{
			return Verse::VValue();
		}
		Verse::FAllocationContext Context = Verse::FAllocationContextPromise{};
		return Value.ToVValue(Context);
	}
#endif

	VERSENATIVE_API static FVerseValue MakeFromProperty(FProperty* Property, const void* Data);

	static FVerseValue MakeFromRuntimeType(UE::Verse::FRuntimeType& Type)
	{
		using namespace UE::Verse;
		FVerseValue Result{EConstruct::UninitializedValue};
		Result.Value.InitializeAsType(Type);
		return Result;
	}

	friend VERSENATIVE_API bool operator==(const FVerseValue& Lhs, const FVerseValue& Rhs);
	friend bool operator!=(const FVerseValue& Lhs, const FVerseValue& Rhs)
	{
		return !(Lhs == Rhs);
	}

	template<typename ValueType>
	bool Is() const
	{
		return &Value.GetType() == &UE::Verse::TRuntimeTypeTraits<ValueType>::GetType();
	}

	template<typename ValueType>
	ValueType AsChecked() const
	{
		check(Is<ValueType>());
		return *BitCast<const ValueType*>(Value.GetDataPointer());
	}

	VERSENATIVE_API FVerseFunction AsFunctionChecked() const;

	template<typename FunctionType>
	TVerseFunction<FunctionType> AsFunctionChecked() const
	{
		return TVerseFunction<FunctionType>(AsFunctionChecked());
	}

	VERSENATIVE_API bool IsUObject() const;
	VERSENATIVE_API TNonNullPtr<UObject> AsUObjectChecked() const;

	template<typename ObjectType>
	TNonNullPtr<ObjectType> AsUObjectChecked() const
	{
		return CastChecked<ObjectType>(AsUObjectChecked().Get());
	}

	UObject* ExtractUObject() const
	{
		if (Is<TObjectPtr<UObject>>() || Is<TObjectPtr<UClass>>())
		{
			return AsUObjectChecked().Get();
		}
		else
		{
			return nullptr;
		}
	}
	Verse::VCell* ExtractCell() const { return nullptr; }

	void* GetDataPointer() { return Value.GetDataPointer(); }
	const void* GetDataPointer() const { return Value.GetDataPointer(); }

	const UE::FDynamicallyTypedValue& GetDynamicallyTypedValue() const { return Value; }
	UE::FDynamicallyTypedValue& GetMutableDynamicallyTypedValue() { return Value; }

	UE::Verse::FRuntimeType& GetType() const
	{
		check(IsInitialized());
		return static_cast<UE::Verse::FRuntimeType&>(Value.GetType());
	}

	verse::string GetDiagnosticString() const
	{
		if (!IsInitialized())
		{
			return verse::string{"Uninitialized"};
		}

		TUtf8StringBuilder<128> Builder;
		UE::Verse::FRuntimeType& Type = static_cast<UE::Verse::FRuntimeType&>(Value.GetType());
		Type.AppendDiagnosticString(Builder, Value.GetDataPointer(), 0);
		return FUtf8StringViewToVerseString(Builder.ToView());
	}

	void AddReferencedObjects(FReferenceCollector& Collector)
	{
		Value.GetType().MarkReachable(Collector);
		Value.GetType().MarkValueReachable(Value.GetDataPointer(), Collector);
	}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	bool IsTypeOf(::verse::FExecutionContext ExecutionContext, ::Verse::FNativeType const& Type) const
	{
		if (LIKELY(IsUObject()))
		{
			return AsUObjectChecked()->IsA(Type.AsUEClassCheckedUnsafeDoNotUse());
		}
		return false;
	}
#endif

private:
	UE::FDynamicallyTypedValue Value;
#else
	bool IsInitialized() const
	{
		return !Value.Get().IsUninitialized();
	}

	// For an owner's FinishDestroy. The VerseVM's GC traces the value, so nothing about it depends on the order in
	// which the purge frees objects.
	void FinishDestroy()
	{
	}

	FVerseValue(const FVerseValue& Other)
	{
		Value.SetTransactionallyIfClosed(Verse::FAllocationContextPromise(), Other.Value.Get());
	}
	FVerseValue(FVerseValue&& Other)
		: FVerseValue(static_cast<const FVerseValue&>(Other))
	{
	}
	FVerseValue& operator=(const FVerseValue& Other)
	{
		Value.SetTransactionallyIfClosed(Verse::FAllocationContextPromise(), Other.Value.Get());
		return *this;
	}
	FVerseValue& operator=(FVerseValue&& Other)
	{
		return operator=(static_cast<const FVerseValue&>(Other));
	}

	explicit FVerseValue(Verse::VValue InValue)
	{
		Value.SetTransactionallyIfClosed(Verse::FAllocationContextPromise(), InValue);
	}

	template<typename ValueType>
	explicit FVerseValue(ValueType&& InValue)
	{
		Verse::FAllocationContext Context = Verse::FAllocationContextPromise{};
		Value.SetTransactionallyIfClosed(Context, ConvertToVValue(Context, Forward<ValueType>(InValue)));
	}

	AUTORTFM_OPEN bool operator==(const FVerseValue& Other) const
	{
		Verse::FRunningContext Context = Verse::FRunningContextPromise{};
		Verse::ECompares Cmp = Verse::VValue::Equal(Context, Value.Get(), Other.Value.Get(), [Context](Verse::VValue Left, Verse::VValue Right) {
			V_DIE_IF(Left.IsPlaceholder());
			V_DIE_IF(Right.IsPlaceholder());
		});
		return Cmp == Verse::ECompares::Eq;
	}

	// TODO(SOL-9475): Share this with FNativeConverter?
	template<typename ValueType>
	bool Is() const = delete;
	template<> bool Is<bool>() const { return Value.Get().IsLogic(); }
	template<> bool Is<int64>() const { return Value.Get().IsInt() && Verse::VInt(Value.Get()).IsInt64(); }
	template<> bool Is<double>() const { return Value.Get().IsFloat(); }
	template<typename StructType>
	AUTORTFM_OPEN bool Is() const requires (Verse::TIsNativeStruct<StructType>::Value)
	{
		if (Verse::VNativeStruct* Struct = Value.Get().DynamicCast<Verse::VNativeStruct>())
		{
			return Verse::VNativeStruct::GetUScriptStruct(*Struct->GetEmergentType()) == StaticStruct<StructType>();
		}
		return false;
	}

	template<typename ValueType>
	AUTORTFM_OPEN ValueType AsChecked() const
	{
		Verse::FAllocationContext Context = Verse::FAllocationContextPromise{};
		Verse::TFromVValue<ValueType> ReturnValue;
		Verse::FOpResult ConvertResult = Verse::FNativeConverter::FromVValue(Context, Value.Get(), ReturnValue);
		V_DIE_UNLESS(ConvertResult.IsReturn());
		return ReturnValue.GetValue();
	}

	Verse::VValue GetValue() const { return Value.Get(); }

	void SetValue(Verse::FAllocationContext Context, Verse::VValue InValue)
	{
		Value.SetTransactionallyIfClosed(Context, InValue);
	}

	bool IsUObject() const
	{
		return Value.Get().IsUObject();
	}

	TNonNullPtr<UObject> AsUObjectChecked() const
	{
		return Value.Get().AsUObject();
	}

	template<typename ObjectType>
	TNonNullPtr<ObjectType> AsUObjectChecked() const
	{
		return CastChecked<ObjectType>(Value.Get().AsUObject());
	}

	UObject* ExtractUObject() const { return Value.Get().ExtractUObject(); }
	Verse::VCell* ExtractCell() const { return Value.Get().ExtractCell(); }

	verse::string GetDiagnosticString() const
	{
		return AutoRTFM::Open([&] {
			Verse::FRunningContext Context = Verse::FRunningContextPromise{};
			TUtf8StringBuilder<128> Builder;
			TSet<const void*> VisitedObjects;
			Value.Get().AppendToString(Context, Builder, Verse::EValueStringFormat::Diagnostic, VisitedObjects);
			return FUtf8StringViewToVerseString(Builder.ToView());
		});
	}

	void AddReferencedObjects(FReferenceCollector& Collector)
	{
		Collector.AddReferencedVerseValue(Value);
	}

	// Returns true iff this value is of the given type.
	// TODO(SOL-8496): Consider moving this to ::Verse::FNativeType::IsTypeOf().
	bool IsTypeOf(::verse::FExecutionContext ExecutionContext, ::Verse::FNativeType const& Type) const
	{
		if (::Verse::VObject* Object = GetValue().DynamicCast<::Verse::VObject>())
		{
			return IsTypeOf(ExecutionContext, Type, *Object);
		}
		if (LIKELY(IsUObject()))
		{
			return AsUObjectChecked()->IsA(Type.AsUEClassCheckedUnsafeDoNotUse());
		}
		return false;
	}

private:
	AUTORTFM_OPEN bool IsTypeOf(::verse::FExecutionContext ExecutionContext, ::Verse::FNativeType const& Type, ::Verse::VObject& Object) const
	{
		return Type.Subsumes(ExecutionContext.GetContext(), Object);
	}

	template<typename ValueType>
	AUTORTFM_OPEN static Verse::VValue ConvertToVValue(Verse::FAllocationContext Context, ValueType&& InValue)
	{
		return Verse::FNativeConverter::ToVValue(Context, Forward<ValueType>(InValue));
	}

	Verse::TWriteBarrier<Verse::VValue> Value;
#endif
};

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
template <>
struct Verse::TFromVValue<FVerseValue>
{
	FVerseValue Value{FVerseValue::EConstruct::UninitializedValue};
	FVerseValue GetValue() { return MoveTemp(Value); }
};

inline Verse::VValue Verse::FNativeConverter::ToVValue(FAllocationContext Context, const FVerseValue& Value)
{
#if WITH_VERSE_VM_LAYOUT
	return Value.GetValue();
#else
	if (!Value.IsInitialized())
	{
		return VValue();
	}
	return Value.GetDynamicallyTypedValue().ToVValue(Context);
#endif
}

inline Verse::FOpResult Verse::FNativeConverter::FromVValue(FAllocationContext Context, const VValue Value, Verse::TFromVValue<FVerseValue>& OutNative)
{
#if WITH_VERSE_VM_LAYOUT
	OutNative.Value.SetValue(Context, Value);
	return {FOpResult::Return};
#else
	if (!OutNative.Value.GetMutableDynamicallyTypedValue().InitializeFromVValue(Context, Value))
	{
		Context.RaiseVerseRuntimeError(ERuntimeDiagnostic::ErrRuntime_GeneratedNativeInternal, FText::FromString("Cannot store this value in an FVerseValue."));
		return {FOpResult::Error};
	}
	return {FOpResult::Return};
#endif
}
#endif

// FVerseValue should just be a simple wrapper around the types 
#if !WITH_VERSE_VM_LAYOUT
static_assert(sizeof(FVerseValue) == sizeof(UE::FDynamicallyTypedValue));
#else
static_assert(sizeof(FVerseValue) == sizeof(Verse::TWriteBarrier<Verse::VValue>));
#endif
