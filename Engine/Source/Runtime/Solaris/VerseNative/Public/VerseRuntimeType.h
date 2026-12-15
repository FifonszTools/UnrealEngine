// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VerseVM/LegacyRuntimeType.h"
#include "VerseVM/VVMNativeFunction.h"
#include "Containers/StringFwd.h"
#include "CoreMinimal.h"
#include <cinttypes>
#include <type_traits>
#include "Containers/ContainersFwd.h"
#include "Misc/NotNull.h"
#include "Serialization/StructuredArchive.h"
#include "UObject/DynamicallyTypedValue.h"
#include "UObject/Class.h"
#include "InterfaceInstance.h"
#include "VerseRational.h"
#include "VerseString.h"
#include "VerseTuple.h"

#include "PropertyReference.h"

#include "VerseVM/VVMUnreachable.h"

#if WITH_VERSE_VM
#include "VerseVM/VVMLog.h"
#include "VerseVM/VVMNativeConverter.h"
#include "VerseVM/VVMRational.h"
#endif

// Forward declarations.
class UObject;
class UScriptStruct;
class FReferenceCollector;
struct FObjectInstancingGraph;
template<typename OptionalType> struct TOptional;

namespace UE::Verse {

using VerseEnumIntType = uint8_t;
enum class EVerseAnyEnum : VerseEnumIntType {};

VERSENATIVE_API UE::Verse::FRuntimeType& GetRuntimeTypeFromProperty(FProperty* Property);
#if WITH_VERSE_VM
AUTORTFM_DISABLE VERSENATIVE_API UE::Verse::FRuntimeType* GetRuntimeTypeForVValue(::Verse::FAllocationContext Context, ::Verse::VValue Value);
#endif
VERSENATIVE_API bool DoesClassObjectFitProperty(const FProperty& DestProperty, const UObject* RawObj);
VERSENATIVE_API void operator<<(FStructuredArchive::FSlot Slot, FRuntimeType*& Type);
VERSENATIVE_API UE::Verse::FRuntimeType* ImportRuntimeTypeFromText(const TCHAR*& InputCursor, FOutputDevice* ErrorText);
VERSENATIVE_API void ExportRuntimeTypeToText(FString& OutputString, UE::Verse::FRuntimeType& Type);

namespace Private
{
	inline void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, bool Value, uint32 RecursionDepth) { Builder.Append(Value ? UTF8TEXT("true") : UTF8TEXT("false")); }
	inline void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, uint8 C, uint32 RecursionDepth) { VERSE_UNREACHABLE(); }
	VERSENATIVE_API void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, verse::char8 C, uint32 RecursionDepth);
	VERSENATIVE_API void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, verse::char32 C, uint32 RecursionDepth);
	inline void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, int64 I, uint32 RecursionDepth) { Builder.Appendf(UTF8TEXT("%" PRIi64), I); }
	VERSENATIVE_API void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, double D, uint32 RecursionDepth);
	VERSENATIVE_API void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, const FVerseRational& R, uint32 RecursionDepth);
	VERSENATIVE_API void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, const verse::string& S, uint32 RecursionDepth);
	VERSENATIVE_API void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, FName N, uint32 RecursionDepth);
	VERSENATIVE_API void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, UObject* Object, uint32 RecursionDepth);
	inline void AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, const ::Verse::FLegacyFunction& Function, uint32 RecursionDepth) { Function.AppendDiagnosticString(Builder, RecursionDepth); }

	template<typename CType>
	struct TRuntimeTypeFromCType : FRuntimeType
	{
		static constexpr EContainsReferences ContainsReferenceSpecialize = EContainsReferences::DoesNot;

		explicit TRuntimeTypeFromCType(EKind Kind)
			: FRuntimeType(Kind, sizeof(CType), UE_FORCE_CONSTEVAL(FMath::ConstExprCeilLogTwo(alignof(CType))), ContainsReferenceSpecialize)
		{}

		// Verse::FRuntimeType interface.
		virtual void AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const override
		{
			AppendDiagnosticStringForCType(Builder, *static_cast<const CType*>(Data), RecursionDepth);
		}

		// FDynamicallyTypedValueType interface.
		virtual void MarkValueReachable(void* Data, FReferenceCollector& Collector) const override
		{
			MarkValueReachable(*static_cast<CType*>(Data), Collector);
		}
		void MarkValueReachable(CType& Data, FReferenceCollector& Collector) const {}

		virtual void InitializeValue(void* Data) const override
		{
			new(Data) CType();
		}
		virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override
		{
			const FRuntimeType* UnwrappedType = &SourceType;
			while (UnwrappedType->Kind == FRuntimeType::EKind::Dynamic)
			{
				const FDynamicallyTypedValue* SourceValue = static_cast<const FDynamicallyTypedValue*>(SourceData);
				if (&SourceValue->GetType() == &FDynamicallyTypedValue::NullType())
				{
					InitializeValue(DestData);
					return false;
				}
				SourceData = SourceValue->GetDataPointer();
				UnwrappedType = &static_cast<const FRuntimeType&>(SourceValue->GetType());
			}
			if (this == UnwrappedType)
			{
				new(DestData) CType(*static_cast<const CType*>(SourceData));
				return true;
			}
			InitializeValue(DestData);
			return false;
		}
		virtual void DestroyValue(void* Data) const override
		{
			static_cast<CType*>(Data)->~CType();
		}

#if WITH_VERSE_VM
		AUTORTFM_DISABLE virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override
		{
			// Custom conversion code for FVerseRational since it's not known to FNativeConverter
			if constexpr (std::is_same<CType, FVerseRational>::value)
			{
				const FVerseRational& Rational = *static_cast<const FVerseRational*>(Data);
				return ::Verse::VRational::New(Context, ::Verse::VInt(Context, Rational.Numerator), ::Verse::VInt(Context, Rational.Denominator));
			}
			else if constexpr (std::is_same<CType, EVerseAnyEnum>::value)
			{
				VERSE_UNREACHABLE(); // This version of the function must be overridden in a child class
			}
			else if constexpr (std::is_same<CType, FName>::value)
			{
				VERSE_UNREACHABLE(); // The BPVerse dialect's `name` has no VerseVM value yet.
			}
			else
			{
				return ::Verse::FNativeConverter::ToVValue(Context, *static_cast<const CType*>(Data));
			}
		}

		AUTORTFM_DISABLE virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override
		{
			if constexpr (std::is_same_v<CType, EVerseAnyEnum>)
			{
				VERSE_UNREACHABLE(); // This version of the function must be overridden in a child class
			}
			else if constexpr (std::is_same_v<CType, FName>)
			{
				return false; // The BPVerse dialect's `name` has no VerseVM value yet.
			}
			else
			{
				::Verse::TFromVValue<CType> NativeValue;
				if (!::Verse::FNativeConverter::FromVValue(Context, Value, NativeValue).IsReturn())
				{
					return false;
				}
				new (DestData) CType(MoveTemp(NativeValue.Value));
				return true;
			}
		}
#endif

		virtual void SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const override
		{
			SerializeValueImpl(Slot, Data, DefaultData);
		}
		static void SerializeValueImpl(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData)
		{
			CType& Value = Slot.GetUnderlyingArchive().IsLoading() ? *new(Data) CType() : *static_cast<CType*>(Data);
			Slot << Value;
		}

		virtual uint32 GetValueHash(const void* Data) const override
		{
			return GetValueHash(*static_cast<const CType*>(Data));
		}
		uint32 GetValueHash(const CType& Data) const
		{
			return GetTypeHash(Data);
		}

		virtual bool AreIdentical(const void* DataA, const void* DataB) const override
		{
			return AreIdentical(*static_cast<const CType*>(DataA), *static_cast<const CType*>(DataB));
		}
		bool AreIdentical(const CType& DataA, const CType& DataB) const
		{
			return DataA == DataB;
		}

		virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override
		{
			if (TypeB.Kind == EKind::Dynamic)
			{
				return UE::Verse::AreEquivalent(*this, DataA, *static_cast<const FDynamicallyTypedValue*>(DataB));
			}
			return this == &TypeB && AreIdentical(DataA, DataB);
		}

		virtual void InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const override
		{
			InstanceSubobjects(*static_cast<CType*>(Data), static_cast<const CType*>(DefaultData), Owner, InstanceGraph);
		}
		void InstanceSubobjects(CType& Data, const CType* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const {}

		virtual bool HasIntrusiveUnsetOptionalState() const override
		{
			return TPropertyTypeFundamentals<CType>::HasIntrusiveUnsetOptionalState();
		}

		virtual void InitializeIntrusiveUnsetOptionalValue(void* Data) const override
		{
			return TPropertyTypeFundamentals<CType>::InitializeIntrusiveUnsetOptionalValue(Data);
		}

		virtual bool IsIntrusiveOptionalValueSet(const void* Data) const override
		{
			return TPropertyTypeFundamentals<CType>::IsIntrusiveOptionalValueSet(Data);
		}
	};

	template<>
	uint32 TRuntimeTypeFromCType<double>::GetValueHash(const double& Data) const;

	template<>
	inline void TRuntimeTypeFromCType<verse::char8>::SerializeValueImpl(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData)
	{
		TRuntimeTypeFromCType<uint8>::SerializeValueImpl(Slot, Data, DefaultData);
	}

	template<>
	inline bool TRuntimeTypeFromCType<verse::string>::AreIdentical(const verse::string& StringA, const verse::string& StringB) const
	{
		return StringA.Equals(StringB);
	}

	using EContainsReferences = FDynamicallyTypedValueType::EContainsReferences;

	template<>
	constexpr EContainsReferences TRuntimeTypeFromCType<TObjectPtr<UObject>>::ContainsReferenceSpecialize = EContainsReferences::Maybe;
	template<>
	inline void TRuntimeTypeFromCType<TObjectPtr<UObject>>::MarkValueReachable(TObjectPtr<UObject>& Object, FReferenceCollector& Collector) const
	{
		Collector.AddReferencedObject(Object);
	}
	template<>
	VERSENATIVE_API bool TRuntimeTypeFromCType<TObjectPtr<UObject>>::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const;
	template<>
	void TRuntimeTypeFromCType<TObjectPtr<UObject>>::InstanceSubobjects(TObjectPtr<UObject>& Object, const TObjectPtr<UObject>* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const;
#if WITH_VERSE_VM
	template<>
	AUTORTFM_DISABLE VERSENATIVE_API bool TRuntimeTypeFromCType<TObjectPtr<UObject>>::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const;
#endif

	template<>
	constexpr EContainsReferences TRuntimeTypeFromCType<::Verse::FLegacyFunction>::ContainsReferenceSpecialize = EContainsReferences::Maybe;
	template<>
	inline void TRuntimeTypeFromCType<::Verse::FLegacyFunction>::MarkValueReachable(::Verse::FLegacyFunction& Function, FReferenceCollector& Collector) const
	{
		Function.AddReferencedObjects(Collector);
	}
	template<>
	void TRuntimeTypeFromCType<::Verse::FLegacyFunction>::InstanceSubobjects(::Verse::FLegacyFunction& Object, const ::Verse::FLegacyFunction* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const;
	template<>
	inline bool TRuntimeTypeFromCType<TObjectPtr<UObject>>::HasIntrusiveUnsetOptionalState() const
	{
		return TPropertyTypeFundamentals<TNonNullPtr<UObject>>::HasIntrusiveUnsetOptionalState();
	}
	template<>
	inline void TRuntimeTypeFromCType<TObjectPtr<UObject>>::InitializeIntrusiveUnsetOptionalValue(void* Data) const
	{
		return TPropertyTypeFundamentals<TNonNullPtr<UObject>>::InitializeIntrusiveUnsetOptionalValue(Data);
	}
	template<>
	inline bool TRuntimeTypeFromCType<TObjectPtr<UObject>>::IsIntrusiveOptionalValueSet(const void* Data) const
	{
		return TPropertyTypeFundamentals<TNonNullPtr<UObject>>::IsIntrusiveOptionalValueSet(Data);
	}
}

#define DEFINE_VERSE_RUNTIME_TYPE_FROM_C_TYPE(RuntimeTypeKind, CType, ValidExpr) \
	struct FRuntimeType##RuntimeTypeKind : Private::TRuntimeTypeFromCType<CType> \
	{ \
		static VERSENATIVE_API FRuntimeType##RuntimeTypeKind& Get(); \
		VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override; \
		VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override; \
		virtual bool IsValid(const void* Data) const override { return ValidExpr; } \
		VERSENATIVE_API virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override; \
	protected: \
		FRuntimeType##RuntimeTypeKind(EKind InKind = EKind::RuntimeTypeKind) : TRuntimeTypeFromCType(InKind) {} \
	};

DEFINE_VERSE_RUNTIME_TYPE_FROM_C_TYPE(Char8, verse::char8, true)
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeChar8, verse::char8)

DEFINE_VERSE_RUNTIME_TYPE_FROM_C_TYPE(Char32, verse::char32, true)
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeChar32, verse::char32)

DEFINE_VERSE_RUNTIME_TYPE_FROM_C_TYPE(Object, TObjectPtr<UObject>, !!*reinterpret_cast<const TObjectPtr<UObject>*>(Data))
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeObject, TObjectPtr<UObject>)

#if WITH_VERSE_VM
namespace Private
{
	template<>
	VERSENATIVE_API ::Verse::VValue TRuntimeTypeFromCType<::Verse::FLegacyFunction>::ToVValue(::Verse::FAllocationContext Context, const void* Data) const;
	template<>
	AUTORTFM_DISABLE VERSENATIVE_API bool TRuntimeTypeFromCType<::Verse::FLegacyFunction>::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const;
}
#endif

DEFINE_VERSE_RUNTIME_TYPE_FROM_C_TYPE(Function, ::Verse::FLegacyFunction, reinterpret_cast<const ::Verse::FLegacyFunction*>(Data)->IsValid())
#if !WITH_VERSE_VM_LAYOUT
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeFunction, FVerseFunction)
#endif

template<typename ObjectType>
struct TRuntimeTypeTraits<TObjectPtr<const ObjectType>> : TRuntimeTypeTraits<TObjectPtr<ObjectType>>{};

template<typename ObjectType>
struct TRuntimeTypeTraits<TNonNullPtr<ObjectType>>
{
	static std::enable_if_t<std::is_base_of_v<UObject, ObjectType> && !std::is_same_v<UClass, ObjectType>, FRuntimeTypeObject>& GetType()
	{
		return FRuntimeTypeObject::Get();
	}
};

#if !WITH_VERSE_VM_LAYOUT
template<typename FunctionType>
struct TRuntimeTypeTraits<TVerseFunction<FunctionType>> : public TRuntimeTypeTraits<FVerseFunction>
{
};
#endif // !WITH_VERSE_VM_LAYOUT

struct FRuntimeTypeClass : FRuntimeTypeObject
{
	static VERSENATIVE_API FRuntimeTypeClass& Get();

	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;
#if WITH_VERSE_VM
	AUTORTFM_DISABLE VERSENATIVE_API virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override;
	AUTORTFM_DISABLE VERSENATIVE_API virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override;
#endif

	virtual void InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const override
	{
		if (*static_cast<TObjectPtr<UObject>*>(Data))
		{
			Private::TRuntimeTypeFromCType<TObjectPtr<UObject>>::InstanceSubobjects(Data, DefaultData, Owner, InstanceGraph);
		}
	}

	VERSENATIVE_API virtual bool HasIntrusiveUnsetOptionalState() const override;
	VERSENATIVE_API virtual void InitializeIntrusiveUnsetOptionalValue(void* Data) const override;
	VERSENATIVE_API virtual bool IsIntrusiveOptionalValueSet(const void* Data) const override;

protected:
	FRuntimeTypeClass() : FRuntimeTypeObject(EKind::Class) {}
};
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeClass, TObjectPtr<UClass>)

struct FRuntimeTypeLogic : Private::TRuntimeTypeFromCType<bool>
{
	static VERSENATIVE_API FRuntimeTypeLogic& Get();

	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;

	VERSENATIVE_API virtual uint32 GetValueHash(const void* Data) const override;

	VERSENATIVE_API virtual bool AreIdentical(const void* DataA, const void* DataB) const override;
	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override {};

private:
	FRuntimeTypeLogic() : TRuntimeTypeFromCType(EKind::Logic) {}
};
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeLogic, bool)

struct FRuntimeTypeInt64 : Private::TRuntimeTypeFromCType<int64>
{
	static VERSENATIVE_API FRuntimeTypeInt64& Get();

	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override {};

private:
	FRuntimeTypeInt64() : TRuntimeTypeFromCType(EKind::Int64) {}
};
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeInt64, int64);

struct FRuntimeTypeRational : Private::TRuntimeTypeFromCType<FVerseRational>
{
	static VERSENATIVE_API FRuntimeTypeRational& Get();

	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;

	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override {};

private:
	FRuntimeTypeRational() : TRuntimeTypeFromCType(EKind::Rational) {}
};
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeRational, FVerseRational);

struct FRuntimeTypeString : Private::TRuntimeTypeFromCType<verse::string>
{
	static VERSENATIVE_API FRuntimeTypeString& Get();

	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;

	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override {};

private:
	FRuntimeTypeString() : TRuntimeTypeFromCType(EKind::String) {}
};

/**
 * An FName: the value of the BPVerse dialect's `name` type (Solaris, VerseScriptReflection.cpp, storage types), with
 * FName's identity, hash and text. It compares with a `string` too, by FName's rules (see AreEquivalent), the way an
 * int64 compares with a rational. Only the BPVerse dialect generates an FNameProperty, so only it reaches this kind.
 */
struct FRuntimeTypeName : Private::TRuntimeTypeFromCType<FName>
{
	static VERSENATIVE_API FRuntimeTypeName& Get();

	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override {};

private:
	FRuntimeTypeName() : TRuntimeTypeFromCType(EKind::Name) {}
};
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeName, FName);
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeString, verse::string)

struct FRuntimeTypeFloat : Private::TRuntimeTypeFromCType<double>
{
	static VERSENATIVE_API FRuntimeTypeFloat& Get();

	VERSENATIVE_API virtual bool AreIdentical(const void* DataA, const void* DataB) const override;
	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override {};

private:
	FRuntimeTypeFloat() : TRuntimeTypeFromCType(FRuntimeType::EKind::Float) {}
};
VERSE_DEFINE_NONPARAMETRIC_RUNTIME_TYPE(FRuntimeTypeFloat, double)

struct FRuntimeTypeOption : FRuntimeType
{
	static VERSENATIVE_API FRuntimeTypeOption& Get(FRuntimeType& ValueType);

	FRuntimeType& GetValueType() const { return ValueType; }

	VERSENATIVE_API bool IsSet(const void*) const;

	// Verse::FRuntimeType interface.
	VERSENATIVE_API virtual void AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const override;

	// FDynamicallyTypedValueType interface.
	VERSENATIVE_API virtual void MarkReachable(FReferenceCollector& Collector) override;
	VERSENATIVE_API virtual void MarkValueReachable(void* Data, FReferenceCollector& Collector) const override;

	VERSENATIVE_API virtual void InitializeValue(void* Data) const override;
	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;
	VERSENATIVE_API virtual void DestroyValue(void* Data) const override;

#if WITH_VERSE_VM
	AUTORTFM_DISABLE VERSENATIVE_API virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override;
	AUTORTFM_DISABLE VERSENATIVE_API virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override;
#endif

	VERSENATIVE_API virtual void SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	VERSENATIVE_API virtual uint32 GetValueHash(const void* Data) const override;
	VERSENATIVE_API virtual bool AreIdentical(const void* DataA, const void* DataB) const override;
	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;
	VERSENATIVE_API virtual bool IsValid(const void* Data) const override;

	VERSENATIVE_API virtual void InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const override;

	VERSENATIVE_API virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override;

private:
	FRuntimeType& ValueType;
	const bool bValueHasIntrusiveUnsetOptionalState;

protected:
	VERSENATIVE_API explicit FRuntimeTypeOption(FRuntimeType& InValueType);
};
template<typename ValueType>
struct TRuntimeTypeTraits<TOptional<ValueType>>
{
	static FRuntimeTypeOption& GetType()
	{
		return FRuntimeTypeOption::Get(TRuntimeTypeTraits<ValueType>::GetType());
	}
};

template<typename ValueType>
struct TRuntimeTypeTraits<TInterfaceInstance<ValueType>>
{
	static FRuntimeTypeObject& GetType()
	{
		return FRuntimeTypeObject::Get();
	}
};

struct FRuntimeTypeReference : FRuntimeType
{
	static VERSENATIVE_API FRuntimeTypeReference& Get(FRuntimeType& ValueType);

	FRuntimeType& GetValueType() const { return ValueType; }

	// Verse::FRuntimeType interface.
	VERSENATIVE_API virtual void AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const override;

	// FDynamicallyTypedValueType interface.
	VERSENATIVE_API virtual void MarkReachable(FReferenceCollector& Collector) override;
	VERSENATIVE_API virtual void MarkValueReachable(void* Data, FReferenceCollector& Collector) const override;

	VERSENATIVE_API virtual void InitializeValue(void* Data) const override;

	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;

	VERSENATIVE_API virtual void DestroyValue(void* Data) const override;

#if WITH_VERSE_VM
	AUTORTFM_DISABLE VERSENATIVE_API virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override;
	AUTORTFM_DISABLE VERSENATIVE_API virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override;
#endif

	VERSENATIVE_API virtual void SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;

	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	VERSENATIVE_API virtual uint32 GetValueHash(const void* Data) const override;

	VERSENATIVE_API virtual bool AreIdentical(const void* DataA, const void* DataB) const override;

	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;

	VERSENATIVE_API virtual bool IsValid(const void* Data) const override;

	VERSENATIVE_API virtual void InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const override;

	VERSENATIVE_API virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override;

	void* GetPointee(const void* Data) const
	{
		return static_cast<const FReferencePropertyValue*>(Data)->PropertyAddress;
	}

	void SetRef(void* Data, FProperty* Prop, void* Value)
	{
		auto* Ref = static_cast<FReferencePropertyValue*>(Data);
		Ref->Property = Prop;
		Ref->PropertyAddress = static_cast<uint8*>(Value);
	}

 protected:
	VERSENATIVE_API explicit FRuntimeTypeReference(FRuntimeType& InValueType);

 private:
	bool IsSet(const void* Data) const
	{
		return Data && GetPointee(Data) != nullptr;
	}

	FRuntimeType& ValueType;
};

struct FRuntimeTypeArray : FRuntimeType
{
	static VERSENATIVE_API FRuntimeTypeArray& Get(FRuntimeType& ElementType);

	FRuntimeType& GetElementType() const { return ElementType; }

	// Verse::FRuntimeType interface.
	VERSENATIVE_API virtual void AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const override;

	// FDynamicallyTypedValueType interface.
	VERSENATIVE_API virtual void MarkReachable(FReferenceCollector& Collector) override;
	VERSENATIVE_API virtual void MarkValueReachable(void* Data, FReferenceCollector& Collector) const override;

	VERSENATIVE_API virtual void InitializeValue(void* Data) const override;
	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;
	VERSENATIVE_API virtual void DestroyValue(void* Data) const override;

#if WITH_VERSE_VM
	AUTORTFM_DISABLE VERSENATIVE_API virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override;
	AUTORTFM_DISABLE VERSENATIVE_API virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override;
#endif

	VERSENATIVE_API virtual void SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	VERSENATIVE_API virtual uint32 GetValueHash(const void* Data) const override;
	VERSENATIVE_API virtual bool AreIdentical(const void* DataA, const void* DataB) const override;
	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;
	VERSENATIVE_API virtual bool IsValid(const void* Data) const override;

	VERSENATIVE_API virtual void InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const override;

	VERSENATIVE_API virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override;

	VERSENATIVE_API virtual bool HasIntrusiveUnsetOptionalState() const override;
	VERSENATIVE_API virtual void InitializeIntrusiveUnsetOptionalValue(void* Data) const override;
	VERSENATIVE_API virtual bool IsIntrusiveOptionalValueSet(const void* Data) const override;

private:
	FRuntimeType& ElementType;

protected:
	VERSENATIVE_API explicit FRuntimeTypeArray(FRuntimeType& InElementType);
};
template<typename ElementType>
struct TRuntimeTypeTraits<TArray<ElementType>>
{
	static FRuntimeTypeArray& GetType()
	{
		return FRuntimeTypeArray::Get(TRuntimeTypeTraits<ElementType>::GetType());
	}
};

struct FRuntimeTypeMap : FRuntimeType
{
	static VERSENATIVE_API FRuntimeTypeMap& Get(FRuntimeType& KeyType, FRuntimeType& ValueType);

	FRuntimeType& GetKeyType() const { return KeyType; }
	FRuntimeType& GetValueType() const { return ValueType; }

	// Verse::FRuntimeType interface.
	VERSENATIVE_API virtual void AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const override;

	// FDynamicallyTypedValueType interface.
	VERSENATIVE_API virtual void MarkReachable(FReferenceCollector& Collector) override;
	VERSENATIVE_API virtual void MarkValueReachable(void* Data, FReferenceCollector& Collector) const override;

	VERSENATIVE_API virtual void InitializeValue(void* Data) const override;
	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;
	VERSENATIVE_API virtual void DestroyValue(void* Data) const override;

#if WITH_VERSE_VM
	AUTORTFM_DISABLE VERSENATIVE_API virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override;
	AUTORTFM_DISABLE VERSENATIVE_API virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override;
#endif

	VERSENATIVE_API virtual void SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	VERSENATIVE_API virtual uint32 GetValueHash(const void* Data) const override;
	VERSENATIVE_API virtual bool AreIdentical(const void* DataA, const void* DataB) const override;
	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;
	VERSENATIVE_API virtual bool IsValid(const void* Data) const override;

	VERSENATIVE_API virtual void InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const override;

	VERSENATIVE_API virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override;

	VERSENATIVE_API virtual bool HasIntrusiveUnsetOptionalState() const override;
	VERSENATIVE_API virtual void InitializeIntrusiveUnsetOptionalValue(void* Data) const override;
	VERSENATIVE_API virtual bool IsIntrusiveOptionalValueSet(const void* Data) const override;

private:
	FRuntimeType& KeyType;
	FRuntimeType& ValueType;

protected:
	VERSENATIVE_API FRuntimeTypeMap(FRuntimeType& InKeyType, FRuntimeType& InValueType);
};
template<typename KeyType, typename ValueType>
struct TRuntimeTypeTraits<TMap<KeyType, ValueType>>
{
	static FRuntimeTypeMap& GetType()
	{
		return FRuntimeTypeMap::Get(
			TRuntimeTypeTraits<KeyType>::GetType(),
			TRuntimeTypeTraits<ValueType>::GetType());
	}
};

struct FRuntimeTypeTuple : FRuntimeType
{
	static VERSENATIVE_API FRuntimeTypeTuple& Get(TArray<FRuntimeType*>&& ElementTypes);

	const TArray<FRuntimeType*>& GetElementTypes() const { return ElementTypes; }
	int32 NumElements() const { return ElementTypes.Num(); }
	const FRuntimeType& operator[](int32 Index) const { return *ElementTypes[Index]; }

	// Verse::FRuntimeType interface.
	VERSENATIVE_API virtual void AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const override;

	// FDynamicallyTypedValueType interface.
	VERSENATIVE_API virtual void MarkReachable(FReferenceCollector& Collector) override;
	VERSENATIVE_API virtual void MarkValueReachable(void* Data, FReferenceCollector& Collector) const override;

	VERSENATIVE_API virtual void InitializeValue(void* Data) const override;
	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;
	VERSENATIVE_API virtual void DestroyValue(void* Data) const override;

#if WITH_VERSE_VM
	AUTORTFM_DISABLE VERSENATIVE_API virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override;
	AUTORTFM_DISABLE VERSENATIVE_API virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override;
#endif

	VERSENATIVE_API virtual void SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	VERSENATIVE_API virtual uint32 GetValueHash(const void* Data) const override;
	VERSENATIVE_API virtual bool AreIdentical(const void* DataA, const void* DataB) const override;
	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;
	VERSENATIVE_API virtual bool IsValid(const void* Data) const override;

	VERSENATIVE_API virtual void InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const override;

	VERSENATIVE_API virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override;

private:
	TArray<FRuntimeType*> ElementTypes;

protected:
	VERSENATIVE_API explicit FRuntimeTypeTuple(TArray<FRuntimeType*>&& ElementTypes);
};
template<typename... ElementTypes>
struct TRuntimeTypeTraits<verse::tuple<ElementTypes...>>
{
	static FRuntimeTypeTuple& GetType()
	{
		FRuntimeTypeTuple* ResultType = nullptr;

		UE_AUTORTFM_OPEN
		{
			TArray<FRuntimeType*> OutRuntimeTypeArray{&TRuntimeTypeTraits<ElementTypes>::GetType()...};
			ResultType = &FRuntimeTypeTuple::Get(MoveTemp(OutRuntimeTypeArray));
		};

		// Disable the code analysis warning that complains that Result might
		// be null as its only complaining because of the AutoRTFM open above.
		return *ResultType;
	}
};

struct FRuntimeTypeStruct : FRuntimeType
{
	static VERSENATIVE_API FRuntimeTypeStruct& Get(UScriptStruct* Struct);

	struct FField
	{
		FString Name;
		FRuntimeType& Type;
		const FProperty* Property;
		int32 Offset;
	};

	UScriptStruct* GetStruct() const { return Struct; }
	const TArray<FField>& GetFields() const { return Fields; }

	// Verse::FRuntimeType interface.
	VERSENATIVE_API virtual void AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const override;

	// FDynamicallyTypedValueType interface.
	VERSENATIVE_API virtual void MarkReachable(FReferenceCollector& Collector) override;
	VERSENATIVE_API virtual void MarkValueReachable(void* Data, FReferenceCollector& Collector) const override;

	VERSENATIVE_API virtual void InitializeValue(void* Data) const override;
	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;
	VERSENATIVE_API virtual void DestroyValue(void* Data) const override;

#if WITH_VERSE_VM
	AUTORTFM_DISABLE VERSENATIVE_API virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override;
	AUTORTFM_DISABLE VERSENATIVE_API virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override;
#endif

	VERSENATIVE_API virtual void SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const override;

	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	VERSENATIVE_API virtual uint32 GetValueHash(const void* Data) const override;
	VERSENATIVE_API virtual bool AreIdentical(const void* DataA, const void* DataB) const override;
	VERSENATIVE_API virtual bool AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const override;
	VERSENATIVE_API virtual bool IsValid(const void* Data) const override;

	VERSENATIVE_API virtual void InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const override;

	VERSENATIVE_API virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override;

private:
	TObjectPtr<UScriptStruct> Struct;
	TArray<FField> Fields;

protected:
	VERSENATIVE_API explicit FRuntimeTypeStruct(UScriptStruct* Struct, TArray<FField>&& InFields, EContainsReferences ContainsReferences);
};

inline verse::string AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, EVerseAnyEnum Value, uint32 RecursionDepth) { VERSE_UNREACHABLE(); }

struct FRuntimeTypeEnum : Private::TRuntimeTypeFromCType<EVerseAnyEnum>
{
	static VERSENATIVE_API FRuntimeTypeEnum& Get(UEnum* Enum);

	UEnum* GetEnum() const { return Enum; }

	VERSENATIVE_API virtual void AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const override;
	VERSENATIVE_API virtual void MarkReachable(FReferenceCollector& Collector) override;
	VERSENATIVE_API virtual bool TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty = nullptr) const override;

#if WITH_VERSE_VM
	AUTORTFM_DISABLE VERSENATIVE_API virtual ::Verse::VValue ToVValue(::Verse::FAllocationContext Context, const void* Data) const override;
	AUTORTFM_DISABLE VERSENATIVE_API virtual bool InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const override;
#endif

	VERSENATIVE_API virtual void SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const override;
	VERSENATIVE_API virtual void ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const override;
	VERSENATIVE_API virtual bool ImportValueFromText(const TCHAR*& InputString, void* Data, UObject* Parent, FOutputDevice* ErrorText) const override;

	virtual void ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const override {};

protected:
	FRuntimeTypeEnum(UEnum* InEnum)
		: TRuntimeTypeFromCType(EKind::Enumeration)
		, Enum(InEnum)
	{
	}

private:
	TObjectPtr<UEnum> Enum;
};
} // namespace UE::Verse
