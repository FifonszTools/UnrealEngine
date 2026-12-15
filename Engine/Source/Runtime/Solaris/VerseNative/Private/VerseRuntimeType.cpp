// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseRuntimeType.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "HAL/CriticalSection.h"
#include "Logging/LogMacros.h"
#include "Misc/Parse.h"
#include "Misc/ScopeLock.h"
#include "Misc/StructBuilder.h"
#include "UObject/ObjectInstancingGraph.h"
#include "UObject/PropertyOptional.h"
#include "UObject/VerseClassProperty.h"
#include "UObject/VerseStringProperty.h"
#include "Serialization/StructuredArchive.h"
#include "Templates/UniquePtr.h"
#include "ULangUEUtils.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/LegacyFunctionProperty.h"
#include "VerseInteropTypes.h"
#include "VerseVM/VVMFloatPrinting.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMObjectPrinting.h"
#include "VerseVM/VVMTextPrinting.h"
#include "VerseVM/VVMUnreachable.h"
#include "VerseVM/VVMValuePrinting.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/VVMVerseStruct.h"
#include "VerseString.h"
#include "AutoRTFM.h"
#include "Math/PreciseFP.h"

#include "uLang/Common/Misc/MathUtils.h"
#include "uLang/Common/Text/UTF8StringView.h"
#include "uLang/Common/Text/VerseStringEscaping.h"

#include <limits>

#if WITH_VERSE_VM
#include "VerseVM/Inline/VVMArrayBaseInline.h"
#include "VerseVM/Inline/VVMIntInline.h"
#include "VerseVM/Inline/VVMMapInline.h"
#include "VerseVM/Inline/VVMNativeStructInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMEnumeration.h"
#include "VerseVM/VVMEnumerator.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMInt.h"
#include "VerseVM/VVMMap.h"
#include "VerseVM/VVMNativeRef.h"
#include "VerseVM/VVMNativeString.h"
#include "VerseVM/Inline/VVMObjectInline.h"
#include "VerseVM/Inline/VVMShapeInline.h"
#include "VerseVM/VVMNativeStruct.h"
#include "VerseVM/VVMOption.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMValueObject.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogVerseRuntimeType, Display, All);

namespace {
bool UnwrapDynamicSource(const void*& InOutSourceData, const UE::Verse::FRuntimeType*& InOutSourceType)
{
	while (InOutSourceType->Kind == UE::Verse::FRuntimeType::EKind::Dynamic)
	{
		const UE::FDynamicallyTypedValue* SourceValue = static_cast<const UE::FDynamicallyTypedValue*>(InOutSourceData);
		if (&SourceValue->GetType() == &UE::FDynamicallyTypedValue::NullType())
		{
			return false;
		}
		InOutSourceData = SourceValue->GetDataPointer();
		InOutSourceType = &static_cast<const UE::Verse::FRuntimeType&>(SourceValue->GetType());
	}
	return true;
}

bool IsTupleStruct(const UScriptStruct* Struct)
{
	const UVerseStruct* VerseStruct = Cast<UVerseStruct>(Struct);
	return VerseStruct && VerseStruct->IsTuple();
}

bool IsEmptyTupleStruct(const UE::Verse::FRuntimeTypeStruct& StructType)
{
	const UScriptStruct* Struct = StructType.GetStruct();
	if (!IsTupleStruct(Struct))
	{
		return false;
	}
	const int32 NumFields = StructType.GetFields().Num();
	if (NumFields == 0)
	{
		return true;
	}
	return NumFields == 1
		&& Struct->ChildProperties
		&& Struct->ChildProperties->GetFName() == UVerseClass::StructPaddingDummyName
		&& Struct->ChildProperties->Next == nullptr;
}

bool DoesObjectFitProperty(const FProperty& DestProperty, const UObject* Obj)
{
	const FObjectProperty* ObjProp = CastField<FObjectProperty>(&DestProperty);
	if (!ObjProp)
	{
		return false;
	}
	if (!Obj)
	{
		return !ObjProp->HasAnyPropertyFlags(CPF_NonNullable);
	}
	const UClass* ExpectedClass = ObjProp->PropertyClass;
	if (!ExpectedClass)
	{
		return false;
	}
	if (ExpectedClass->HasAnyClassFlags(CLASS_Interface))
	{
		return Obj->GetClass()->ImplementsInterface(ExpectedClass);
	}
	return Obj->IsA(ExpectedClass);
}

struct FVerseRuntimeTypeCache
{
	template<typename KeyType, typename ValueType>
	struct TTypeMap
	{
		template<typename CreateThunkType>
		ValueType& GetOrCreate(const KeyType& Key, CreateThunkType CreateThunk)
		{
			TUniquePtr<ValueType>& ValueRef = Map.FindOrAdd(Key);
			if (!ValueRef)
			{
				const int32 MapNum = Map.Num();
				TUniquePtr<ValueType> ValueUniquePtr{CreateThunk()};
				check(MapNum == Map.Num()); // Check that CreateThunk didn't possibly invalidate the Map.
				ValueRef = MoveTemp(ValueUniquePtr);
			}
			return *ValueRef.Get();
		}

		ValueType* Get(const KeyType& Key)
		{
			if (TUniquePtr<ValueType>* ValuePtr = Map.Find(Key))
			{
				check(ValuePtr->Get());
				return ValuePtr->Get();
			}
			else
			{
				return nullptr;
			}
		}

		void Add(const KeyType& Key, ValueType& Value)
		{
			Map.Add(Key, TUniquePtr<ValueType>(&Value));
		}

		// This unmarks types that are no longer reachable and
		// queues them up for deletion so that they can be deleted post-purging of `UObject`s, since otherwise the
		// `UObject` destructor will call `FRuntimeType::DestroyValue` after the type's destructor has already been
		// called and cause a use-after-free.
		void QueueUnreachablesForRemoval()
		{
			for (typename TMap<KeyType, TUniquePtr<ValueType>>::TIterator MapIt(Map); MapIt; ++MapIt)
			{
				if (!MapIt.Value()->IsReachable())
				{
					TypesQueuedForDeletion.Add(MoveTemp(MapIt.Value()));
					MapIt.RemoveCurrent();
				}
				else
				{
					MapIt.Value()->UnmarkReachable();
				}
			}
		}

		void DeleteUnreachable()
		{
			TypesQueuedForDeletion.Empty();  // Should remove all remaining references to the `TUniquePtr`s, so they should get their destructors called.
		}

	private:
		TMap<KeyType, TUniquePtr<ValueType>> Map;
		TArray<TUniquePtr<ValueType>> TypesQueuedForDeletion;
	};

	FCriticalSection Mutex;

	TTypeMap<UE::Verse::FRuntimeType*, UE::Verse::FRuntimeTypeOption> OptionTypes;
	TTypeMap<UE::Verse::FRuntimeType*, UE::Verse::FRuntimeTypeReference> ReferenceTypes;
	TTypeMap<UE::Verse::FRuntimeType*, UE::Verse::FRuntimeTypeArray> ArrayTypes;
	TTypeMap<TTuple<UE::Verse::FRuntimeType*, UE::Verse::FRuntimeType*>, UE::Verse::FRuntimeTypeMap> MapTypes;
	TTypeMap<TArray<UE::Verse::FRuntimeType*>, UE::Verse::FRuntimeTypeTuple> TupleTypes;
	TTypeMap<UEnum*, UE::Verse::FRuntimeTypeEnum> EnumTypes;
	TTypeMap<UStruct*, UE::Verse::FRuntimeTypeStruct> StructTypes;
	
	static FVerseRuntimeTypeCache& Get()
	{
		static FVerseRuntimeTypeCache Cache;
		return Cache;
	}

private:
	FVerseRuntimeTypeCache()
	{
		PostReachabilityAnalysisHandle = FCoreUObjectDelegates::PostReachabilityAnalysis.AddRaw(this, &FVerseRuntimeTypeCache::QueueUnreachableTypesForRemoval);
		PostGCPurgeHandle = FCoreUObjectDelegates::GetPostPurgeGarbageDelegate().AddRaw(this, &FVerseRuntimeTypeCache::PurgeUnreachableTypes);
	}

	~FVerseRuntimeTypeCache()
	{
		FCoreUObjectDelegates::PostReachabilityAnalysis.Remove(PostReachabilityAnalysisHandle);
		FCoreUObjectDelegates::GetPostPurgeGarbageDelegate().Remove(PostGCPurgeHandle);
	}

	void QueueUnreachableTypesForRemoval()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FVerseRuntimeTypeCache::QueueUnreachableTypesForRemoval);
		FScopeLock ScopedLock(&Mutex);
		OptionTypes.QueueUnreachablesForRemoval();
		ReferenceTypes.QueueUnreachablesForRemoval();
		ArrayTypes.QueueUnreachablesForRemoval();
		MapTypes.QueueUnreachablesForRemoval();
		TupleTypes.QueueUnreachablesForRemoval();
		EnumTypes.QueueUnreachablesForRemoval();
		StructTypes.QueueUnreachablesForRemoval();
	}

	void PurgeUnreachableTypes()
	{
		FScopeLock ScopedLock(&Mutex);
		OptionTypes.DeleteUnreachable();
		ReferenceTypes.DeleteUnreachable();
		ArrayTypes.DeleteUnreachable();
		MapTypes.DeleteUnreachable();
		TupleTypes.DeleteUnreachable();
		EnumTypes.DeleteUnreachable();
		StructTypes.DeleteUnreachable();
	}

	FDelegateHandle PostReachabilityAnalysisHandle;
	FDelegateHandle PostGCPurgeHandle;
};


FScriptMapLayout CalcMapLayout(const UE::Verse::FRuntimeTypeMap& MapType)
{
	return FScriptMap::GetScriptLayout(
		IntCastChecked<int32>(MapType.GetKeyType().GetNumBytes()),
		MapType.GetKeyType().GetMinAlignment(),
		IntCastChecked<int32>(MapType.GetValueType().GetNumBytes()),
		MapType.GetValueType().GetMinAlignment());
}

int32 CoerceSizeToInt32(SIZE_T Size)
{
	check(Size <= INT_MAX);
	return static_cast<int32>(Size);
}

FStructBuilder CalcTupleNumBytesAndAlignment(const TArray<UE::Verse::FRuntimeType*>& ElementTypes)
{
	FStructBuilder StructBuilder;
	for (UE::Verse::FRuntimeType* ElementType : ElementTypes)
	{
		StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
	}
	if (ElementTypes.IsEmpty())
	{
		// Empty tuple occupies one padding byte, matching its reflected struct layout.
		StructBuilder.AddMember(1, 1);
	}
	return StructBuilder;
}

void InitializeEmptyTuplePadding(const TArray<UE::Verse::FRuntimeType*>& ElementTypes, void* Data)
{
	if (ElementTypes.IsEmpty())
	{
		*static_cast<uint8*>(Data) = 0;
	}
}

SIZE_T CalcTupleNumBytes(const TArray<UE::Verse::FRuntimeType*>& ElementTypes)
{
	return CalcTupleNumBytesAndAlignment(ElementTypes).GetSize();
}

uint8 CalcTupleMinAlignmentLog2(const TArray<UE::Verse::FRuntimeType*>& ElementTypes)
{
	return static_cast<uint8>(FMath::CeilLogTwo(CalcTupleNumBytesAndAlignment(ElementTypes).GetAlignment()));
}

UE::FDynamicallyTypedValueType::EContainsReferences AnyElementContainsReferences(const TArray<UE::Verse::FRuntimeType*>& ElementTypes)
{
	using EContainsReferences = UE::FDynamicallyTypedValueType::EContainsReferences;
	for (UE::Verse::FRuntimeType* ElementType : ElementTypes)
	{
		if (ElementType->GetContainsReferences() != EContainsReferences::DoesNot)
		{
			return EContainsReferences::Maybe;
		}
	}
	return EContainsReferences::DoesNot;
}

bool AreTupleAndArrayEquivalent(const UE::Verse::FRuntimeTypeTuple& TupleType, const void* TupleData, const UE::Verse::FRuntimeTypeArray& ArrayType, const void* ArrayData)
{
	const FScriptArray* Array = static_cast<const FScriptArray*>(ArrayData);
	auto NumElements = TupleType.NumElements();
	if (NumElements != Array->Num())
	{
		return false;
	}
	FStructBuilder StructBuilderA;
	const uint8* TupleElementsData = static_cast<const uint8*>(TupleData);
	const uint8* ArrayElementsData = static_cast<const uint8*>(Array->GetData());
	SIZE_T ArrayElementNumBytes = ArrayType.GetElementType().GetNumBytes();
	for (int32 I = 0; I != NumElements; ++I)
	{
		const UE::Verse::FRuntimeType& TupleElementType = *TupleType.GetElementTypes()[I];
		const int32 TupleElementOffset = StructBuilderA.AddMember(
			CoerceSizeToInt32(TupleElementType.GetNumBytes()),
			TupleElementType.GetMinAlignment());
		if (!TupleElementType.AreEquivalent(
			TupleElementsData + TupleElementOffset,
			ArrayType.GetElementType(),
			ArrayElementsData + I * ArrayElementNumBytes))
		{
			return false;
		}
	}
	return true;
}

template<typename ResultType>
ResultType* FindImportedObject(UObject* Parent, const TCHAR* Text, FOutputDevice* ErrorText)
{
	UObject* Result = nullptr;

	// if we have a parent, look in the parent, then it's outer, then it's outer, ... 
	// this is because exported object properties that point to objects in the level aren't
	// fully qualified, and this will step up the nested object chain to solve any name
	// collisions within a nested object tree
	UObject* ScopedSearchRoot = Parent;
	while (!Result && ScopedSearchRoot)
	{
		Result = StaticFindObjectSafe(ResultType::StaticClass(), ScopedSearchRoot, Text);
		ScopedSearchRoot = ScopedSearchRoot->GetOuter();
	}

	if (!Result)
	{
		// attempt to find a fully qualified object
		Result = StaticFindObjectSafe(ResultType::StaticClass(), nullptr, Text);
	}

	// If we still can't find it, try to load it. (Only try to load fully qualified names)
	if (!Result && !UE::IsSavingPackage())
	{
		const uint32 LoadFlags = LOAD_NoWarn | LOAD_FindIfFail;

		ErrorText->Logf(ELogVerbosity::Verbose, TEXT("FindImportedObject is attempting to import [%s] with StaticLoadObject"), Text);
		Result = StaticLoadObject(ResultType::StaticClass(), nullptr, Text, nullptr, LoadFlags, nullptr, true);
	}

	// if we found an object, and we have a parent, make sure we are in the same package or share an outer if the found object is private, unless it's a cross level property
	if (Result && !Result->HasAnyFlags(RF_Public) && Parent
		&& Result->GetOutermostObject() != Parent->GetOutermostObject()
		&& Result->GetPackage() != Parent->GetPackage())
	{
		ErrorText->Logf(ELogVerbosity::Error, TEXT("Illegal TEXT reference to a private object in external package (%s) from referencer (%s).  Import failed..."), *Result->GetFullName(), *Parent->GetFullName());
		return nullptr;
	}

	return CastChecked<ResultType>(Result);
}

template<typename VerseRuntimeType, typename UnrealType>
bool ImportUnrealTypeFromString(const TCHAR*& InputCursor, VerseRuntimeType*& OutValue, FOutputDevice* ErrorText)
{
	if (*InputCursor != TEXT('('))
	{
		return false;
	}
	++InputCursor;

	const TCHAR* NameStart = InputCursor;
	while (*InputCursor && *InputCursor != TEXT(')'))
	{
		++InputCursor;
	}
	if (InputCursor == NameStart)
	{
		return false;
	}
	const size_t NumTCHARs = InputCursor - NameStart;
	const FString TypePath(FStringView(NameStart, IntCastChecked<int32>(NumTCHARs)));

	if (*InputCursor != TEXT(')'))
	{
		return false;
	}
	++InputCursor;

	UnrealType* UnrealValue = FindImportedObject<UnrealType>(nullptr, *TypePath, ErrorText);
	OutValue = UnrealValue ? &VerseRuntimeType::Get(UnrealValue) : nullptr;
	return !!OutValue;
}

template<typename IntType>
void ExportIntegerValueToText(FString& OutputString, const IntType& Value)
{
	OutputString += LexToString(Value);
}

template<typename IntType>
bool ImportIntegerValueFromText(const TCHAR*& InputCursor, IntType& Value)
{
	const TCHAR* Start = InputCursor;

	if (*InputCursor == TEXT('-') || *InputCursor == TEXT('+'))
	{
		++InputCursor;
	}

	bool bValid = false;
	while (*InputCursor >= '0' && *InputCursor <= '9')
	{
		++InputCursor;
		bValid = true;
	}

	if (!bValid)
	{
		return false;
	}

	// TODO: return false for out-of-range inputs.
	LexFromString(Value, Start);
	return true;
}
}

void UE::Verse::ExportRuntimeTypeToText(FString& OutputString, UE::Verse::FRuntimeType& Type)
{
	using namespace UE::Verse;
	switch (Type.Kind)
	{
	case FRuntimeType::EKind::Dynamic: OutputString += TEXT("any"); break;
	case FRuntimeType::EKind::Logic: OutputString += TEXT("logic"); break;
	case FRuntimeType::EKind::Float: OutputString += TEXT("float"); break;
	case FRuntimeType::EKind::Char8: OutputString += TEXT("char8"); break;
	case FRuntimeType::EKind::Char32: OutputString += TEXT("char32"); break;
	case FRuntimeType::EKind::Int64: OutputString += TEXT("int64"); break;
	case FRuntimeType::EKind::Rational: OutputString += TEXT("rational"); break;
	case FRuntimeType::EKind::String: OutputString += TEXT("string"); break;
	case FRuntimeType::EKind::Name: OutputString += TEXT("name"); break;
	case FRuntimeType::EKind::Class: OutputString += TEXT("class"); break;
	case FRuntimeType::EKind::Object: OutputString += TEXT("object"); break;
	case FRuntimeType::EKind::Function: OutputString += TEXT("function"); break;
	case FRuntimeType::EKind::Option:
		OutputString += TEXT("option(");
		ExportRuntimeTypeToText(OutputString, static_cast<FRuntimeTypeOption&>(Type).GetValueType());
		OutputString += TEXT(')');
		break;
	case FRuntimeType::EKind::Reference:
		OutputString += TEXT("ref(");
		ExportRuntimeTypeToText(OutputString, static_cast<FRuntimeTypeReference&>(Type).GetValueType());
		OutputString += TEXT(')');
		break;
	case FRuntimeType::EKind::Array:
		OutputString += TEXT("array(");
		ExportRuntimeTypeToText(OutputString, static_cast<FRuntimeTypeArray&>(Type).GetElementType());
		OutputString += TEXT(')');
		break;
	case FRuntimeType::EKind::Map:
		OutputString += TEXT("map(");
		ExportRuntimeTypeToText(OutputString, static_cast<FRuntimeTypeMap&>(Type).GetKeyType());
		OutputString += TEXT(',');
		ExportRuntimeTypeToText(OutputString, static_cast<FRuntimeTypeMap&>(Type).GetValueType());
		OutputString += TEXT(')');
		break;
	case FRuntimeType::EKind::Tuple:
	{
		OutputString += TEXT("tuple(");
		FRuntimeTypeTuple& TupleType = static_cast<FRuntimeTypeTuple&>(Type);
		bool bFirstElement = true;
		for (FRuntimeType* ElementType : TupleType.GetElementTypes())
		{
			if (!bFirstElement)
			{
				OutputString += TEXT(',');
			}
			bFirstElement = false;
			ExportRuntimeTypeToText(OutputString, *ElementType);
		}
		OutputString += TEXT(')');
		break;
	}
	case FRuntimeType::EKind::Struct:
	{
		OutputString += TEXT("struct(");
		OutputString += static_cast<FRuntimeTypeStruct&>(Type).GetStruct()->GetPathName();
		OutputString += TEXT(')');
		break;
	}
	case FRuntimeType::EKind::Enumeration:
	{
		OutputString += TEXT("enum(");
		OutputString += static_cast<FRuntimeTypeEnum&>(Type).GetEnum()->GetPathName();
		OutputString += TEXT(')');
		break;
	}
	default: UE_LOGF(LogVerseRuntimeType, Fatal, "Unknown Verse runtime type kind %d", int(Type.Kind));
	};
}

UE::Verse::FRuntimeType* UE::Verse::ImportRuntimeTypeFromText(const TCHAR*& InputCursor, FOutputDevice* ErrorText)
{
	using namespace UE::Verse;
	FString KindString;
	InputCursor = FPropertyHelpers::ReadToken(InputCursor, KindString);
	if      (KindString == "any"     ) { return &FRuntimeTypeDynamic ::Get(); }
	else if (KindString == "logic"   ) { return &FRuntimeTypeLogic   ::Get(); }
	else if (KindString == "float"   ) { return &FRuntimeTypeFloat   ::Get(); }
	else if (KindString == "char8"   ) { return &FRuntimeTypeChar8   ::Get(); }
	else if (KindString == "char32"  ) { return &FRuntimeTypeChar32  ::Get(); }
	else if (KindString == "int64"   ) { return &FRuntimeTypeInt64   ::Get(); }
	else if (KindString == "string"  ) { return &FRuntimeTypeString  ::Get(); }
	else if (KindString == "name"    ) { return &FRuntimeTypeName    ::Get(); }
	else if (KindString == "class"   ) { return &FRuntimeTypeClass   ::Get(); }
	else if (KindString == "object"  ) { return &FRuntimeTypeObject  ::Get(); }
	else if (KindString == "function") { return &FRuntimeTypeFunction::Get(); }
	else if (KindString == "option")
	{
		if (*InputCursor != TEXT('('))
		{
			return nullptr;
		}
		++InputCursor;

		FRuntimeType* ValueType = ImportRuntimeTypeFromText(InputCursor, ErrorText);
		if (!ValueType)
		{
			return nullptr;
		}

		if (*InputCursor != TEXT(')'))
		{
			return nullptr;
		}
		++InputCursor;

		return &FRuntimeTypeOption::Get(*ValueType);
	}
	else if (KindString == "array")
	{
		if (*InputCursor != TEXT('('))
		{
			return nullptr;
		}
		++InputCursor;

		FRuntimeType* ElementType = ImportRuntimeTypeFromText(InputCursor, ErrorText);
		if (!ElementType)
		{
			return nullptr;
		}

		if (*InputCursor != TEXT(')'))
		{
			return nullptr;
		}
		++InputCursor;

		return &FRuntimeTypeArray::Get(*ElementType);
	}
	else if (KindString == "map")
	{
		if (*InputCursor != TEXT('('))
		{
			return nullptr;
		}
		++InputCursor;

		FRuntimeType* KeyType = ImportRuntimeTypeFromText(InputCursor, ErrorText);
		if (!KeyType)
		{
			return nullptr;
		}

		if (*InputCursor != TEXT(','))
		{
			return nullptr;
		}
		++InputCursor;

		FRuntimeType* ValueType = ImportRuntimeTypeFromText(InputCursor, ErrorText);
		if (!ValueType)
		{
			return nullptr;
		}

		if (*InputCursor != TEXT(')'))
		{
			return nullptr;
		}
		++InputCursor;

		return &FRuntimeTypeMap::Get(*KeyType, *ValueType);
	}
	else if (KindString == "tuple")
	{
		if (*InputCursor != TEXT('('))
		{
			return nullptr;
		}
		++InputCursor;

		TArray<FRuntimeType*> ElementTypes;
		ElementTypes.Reserve(8);

		if (*InputCursor != TEXT(')'))
		{
			while (true)
			{
				FRuntimeType* ElementType = ImportRuntimeTypeFromText(InputCursor, ErrorText);
				if (!ElementType)
				{
					return nullptr;
				}
				ElementTypes.Add(ElementType);

				if (*InputCursor == TEXT(','))
				{
					++InputCursor;
				}
				else
				{
					break;
				}
			}
		}

		if (*InputCursor != TEXT(')'))
		{
			return nullptr;
		}
		++InputCursor;

		UE::Verse::FRuntimeType* ResultType = nullptr;
		UE_AUTORTFM_OPEN
		{
			TArray<FRuntimeType*> OutElementTypes = ElementTypes;

			ResultType = &FRuntimeTypeTuple::Get(MoveTemp(OutElementTypes));
		};

		return ResultType;
	}
	else if (KindString == "struct")
	{
		FRuntimeTypeStruct* StructType = nullptr;
		if (!ImportUnrealTypeFromString<FRuntimeTypeStruct, UScriptStruct>(InputCursor, StructType, ErrorText))
		{
			return nullptr;
		}
		return StructType;
	}
	else if (KindString == "enum")
	{
		FRuntimeTypeEnum* EnumType = nullptr;
		if (!ImportUnrealTypeFromString<FRuntimeTypeEnum, UEnum>(InputCursor, EnumType, ErrorText))
		{
			return nullptr;
		}
		return EnumType;
	}
	else
	{
		return nullptr;
	}
}

namespace UE::Verse {

bool DoesClassObjectFitProperty(const FProperty& DestProperty, const UObject* RawObj)
{
	if (const FClassProperty* ClassProp = CastField<FClassProperty>(&DestProperty))
	{
		if (!RawObj)
		{
			return !CastField<FVerseClassProperty>(ClassProp)
				&& !ClassProp->HasAnyPropertyFlags(CPF_NonNullable);
		}
		const UClass* ClassObj = Cast<UClass>(RawObj);
		if (!ClassObj)
		{
			return false;
		}
		if (const UClass* MetaClass = ClassProp->MetaClass)
		{
			const bool bMatchesMeta = MetaClass->HasAnyClassFlags(CLASS_Interface)
				? (ClassObj == MetaClass || ClassObj->ImplementsInterface(MetaClass))
				: ClassObj->IsChildOf(MetaClass);
			if (!bMatchesMeta)
			{
				return false;
			}
		}
		if (const FVerseClassProperty* VerseClassProp = CastField<FVerseClassProperty>(ClassProp))
		{
			if ((VerseClassProp->bRequiresConcrete && !FVerseClassProperty::StaticIsClassConcrete(ClassObj))
				|| (VerseClassProp->bRequiresCastable && !FVerseClassProperty::StaticIsClassCastable(ClassObj)))
			{
				return false;
			}
		}
		return true;
	}
	return DoesObjectFitProperty(DestProperty, RawObj);
}

UE::Verse::FRuntimeType& GetRuntimeTypeFromProperty(FProperty* Property)
{
	using namespace UE::Verse;
	if (CastField<FVerseDynamicProperty>(Property))
	{
		return FRuntimeTypeDynamic::Get();
	}
	else if (CastField<FDoubleProperty>(Property))
	{
		return FRuntimeTypeFloat::Get();
	}
	else if (CastField<FVerseFunctionProperty>(Property))
	{
		return FRuntimeTypeFunction::Get();
	}
	else if (CastField<FBoolProperty>(Property))
	{
		return FRuntimeTypeLogic::Get();
	}
	else if (FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
	{
		if (CastField<FClassProperty>(ObjectProperty)
			|| (ObjectProperty->PropertyClass && ObjectProperty->PropertyClass->IsChildOf<UStruct>()))
		{
			return FRuntimeTypeClass::Get();
		}
		return FRuntimeTypeObject::Get();
	}
	else if (FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
	{
		return FRuntimeTypeEnum::Get(EnumProperty->GetEnum());
	}
	else if (CastField<FByteProperty>(Property))
	{
		return FRuntimeTypeChar8::Get();
	}
	else if (CastField<FIntProperty>(Property))
	{
		return FRuntimeTypeChar32::Get();
	}
	else if (CastField<FInt64Property>(Property))
	{
		return FRuntimeTypeInt64::Get();
	}
	else if (CastField<FNameProperty>(Property))
	{
		return FRuntimeTypeName::Get();
	}
	else if (FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		return FRuntimeTypeStruct::Get(StructProperty->Struct);
	}
	else if (FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
	{
		return FRuntimeTypeArray::Get(GetRuntimeTypeFromProperty(ArrayProperty->Inner));
	}
	else if (FVerseStringProperty* StringProperty = CastField<FVerseStringProperty>(Property))
	{
		return FRuntimeTypeString::Get();
	}
	else if (FMapProperty* MapProperty = CastField<FMapProperty>(Property))
	{
		return FRuntimeTypeMap::Get(
			GetRuntimeTypeFromProperty(MapProperty->KeyProp),
			GetRuntimeTypeFromProperty(MapProperty->ValueProp));
	}
	else if (FOptionalProperty* OptionProperty = CastField<FOptionalProperty>(Property))
	{
		return FRuntimeTypeOption::Get(GetRuntimeTypeFromProperty(OptionProperty->GetValueProperty()));
	}
	else
	{
		UE_LOGF(LogVerseRuntimeType, Fatal, "Couldn't determine the runtime type for %ls", *Property->GetFullName());
		VERSE_UNREACHABLE();
	}
}

void operator<<(FStructuredArchive::FSlot Slot, FRuntimeType*& Type)
{
	#define VISIT_KIND(Name) static FName KindName_##Name(#Name);
	VERSE_ENUM_RUNTIME_TYPE_KINDS(VISIT_KIND)
	#undef VISIT_KIND

	FArchive& Ar = Slot.GetUnderlyingArchive();
	FStructuredArchive::FRecord Record = Slot.EnterRecord();
	FStructuredArchive::FSlot KindField = Record.EnterField(TEXT("Kind"));
	if (Ar.IsLoading())
	{
		// Load the name of the type kind.
		FName KindName;
		KindField << KindName;

		// Map the name to the FRuntimeType::EKind enumerator.
		FRuntimeType::EKind Kind = FRuntimeType::EKind::Dynamic;
		bool bKindIsValid = false;
		#define VISIT_KIND(Name) if (KindName == KindName_##Name) { Kind = FRuntimeType::EKind::Name; bKindIsValid = true; }
		VERSE_ENUM_RUNTIME_TYPE_KINDS(VISIT_KIND)
		#undef VISIT_KIND
		if (!bKindIsValid)
		{
			UE_LOGF(LogVerseRuntimeType, Fatal, "Unknown Verse runtime type kind name '%ls'", *KindName.ToString());
		}

		// Deserialize the type parameters and find/create the corresponding FRuntimeType.
		switch(Kind)
		{
		case FRuntimeType::EKind::Dynamic: Type = &FRuntimeTypeDynamic::Get(); break;
		case FRuntimeType::EKind::Logic: Type = &FRuntimeTypeLogic::Get(); break;
		case FRuntimeType::EKind::Float: Type = &FRuntimeTypeFloat::Get(); break;
		case FRuntimeType::EKind::Char8: Type = &FRuntimeTypeChar8::Get(); break;
		case FRuntimeType::EKind::Char32: Type = &FRuntimeTypeChar32::Get(); break;
		case FRuntimeType::EKind::Int64: Type = &FRuntimeTypeInt64::Get(); break;
		case FRuntimeType::EKind::Rational: Type = &FRuntimeTypeRational::Get(); break;
		case FRuntimeType::EKind::String: Type = &FRuntimeTypeString::Get(); break;
		case FRuntimeType::EKind::Name: Type = &FRuntimeTypeName::Get(); break;
		case FRuntimeType::EKind::Class: Type = &FRuntimeTypeClass::Get(); break;
		case FRuntimeType::EKind::Object: Type = &FRuntimeTypeObject::Get(); break;
		case FRuntimeType::EKind::Function: Type = &FRuntimeTypeFunction::Get(); break;
		case FRuntimeType::EKind::Option:
		{
			FRuntimeType* ValueType = nullptr;
			Record.EnterField(TEXT("ValueType")) << ValueType;
			check(ValueType);
			Type = &FRuntimeTypeOption::Get(*ValueType);
			break;
		}
		case FRuntimeType::EKind::Reference:
		{
			FRuntimeType* ValueType = nullptr;
			Record.EnterField(TEXT("ValueType")) << ValueType;
			check(ValueType);
			Type = &FRuntimeTypeReference::Get(*ValueType);
			break;
		}
		case FRuntimeType::EKind::Array:
		{
			FRuntimeType* ElementType = nullptr;
			Record.EnterField(TEXT("ElementType")) << ElementType;
			check(ElementType);
			Type = &FRuntimeTypeArray::Get(*ElementType);
			break;
		}
		case FRuntimeType::EKind::Map:
		{
			FRuntimeType* KeyType = nullptr;
			FRuntimeType* ValueType = nullptr;
			Record.EnterField(TEXT("KeyType")) << KeyType;
			Record.EnterField(TEXT("ValueType")) << ValueType;
			check(KeyType);
			check(ValueType);
			Type = &FRuntimeTypeMap::Get(*KeyType, *ValueType);
			break;
		}
		case FRuntimeType::EKind::Tuple:
		{
			int32 NumElementTypes = 0;
			FStructuredArchive::FArray Array = Record.EnterArray(TEXT("ElementTypes"), NumElementTypes);
			TArray<FRuntimeType*> ElementTypes;
			ElementTypes.Reserve(8);
			for (int32 ElementIndex = 0; ElementIndex < NumElementTypes; ++ElementIndex)
			{
				FStructuredArchive::FSlot ElementSlot = Array.EnterElement();
				FRuntimeType* ElementType = nullptr;
				ElementSlot << ElementType;
				check(ElementType);
				ElementTypes.Add(ElementType);
			}

			UE::Verse::FRuntimeType* ResultType = nullptr;
			UE_AUTORTFM_OPEN
			{
				TArray<FRuntimeType*> OutElementTypes = ElementTypes;

				ResultType = &FRuntimeTypeTuple::Get(MoveTemp(OutElementTypes));
			};

			Type = ResultType;
			break;
		}
		case FRuntimeType::EKind::Struct:
		{
			UScriptStruct* Struct = nullptr;
			Record.EnterField(TEXT("Struct")) << Struct;
			Type = &FRuntimeTypeStruct::Get(Struct);
			break;
		}
		case FRuntimeType::EKind::Enumeration:
		{
			UEnum* Enum = nullptr;
			Record.EnterField(TEXT("Enum")) << Enum;
			Type = &FRuntimeTypeEnum::Get(Enum);
			break;
		}
		default:
			UE_LOGF(LogVerseRuntimeType, Fatal, "Unknown Verse runtime type kind %d", int(Kind));
			break;
		};
	}
	else
	{
		// Necessary to convince static analysis that Type!=nullptr.
		ULANG_ASSERT(Type);

		// Map the FRuntimeType::EKind enumerator to a name and serialize it.
		FName KindName;
		switch (Type->Kind)
		{
		#define VISIT_KIND(Name) case FRuntimeType::EKind::Name: KindName = KindName_##Name; break;
		VERSE_ENUM_RUNTIME_TYPE_KINDS(VISIT_KIND)
		#undef VISIT_KIND
		default:
			UE_LOGF(LogVerseRuntimeType, Fatal, "Unknown Verse runtime type kind %d", int(Type->Kind));
		}
		KindField << KindName;

		// Save kind-specific type fields.
		switch (Type->Kind)
		{
		case FRuntimeType::EKind::Dynamic:
		case FRuntimeType::EKind::Logic:
		case FRuntimeType::EKind::Float:
		case FRuntimeType::EKind::Char8:
		case FRuntimeType::EKind::Char32:
		case FRuntimeType::EKind::Int64:
		case FRuntimeType::EKind::Rational:
		case FRuntimeType::EKind::String:
		case FRuntimeType::EKind::Name:
		case FRuntimeType::EKind::Class:
		case FRuntimeType::EKind::Object:
		case FRuntimeType::EKind::Function:
			break;
		case FRuntimeType::EKind::Option:
		{
			FRuntimeType* ValueType = &static_cast<FRuntimeTypeOption*>(Type)->GetValueType();
			Record.EnterField(TEXT("ValueType")) << ValueType;
			break;
		}
		case FRuntimeType::EKind::Reference:
		{
			FRuntimeType* ValueType = &static_cast<FRuntimeTypeReference*>(Type)->GetValueType();
			Record.EnterField(TEXT("ValueType")) << ValueType;
			break;
		}
		case FRuntimeType::EKind::Array:
		{
			FRuntimeType* ElementType = &static_cast<FRuntimeTypeArray*>(Type)->GetElementType();
			Record.EnterField(TEXT("ElementType")) << ElementType;
			break;
		}
		case FRuntimeType::EKind::Map:
		{
			FRuntimeTypeMap* MapType = static_cast<FRuntimeTypeMap*>(Type);
			FRuntimeType* KeyType = &MapType->GetKeyType();
			FRuntimeType* ValueType = &MapType->GetValueType();
			Record.EnterField(TEXT("KeyType")) << KeyType;
			Record.EnterField(TEXT("ValueType")) << ValueType;
			break;
		}
		case FRuntimeType::EKind::Tuple:
		{
			FRuntimeTypeTuple* TupleType = static_cast<FRuntimeTypeTuple*>(Type);
			int32 NumElementTypes = TupleType->GetElementTypes().Num();
			FStructuredArchive::FArray Array = Record.EnterArray(TEXT("ElementTypes"), NumElementTypes);
			for (FRuntimeType* ElementType : TupleType->GetElementTypes())
			{
				FStructuredArchive::FSlot ElementSlot = Array.EnterElement();
				ElementSlot << ElementType;
			}
			break;
		}
		case FRuntimeType::EKind::Struct:
		{
			FRuntimeTypeStruct* StructType = static_cast<FRuntimeTypeStruct*>(Type);
			UScriptStruct* Struct = StructType->GetStruct();
			Record.EnterField(TEXT("Struct")) << Struct;
			break;
		}
		case FRuntimeType::EKind::Enumeration:
		{
			FRuntimeTypeEnum* EnumType = static_cast<FRuntimeTypeEnum*>(Type);
			UEnum* Enum = EnumType->GetEnum();
			Record.EnterField(TEXT("Enum")) << Enum;
			break;
		}
		default:
			UE_LOGF(LogVerseRuntimeType, Fatal, "Unknown Verse runtime type kind %d", int(Type->Kind));
		};
	}
}

bool IsEquivalentToFalse(const FRuntimeType& Type, const void* Data)
{
	if (Type.Kind == FRuntimeType::EKind::Logic)
	{
		return !((*static_cast<const uint8*>(Data)) & 1);
	}
	else if (Type.Kind == FRuntimeType::EKind::Option)
	{
		return !static_cast<const FRuntimeTypeOption&>(Type).IsSet(Data);
	}
	else if (Type.Kind == FRuntimeType::EKind::Array)
	{
		return static_cast<const FScriptArray*>(Data)->Num() == 0;
	}
	else if (Type.Kind == FRuntimeType::EKind::Tuple)
	{
		return static_cast<const FRuntimeTypeTuple&>(Type).NumElements() == 0;
	}
	else if (Type.Kind == FRuntimeType::EKind::Map)
	{
		return static_cast<const FScriptMap*>(Data)->Num() == 0;
	}
	else if (Type.Kind == FRuntimeType::EKind::String)
	{
		return static_cast<const verse::string*>(Data)->Len() == 0;
	}
	else
	{
		return false;
	}
}

// Implement the static Get functions for the global types.
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeLogic)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeFloat)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeChar8)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeChar32)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeInt64)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeRational)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeString)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeName)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeClass)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeObject)
VERSE_IMPLEMENT_GLOBAL_RUNTIME_TYPE(FRuntimeTypeFunction)

#if WITH_VERSE_VM
FRuntimeType* GetRuntimeTypeForVValue(::Verse::FAllocationContext Context, ::Verse::VValue Value)
{
	using namespace ::Verse;

	if (Value.IsLogic())
	{
		return &FRuntimeTypeLogic::Get();
	}
	if (Value.IsInt())
	{
		return Value.AsInt().IsInt64() ? &FRuntimeTypeInt64::Get() : nullptr;
	}
	if (Value.IsFloat())
	{
		return &FRuntimeTypeFloat::Get();
	}
	if (Value.IsChar())
	{
		return &FRuntimeTypeChar8::Get();
	}
	if (Value.IsChar32())
	{
		return &FRuntimeTypeChar32::Get();
	}
	if (Value.IsUObject())
	{
		return &FRuntimeTypeObject::Get();
	}
	if (VRational* Rational = Value.DynamicCast<VRational>())
	{
		return (Rational->Numerator.Get().AsInt().IsInt64() && Rational->Denominator.Get().AsInt().IsInt64())
			? &FRuntimeTypeRational::Get()
			: nullptr;
	}
	if (VEnumerator* Enumerator = Value.DynamicCast<VEnumerator>())
	{
		VEnumeration* Enumeration = Enumerator->GetEnumeration();
		UEnum* Enum = Enumeration ? Enumeration->GetOrCreateUEType<UEnum>(Context) : nullptr;
		return Enum ? &FRuntimeTypeEnum::Get(Enum) : nullptr;
	}
	if (VClass* Class = Value.DynamicCast<VClass>())
	{
		return Class->GetOrCreateNativeType(Context) ? &FRuntimeTypeClass::Get() : nullptr;
	}
	if (Value.IsCellOfType<VOption>())
	{
		return &FRuntimeTypeOption::Get(FRuntimeTypeDynamic::Get());
	}
	if (VArrayBase* Array = Value.DynamicCast<VArrayBase>())
	{
		if (Array->GetArrayType() == EArrayType::Char8)
		{
			return &FRuntimeTypeString::Get();
		}
		return &FRuntimeTypeArray::Get(FRuntimeTypeDynamic::Get());
	}
	if (Value.IsCellOfType<VMapBase>())
	{
		return &FRuntimeTypeMap::Get(FRuntimeTypeDynamic::Get(), FRuntimeTypeDynamic::Get());
	}
	if (VNativeStruct* NativeStruct = Value.DynamicCast<VNativeStruct>())
	{
		UScriptStruct* ScriptStruct = VNativeStruct::GetUScriptStruct(*NativeStruct->GetEmergentType());
		return ScriptStruct ? &FRuntimeTypeStruct::Get(ScriptStruct) : nullptr;
	}
	if (VValueObject* ValueStruct = Value.DynamicCast<VValueObject>())
	{
		VClass* Class = ValueStruct->GetEmergentType()->Type.Get()->DynamicCast<VClass>();
		if (Class && Class->IsStruct())
		{
			UScriptStruct* ScriptStruct = Cast<UScriptStruct>(Class->GetOrCreateNativeType(Context));
			return ScriptStruct ? &FRuntimeTypeStruct::Get(ScriptStruct) : nullptr;
		}
	}
	if (Value.IsCellOfType<VFunction>())
	{
		return &FRuntimeTypeFunction::Get();
	}
	return nullptr;
}
#endif

template<>
uint32 Private::TRuntimeTypeFromCType<double>::GetValueHash(const double& Data) const
{
	return UE::PreciseFPHash(Data);
}

void Private::AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, verse::char8 C, uint32 RecursionDepth)
{
	::Verse::AppendVerseToString(Builder, static_cast<UTF8CHAR>(C));
}

void Private::AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, verse::char32 C, uint32 RecursionDepth)
{
	::Verse::AppendVerseToString(Builder, static_cast<UTF32CHAR>(C));
}

void Private::AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, double D, uint32 RecursionDepth)
{
	::Verse::AppendDecimalToString(Builder, ::Verse::VFloat(D));
}

void Private::AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, const FVerseRational& R, uint32 RecursionDepth)
{
	R.AppendToString(Builder);
}

void Private::AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, const verse::string& S, uint32 RecursionDepth)
{
	::Verse::AppendVerseToString(Builder, FUtf8StringView(S));
}

void Private::AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, FName N, uint32 RecursionDepth)
{
	Builder.Append(WriteToUtf8String<FName::StringBufferSize>(N));
}

bool FRuntimeTypeName::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	if (TypeB.Kind == EKind::String)
	{
		// A name and a string are equivalent when the string names the name, by FName's rules: without case, and with a
		// `_N` suffix as the number. The string is looked up, not added, so a comparison never grows the name table; a
		// string no name was ever made from names nothing, except the empty string and "None", which name NAME_None.
		const FName& A = *static_cast<const FName*>(DataA);
		const FString B = VerseStringToFString(*static_cast<const verse::string*>(DataB));
		if (B.IsEmpty() || B.Equals(TEXT("None"), ESearchCase::IgnoreCase))
		{
			return A.IsNone();
		}
		const FName FoundB(*B, FNAME_Find);
		return !FoundB.IsNone() && A == FoundB;
	}
	return TRuntimeTypeFromCType<FName>::AreEquivalent(DataA, TypeB, DataB);
}

void FRuntimeTypeName::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	// As the quoted string of the name's spelling, the way a string exports.
	const verse::string Spelling = FStringToVerseString(static_cast<const FName*>(Data)->ToString());
	FRuntimeTypeString::Get().ExportValueToText(OutputString, &Spelling, nullptr, Parent, ExportRootScope);
}

bool FRuntimeTypeName::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	verse::string Spelling;
	if (!FRuntimeTypeString::Get().ImportValueFromText(InputCursor, &Spelling, Parent, ErrorText))
	{
		return false;
	}
	*static_cast<FName*>(Data) = FName(*VerseStringToFString(Spelling));
	return true;
}

void Private::AppendDiagnosticStringForCType(FUtf8StringBuilderBase& Builder, UObject* Object, uint32 RecursionDepth)
{
	TSet<const void*> VisitedObjects;
	::Verse::AppendToString(Builder, Object, ::Verse::EValueStringFormat::Diagnostic, VisitedObjects, RecursionDepth);
}

void FRuntimeTypeChar8::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const uint8& Value = *static_cast<const uint8*>(Data);
	ExportIntegerValueToText(OutputString, Value);
}

bool FRuntimeTypeChar8::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	uint8& Value = *static_cast<uint8*>(Data);
	return ImportIntegerValueFromText(InputCursor, Value);
}

void FRuntimeTypeChar8::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
}

void FRuntimeTypeChar32::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	// Use uint32 as LexToString isn't defined for character types
	const uint32& Value = *static_cast<const uint32*>(Data);
	ExportIntegerValueToText(OutputString, Value);
}

bool FRuntimeTypeChar32::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	// Use uint32 as LexFromString isn't defined for character types
	uint32& Value = *static_cast<uint32*>(Data);
	return ImportIntegerValueFromText(InputCursor, Value);
}

void FRuntimeTypeChar32::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
}

bool FRuntimeTypeInt64::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	if (TypeB.Kind == EKind::Rational)
	{
		// Let FRuntimeTypeRational handle the rational vs int64 comparison.
		return TypeB.AreEquivalent(DataB, *this, DataA);
	}
	return TRuntimeTypeFromCType<int64>::AreEquivalent(DataA, TypeB, DataB);
}

void FRuntimeTypeInt64::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const int64& Value = *static_cast<const int64*>(Data);
	ExportIntegerValueToText(OutputString, Value);
}

bool FRuntimeTypeInt64::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	int64& Value = *static_cast<int64*>(Data);
	return ImportIntegerValueFromText(InputCursor, Value);
}

bool FRuntimeTypeRational::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (!UnwrapDynamicSource(SourceData, UnwrappedType))
	{
		InitializeValue(DestData);
		return false;
	}

	if (this == UnwrappedType
		|| (UnwrappedType->Kind == EKind::Struct
			&& static_cast<const FRuntimeTypeStruct*>(UnwrappedType)->GetStruct() == FVerseRational::StaticStruct()))
	{
		new(DestData) FVerseRational(*static_cast<const FVerseRational*>(SourceData));
		return true;
	}
	if (UnwrappedType->Kind == EKind::Int64)
	{
		new(DestData) FVerseRational{*static_cast<const int64*>(SourceData), 1};
		return true;
	}

	InitializeValue(DestData);
	return false;
}

bool FRuntimeTypeRational::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	if (TypeB.Kind == EKind::Int64)
	{
		const FVerseRational& A = *reinterpret_cast<const FVerseRational*>(DataA);
		const int64& B = *reinterpret_cast<const int64*>(DataB);

		FVerseRational ReducedA = A.ReduceAndNormalizeSigns();
		return ReducedA.Denominator == 1 && ReducedA.Numerator == B;
	}
	return TRuntimeTypeFromCType<FVerseRational>::AreEquivalent(DataA, TypeB, DataB);
}

void FRuntimeTypeRational::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const FVerseRational& Value = *static_cast<const FVerseRational*>(Data);
	ExportIntegerValueToText(OutputString, Value.Numerator);
	OutputString += TEXT("/");
	ExportIntegerValueToText(OutputString, Value.Denominator);
}

bool FRuntimeTypeRational::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	FVerseRational& Value = *static_cast<FVerseRational*>(Data);
	if (!ImportIntegerValueFromText(InputCursor, Value.Numerator))
	{
		return false;
	}

	while (FChar::IsWhitespace(*InputCursor)) { ++InputCursor; }

	if (*InputCursor != TEXT('/'))
	{
		return false;
	}
	++InputCursor;

	while (FChar::IsWhitespace(*InputCursor)) { ++InputCursor; }

	return ImportIntegerValueFromText(InputCursor, Value.Denominator);
}

void FRuntimeTypeObject::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	UObject* Value = *static_cast<UObject* const*>(Data);
	OutputString += FObjectPropertyBase::GetExportPath(Value, Parent, ExportRootScope, PPF_Delimited);
}

bool FRuntimeTypeObject::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	UObject*& Value = *static_cast<UObject**>(Data);

	const TCHAR* Buffer = InputCursor;
	const TCHAR* Start = Buffer;

	TStringBuilder<256> Token;
	Buffer = FPropertyHelpers::ReadToken(Buffer, /* out */ Token, true);
	if (Buffer == nullptr)
	{
		return false;
	}

	while (FChar::IsWhitespace(*Buffer)) { ++Buffer; }

	if (*Buffer == TCHAR('\''))
	{
		Token.Reset();
		Buffer = FPropertyHelpers::ReadToken(++Buffer, /* out */ Token, true);
		if (Buffer == nullptr)
		{
			return false;
		}

		if (*Buffer++ != TCHAR('\''))
		{
			return false;
		}
	}
	
	// Try the find the object.
	Value = FindImportedObject<UObject>(Parent, Token.ToString(), ErrorText);

	// If we couldn't find it or load it, we'll have to do without it.
	if (!Value)
	{
		SIZE_T NumTCHARs = Buffer - Start;
		ErrorText->Logf(ELogVerbosity::Error, TEXT("Unresolved reference to '%s'"), *FString::ConstructFromPtrSize(Start, IntCastChecked<int32>(NumTCHARs)));
		return false;
	}

	InputCursor = Buffer;
	return true;
}

void FRuntimeTypeObject::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
	const TObjectPtr<UObject>* ObjectValue = static_cast<const TObjectPtr<UObject>*>(Data);
	if (*ObjectValue)
	{
		ObjectFunc(*ObjectValue);
	}
}

template<>
bool UE::Verse::Private::TRuntimeTypeFromCType<TObjectPtr<UObject>>::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (UnwrapDynamicSource(SourceData, UnwrappedType) && this == UnwrappedType)
	{
		const TObjectPtr<UObject>& SourceObj = *static_cast<const TObjectPtr<UObject>*>(SourceData);
		if (!DestProperty || DoesObjectFitProperty(*DestProperty, SourceObj))
		{
			new(DestData) TObjectPtr<UObject>(SourceObj);
			return true;
		}
	}
	InitializeValue(DestData);
	return false;
}

template<>
void UE::Verse::Private::TRuntimeTypeFromCType<TObjectPtr<UObject>>::InstanceSubobjects(TObjectPtr<UObject>& Object, const TObjectPtr<UObject>* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const
{
	UObject* InstancedObject = InstanceGraph->InstancePropertyValue(DefaultData ? *DefaultData : nullptr, Object, Owner, EInstancePropertyValueFlags::CausesInstancing | EInstancePropertyValueFlags::AllowSelfReference);
	Object = InstancedObject;
}

#if WITH_VERSE_VM
template<>
bool UE::Verse::Private::TRuntimeTypeFromCType<TObjectPtr<UObject>>::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	if (Value.IsUObject())
	{
		new (DestData) TObjectPtr<UObject>(Value.AsUObject());
		return true;
	}
	return false;
}
#endif

void FRuntimeTypeFunction::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const ::Verse::FLegacyFunction& Value = *static_cast<const ::Verse::FLegacyFunction*>(Data);
	FVerseFunctionProperty::ExportValueToText(OutputString, Value, Parent);
}

bool FRuntimeTypeFunction::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	InputCursor = FVerseFunctionProperty::ImportValueFromText(*static_cast<::Verse::FLegacyFunction*>(Data), nullptr, InputCursor, Parent, ErrorText);
	return InputCursor != nullptr;
}

void FRuntimeTypeFunction::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
	const ::Verse::FLegacyFunction& FunctionValue = *static_cast<const ::Verse::FLegacyFunction*>(Data);
	if (FunctionValue.GetUObject())
	{
		ObjectFunc(FunctionValue.GetUObject());
	}
}

template<>
void UE::Verse::Private::TRuntimeTypeFromCType<::Verse::FLegacyFunction>::InstanceSubobjects(::Verse::FLegacyFunction& Function, ::Verse::FLegacyFunction const* DefaultFunction, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const
{
	Function.InstanceSubobjects(DefaultFunction, Owner, InstanceGraph);
}

#if WITH_VERSE_VM
template<>
::Verse::VValue UE::Verse::Private::TRuntimeTypeFromCType<::Verse::FLegacyFunction>::ToVValue(::Verse::FAllocationContext Context, const void* Data) const
{
	return FVerseFunctionProperty::ResolveFunction(Context, *static_cast<const ::Verse::FLegacyFunction*>(Data));
}

template<>
bool UE::Verse::Private::TRuntimeTypeFromCType<::Verse::FLegacyFunction>::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	::Verse::FLegacyFunction Function;
	if (!FVerseFunctionProperty::FromFunction(Context, Value, Function))
	{
		return false;
	}
	new (DestData) ::Verse::FLegacyFunction(MoveTemp(Function));
	return true;
}

::Verse::VValue FRuntimeTypeClass::ToVValue(::Verse::FAllocationContext Context, const void* Data) const
{
	const TObjectPtr<UObject>& Object = *static_cast<const TObjectPtr<UObject>*>(Data);
	if (!Object)
	{
		return ::Verse::VValue();
	}
	::Verse::FNativeType NativeType(CastChecked<UStruct>(Object.Get()));
	return *NativeType.GetType(Context);
}

bool FRuntimeTypeClass::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	if (::Verse::VClass* Class = Value.DynamicCast<::Verse::VClass>())
	{
		if (UStruct* UEType = Class->GetOrCreateNativeType(Context))
		{
			new (DestData) TObjectPtr<UObject>(UEType);
			return true;
		}
	}
	return false;
}
#endif

bool FRuntimeTypeClass::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (!UnwrapDynamicSource(SourceData, UnwrappedType))
	{
		InitializeValue(DestData);
		return false;
	}

	if (this == UnwrappedType)
	{
		const TObjectPtr<UObject>& SourceObj = *static_cast<const TObjectPtr<UObject>*>(SourceData);
		if (!DestProperty || DoesClassObjectFitProperty(*DestProperty, SourceObj))
		{
			new(DestData) TObjectPtr<UObject>(SourceObj);
			return true;
		}
	}
	else if (UnwrappedType->Kind == EKind::Object)
	{
		const TObjectPtr<UObject>& SourceObj = *static_cast<const TObjectPtr<UObject>*>(SourceData);
		if ((!SourceObj || SourceObj->IsA<UStruct>()) && (!DestProperty || DoesClassObjectFitProperty(*DestProperty, SourceObj)))
		{
			new(DestData) TObjectPtr<UObject>(SourceObj);
			return true;
		}
	}

	InitializeValue(DestData);
	return false;
}

bool FRuntimeTypeClass::HasIntrusiveUnsetOptionalState() const
{
	return false;
}

void FRuntimeTypeClass::InitializeIntrusiveUnsetOptionalValue(void* Data) const
{
	VERSE_UNREACHABLE();
}

bool FRuntimeTypeClass::IsIntrusiveOptionalValueSet(const void* Data) const
{
	VERSE_UNREACHABLE();
}

bool FRuntimeTypeLogic::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (!UnwrapDynamicSource(SourceData, UnwrappedType))
	{
		InitializeValue(DestData);
		return false;
	}

	if (this == UnwrappedType)
	{
		new(DestData) uint8((*static_cast<const uint8*>(SourceData)) & 1);
		return true;
	}
	if (UnwrappedType->Kind == EKind::Tuple && static_cast<const FRuntimeTypeTuple*>(UnwrappedType)->NumElements() == 0)
	{
		new(DestData) uint8(0);
		return true;
	}

	InitializeValue(DestData);
	return false;
}

uint32 FRuntimeTypeLogic::GetValueHash(const void* Data) const
{
	return GetTypeHash(static_cast<bool>((*static_cast<const uint8*>(Data)) & 1));
}

bool FRuntimeTypeLogic::AreIdentical(const void* DataA, const void* DataB) const
{
	// @see FBoolProperty::Identical
	return ((*static_cast<const uint8*>(DataA)) & 1) == ((*static_cast<const uint8*>(DataB)) & 1);
}

bool FRuntimeTypeLogic::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	if (!(*static_cast<const uint8*>(DataA) & 1) && IsEquivalentToFalse(TypeB, DataB))
	{
		return true;
	}
	return TRuntimeTypeFromCType<bool>::AreEquivalent(DataA, TypeB, DataB);
}

void FRuntimeTypeLogic::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const bool Value = !!(*static_cast<const uint8*>(Data) & 1);
	OutputString += Value ? TEXT("true") : TEXT("false");
}

bool FRuntimeTypeLogic::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	if (InputCursor[0] == TEXT('f') && InputCursor[1] == TEXT('a') && InputCursor[2] == TEXT('l') && InputCursor[3] == TEXT('s') && InputCursor[4] == TEXT('e'))
	{
		InputCursor += 5;
		*static_cast<uint8*>(Data) = 0;
		return true;
	}
	else if (InputCursor[0] == TEXT('t') && InputCursor[1] == TEXT('r') && InputCursor[2] == TEXT('u') && InputCursor[3] == TEXT('e'))
	{
		InputCursor += 4;
		*static_cast<uint8*>(Data) = 1;
		return true;
	}
	else
	{
		return false;
	}
}

bool FRuntimeTypeString::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (!UnwrapDynamicSource(SourceData, UnwrappedType))
	{
		InitializeValue(DestData);
		return false;
	}

	if (this == UnwrappedType)
	{
		new(DestData) verse::string(*static_cast<const verse::string*>(SourceData));
		return true;
	}

	const FRuntimeType& Char8Type = FRuntimeTypeChar8::Get();
	if (UnwrappedType->Kind == EKind::Tuple)
	{
		const FRuntimeTypeTuple& SourceTypeTuple = static_cast<const FRuntimeTypeTuple&>(*UnwrappedType);
		const int32 NumChars = SourceTypeTuple.NumElements();
		TArray<UTF8CHAR, TInlineAllocator<64>> Chars;
		Chars.Reserve(NumChars);

		FStructBuilder SourceStructBuilder;
		const uint8* SourceElementsData = static_cast<const uint8*>(SourceData);
		for (int32 Index = 0; Index < NumChars; ++Index)
		{
			const FRuntimeType& SourceElementType = SourceTypeTuple[Index];
			const int32 SourceElementOffset = SourceStructBuilder.AddMember(
				CoerceSizeToInt32(SourceElementType.GetNumBytes()),
				SourceElementType.GetMinAlignment());
			verse::char8 CharValue = 0;
			if (!Char8Type.TryInitializeValueFrom(&CharValue, SourceElementsData + SourceElementOffset, SourceElementType))
			{
				InitializeValue(DestData);
				return false;
			}
			Chars.Add(CharValue);
		}
		new(DestData) verse::string(FUtf8String::ConstructFromPtrSize(Chars.GetData(), NumChars));
		return true;
	}
	if (UnwrappedType->Kind == EKind::Array)
	{
		const FRuntimeTypeArray& SourceTypeArray = static_cast<const FRuntimeTypeArray&>(*UnwrappedType);
		const FScriptArray* SourceArray = static_cast<const FScriptArray*>(SourceData);
		const int32 NumChars = SourceArray->Num();
		const FRuntimeType& SourceElementType = SourceTypeArray.GetElementType();
		if (SourceElementType.Kind == EKind::Char8)
		{
			const UTF8CHAR* SourceChars = static_cast<const UTF8CHAR*>(SourceArray->GetData());
			new(DestData) verse::string(FUtf8String::ConstructFromPtrSize(SourceChars, NumChars));
			return true;
		}
		if (SourceElementType.Kind == EKind::Dynamic)
		{
			TArray<UTF8CHAR, TInlineAllocator<64>> Chars;
			Chars.Reserve(NumChars);
			const SIZE_T SourceElementNumBytes = SourceElementType.GetNumBytes();
			const uint8* SourceElementData = static_cast<const uint8*>(SourceArray->GetData());
			for (int32 Index = 0; Index < NumChars; ++Index)
			{
				verse::char8 CharValue = 0;
				if (!Char8Type.TryInitializeValueFrom(&CharValue, SourceElementData + Index * SourceElementNumBytes, SourceElementType))
				{
					InitializeValue(DestData);
					return false;
				}
				Chars.Add(CharValue);
			}
			new(DestData) verse::string(FUtf8String::ConstructFromPtrSize(Chars.GetData(), NumChars));
			return true;
		}
		if (NumChars == 0 && SourceElementType.Kind == EKind::Logic)
		{
			InitializeValue(DestData);
			return true;
		}
	}

	InitializeValue(DestData);
	return false;
}

bool FRuntimeTypeString::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	if (TypeB.Kind == EKind::Array || TypeB.Kind == EKind::Tuple || TypeB.Kind == EKind::Name)
	{
		// Let FRuntimeTypeArray/FRuntimeTypeTuple handle the string vs []char comparison, and FRuntimeTypeName the string vs name one.
		return TypeB.AreEquivalent(DataB, *this, DataA);
	}
	if (static_cast<const verse::string*>(DataA)->Len() == 0 && IsEquivalentToFalse(TypeB, DataB))
	{
		return true;
	}
	return TRuntimeTypeFromCType<verse::string>::AreEquivalent(DataA, TypeB, DataB);
}

void FRuntimeTypeString::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const verse::string& VerseString = *static_cast<const verse::string*>(Data);
	const FString UnrealString = VerseStringToFString(VerseString);

	OutputString += TEXT('\"');
	for (TCHAR Char : UnrealString)
	{
		switch(Char)
		{
		case TEXT('\\'): OutputString += TEXT("\\\\"); break;
		case TEXT('\''): OutputString += TEXT("\\\'"); break;
		case TEXT('\"'): OutputString += TEXT("\\\""); break;
		case TEXT('\n'): OutputString += TEXT("\\n"); break;
		case TEXT('\r'): OutputString += TEXT("\\r"); break;
		case TEXT('\t'): OutputString += TEXT("\\t"); break;
		default: OutputString += Char;
		}
	}
	OutputString += TEXT('\"');
}

bool FRuntimeTypeString::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	if (*InputCursor != TEXT('\"'))
	{
		return false;
	}
	++InputCursor;

	FString UnrealString;
	while (*InputCursor && *InputCursor != TEXT('\"'))
	{
		if (*InputCursor == TEXT('\\'))
		{
			++InputCursor;
			switch (*InputCursor)
			{
			case TEXT('\\'): UnrealString += TEXT('\\'); break;
			case TEXT('\''): UnrealString += TEXT('\''); break;
			case TEXT('\"'): UnrealString += TEXT('\"'); break;
			case TEXT('n'):  UnrealString += TEXT('\n'); break;
			case TEXT('r'):  UnrealString += TEXT('\r'); break;
			case TEXT('t'):  UnrealString += TEXT('\t'); break;
			default: return false;
			}
			++InputCursor;
		}
		else
		{
			UnrealString += *InputCursor;
			++InputCursor;
		}
	}

	if (*InputCursor != TEXT('\"'))
	{
		return false;
	}
	++InputCursor;

	verse::string& VerseString = *static_cast<verse::string*>(Data);
	new(&VerseString) verse::string(FStringToVerseString(UnrealString));

	return true;
}

bool FRuntimeTypeFloat::AreIdentical(const void* DataA, const void* DataB) const
{
	return UE::PreciseFPEqual(*static_cast<const double*>(DataA), *static_cast<const double*>(DataB));
}

bool FRuntimeTypeFloat::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	if (TypeB.Kind == EKind::Dynamic)
	{
		return UE::Verse::AreEquivalent(*this, DataA, *static_cast<const FDynamicallyTypedValue*>(DataB));
	}
	return
		this == &TypeB &&
		UE::PreciseFPEqual(*static_cast<const double*>(DataA), *static_cast<const double*>(DataB));
}

void FRuntimeTypeFloat::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const double& Value = *static_cast<const double*>(Data);
	if (uLang::CMath::FloatIsNaN(Value))
	{
		OutputString += TEXT("NaN");
	}
	else if (uLang::CMath::FloatIsInfinite(Value))
	{
		if (Value < 0.0)
		{
			OutputString += TEXT('-');
		}
		OutputString += TEXT("Inf");
	}
	else
	{
		OutputString += FString::Printf(TEXT("%.18g"), Value);
	}
}

bool FRuntimeTypeFloat::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	double& Value = *static_cast<double*>(Data);

	const TCHAR* Start = InputCursor;

	if (InputCursor[0] == TEXT('N') && InputCursor[1] == TEXT('a') && InputCursor[2] == TEXT('N'))
	{
		InputCursor += 3;
		Value = uLang::CMath::FloatNaN();
		return true;
	}

	const bool bNegative = *InputCursor == TEXT('-');
	if (bNegative || *InputCursor == TEXT('+'))
	{
		++InputCursor;
	}

	if (InputCursor[0] == TEXT('I') && InputCursor[1] == TEXT('n') && InputCursor[2] == TEXT('f'))
	{
		InputCursor += 3;
		Value = uLang::CMath::FloatInfinity();
		if (bNegative)
		{
			Value = -Value;
		}
		return true;
	}

	bool bValid = false;
	while (*InputCursor >= TEXT('0') && *InputCursor <= TEXT('9'))
	{
		++InputCursor;
		bValid = true;
	}

	if (bValid && *InputCursor == TEXT('.'))
	{
		++InputCursor;
		bValid = false;

		while (*InputCursor >= TEXT('0') && *InputCursor <= TEXT('9'))
		{
			++InputCursor;
			bValid = true;
		}
	}

	if (bValid && *InputCursor == TEXT('e'))
	{
		++InputCursor;
		bValid = false;
		
		if (*InputCursor == TEXT('-') || *InputCursor == TEXT('+'))
		{
			++InputCursor;
		}

		while (*InputCursor >= TEXT('0') && *InputCursor <= TEXT('9'))
		{
			++InputCursor;
			bValid = true;
		}
	}

	if (!bValid)
	{
		return false;
	}

	// TODO: return false for out-of-range values.
	LexFromString(Value, Start);
	return true;
}

//
// FRuntimeTypeOption
//

FRuntimeTypeOption::FRuntimeTypeOption(FRuntimeType& InValueType)
: FRuntimeType(
	FRuntimeType::EKind::Option,
	// Option non-nullable pointers are stored as nullable pointers.
	InValueType.HasIntrusiveUnsetOptionalState() ? InValueType.GetNumBytes() : Align(InValueType.GetNumBytes() + 1, InValueType.GetMinAlignment()),
	InValueType.GetMinAlignmentLogTwo(),
	InValueType.GetContainsReferences())
, ValueType(InValueType)
, bValueHasIntrusiveUnsetOptionalState(InValueType.HasIntrusiveUnsetOptionalState())
{}

void FRuntimeTypeOption::AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const
{
	const bool bIsSet = bValueHasIntrusiveUnsetOptionalState
		? ValueType.IsIntrusiveOptionalValueSet(Data)
		: *reinterpret_cast<const bool*>(reinterpret_cast<const uint8*>(Data) + ValueType.GetNumBytes());
	if (bIsSet)
	{
		Builder.Append(UTF8TEXT("option{"));
		ValueType.AppendDiagnosticString(Builder, Data, RecursionDepth + 1);
		Builder.AppendChar(UTF8TEXT('}'));
	}
	else
	{
		Builder.Append(UTF8TEXT("false"));
	}
}

void FRuntimeTypeOption::MarkReachable(FReferenceCollector& Collector)
{
	if (!IsReachable())
	{
		FRuntimeType::MarkReachable(Collector);
		ValueType.MarkReachable(Collector);
	}
}

void FRuntimeTypeOption::MarkValueReachable(void* Data, FReferenceCollector& Collector) const
{
	if (bValueHasIntrusiveUnsetOptionalState)
	{
		if (ValueType.IsIntrusiveOptionalValueSet(Data))
		{
			ValueType.MarkValueReachable(Data, Collector);
		}
	}
	else
	{
		const bool* IsSetPointer = reinterpret_cast<const bool*>(reinterpret_cast<const uint8*>(Data) + ValueType.GetNumBytes());
		if (*IsSetPointer)
		{
			ValueType.MarkValueReachable(Data, Collector);
		}
	}
}

void FRuntimeTypeOption::DestroyValue(void* Data) const
{
	if (bValueHasIntrusiveUnsetOptionalState)
	{
		if (ValueType.IsIntrusiveOptionalValueSet(Data))
		{
			ValueType.DestroyValue(Data);
		}
	}
	else
	{
		bool* IsSetPointer = reinterpret_cast<bool*>(reinterpret_cast<uint8*>(Data) + ValueType.GetNumBytes());
		if (*IsSetPointer)
		{
			ValueType.DestroyValue(Data);
			*IsSetPointer = false;
		}
	}
}

void FRuntimeTypeOption::InitializeValue(void* Data) const
{
	if (bValueHasIntrusiveUnsetOptionalState)
	{
		ValueType.InitializeIntrusiveUnsetOptionalValue(Data);
	}
	else
	{
		memset(Data, 0, GetNumBytes());
	}
}

bool FRuntimeTypeOption::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (UnwrapDynamicSource(SourceData, UnwrappedType) && UnwrappedType->Kind == FRuntimeType::EKind::Option)
	{
		const FOptionalProperty* DestOptionProp = DestProperty ? CastField<FOptionalProperty>(DestProperty) : nullptr;
		const FProperty* DestInnerProp = DestOptionProp ? DestOptionProp->GetValueProperty() : nullptr;
		const FRuntimeTypeOption& SourceTypeOption = static_cast<const FRuntimeTypeOption&>(*UnwrappedType);
		const bool SourceIsSet = SourceTypeOption.IsSet(SourceData);
		if (bValueHasIntrusiveUnsetOptionalState)
		{
			if (!SourceIsSet)
			{
				ValueType.InitializeIntrusiveUnsetOptionalValue(DestData);
				return true;
			}
			if (ValueType.TryInitializeValueFrom(DestData, SourceData, SourceTypeOption.ValueType, DestInnerProp))
			{
				return true;
			}
			ValueType.DestroyValue(DestData);
			ValueType.InitializeIntrusiveUnsetOptionalValue(DestData);
			return false;
		}

		bool* DestIsSetPointer = reinterpret_cast<bool*>(reinterpret_cast<uint8*>(DestData) + ValueType.GetNumBytes());
		if (!SourceIsSet)
		{
			InitializeValue(DestData);
			return true;
		}
		if (ValueType.TryInitializeValueFrom(DestData, SourceData, SourceTypeOption.ValueType, DestInnerProp))
		{
			*DestIsSetPointer = true;
			return true;
		}
		ValueType.DestroyValue(DestData);
		*DestIsSetPointer = false;
		return false;
	}

	InitializeValue(DestData);
	return false;
}

#if WITH_VERSE_VM
::Verse::VValue FRuntimeTypeOption::ToVValue(::Verse::FAllocationContext Context, const void* Data) const
{
	if (IsSet(Data))
	{
		return ::Verse::VOption::New(Context, ValueType.ToVValue(Context, Data));
	}
	else
	{
		return ::Verse::GlobalFalse();
	}
}

bool FRuntimeTypeOption::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	if (Value == ::Verse::GlobalFalse())
	{
		InitializeValue(DestData);
		return true;
	}
	::Verse::VOption* Option = Value.DynamicCast<::Verse::VOption>();
	if (!Option)
	{
		return false;
	}
	if (!ValueType.InitializeFromVValue(Context, DestData, Option->GetValue()))
	{
		return false;
	}
	if (!bValueHasIntrusiveUnsetOptionalState)
	{
		bool* DestIsSetPointer = reinterpret_cast<bool*>(reinterpret_cast<uint8*>(DestData) + ValueType.GetNumBytes());
		*DestIsSetPointer = true;
	}
	return true;
}
#endif

void FRuntimeTypeOption::SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const
{
	FArchive& UnderlyingArchive = Slot.GetUnderlyingArchive();

	FStructuredArchive::FRecord Stream = Slot.EnterRecord();

	if (bValueHasIntrusiveUnsetOptionalState)
	{
		// Conditionally serialize the value if it's non-null.
		TOptional<FStructuredArchive::FSlot> ValueSlot = Stream.TryEnterField(
			TEXT("Value"),
			ValueType.IsIntrusiveOptionalValueSet(Data));
		if (ValueSlot.IsSet())
		{
			ValueType.SerializeValue(
				*ValueSlot,
				Data,
				DefaultData && *reinterpret_cast<const void* const*>(DefaultData) != nullptr ? DefaultData : nullptr);
		}
	}
	else
	{
		bool* IsSetPointer = reinterpret_cast<bool*>(reinterpret_cast<uint8*>(Data) + ValueType.GetNumBytes());
		const bool* DefaultIsSetPointer = DefaultData ? reinterpret_cast<const bool*>(reinterpret_cast<const uint8*>(DefaultData) + ValueType.GetNumBytes()) : nullptr;

		// Conditionally serialize the value if the option is set.
		TOptional<FStructuredArchive::FSlot> ValueSlot = Stream.TryEnterField(
			TEXT("Value"),
			*IsSetPointer);

		if (UnderlyingArchive.IsLoading())
		{
			*IsSetPointer = ValueSlot.IsSet();
		}

		if (ValueSlot.IsSet())
		{
			ValueType.SerializeValue(*ValueSlot, Data, DefaultData && *DefaultIsSetPointer ? DefaultData : nullptr);
		}
	}
}

void FRuntimeTypeOption::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	OutputString += TEXT('(');
	if (IsSet(Data))
	{
		ValueType.ExportValueToText(
			OutputString,
			Data,
			DefaultData && IsSet(DefaultData) ? DefaultData : nullptr,
			Parent,
			ExportRootScope);
	}
	OutputString += TEXT(')');
}

bool FRuntimeTypeOption::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	if (*InputCursor != TEXT('('))
	{
		return false;
	}
	++InputCursor;

	if (*InputCursor != TEXT(')'))
	{
		if (!ValueType.ImportValueFromText(InputCursor, Data, Parent, ErrorText))
		{
			return false;
		}

		if (!bValueHasIntrusiveUnsetOptionalState)
		{
			bool* IsSetPointer = reinterpret_cast<bool*>(reinterpret_cast<uint8*>(Data) + ValueType.GetNumBytes());
			*IsSetPointer = true;
		}
	}
	else
	{
		InitializeValue(Data);
	}

	if (*InputCursor != TEXT(')'))
	{
		return false;
	}
	++InputCursor;

	return true;
}

uint32 FRuntimeTypeOption::GetValueHash(const void* Data) const
{
	return IsSet(Data) ? ValueType.GetValueHash(Data) : 0;
}

bool FRuntimeTypeOption::AreIdentical(const void* DataA, const void* DataB) const
{
	const bool bIsSetA = IsSet(DataA);
	const bool bIsSetB = IsSet(DataB);
	if (bIsSetA != bIsSetB)
	{
		return false;
	}
	return !bIsSetA || ValueType.AreIdentical(DataA, DataB);
}

bool FRuntimeTypeOption::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	EKind KindB = TypeB.Kind;
	if (KindB == EKind::Dynamic)
	{
		return UE::Verse::AreEquivalent(*this, DataA, *static_cast<const FDynamicallyTypedValue*>(DataB));
	}
	const bool bIsSetA = IsSet(DataA);
	if (KindB == EKind::Option)
	{
		const FRuntimeTypeOption& OptionTypeB = static_cast<const FRuntimeTypeOption&>(TypeB);
		if (bIsSetA)
		{
			if (OptionTypeB.IsSet(DataB))
			{
				return ValueType.AreEquivalent(DataA, OptionTypeB.ValueType, DataB);
			}
			return false;
		}
		if (OptionTypeB.IsSet(DataB))
		{
			return false;
		}
		return true;
	}
	if (!bIsSetA && IsEquivalentToFalse(TypeB, DataB))
	{
		return true;
	}
	return false;
}

bool FRuntimeTypeOption::IsValid(const void* Data) const
{
	return !IsSet(Data) || ValueType.IsValid(Data);
}

void FRuntimeTypeOption::InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const
{
	if (IsSet(Data))
	{
		ValueType.InstanceSubobjects(
			Data,
			DefaultData && IsSet(DefaultData) ? DefaultData : nullptr,
			Owner,
			InstanceGraph);
	}
}

void FRuntimeTypeOption::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
	if (IsSet(Data))
	{
		ValueType.ForEachSubobject(Data, ObjectFunc);
	}
}

bool FRuntimeTypeOption::IsSet(void const* Data) const
{
	if (bValueHasIntrusiveUnsetOptionalState)
	{
		return ValueType.IsIntrusiveOptionalValueSet(Data);
	}
	return *reinterpret_cast<const bool*>(reinterpret_cast<const uint8*>(Data) + ValueType.GetNumBytes());
}

FRuntimeTypeOption& FRuntimeTypeOption::Get(FRuntimeType& ValueType)
{
	FRuntimeTypeOption* Result;
	UE_AUTORTFM_OPEN
	{
		FVerseRuntimeTypeCache& Cache = FVerseRuntimeTypeCache::Get();
		FScopeLock ScopedLock(&Cache.Mutex);
		Result = &Cache.OptionTypes.GetOrCreate(
			&ValueType,
			[&ValueType]() {return new FRuntimeTypeOption(ValueType); });
	};
	return *Result;
}

//
// FRuntimeTypeReference
//

FRuntimeTypeReference& FRuntimeTypeReference::Get(FRuntimeType& ValueType)
{
	FRuntimeTypeReference* Result;
	UE_AUTORTFM_OPEN
	{
		FVerseRuntimeTypeCache& Cache = FVerseRuntimeTypeCache::Get();
		FScopeLock ScopedLock(&Cache.Mutex);
		Result = &Cache.ReferenceTypes.GetOrCreate(
			&ValueType,
			[&ValueType]() {return new FRuntimeTypeReference(ValueType); });
	};
	return *Result;
}

FRuntimeTypeReference::FRuntimeTypeReference(FRuntimeType& InValueType)
	: FRuntimeType{
			FRuntimeType::EKind::Reference,
			sizeof(FReferencePropertyValue),
			UE_FORCE_CONSTEVAL(FMath::ConstExprCeilLogTwo(alignof(FReferencePropertyValue))),
			InValueType.GetContainsReferences()
		},
		ValueType{InValueType}
{
}

// Verse::FRuntimeType interface.
void FRuntimeTypeReference::AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const
{
	if (IsSet(Data))
	{
		Builder.Append(UTF8TEXT("ref{"));
		ValueType.AppendDiagnosticString(Builder, GetPointee(Data), RecursionDepth + 1);
		Builder.AppendChar(UTF8TEXT('}'));
	}
	else
	{
		Builder.Append(UTF8TEXT("null"));
	}
}

// FDynamicallyTypedValueType interface.
void FRuntimeTypeReference::MarkReachable(FReferenceCollector& Collector)
{
	if (!IsReachable())
	{
		FRuntimeType::MarkReachable(Collector);
		ValueType.MarkReachable(Collector);
	}
}
void FRuntimeTypeReference::MarkValueReachable(void* Data, FReferenceCollector& Collector) const
{
	if (IsSet(Data))
	{
		ValueType.MarkValueReachable(GetPointee(Data), Collector);
	}
}

void FRuntimeTypeReference::InitializeValue(void* Data) const
{
	memset(Data, 0, GetNumBytes());
}

bool FRuntimeTypeReference::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (UnwrapDynamicSource(SourceData, UnwrappedType) && this == UnwrappedType)
	{
		*static_cast<FReferencePropertyValue*>(DestData) = *static_cast<const FReferencePropertyValue*>(SourceData);
		return true;
	}
	InitializeValue(DestData);
	return false;
}

void FRuntimeTypeReference::DestroyValue(void* Data) const
{
	auto* Ref = static_cast<FReferencePropertyValue*>(Data);
	Ref->PropertyAddress = nullptr;
}

#if WITH_VERSE_VM
::Verse::VValue FRuntimeTypeReference::ToVValue(::Verse::FAllocationContext Context, const void* Data) const
{
	if (IsSet(Data))
	{
		return ValueType.ToVValue(Context, GetPointee(Data));
	}
	else
	{
		return ::Verse::GlobalFalse();
	}
}

bool FRuntimeTypeReference::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	return false;
}
#endif

void FRuntimeTypeReference::SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const
{
	FArchive& UnderlyingArchive = Slot.GetUnderlyingArchive();

	FStructuredArchive::FRecord Stream = Slot.EnterRecord();

	// Conditionally serialize the value if the reference isn't null
	TOptional<FStructuredArchive::FSlot> ValueSlot = Stream.TryEnterField(
		TEXT("Value"),
		IsSet(Data));

	if (ValueSlot.IsSet())
	{
		ValueType.SerializeValue(*ValueSlot, GetPointee(Data), IsSet(DefaultData) ? DefaultData : nullptr);
	}
}

void FRuntimeTypeReference::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	OutputString += TEXT('(');
	if (IsSet(Data))
	{
		ValueType.ExportValueToText(
			OutputString,
			GetPointee(Data),
			IsSet(DefaultData) ? DefaultData : nullptr,
			Parent,
			ExportRootScope);
	}
	OutputString += TEXT(')');
}

bool FRuntimeTypeReference::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	if (*InputCursor != TEXT('('))
	{
		return false;
	}
	++InputCursor;

	if (*InputCursor != TEXT(')'))
	{
		if (!ValueType.ImportValueFromText(InputCursor, GetPointee(Data), Parent, ErrorText))
		{
			return false;
		}
	}
	else
	{
		InitializeValue(Data);
	}

	if (*InputCursor != TEXT(')'))
	{
		return false;
	}
	++InputCursor;

	return true;
}

uint32 FRuntimeTypeReference::GetValueHash(const void* Data) const
{
	return IsSet(Data) ? ValueType.GetValueHash(GetPointee(Data)) : 0;
}

bool FRuntimeTypeReference::AreIdentical(const void* DataA, const void* DataB) const
{
	if (IsSet(DataA) != IsSet(DataB))
	{
		return false;
	}
	else if (IsSet(DataA))
	{
		return ValueType.AreIdentical(GetPointee(DataA), GetPointee(DataB));
	}
	return true;
}

bool FRuntimeTypeReference::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	EKind KindB = TypeB.Kind;
	if (KindB == EKind::Dynamic)
	{
		return UE::Verse::AreEquivalent(*this, DataA, *static_cast<const FDynamicallyTypedValue*>(DataB));
	}
	const bool bIsSetA = IsSet(DataA);
	if (KindB == EKind::Reference)
	{
		const FRuntimeTypeReference& RefTypeB = static_cast<const FRuntimeTypeReference&>(TypeB);
		if (bIsSetA)
		{
			if (RefTypeB.IsSet(DataB))
			{
				return ValueType.AreEquivalent(GetPointee(DataA), RefTypeB.ValueType, GetPointee(DataB));
			}
			return false;
		}
		if (RefTypeB.IsSet(DataB))
		{
			return false;
		}
		return true;
	}
	if (!bIsSetA && IsEquivalentToFalse(TypeB, DataB))
	{
		return true;
	}
	return false;
}

bool FRuntimeTypeReference::IsValid(const void* Data) const
{
	return !IsSet(Data) || ValueType.IsValid(GetPointee(Data));
}

void FRuntimeTypeReference::InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const
{
	if (IsSet(Data))
	{
		ValueType.InstanceSubobjects(
			GetPointee(Data),
			IsSet(DefaultData) ? DefaultData : nullptr,
			Owner,
			InstanceGraph);
	}
}

void FRuntimeTypeReference::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
	if (IsSet(Data))
	{
		ValueType.ForEachSubobject(GetPointee(Data), ObjectFunc);
	}
}

//
// FRuntimeTypeArray
//

FRuntimeTypeArray::FRuntimeTypeArray(FRuntimeType& InElementType)
: FRuntimeType(
	FRuntimeType::EKind::Array,
	sizeof(FScriptArray),
	UE_FORCE_CONSTEVAL(FMath::ConstExprCeilLogTwo(alignof(FScriptArray))),
	InElementType.GetContainsReferences())
, ElementType(InElementType)
{}

void FRuntimeTypeArray::AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const
{
	const FScriptArray* Array = static_cast<const FScriptArray*>(Data);
	const bool bUseArrayMacro = Array->Num() == 1; // Use the array{} macro if there's a single element. Otherwise, just use commas.
	Builder.Append(bUseArrayMacro ? UTF8TEXT("array{") : UTF8TEXT("("));
	FUtf8StringView Separator = UTF8TEXT("");
	for (int32 Index = 0; Index < Array->Num(); ++Index)
	{
		Builder.Append(Separator);
		Separator = UTF8TEXT(", ");

		ElementType.AppendDiagnosticString(Builder, static_cast<const uint8*>(Array->GetData()) + Index * ElementType.GetNumBytes(), RecursionDepth + 1);
	}
	Builder.Append(bUseArrayMacro ? UTF8TEXT("}") : UTF8TEXT(")"));
}

void FRuntimeTypeArray::MarkReachable(FReferenceCollector& Collector)
{
	if (!IsReachable())
	{
		// Propagate reachability to the element type.
		FRuntimeType::MarkReachable(Collector);
		ElementType.MarkReachable(Collector);
	}
}

void FRuntimeTypeArray::MarkValueReachable(void* Data, FReferenceCollector& Collector) const
{
	FScriptArray* Array = static_cast<FScriptArray*>(Data);
	for (int32 Index = 0; Index < Array->Num(); ++Index)
	{
		ElementType.MarkValueReachable(static_cast<uint8*>(Array->GetData()) + Index * ElementType.GetNumBytes(), Collector);
	}
}

void FRuntimeTypeArray::DestroyValue(void* Data) const
{
	FScriptArray* Array = static_cast<FScriptArray*>(Data);
	// Destroy the elements.
	if (const int32 Num = Array->NumUnchecked())
	{
		uint8* ElementData = static_cast<uint8*>(Array->GetData());
		for (int32 Index = 0; Index < Num; ++Index)
		{
			ElementType.DestroyValue(ElementData + Index * ElementType.GetNumBytes());
		}
	}
	// Empty the array.
	Array->Empty(0, IntCastChecked<int32>(ElementType.GetNumBytes()), ElementType.GetMinAlignment());
	Array->~FScriptArray();
}

void FRuntimeTypeArray::InitializeValue(void* Data) const
{
	new(Data) FScriptArray;
}

bool FRuntimeTypeArray::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (!UnwrapDynamicSource(SourceData, UnwrappedType))
	{
		InitializeValue(DestData);
		return false;
	}

	const FArrayProperty* DestArrayProp = DestProperty ? CastField<FArrayProperty>(DestProperty) : nullptr;
	const FProperty* DestInnerProp = DestArrayProp ? DestArrayProp->Inner : nullptr;
	const int32 ElementBytes = IntCastChecked<int32>(ElementType.GetNumBytes());
	const uint32 ElementAlignment = ElementType.GetMinAlignment();
	// TryInitializeValueFrom leaves the failed slot default-initialized, so destroy [0 .. FailedIndex] inclusive.
	auto&& DestroyInitializedThrough = [this, ElementBytes, ElementAlignment](FScriptArray* DestArray, int32 FailedIndex)
	{
		uint8* DestElementData = static_cast<uint8*>(DestArray->GetData());
		const SIZE_T ElementNumBytes = ElementType.GetNumBytes();
		for (int32 CleanupIndex = 0; CleanupIndex <= FailedIndex; ++CleanupIndex)
		{
			ElementType.DestroyValue(DestElementData + CleanupIndex * ElementNumBytes);
		}
		DestArray->Empty(0, ElementBytes, ElementAlignment);
	};

	if (UnwrappedType->Kind == FRuntimeType::EKind::Array)
	{
		const FRuntimeTypeArray& SourceTypeArray = static_cast<const FRuntimeTypeArray&>(*UnwrappedType);
		const FScriptArray* SourceArray = static_cast<const FScriptArray*>(SourceData);
		FScriptArray* DestArray = new(DestData) FScriptArray;

		const int32 Num = SourceArray->Num();
		DestArray->Add(Num, ElementBytes, ElementAlignment);
		if (Num)
		{
			const SIZE_T ElementNumBytes = ElementType.GetNumBytes();
			const FRuntimeType& SourceElementType = SourceTypeArray.ElementType;
			const SIZE_T SourceElementNumBytes = SourceElementType.GetNumBytes();
			const uint8* SourceElementData = static_cast<const uint8*>(SourceArray->GetData());
			uint8* DestElementData = static_cast<uint8*>(DestArray->GetData());
			for (int32 Index = 0; Index < Num; ++Index)
			{
				uint8* DestElem = DestElementData + Index * ElementNumBytes;
				if (!ElementType.TryInitializeValueFrom(DestElem, SourceElementData + Index * SourceElementNumBytes, SourceElementType, DestInnerProp))
				{
					DestroyInitializedThrough(DestArray, Index);
					return false;
				}
			}
		}
		return true;
	}
	if (UnwrappedType->Kind == FRuntimeType::EKind::Tuple)
	{
		const FRuntimeTypeTuple& SourceTypeTuple = static_cast<const FRuntimeTypeTuple&>(*UnwrappedType);
		FScriptArray* DestArray = new(DestData) FScriptArray;

		const int32 Num = SourceTypeTuple.NumElements();
		DestArray->Add(Num, ElementBytes, ElementAlignment);
		if (Num)
		{
			FStructBuilder SourceStructBuilder;
			const SIZE_T ElementNumBytes = ElementType.GetNumBytes();
			const uint8* SourceElementsData = static_cast<const uint8*>(SourceData);
			uint8* DestElementData = static_cast<uint8*>(DestArray->GetData());
			for (int32 Index = 0; Index < Num; ++Index)
			{
				const FRuntimeType& SourceElementType = SourceTypeTuple[Index];
				const int32 SourceElementOffset = SourceStructBuilder.AddMember(
					CoerceSizeToInt32(SourceElementType.GetNumBytes()),
					SourceElementType.GetMinAlignment());
				uint8* DestElem = DestElementData + Index * ElementNumBytes;
				if (!ElementType.TryInitializeValueFrom(DestElem, SourceElementsData + SourceElementOffset, SourceElementType, DestInnerProp))
				{
					DestroyInitializedThrough(DestArray, Index);
					return false;
				}
			}
		}
		return true;
	}
	if (UnwrappedType->Kind == FRuntimeType::EKind::String
		&& (ElementType.Kind == EKind::Char8 || ElementType.Kind == EKind::Dynamic))
	{
		const verse::string* SourceString = static_cast<const verse::string*>(SourceData);
		FScriptArray* DestArray = new(DestData) FScriptArray;

		const int32 Num = SourceString->Len();
		DestArray->Add(Num, ElementBytes, ElementAlignment);
		if (Num)
		{
			const verse::char8* SourceChars = **SourceString;
			if (ElementType.Kind == EKind::Char8)
			{
				FMemory::Memcpy(DestArray->GetData(), SourceChars, Num);
				return true;
			}
			const SIZE_T ElementNumBytes = ElementType.GetNumBytes();
			uint8* DestElementData = static_cast<uint8*>(DestArray->GetData());
			const FRuntimeType& Char8Type = FRuntimeTypeChar8::Get();
			for (int32 Index = 0; Index < Num; ++Index)
			{
				uint8* DestElem = DestElementData + Index * ElementNumBytes;
				if (!ElementType.TryInitializeValueFrom(DestElem, SourceChars + Index, Char8Type, DestInnerProp))
				{
					DestroyInitializedThrough(DestArray, Index);
					return false;
				}
			}
		}
		return true;
	}

	InitializeValue(DestData);
	return false;
}

#if WITH_VERSE_VM
::Verse::VValue FRuntimeTypeArray::ToVValue(::Verse::FAllocationContext Context, const void* Data) const
{
	const FScriptArray* Array = static_cast<const FScriptArray*>(Data);
	::Verse::VArray& NewArray = ::Verse::VArray::New(Context, Array->Num(), [this, Context, Array](uint32 Index) {
		return ElementType.ToVValue(Context, (uint8*)Array->GetData() + Index * ElementType.GetNumBytes());
	});
	return NewArray;
}

bool FRuntimeTypeArray::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	::Verse::VArrayBase* Array = Value.DynamicCast<::Verse::VArrayBase>();
	if (!Array)
	{
		return false;
	}

	const int32 ElementBytes = IntCastChecked<int32>(ElementType.GetNumBytes());
	const uint32 ElementAlignment = ElementType.GetMinAlignment();
	FScriptArray* DestArray = new (DestData) FScriptArray;
	const uint32 Num = Array->Num();
	DestArray->Add(IntCastChecked<int32>(Num), ElementBytes, ElementAlignment);
	uint8* DestElementData = static_cast<uint8*>(DestArray->GetData());
	for (uint32 Index = 0; Index < Num; ++Index)
	{
		if (!ElementType.InitializeFromVValue(Context, DestElementData + static_cast<SIZE_T>(Index) * ElementBytes, Array->GetValue(Index)))
		{
			for (uint32 DestroyIndex = 0; DestroyIndex < Index; ++DestroyIndex)
			{
				ElementType.DestroyValue(DestElementData + static_cast<SIZE_T>(DestroyIndex) * ElementBytes);
			}
			DestArray->~FScriptArray();
			return false;
		}
	}
	return true;
}
#endif

void FRuntimeTypeArray::SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const
{
	FScriptArray* Array = Slot.GetUnderlyingArchive().IsLoading()
		? new(Data) FScriptArray
		: static_cast<FScriptArray*>(Data);
	const FScriptArray* DefaultArray = static_cast<const FScriptArray*>(DefaultData);
	int32 NumElements = Array->Num();
	FStructuredArchiveArray StructuredArchiveArray = Slot.EnterArray(NumElements);

	// When loading, resize the array to the number of elements being loaded.
	if (Slot.GetUnderlyingArchive().IsLoading())
	{
		Array->Add(NumElements, IntCastChecked<int32>(ElementType.GetNumBytes()), ElementType.GetMinAlignment());
	}

	// Serialize the elements.
	for (int32 ElementIndex = 0; ElementIndex < NumElements; ++ElementIndex)
	{
		ElementType.SerializeValue(
			StructuredArchiveArray.EnterElement(),
			(uint8*)Array->GetData() + ElementIndex * ElementType.GetNumBytes(),
			DefaultArray && ElementIndex < DefaultArray->Num()
				? (uint8*)DefaultArray->GetData() + ElementIndex * ElementType.GetNumBytes()
				: nullptr
			);
	}
}

void FRuntimeTypeArray::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const FScriptArray& Array = *static_cast<const FScriptArray*>(Data);
	const FScriptArray* DefaultArray = static_cast<const FScriptArray*>(DefaultData);

	OutputString += TEXT('(');

	for (int32 ElementIndex = 0; ElementIndex < Array.Num(); ++ElementIndex)
	{
		if (ElementIndex != 0)
		{
			OutputString += TEXT(',');
		}
		ElementType.ExportValueToText(
			OutputString,
			(uint8*)Array.GetData() + ElementIndex * ElementType.GetNumBytes(),
			DefaultArray ? (uint8*)DefaultArray->GetData() + ElementIndex * ElementType.GetNumBytes() : nullptr,
			Parent,
			ExportRootScope);
	}

	OutputString += TEXT(')');
}

bool FRuntimeTypeArray::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	FScriptArray& Array = *new(Data) FScriptArray;

	if (*InputCursor != TEXT('('))
	{
		return false;
	}
	++InputCursor;

	if (*InputCursor != TEXT(')'))
	{
		while (true)
		{
			const int32 Index = Array.Add(1, IntCastChecked<int32>(ElementType.GetNumBytes()), ElementType.GetMinAlignment());
			if (!ElementType.ImportValueFromText(InputCursor, (uint8*)Array.GetData() + Index * ElementType.GetNumBytes(), Parent, ErrorText))
			{
				return false;
			}

			if (*InputCursor != TEXT(','))
			{
				break;
			}
			++InputCursor;
		}
	}

	if (*InputCursor != TEXT(')'))
	{
		return false;
	}
	++InputCursor;

	return true;
}

uint32 FRuntimeTypeArray::GetValueHash(const void* Data) const
{
	const FScriptArray* Array = static_cast<const FScriptArray*>(Data);
	const int32 NumElements = Array->Num();
	uint32 CombinedHash = ::GetTypeHash(NumElements);
	if (NumElements)
	{
		const uint8* ElementData = (const uint8*)Array->GetData();
		for (int32 Index = 0; Index < NumElements; ++Index)
		{
			CombinedHash = HashCombine(CombinedHash, ElementType.GetValueHash(ElementData + Index * ElementType.GetNumBytes()));
		}
	}
	return CombinedHash;
}

bool FRuntimeTypeArray::AreIdentical(const void* DataA, const void* DataB) const
{
	const FScriptArray* ArrayA = static_cast<const FScriptArray*>(DataA);
	const FScriptArray* ArrayB = static_cast<const FScriptArray*>(DataB);
	const int32 Num = ArrayA->Num();
	if (ArrayB->Num() != Num)
	{
		return false;
	}
	const uint8* ElementDataA = static_cast<const uint8*>(ArrayA->GetData());
	const uint8* ElementDataB = static_cast<const uint8*>(ArrayB->GetData());
	for (int32 Index = 0; Index != Num; ++Index)
	{
		if (!ElementType.AreIdentical(
			ElementDataA + Index * ElementType.GetNumBytes(),
			ElementDataB + Index * ElementType.GetNumBytes()))
		{
			return false;
		}
	}
	return true;
}

bool FRuntimeTypeArray::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	EKind KindB = TypeB.Kind;
	if (KindB == EKind::Dynamic)
	{
		return UE::Verse::AreEquivalent(*this, DataA, *static_cast<const FDynamicallyTypedValue*>(DataB));
	}
	const FScriptArray* ArrayA = static_cast<const FScriptArray*>(DataA);
	if (KindB == EKind::Array)
	{
		const FRuntimeType& ElementTypeB = static_cast<const FRuntimeTypeArray&>(TypeB).GetElementType();
		const FScriptArray* ArrayB = static_cast<const FScriptArray*>(DataB);
		int32 NumElements = ArrayA->Num();
		if (NumElements != ArrayB->Num())
		{
			return false;
		}
		const uint8* ElementsDataA = static_cast<const uint8*>(ArrayA->GetData());
		SIZE_T ElementNumBytesA = ElementType.GetNumBytes();
		const uint8* ElementsDataB = static_cast<const uint8*>(ArrayB->GetData());
		SIZE_T ElementNumBytesB = ElementTypeB.GetNumBytes();
		for (int32 I = 0; I != NumElements; ++I)
		{
			if (!ElementType.AreEquivalent(ElementsDataA + I * ElementNumBytesA, ElementTypeB, ElementsDataB + I * ElementNumBytesB))
			{
				return false;
			}
		}
		return true;
	}
	if (KindB == EKind::Tuple)
	{
		return AreTupleAndArrayEquivalent(static_cast<const FRuntimeTypeTuple&>(TypeB), DataB, *this, DataA);
	}
	if (KindB == EKind::String)
	{
		const verse::string* StringB = static_cast<const verse::string*>(DataB);
		const int32 NumElements = ArrayA->Num();
		if (NumElements != StringB->Len())
		{
			return false;
		}
		const uint8* ElementsDataA = static_cast<const uint8*>(ArrayA->GetData());
		SIZE_T ElementNumBytesA = ElementType.GetNumBytes();
		const UTF8CHAR* ElementsDataB = **StringB;
		for (int32 I = 0; I != NumElements; ++I)
		{
			if (!ElementType.AreEquivalent(
				ElementsDataA + I * ElementNumBytesA,
				FRuntimeTypeChar8::Get(), 
				ElementsDataB + I))
			{
				return false;
			}
		}
		return true;
	}
	if (ArrayA->Num() == 0 && IsEquivalentToFalse(TypeB, DataB))
	{
		return true;
	}
	return false;
}

bool FRuntimeTypeArray::IsValid(const void* Data) const
{
	const FScriptArray* Array = static_cast<const FScriptArray*>(Data);
	const uint8* ElementsData = static_cast<const uint8*>(Array->GetData());
	const SIZE_T ElementNumBytes = ElementType.GetNumBytes();
	for (int32 I = 0; I != Array->Num(); ++I)
	{
		if (!ElementType.IsValid(ElementsData + I * ElementNumBytes))
		{
			return false;
		}
	}
	return true;
}

void FRuntimeTypeArray::InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const
{
	FScriptArray* Array = static_cast<FScriptArray*>(Data);
	const FScriptArray* DefaultArray = static_cast<const FScriptArray*>(DefaultData);

	// Instance each element.
	for (int32 ElementIndex = 0; ElementIndex < Array->Num(); ++ElementIndex)
	{
		ElementType.InstanceSubobjects(
			(uint8*)Array->GetData() + ElementIndex * ElementType.GetNumBytes(),
			DefaultArray && ElementIndex < DefaultArray->Num()
				? (uint8*)DefaultArray->GetData() + ElementIndex * ElementType.GetNumBytes()
				: nullptr,
			Owner,
			InstanceGraph
			);
	}
}

void FRuntimeTypeArray::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
	const FScriptArray* Array = static_cast<const FScriptArray*>(Data);

	// Instance each element.
	for (int32 ElementIndex = 0; ElementIndex < Array->Num(); ++ElementIndex)
	{
		ElementType.ForEachSubobject((uint8*)Array->GetData() + ElementIndex * ElementType.GetNumBytes(), ObjectFunc);
	}
}

bool FRuntimeTypeArray::HasIntrusiveUnsetOptionalState() const
{
	return TPropertyTypeFundamentals<FScriptArray>::HasIntrusiveUnsetOptionalState();
}
void FRuntimeTypeArray::InitializeIntrusiveUnsetOptionalValue(void* Data) const
{
	return TPropertyTypeFundamentals<FScriptArray>::InitializeIntrusiveUnsetOptionalValue(Data);
}
bool FRuntimeTypeArray::IsIntrusiveOptionalValueSet(const void* Data) const
{
	return TPropertyTypeFundamentals<FScriptArray>::IsIntrusiveOptionalValueSet(Data);
}

FRuntimeTypeArray& FRuntimeTypeArray::Get(FRuntimeType& ElementType)
{
	FRuntimeTypeArray* Result;
	UE_AUTORTFM_OPEN
	{
		FVerseRuntimeTypeCache& Cache = FVerseRuntimeTypeCache::Get();
		FScopeLock ScopedLock(&Cache.Mutex);
		Result = &Cache.ArrayTypes.GetOrCreate(
			&ElementType,
			[&ElementType]() {return new FRuntimeTypeArray(ElementType); });
	};
	return *Result;
}

//
// FRuntimeTypeMap
//

FRuntimeTypeMap::FRuntimeTypeMap(FRuntimeType& InKeyType, FRuntimeType& InValueType)
: FRuntimeType(
	FRuntimeType::EKind::Map,
	sizeof(FScriptMap),
	UE_FORCE_CONSTEVAL(FMath::ConstExprCeilLogTwo(alignof(FScriptMap))),
	InKeyType.GetContainsReferences() == EContainsReferences::DoesNot
	&& InValueType.GetContainsReferences() == EContainsReferences::DoesNot
		? EContainsReferences::DoesNot
		: EContainsReferences::Maybe)
, KeyType(InKeyType)
, ValueType(InValueType)
{}

void FRuntimeTypeMap::AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const
{
	Builder.Append(UTF8TEXT("map{"));
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	const FScriptMap* Map = static_cast<const FScriptMap*>(Data);
	FUtf8StringView Separator = UTF8TEXT("");
	for (int32 Index = 0; Index < Map->GetMaxIndex(); ++Index)
	{
		if (Map->IsValidIndex(Index))
		{
			Builder.Append(Separator);
			Separator = UTF8TEXT(", ");

			const uint8* Pair = (const uint8*)Map->GetData(Index, MapLayout);
			KeyType.AppendDiagnosticString(Builder, Pair, RecursionDepth + 1);
			Builder.Append(UTF8TEXT(" => "));
			ValueType.AppendDiagnosticString(Builder, Pair + MapLayout.ValueOffset, RecursionDepth + 1);
		}
	}
	Builder.AppendChar(UTF8TEXT('}'));
}

void FRuntimeTypeMap::MarkReachable(FReferenceCollector& Collector)
{
	if (!IsReachable())
	{
		// Propagate reachability to the key and value types.
		FRuntimeType::MarkReachable(Collector);
		KeyType.MarkReachable(Collector);
		ValueType.MarkReachable(Collector);
	}
}

void FRuntimeTypeMap::MarkValueReachable(void* Data, FReferenceCollector& Collector) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	FScriptMap* Map = (FScriptMap*)Data;
	for (int32 Index = 0; Index < Map->GetMaxIndex(); ++Index)
	{
		if (Map->IsValidIndex(Index))
		{
			uint8* Pair = (uint8*)Map->GetData(Index, MapLayout);
			KeyType.MarkValueReachable(Pair, Collector);
			ValueType.MarkValueReachable(Pair + MapLayout.ValueOffset, Collector);
		}
	}
}

void FRuntimeTypeMap::DestroyValue(void* Data) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	FScriptMap* Map = static_cast<FScriptMap*>(Data);
	const int32 Num = Map->Num();
	if (Num)
	{
		for (int32 Index = 0, MaxIndex = Map->GetMaxIndex(); Index != MaxIndex; ++Index)
		{
			if (Map->IsValidIndex(Index))
			{
				uint8* PairData = static_cast<uint8*>(Map->GetData(Index, MapLayout));
				uint8* KeyData = PairData;
				uint8* ValueData = PairData + MapLayout.ValueOffset;

				KeyType.DestroyValue(KeyData);
				ValueType.DestroyValue(ValueData);
			}
		}
	}
	Map->Empty(0, MapLayout);
	Map->~FScriptMap();
}

void FRuntimeTypeMap::InitializeValue(void* Data) const
{
	new(Data) FScriptMap;
}

bool FRuntimeTypeMap::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (UnwrapDynamicSource(SourceData, UnwrappedType) && UnwrappedType->Kind == FRuntimeType::EKind::Map)
	{
		const FMapProperty* DestMapProp = DestProperty ? CastField<FMapProperty>(DestProperty) : nullptr;
		const FProperty* DestKeyProp = DestMapProp ? DestMapProp->KeyProp : nullptr;
		const FProperty* DestValueProp = DestMapProp ? DestMapProp->ValueProp : nullptr;
		const FRuntimeTypeMap& SourceTypeMap = static_cast<const FRuntimeTypeMap&>(*UnwrappedType);
		const FScriptMapLayout SourceMapLayout = CalcMapLayout(SourceTypeMap);
		const FScriptMapLayout MapLayout = CalcMapLayout(*this);
		const FScriptMap* SourceMap = static_cast<const FScriptMap*>(SourceData);
		FScriptMap* DestMap = new(DestData) FScriptMap;
		const int32 NumPairs = SourceMap->Num();
		if (NumPairs)
		{
			DestMap->Empty(NumPairs, MapLayout);
			int32 InitializedPairs = 0;
			// TryInitializeValueFrom leaves a failed key/value default-initialized, so cleanup destroys it too.
			auto&& DestroyInitializedPairs = [this, &MapLayout, DestMap](int32 Count)
			{
				for (int32 CleanupIndex = 0; CleanupIndex < Count; ++CleanupIndex)
				{
					uint8* PairData = static_cast<uint8*>(DestMap->GetData(CleanupIndex, MapLayout));
					KeyType.DestroyValue(PairData);
					ValueType.DestroyValue(PairData + MapLayout.ValueOffset);
				}
				DestMap->Empty(0, MapLayout);
			};

			for (int32 Index = 0, MaxIndex = SourceMap->GetMaxIndex(); Index != MaxIndex; ++Index)
			{
				if (SourceMap->IsValidIndex(Index))
				{
					const uint8* SourcePairData = static_cast<const uint8*>(SourceMap->GetData(Index, SourceMapLayout));
					const uint8* SourceKeyData = SourcePairData;
					const uint8* SourceValueData = SourcePairData + SourceMapLayout.ValueOffset;
					const int32 DestIndex = DestMap->AddUninitialized(MapLayout);
					check(DestIndex == InitializedPairs);
					uint8* DestPairData = static_cast<uint8*>(DestMap->GetData(DestIndex, MapLayout));
					uint8* DestKeyData = DestPairData;
					uint8* DestValueData = DestPairData + MapLayout.ValueOffset;
					if (!KeyType.TryInitializeValueFrom(DestKeyData, SourceKeyData, SourceTypeMap.KeyType, DestKeyProp))
					{
						KeyType.DestroyValue(DestKeyData);
						DestroyInitializedPairs(InitializedPairs);
						return false;
					}
					if (!ValueType.TryInitializeValueFrom(DestValueData, SourceValueData, SourceTypeMap.ValueType, DestValueProp))
					{
						DestroyInitializedPairs(InitializedPairs + 1);
						return false;
					}
					++InitializedPairs;
				}
			}

			DestMap->Rehash(MapLayout, [this](const void* KeyData)
			{
				return KeyType.GetValueHash(KeyData);
			});
		}
		return true;
	}

	InitializeValue(DestData);
	return false;
}

#if WITH_VERSE_VM
::Verse::VValue FRuntimeTypeMap::ToVValue(::Verse::FAllocationContext Context, const void* Data) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	const FScriptMap* Map = static_cast<const FScriptMap*>(Data);
	TArray<TPair<::Verse::VValue, ::Verse::VValue>> Pairs;
	Pairs.Reserve(Map->Num());
	for (int32 Index = 0; Index < Map->GetMaxIndex(); ++Index)
	{
		if (Map->IsValidIndex(Index))
		{
			const uint8* PairData = static_cast<const uint8*>(Map->GetData(Index, MapLayout));
			const uint8* KeyData = PairData;
			const uint8* ValueData = PairData + MapLayout.ValueOffset;
			Pairs.Push({KeyType.ToVValue(Context, KeyData), ValueType.ToVValue(Context, ValueData)});
		}
	}
	return ::Verse::VMapBase::New<::Verse::VMap>(Context, Pairs.Num(), [&](uint32 I) { return Pairs[I]; });
}

bool FRuntimeTypeMap::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	::Verse::VMapBase* Map = Value.DynamicCast<::Verse::VMapBase>();
	if (!Map)
	{
		return false;
	}

	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	FScriptMap* DestMap = new (DestData) FScriptMap;
	DestMap->Empty(IntCastChecked<int32>(Map->Num()), MapLayout);
	int32 InitializedPairs = 0;
	auto DestroyInitializedPairs = [this, &MapLayout, DestMap](int32 Count)
	{
		for (int32 CleanupIndex = 0; CleanupIndex < Count; ++CleanupIndex)
		{
			uint8* PairData = static_cast<uint8*>(DestMap->GetData(CleanupIndex, MapLayout));
			KeyType.DestroyValue(PairData);
			ValueType.DestroyValue(PairData + MapLayout.ValueOffset);
		}
		DestMap->Empty(0, MapLayout);
		DestMap->~FScriptMap();
	};

	for (TPair<::Verse::VValue, ::Verse::VValue> Pair : *Map)
	{
		const int32 DestIndex = DestMap->AddUninitialized(MapLayout);
		check(DestIndex == InitializedPairs);
		uint8* DestPairData = static_cast<uint8*>(DestMap->GetData(DestIndex, MapLayout));
		uint8* DestKeyData = DestPairData;
		uint8* DestValueData = DestPairData + MapLayout.ValueOffset;
		if (!KeyType.InitializeFromVValue(Context, DestKeyData, Pair.Key))
		{
			DestroyInitializedPairs(InitializedPairs);
			return false;
		}
		if (!ValueType.InitializeFromVValue(Context, DestValueData, Pair.Value))
		{
			KeyType.DestroyValue(DestKeyData);
			DestroyInitializedPairs(InitializedPairs);
			return false;
		}
		++InitializedPairs;
	}
	DestMap->Rehash(MapLayout, [this](const void* KeyData) {
		return KeyType.GetValueHash(KeyData);
	});
	return true;
}
#endif

void FRuntimeTypeMap::SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	FScriptMap* Map = Slot.GetUnderlyingArchive().IsLoading()
		? new(Data) FScriptMap
		: static_cast<FScriptMap*>(Data);
	const FScriptMap* DefaultMap = DefaultData ? static_cast<const FScriptMap*>(DefaultData) : nullptr;
	int32 NumPairs = Map->Num();
	FStructuredArchiveArray StructuredArchiveArray = Slot.EnterArray(NumPairs);

	if (Slot.GetUnderlyingArchive().IsLoading())
	{
		for (int32 Index = 0; Index < NumPairs; ++Index)
		{
			const int32 DestIndex = Map->AddUninitialized(MapLayout);
			check(DestIndex == Index);
			uint8* PairData = static_cast<uint8*>(Map->GetData(Index, MapLayout));
			uint8* KeyData = PairData;
			uint8* ValueData = PairData + MapLayout.ValueOffset;
			const uint8* DefaultPairData = DefaultMap && DefaultMap->IsValidIndex(Index) ? static_cast<const uint8*>(DefaultMap->GetData(Index, MapLayout)) : nullptr;
			const uint8* DefaultKeyData = DefaultPairData;
			const uint8* DefaultValueData = DefaultPairData ? DefaultPairData + MapLayout.ValueOffset : nullptr;
			FStructuredArchiveRecord StructuredArchiveRecord = StructuredArchiveArray.EnterElement().EnterRecord();
			KeyType  .SerializeValue(StructuredArchiveRecord.EnterField(TEXT("Key"  )), KeyData  , DefaultKeyData);
			ValueType.SerializeValue(StructuredArchiveRecord.EnterField(TEXT("Value")), ValueData, DefaultValueData);
		}

		Map->Rehash(MapLayout, [this](const void* KeyData)->uint32
		{
			return KeyType.GetValueHash(KeyData);
		});
	}
	else
	{
		for (int32 Index = 0, MaxIndex = Map->GetMaxIndex(); Index != MaxIndex; ++Index)
		{
			if (Map->IsValidIndex(Index))
			{
				uint8* PairData = static_cast<uint8*>(Map->GetData(Index, MapLayout));
				uint8* KeyData = PairData;
				uint8* ValueData = PairData + MapLayout.ValueOffset;
				const uint8* DefaultPairData = DefaultMap && DefaultMap->IsValidIndex(Index) ? static_cast<const uint8*>(DefaultMap->GetData(Index, MapLayout)) : nullptr;
				const uint8* DefaultKeyData = DefaultPairData;
				const uint8* DefaultValueData = DefaultPairData ? DefaultPairData + MapLayout.ValueOffset : nullptr;
				FStructuredArchiveRecord StructuredArchiveRecord = StructuredArchiveArray.EnterElement().EnterRecord();
				KeyType  .SerializeValue(StructuredArchiveRecord.EnterField(TEXT("Key"  )), KeyData  , DefaultKeyData);
				ValueType.SerializeValue(StructuredArchiveRecord.EnterField(TEXT("Value")), ValueData, DefaultValueData);
			}
		}
	}
}

void FRuntimeTypeMap::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	const FScriptMap& Map = *static_cast<const FScriptMap*>(Data);
	const FScriptMap* DefaultMap = static_cast<const FScriptMap*>(DefaultData);

	OutputString += TEXT('(');

	bool bNeedsCommaSeparator = false;
	for (int32 Index = 0, MaxIndex = Map.GetMaxIndex(); Index != MaxIndex; ++Index)
	{
		if (bNeedsCommaSeparator)
		{
			OutputString += TEXT(',');
		}
		if (Map.IsValidIndex(Index))
		{
			const uint8* PairData = static_cast<const uint8*>(Map.GetData(Index, MapLayout));
			const uint8* KeyData = PairData;
			const uint8* ValueData = PairData + MapLayout.ValueOffset;
			const uint8* DefaultPairData = DefaultMap && DefaultMap->IsValidIndex(Index) ? static_cast<const uint8*>(DefaultMap->GetData(Index, MapLayout)) : nullptr;
			const uint8* DefaultKeyData = DefaultPairData;
			const uint8* DefaultValueData = DefaultPairData ? DefaultPairData + MapLayout.ValueOffset : nullptr;
			OutputString += TEXT('(');
			KeyType.ExportValueToText(OutputString, KeyData, DefaultKeyData, Parent, ExportRootScope);
			OutputString += TEXT(',');
			ValueType.ExportValueToText(OutputString, ValueData, DefaultValueData, Parent, ExportRootScope);
			OutputString += TEXT(')');
			bNeedsCommaSeparator = true;
		}
	}

	OutputString += TEXT(')');
}

bool FRuntimeTypeMap::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	FScriptMap& Map = *new(Data) FScriptMap;

	if (*InputCursor != TEXT('('))
	{
		return false;
	}
	++InputCursor;

	if (*InputCursor != TEXT(')'))
	{
		while (true)
		{
			if (*InputCursor != TEXT('('))
			{
				return false;
			}
			++InputCursor;

			const int32 Index = Map.AddUninitialized(MapLayout);
			uint8* PairData = static_cast<uint8*>(Map.GetData(Index, MapLayout));

			if (!KeyType.ImportValueFromText(InputCursor, PairData, Parent, ErrorText))
			{
				return false;
			}

			if (*InputCursor != TEXT(','))
			{
				return false;
			}
			++InputCursor;

			if (!ValueType.ImportValueFromText(InputCursor, PairData + MapLayout.ValueOffset, Parent, ErrorText))
			{
				return false;
			}

			if (*InputCursor != TEXT(')'))
			{
				return false;
			}
			++InputCursor;

			if (*InputCursor != TEXT(','))
			{
				break;
			}
			++InputCursor;
		}
	}

	Map.Rehash(MapLayout, [this](const void* KeyData)
	{
		return KeyType.GetValueHash(KeyData);
	});

	if (*InputCursor != TEXT(')'))
	{
		return false;
	}
	++InputCursor;

	return true;
}

uint32 FRuntimeTypeMap::GetValueHash(const void* Data) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	const FScriptMap* Map = static_cast<const FScriptMap*>(Data);
	const int32 NumPairs = Map->Num();
	uint32 CombinedHash = ::GetTypeHash(NumPairs);
	if (NumPairs)
	{
		for (int32 Index = 0; Index < Map->GetMaxIndex(); ++Index)
		{
			if (Map->IsValidIndex(Index))
			{
				const uint8* PairData = static_cast<const uint8*>(Map->GetData(Index, MapLayout));
				const uint8* KeyData = PairData;
				const uint8* ValueData = PairData + MapLayout.ValueOffset;
				CombinedHash = HashCombine(CombinedHash, KeyType.GetValueHash(KeyData));
				CombinedHash = HashCombine(CombinedHash, ValueType.GetValueHash(ValueData));
			}
		}
	}
	return CombinedHash;
}

bool FRuntimeTypeMap::AreIdentical(const void* DataA, const void* DataB) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	const FScriptMap* MapA = static_cast<const FScriptMap*>(DataA);
	const FScriptMap* MapB = static_cast<const FScriptMap*>(DataB);
	const int32 NumPairs = MapA->Num();
	if (MapB->Num() != NumPairs)
	{
		return false;
	}
	if (NumPairs)
	{
		int32 IndexA = -1;
		int32 IndexB = -1;
		for (int32 DenseIndex = 0; DenseIndex < NumPairs; ++DenseIndex)
		{
			do { ++IndexA; } while (!MapA->IsValidIndex(IndexA));
			do { ++IndexB; } while (!MapB->IsValidIndex(IndexB));

			const uint8* PairDataA = static_cast<const uint8*>(MapA->GetData(IndexA, MapLayout));
			const uint8* KeyDataA = PairDataA;
			const uint8* ValueDataA = PairDataA + MapLayout.ValueOffset;

			const uint8* PairDataB = static_cast<const uint8*>(MapB->GetData(IndexB, MapLayout));
			const uint8* KeyDataB = PairDataB;
			const uint8* ValueDataB = PairDataB + MapLayout.ValueOffset;

			if (!KeyType  .AreIdentical(KeyDataA  , KeyDataB  )
			||  !ValueType.AreIdentical(ValueDataA, ValueDataB))
			{
				return false;
			}
		}
	}
	return true;
}

bool FRuntimeTypeMap::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	EKind KindB = TypeB.Kind;
	if (KindB == EKind::Dynamic)
	{
		return UE::Verse::AreEquivalent(*this, DataA, *static_cast<const FDynamicallyTypedValue*>(DataB));
	}
	const FScriptMap* MapA = static_cast<const FScriptMap*>(DataA);
	if (KindB == EKind::Map)
	{
		FScriptMapLayout MapLayoutA = CalcMapLayout(*this);
		const FRuntimeTypeMap& MapTypeB = static_cast<const FRuntimeTypeMap&>(TypeB);
		FScriptMapLayout MapLayoutB = CalcMapLayout(MapTypeB);
		const FScriptMap* MapB = static_cast<const FScriptMap*>(DataB);
		const int32 Num = MapA->Num();
		if (Num != MapB->Num())
		{
			return false;
		}
		// Verse map equality requires that both maps are indistinguishable, so
		// we must check that the two maps would yield the same iteration order.
		// This makes comparison relatively easy: we just iterate over the pairs
		// in the two maps, and compare that both maps contain the same pairs,
		// in the same order.
		for (int32 IndexA = 0, IndexB = 0, MaxIndexA = MapA->GetMaxIndex(); IndexA != MaxIndexA; ++IndexA, ++IndexB)
		{
			for (;;)
			{
				if (MapA->IsValidIndex(IndexA))
				{
					break;
				}
				++IndexA;
				if (IndexA == MaxIndexA)
				{
					return true;
				}
			}
			for (;;)
			{
				if (MapB->IsValidIndex(IndexB))
				{
					break;
				}
				++IndexB;
			}

			const uint8* PairDataA = static_cast<const uint8*>(MapA->GetData(IndexA, MapLayoutA));
			const uint8* PairDataB = static_cast<const uint8*>(MapB->GetData(IndexB, MapLayoutB));

			const uint8* KeyDataA = PairDataA;
			const uint8* KeyDataB = PairDataB;
			if (!KeyType.AreEquivalent(KeyDataA, MapTypeB.KeyType, KeyDataB))
			{
				return false;
			}

			const uint8* ValueDataA = PairDataA + MapLayoutA.ValueOffset;
			const uint8* ValueDataB = PairDataB + MapLayoutB.ValueOffset;
			if (!ValueType.AreEquivalent(ValueDataA, MapTypeB.ValueType, ValueDataB))
			{
				return false;
			}
		}
		return true;
	}
	if (MapA->Num() == 0 && IsEquivalentToFalse(TypeB, DataB))
	{
		return true;
	}
	return false;
}

bool FRuntimeTypeMap::IsValid(const void* Data) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	const FScriptMap& Map = *static_cast<const FScriptMap*>(Data);
	for (int32 Index = 0; Index < Map.GetMaxIndex(); ++Index)
	{
		if (Map.IsValidIndex(Index))
		{
			const uint8* Pair = static_cast<const uint8*>(Map.GetData(Index, MapLayout));
			if (!KeyType.IsValid(Pair)
				|| !ValueType.IsValid(Pair + MapLayout.ValueOffset))
			{
				return false;
			}
		}
	}
	return true;
}

void FRuntimeTypeMap::InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	FScriptMap& Map = *static_cast<FScriptMap*>(Data);
	const FScriptMap* DefaultMap = static_cast<const FScriptMap*>(DefaultData);

	// Instance each key and value.
	for (int32 Index = 0; Index < Map.GetMaxIndex(); ++Index)
	{
		if (Map.IsValidIndex(Index))
		{
			uint8* PairData = static_cast<uint8*>(Map.GetData(Index, MapLayout));
			uint8* KeyData = PairData;
			uint8* ValueData = PairData + MapLayout.ValueOffset;
			const uint8* DefaultPairData = DefaultMap && DefaultMap->IsValidIndex(Index) ? static_cast<const uint8*>(DefaultMap->GetData(Index, MapLayout)) : nullptr;
			const uint8* DefaultKeyData = DefaultPairData;
			const uint8* DefaultValueData = DefaultPairData ? DefaultPairData + MapLayout.ValueOffset : nullptr;
			KeyType.InstanceSubobjects(KeyData, DefaultKeyData, Owner, InstanceGraph);
			ValueType.InstanceSubobjects(ValueData, DefaultValueData, Owner, InstanceGraph);
		}
	}
}

void FRuntimeTypeMap::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
	const FScriptMapLayout MapLayout = CalcMapLayout(*this);
	const FScriptMap& Map = *static_cast<const FScriptMap*>(Data);

	for (int32 Index = 0; Index < Map.GetMaxIndex(); ++Index)
	{
		if (Map.IsValidIndex(Index))
		{
			const uint8* PairData = static_cast<const uint8*>(Map.GetData(Index, MapLayout));
			const uint8* KeyData = PairData;
			const uint8* ValueData = PairData + MapLayout.ValueOffset;
			KeyType.ForEachSubobject(KeyData, ObjectFunc);
			ValueType.ForEachSubobject(ValueData, ObjectFunc);
		}
	}
}

bool FRuntimeTypeMap::HasIntrusiveUnsetOptionalState() const
{
	return TPropertyTypeFundamentals<FScriptMap>::HasIntrusiveUnsetOptionalState();
}
void FRuntimeTypeMap::InitializeIntrusiveUnsetOptionalValue(void* Data) const
{
	return TPropertyTypeFundamentals<FScriptMap>::InitializeIntrusiveUnsetOptionalValue(Data);
}
bool FRuntimeTypeMap::IsIntrusiveOptionalValueSet(const void* Data) const
{
	return TPropertyTypeFundamentals<FScriptMap>::IsIntrusiveOptionalValueSet(Data);
}

FRuntimeTypeMap& FRuntimeTypeMap::Get(FRuntimeType& KeyType, FRuntimeType& ValueType)
{
	FRuntimeTypeMap* Result;
	UE_AUTORTFM_OPEN
	{
		FVerseRuntimeTypeCache& Cache = FVerseRuntimeTypeCache::Get();
		FScopeLock ScopedLock(&Cache.Mutex);
		Result = &Cache.MapTypes.GetOrCreate(
			TTuple<FRuntimeType*, FRuntimeType*>(&KeyType, &ValueType),
			[&KeyType, &ValueType]() {return new FRuntimeTypeMap(KeyType, ValueType); });
	};
	return *Result;
}

//
// FRuntimeTypeTuple
//

FRuntimeTypeTuple::FRuntimeTypeTuple(TArray<FRuntimeType*>&& InElementTypes)
: FRuntimeType(
	FRuntimeType::EKind::Tuple,
	CalcTupleNumBytes(InElementTypes),
	CalcTupleMinAlignmentLog2(InElementTypes),
	AnyElementContainsReferences(InElementTypes))
, ElementTypes(MoveTemp(InElementTypes))
{}

void FRuntimeTypeTuple::AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const
{
	const bool bUseArrayMacro = ElementTypes.Num() == 1; // Use the array{} macro if there's a single element. Otherwise, just use commas.
	Builder.Append(bUseArrayMacro ? UTF8TEXT("array{") : UTF8TEXT("("));
	FStructBuilder StructBuilder;
	const uint8* ElementsData = static_cast<const uint8*>(Data);
	FUtf8StringView Separator = UTF8TEXT("");
	for (FRuntimeType* ElementType : ElementTypes)
	{
		Builder.Append(Separator);
		Separator = UTF8TEXT(", ");

		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		ElementType->AppendDiagnosticString(Builder, ElementsData + ElementOffset, RecursionDepth + 1);
	}
	Builder.AppendChar(bUseArrayMacro ? UTF8TEXT('}') : UTF8TEXT(')'));
}

void FRuntimeTypeTuple::MarkReachable(FReferenceCollector& Collector)
{
	if (!IsReachable())
	{
		FRuntimeType::MarkReachable(Collector);
		for (FRuntimeType* ElementType : ElementTypes)
		{
			ElementType->MarkReachable(Collector);
		}
	}
}

void FRuntimeTypeTuple::MarkValueReachable(void* Data, FReferenceCollector& Collector) const
{
	FStructBuilder StructBuilder;
	uint8* ElementsData = static_cast<uint8*>(Data);
	for (FRuntimeType* ElementType : ElementTypes)
	{
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		if (ElementType->GetContainsReferences() != EContainsReferences::DoesNot)
		{
			ElementType->MarkValueReachable(ElementsData + ElementOffset, Collector);
		}
	}
}

void FRuntimeTypeTuple::DestroyValue(void* Data) const
{
	FStructBuilder StructBuilder;
	uint8* ElementsData = static_cast<uint8*>(Data);
	for (FRuntimeType* ElementType : ElementTypes)
	{
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		ElementType->DestroyValue(ElementsData + ElementOffset);
	}
}

void FRuntimeTypeTuple::InitializeValue(void* Data) const
{
	InitializeEmptyTuplePadding(ElementTypes, Data);
	FStructBuilder StructBuilder;
	uint8* ElementsData = static_cast<uint8*>(Data);
	for (FRuntimeType* ElementType : ElementTypes)
	{
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		ElementType->InitializeValue(ElementsData + ElementOffset);
	}
}

bool FRuntimeTypeTuple::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (UnwrapDynamicSource(SourceData, UnwrappedType) && UnwrappedType->Kind == FRuntimeType::EKind::Tuple)
	{
		const FRuntimeTypeTuple& SourceTypeTuple = static_cast<const FRuntimeTypeTuple&>(*UnwrappedType);
		const int32 NumElements = ElementTypes.Num();
		if (NumElements != SourceTypeTuple.ElementTypes.Num())
		{
			InitializeValue(DestData);
			return false;
		}
		InitializeEmptyTuplePadding(ElementTypes, DestData);
		FStructBuilder StructBuilder;
		FStructBuilder SourceStructBuilder;
		const uint8* SourceElementsData = static_cast<const uint8*>(SourceData);
		uint8* DestElementsData = static_cast<uint8*>(DestData);
		for (int32 ElementIndex = 0; ElementIndex != NumElements; ++ElementIndex)
		{
			const FRuntimeType* ElementType = ElementTypes[ElementIndex];
			const int32 ElementOffset = StructBuilder.AddMember(
				CoerceSizeToInt32(ElementType->GetNumBytes()),
				ElementType->GetMinAlignment());
			const FRuntimeType* SourceElementType = SourceTypeTuple.ElementTypes[ElementIndex];
			const int32 SourceElementOffset = SourceStructBuilder.AddMember(
				CoerceSizeToInt32(SourceElementType->GetNumBytes()),
				SourceElementType->GetMinAlignment());
			if (!ElementType->TryInitializeValueFrom(
				DestElementsData + ElementOffset,
				SourceElementsData + SourceElementOffset,
				*SourceElementType))
			{
				FStructBuilder CleanupBuilder;
				for (int32 CleanupIndex = 0; CleanupIndex <= ElementIndex; ++CleanupIndex)
				{
					const FRuntimeType* CleanupType = ElementTypes[CleanupIndex];
					const int32 CleanupOffset = CleanupBuilder.AddMember(
						CoerceSizeToInt32(CleanupType->GetNumBytes()),
						CleanupType->GetMinAlignment());
					CleanupType->DestroyValue(DestElementsData + CleanupOffset);
				}
				InitializeValue(DestData);
				return false;
			}
		}
		return true;
	}

	InitializeValue(DestData);
	return false;
}

#if WITH_VERSE_VM
::Verse::VValue FRuntimeTypeTuple::ToVValue(::Verse::FAllocationContext Context, const void* Data) const
{
	FStructBuilder StructBuilder;
	const uint8* ElementsData = static_cast<const uint8*>(Data);
	::Verse::VMutableArray& NewArray = ::Verse::VMutableArray::New(Context, ElementTypes.Num(), ElementTypes.Num(), ::Verse::EArrayType::VValue);
	for (int32 ElementIndex = 0; ElementIndex < ElementTypes.Num(); ++ElementIndex)
	{
		const FRuntimeType& ElementType = *ElementTypes[ElementIndex];
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType.GetNumBytes()), ElementType.GetMinAlignment());
		NewArray.SetVValue(Context, ElementIndex, ElementType.ToVValue(Context, ElementsData + ElementOffset));
	}
	return NewArray;
}

bool FRuntimeTypeTuple::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	::Verse::VArrayBase* Array = Value.DynamicCast<::Verse::VArrayBase>();
	if (!Array || Array->Num() != static_cast<uint32>(ElementTypes.Num()))
	{
		return false;
	}

	InitializeEmptyTuplePadding(ElementTypes, DestData);
	FStructBuilder StructBuilder;
	uint8* ElementsData = static_cast<uint8*>(DestData);
	for (int32 ElementIndex = 0; ElementIndex < ElementTypes.Num(); ++ElementIndex)
	{
		const FRuntimeType& ElementType = *ElementTypes[ElementIndex];
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType.GetNumBytes()), ElementType.GetMinAlignment());
		if (!ElementType.InitializeFromVValue(Context, ElementsData + ElementOffset, Array->GetValue(ElementIndex)))
		{
			FStructBuilder DestroyBuilder;
			for (int32 DestroyIndex = 0; DestroyIndex < ElementIndex; ++DestroyIndex)
			{
				const FRuntimeType& DestroyType = *ElementTypes[DestroyIndex];
				const int32 DestroyOffset = DestroyBuilder.AddMember(CoerceSizeToInt32(DestroyType.GetNumBytes()), DestroyType.GetMinAlignment());
				DestroyType.DestroyValue(ElementsData + DestroyOffset);
			}
			return false;
		}
	}
	return true;
}
#endif

void FRuntimeTypeTuple::SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const
{
	FStructuredArchiveStream StructuredArchiveStream = Slot.EnterStream();
	if (Slot.GetUnderlyingArchive().IsLoading())
	{
		InitializeEmptyTuplePadding(ElementTypes, Data);
	}

	FStructBuilder StructBuilder;
	uint8* ElementsData = static_cast<uint8*>(Data);
	const uint8* DefaultElementsData = static_cast<const uint8*>(DefaultData);
	for (FRuntimeType* ElementType : ElementTypes)
	{
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		ElementType->SerializeValue(
			StructuredArchiveStream.EnterElement(),
			ElementsData + ElementOffset,
			DefaultElementsData ? DefaultElementsData + ElementOffset : nullptr);
	}
}

void FRuntimeTypeTuple::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	FStructBuilder StructBuilder;
	const uint8* ElementsData = static_cast<const uint8*>(Data);
	const uint8* DefaultElementsData = static_cast<const uint8*>(DefaultData);

	OutputString += TEXT('(');

	for (int32 ElementIndex = 0; ElementIndex < ElementTypes.Num(); ++ElementIndex)
	{
		if (ElementIndex != 0)
		{
			OutputString += TEXT(',');
		}
		const FRuntimeType& ElementType = *ElementTypes[ElementIndex];
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType.GetNumBytes()), ElementType.GetMinAlignment());
		ElementType.ExportValueToText(
			OutputString,
			ElementsData + ElementOffset,
			DefaultElementsData ? DefaultElementsData + ElementOffset : nullptr,
			Parent,
			ExportRootScope);
	}

	OutputString += TEXT(')');
}

bool FRuntimeTypeTuple::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	InitializeEmptyTuplePadding(ElementTypes, Data);
	FStructBuilder StructBuilder;
	uint8* ElementsData = static_cast<uint8*>(Data);

	if (*InputCursor != TEXT('('))
	{
		return false;
	}
	++InputCursor;

	for (int32 ElementIndex = 0; ElementIndex < ElementTypes.Num(); ++ElementIndex)
	{
		if (ElementIndex != 0)
		{
			if (*InputCursor != TEXT(','))
			{
				return false;
			}
			++InputCursor;
		}
		const FRuntimeType& ElementType = *ElementTypes[ElementIndex];
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType.GetNumBytes()), ElementType.GetMinAlignment());
		if (!ElementType.ImportValueFromText(InputCursor, ElementsData + ElementOffset, Parent, ErrorText))
		{
			return false;
		}
	}

	if (*InputCursor != TEXT(')'))
	{
		return false;
	}
	++InputCursor;

	return true;
}

uint32 FRuntimeTypeTuple::GetValueHash(const void* Data) const
{
	FStructBuilder StructBuilder;
	const uint8* ElementsData = static_cast<const uint8*>(Data);
	uint32 CombinedHash = 0;
	if (ElementTypes.IsEmpty())
	{
		// Match UVerseStruct::GetStructTypeHash, which hashes the empty tuple's padding byte.
		CombinedHash = HashCombineFast(CombinedHash, GetTypeHash(*ElementsData));
	}
	for (FRuntimeType* ElementType : ElementTypes)
	{
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		CombinedHash = HashCombineFast(CombinedHash, ElementType->GetValueHash(ElementsData + ElementOffset));
	}
	return CombinedHash;
}

bool FRuntimeTypeTuple::AreIdentical(const void* DataA, const void* DataB) const
{
	FStructBuilder StructBuilder;
	const uint8* ElementsDataA = static_cast<const uint8*>(DataA);
	const uint8* ElementsDataB = static_cast<const uint8*>(DataB);
	for (FRuntimeType* ElementType : ElementTypes)
	{
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		if (!ElementType->AreIdentical(ElementsDataA + ElementOffset, ElementsDataB + ElementOffset))
		{
			return false;
		}
	}
	return true;
}

bool FRuntimeTypeTuple::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	EKind KindB = TypeB.Kind;
	if (KindB == EKind::Dynamic)
	{
		return UE::Verse::AreEquivalent(*this, DataA, *static_cast<const FDynamicallyTypedValue*>(DataB));
	}
	if (KindB == EKind::Tuple)
	{
		const FRuntimeTypeTuple& TupleTypeB = static_cast<const FRuntimeTypeTuple&>(TypeB);
		auto NumElements = ElementTypes.Num();
		const TArray<FRuntimeType*>& ElementTypesB = TupleTypeB.ElementTypes;
		if (NumElements != ElementTypesB.Num())
		{
			return false;
		}
		FStructBuilder StructBuilderA;
		const uint8* ElementsDataA = static_cast<const uint8*>(DataA);
		FStructBuilder StructBuilderB;
		const uint8* ElementsDataB = static_cast<const uint8*>(DataB);
		for (auto I = 0; I != NumElements; ++I)
		{
			int32 ElementOffsetA = StructBuilderA.AddMember(
				CoerceSizeToInt32(ElementTypes[I]->GetNumBytes()),
				ElementTypes[I]->GetMinAlignment());
			int32 ElementOffsetB = StructBuilderB.AddMember(
				CoerceSizeToInt32(ElementTypesB[I]->GetNumBytes()),
				ElementTypesB[I]->GetMinAlignment());
			if (!ElementTypes[I]->AreEquivalent(ElementsDataA + ElementOffsetA, *ElementTypesB[I], ElementsDataB + ElementOffsetB))
			{
				return false;
			}
		}
		return true;
	}
	if (KindB == EKind::Array)
	{
		return AreTupleAndArrayEquivalent(*this, DataA, static_cast<const FRuntimeTypeArray&>(TypeB), DataB);
	}
	if (KindB == EKind::String)
	{
		const verse::string* StringB = static_cast<const verse::string*>(DataB);
		const int32 NumChars = NumElements();
		if (StringB->Len() != NumChars)
		{
			return false;
		}
		FStructBuilder StructBuilderA;
		const uint8* ElementsDataA = static_cast<const uint8*>(DataA);
		const verse::char8* ElementsDataB = **StringB;
		for (int32 I = 0; I != NumElements(); ++I)
		{
			FRuntimeType& TupleElementType = *GetElementTypes()[I];
			const int32 ElementOffsetA = StructBuilderA.AddMember(
				CoerceSizeToInt32(TupleElementType.GetNumBytes()),
				TupleElementType.GetMinAlignment());
			if (!TupleElementType.AreEquivalent(
				ElementsDataA + ElementOffsetA,
				FRuntimeTypeChar8::Get(),
				ElementsDataB + I))
			{
				return false;
			}
		}
		return true;
	}
	if (ElementTypes.Num() == 0 && IsEquivalentToFalse(TypeB, DataB))
	{
		return true;
	}
	return false;
}

bool FRuntimeTypeTuple::IsValid(const void* Data) const
{
	FStructBuilder StructBuilder;
	const uint8* ElementsData = static_cast<const uint8*>(Data);
	for (FRuntimeType* ElementType : ElementTypes)
	{
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		if (!ElementType->IsValid(ElementsData + ElementOffset))
		{
			return false;
		}
	}
	return true;
}

void FRuntimeTypeTuple::InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const
{
	FStructBuilder StructBuilder;
	uint8* ElementsData = static_cast<uint8*>(Data);
	const uint8* DefaultElementData = static_cast<const uint8*>(DefaultData);

	// Instance each element.
	for (FRuntimeType* ElementType : ElementTypes)
	{
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		ElementType->InstanceSubobjects(ElementsData + ElementOffset, DefaultElementData ? DefaultElementData + ElementOffset : nullptr, Owner, InstanceGraph);
	}
}

void FRuntimeTypeTuple::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
	FStructBuilder StructBuilder;
	const uint8* ElementsData = static_cast<const uint8*>(Data);

	// Instance each element.
	for (const FRuntimeType* ElementType : ElementTypes)
	{
		const int32 ElementOffset = StructBuilder.AddMember(CoerceSizeToInt32(ElementType->GetNumBytes()), ElementType->GetMinAlignment());
		ElementType->ForEachSubobject(ElementsData + ElementOffset, ObjectFunc);
	}
}

FRuntimeTypeTuple& FRuntimeTypeTuple::Get(TArray<FRuntimeType*>&& ElementTypes)
{
	FVerseRuntimeTypeCache& Cache = FVerseRuntimeTypeCache::Get();
	FScopeLock ScopedLock(&Cache.Mutex);

	return Cache.TupleTypes.GetOrCreate(
		ElementTypes,
		[&ElementTypes](){ return new FRuntimeTypeTuple(MoveTemp(ElementTypes));});
}

FRuntimeTypeStruct::FRuntimeTypeStruct(UScriptStruct* InStruct, TArray<FField>&& InFields, EContainsReferences ContainsReferences)
	: FRuntimeType(
		FRuntimeType::EKind::Struct,
		InStruct->GetStructureSize(),
		static_cast<uint8>(FMath::CeilLogTwo(InStruct->GetMinAlignment())),
		ContainsReferences)
	, Struct(InStruct)
	, Fields(MoveTemp(InFields))
{}

FRuntimeTypeStruct& FRuntimeTypeStruct::Get(UScriptStruct* Struct)
{
	FRuntimeTypeStruct* Result = nullptr;
	UE_AUTORTFM_OPEN
	{
		FVerseRuntimeTypeCache& Cache = FVerseRuntimeTypeCache::Get();
		FScopeLock ScopedLock(&Cache.Mutex);
		// We can't use GetOrCreate here because it doesn't support reentrance
		// through the creation thunk.
		if (FRuntimeTypeStruct* CachedType = Cache.StructTypes.Get(Struct))
		{
			Result = CachedType;
		}
		else
		{
			TArray<FField> TempFields;
			EContainsReferences ContainsReferences = EContainsReferences::DoesNot;
			for (TFieldIterator<FProperty> FieldIt(Struct); FieldIt; ++FieldIt)
			{
				FRuntimeType& FieldType = GetRuntimeTypeFromProperty(*FieldIt);
				if (FieldType.GetContainsReferences() == EContainsReferences::Maybe)
				{
					ContainsReferences = EContainsReferences::Maybe;
				}
				const FString VerseName = ::Verse::Names::UEPropToVerseName(FieldIt->GetFName());
				TempFields.Add(FField{ VerseName, FieldType, *FieldIt, FieldIt->GetOffset_ForInternal() });
			}
			FRuntimeTypeStruct& NewType = *new FRuntimeTypeStruct(Struct, MoveTemp(TempFields), ContainsReferences);
			Cache.StructTypes.Add(Struct, NewType);
			Result = &NewType;
		}
	};

	return *Result;
}

void FRuntimeTypeStruct::AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const
{
	if (UVerseStruct* VerseStruct = Cast<UVerseStruct>(Struct))
	{
		Builder.Append(VerseStruct->QualifiedName);
	}
	else
	{
		Builder.Append(WriteToUtf8String<FName::StringBufferSize>(Struct->GetFName()));
	}
	Builder.AppendChar(UTF8TEXT('{'));
	const uint8* FieldsData = static_cast<const uint8*>(Data);
	FUtf8StringView Separator = UTF8TEXT("");
	for (const FField& Field : Fields)
	{
		Builder.Append(Separator);
		Separator = UTF8TEXT(", ");

		Builder.Append(Field.Name);
		Builder.Append(UTF8TEXT(" := "));
		Field.Type.AppendDiagnosticString(Builder, FieldsData + Field.Offset, RecursionDepth + 1);
	}
	Builder.AppendChar(UTF8TEXT('}'));
}

void FRuntimeTypeStruct::MarkReachable(FReferenceCollector& Collector)
{
	if (!IsReachable())
	{
		FRuntimeType::MarkReachable(Collector);
		Collector.AddReferencedObject(Struct);
		for (const FField& Field : Fields)
		{
			Field.Type.MarkReachable(Collector);
		}
	}
}

void FRuntimeTypeStruct::MarkValueReachable(void* Data, FReferenceCollector& Collector) const
{
	if (Struct->StructFlags & STRUCT_AddStructReferencedObjects)
	{
		UScriptStruct::ICppStructOps* CppStructOps = Struct->GetCppStructOps();
		check(CppStructOps); // else should not have STRUCT_AddStructReferencedObjects
		auto AddStructReferencedObjects = CppStructOps->AddStructReferencedObjects();
		AddStructReferencedObjects(Data, Collector);
	}

	uint8* FieldsData = static_cast<uint8*>(Data);
	for (const FField& Field : Fields)
	{
		if (Field.Type.GetContainsReferences() != EContainsReferences::DoesNot)
		{
			Field.Type.MarkValueReachable(FieldsData + Field.Offset, Collector);
		}
	}
}

void FRuntimeTypeStruct::DestroyValue(void* Data) const
{
	Struct->DestroyStruct(Data);
}

void FRuntimeTypeStruct::InitializeValue(void* Data) const
{
	Struct->InitializeStruct(Data);
}

bool FRuntimeTypeStruct::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (!UnwrapDynamicSource(SourceData, UnwrappedType))
	{
		InitializeValue(DestData);
		return false;
	}

	if (this == UnwrappedType)
	{
		// UStruct::CopyScriptStruct unfortunately requires that the destination is initialized first
		Struct->InitializeStruct(DestData);
		Struct->CopyScriptStruct(DestData, SourceData);
		return true;
	}
	if (Struct == FVerseRational::StaticStruct()
		&& (UnwrappedType->Kind == FRuntimeType::EKind::Rational || UnwrappedType->Kind == FRuntimeType::EKind::Int64))
	{
		return FRuntimeTypeRational::Get().TryInitializeValueFrom(DestData, SourceData, *UnwrappedType, DestProperty);
	}
	if (UnwrappedType->Kind == FRuntimeType::EKind::Tuple && IsTupleStruct(Struct))
	{
		// A tuple type reached through UE reflection is a generated tuple UScriptStruct (this type),
		// while a tuple value wrapped in an FVerseValue carries FRuntimeTypeTuple
		// (TRuntimeTypeTraits<verse::tuple>). Convert element-wise, pairing struct fields with tuple
		// elements by index; each pair converts through the field type's own TryInitializeValueFrom.
		const FRuntimeTypeTuple& SourceTypeTuple = static_cast<const FRuntimeTypeTuple&>(*UnwrappedType);
		if (IsEmptyTupleStruct(*this))
		{
			InitializeValue(DestData);
			return SourceTypeTuple.NumElements() == 0;
		}
		if (Fields.Num() != SourceTypeTuple.NumElements())
		{
			InitializeValue(DestData);
			return false;
		}

		// Zero inter-field alignment padding since the loop below only writes each field's offset.
		FMemory::Memzero(DestData, GetNumBytes());
		FStructBuilder SourceStructBuilder;
		const uint8* SourceElementsData = static_cast<const uint8*>(SourceData);
		uint8* DestFieldsData = static_cast<uint8*>(DestData);
		for (int32 ElementIndex = 0; ElementIndex < Fields.Num(); ++ElementIndex)
		{
			const FRuntimeType& SourceElementType = SourceTypeTuple[ElementIndex];
			const int32 SourceElementOffset = SourceStructBuilder.AddMember(
				CoerceSizeToInt32(SourceElementType.GetNumBytes()),
				SourceElementType.GetMinAlignment());
			const FField& Field = Fields[ElementIndex];
			if (!Field.Type.TryInitializeValueFrom(
				DestFieldsData + Field.Offset,
				SourceElementsData + SourceElementOffset,
				SourceElementType,
				DestProperty ? Field.Property : nullptr))
			{
				for (int32 CleanupIndex = 0; CleanupIndex <= ElementIndex; ++CleanupIndex)
				{
					Fields[CleanupIndex].Type.DestroyValue(DestFieldsData + Fields[CleanupIndex].Offset);
				}
				InitializeValue(DestData);
				return false;
			}
		}
		return true;
	}

	InitializeValue(DestData);
	return false;
}

#if WITH_VERSE_VM
::Verse::VValue FRuntimeTypeStruct::ToVValue(::Verse::FAllocationContext Context, const void* Data) const
{
	::Verse::FOpResult Result = ::Verse::VNativeRef::GetStruct(Context, Data, Struct);
	V_DIE_UNLESS(Result.IsReturn() || Result.IsError());
	return Result.Value;
}

bool FRuntimeTypeStruct::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	if (::Verse::VNativeStruct* NativeStruct = Value.DynamicCast<::Verse::VNativeStruct>())
	{
		if (::Verse::VNativeStruct::GetUScriptStruct(*NativeStruct->GetEmergentType()) != Struct)
		{
			return false;
		}
		Struct->InitializeStruct(DestData);
		Struct->CopyScriptStruct(DestData, NativeStruct->GetStruct());
		return true;
	}
	if (::Verse::VValueObject* ValueStruct = Value.DynamicCast<::Verse::VValueObject>())
	{
		UVerseStruct* VerseStruct = Cast<UVerseStruct>(Struct);
		if (!VerseStruct || VerseStruct->Class.Get() != ValueStruct->GetEmergentType()->Type.Get())
		{
			return false;
		}
		::Verse::VShape& Shape = VerseStruct->Shape.Get(Context).StaticCast<::Verse::VShape>();
		Struct->InitializeStruct(DestData);
		for (auto ShapeEntry = Shape.CreateFieldsIterator(); ShapeEntry; ++ShapeEntry)
		{
			::Verse::FOpResult LoadResult = ValueStruct->LoadField(Context, *ShapeEntry->Key);
			if (!LoadResult.IsReturn())
			{
				Struct->DestroyStruct(DestData);
				return false;
			}
			V_DIE_UNLESS(ShapeEntry->Value.Type == ::Verse::EFieldType::FProperty || ShapeEntry->Value.Type == ::Verse::EFieldType::FVerseProperty);
			::Verse::FOpResult WriteResult = ::Verse::VNativeRef::Set<::Verse::EWriteMode::NonTransactional>(Context, nullptr, nullptr, DestData, ShapeEntry->Value.UProperty, LoadResult.Value);
			if (!WriteResult.IsReturn())
			{
				Struct->DestroyStruct(DestData);
				return false;
			}
		}
		return true;
	}
	return false;
}
#endif

void FRuntimeTypeStruct::SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const
{
	Struct->SerializeItem(Slot, Data, DefaultData);
}

void FRuntimeTypeStruct::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	Struct->ExportText(OutputString, Data, DefaultData, Parent, PPF_Delimited, ExportRootScope, true);
}

bool FRuntimeTypeStruct::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	return !!Struct->ImportText(InputCursor, Data, Parent, PPF_Delimited, ErrorText, Struct->GetName(), true);
}

uint32 FRuntimeTypeStruct::GetValueHash(const void* Data) const
{
	return Struct->GetStructTypeHash(Data);
}

bool FRuntimeTypeStruct::AreIdentical(const void* DataA, const void* DataB) const
{
	return Struct->CompareScriptStruct(DataA, DataB, 0);
}

bool FRuntimeTypeStruct::AreEquivalent(const void* DataA, const FRuntimeType& TypeB, const void* DataB) const
{
	EKind KindB = TypeB.Kind;
	if (KindB == EKind::Dynamic)
	{
		return UE::Verse::AreEquivalent(*this, DataA, *static_cast<const FDynamicallyTypedValue*>(DataB));
	}
	return this == &TypeB && AreIdentical(DataA, DataB);
}

bool FRuntimeTypeStruct::IsValid(const void* Data) const
{
	const uint8* FieldsData = static_cast<const uint8*>(Data);
	for (const FField& Field : Fields)
	{
		if (!Field.Type.IsValid(FieldsData + Field.Offset))
		{
			return false;
		}
	}
	return true;
}

void FRuntimeTypeStruct::InstanceSubobjects(void* Data, void const* DefaultData, TNotNull<UObject*> Owner, FObjectInstancingGraph* InstanceGraph) const
{
	Struct->InstanceSubobjectTemplates(Data, DefaultData, Struct, Owner, InstanceGraph);
}

void FRuntimeTypeStruct::ForEachSubobject(const void* Data, TFunctionRef<void(const UObject*)> ObjectFunc) const
{
	const uint8* FieldsData = static_cast<const uint8*>(Data);
	for (const FField& Field : Fields)
	{
		Field.Type.ForEachSubobject(FieldsData + Field.Offset, ObjectFunc);
	}
}

FRuntimeTypeEnum& FRuntimeTypeEnum::Get(UEnum* Enum)
{
	FRuntimeTypeEnum* Result;
	UE_AUTORTFM_OPEN
	{
		check(Enum->GetMaxEnumValue() <= int64(std::numeric_limits<VerseEnumIntType>::max()));
		FVerseRuntimeTypeCache& Cache = FVerseRuntimeTypeCache::Get();
		FScopeLock ScopedLock(&Cache.Mutex);
		Result = &Cache.EnumTypes.GetOrCreate(Enum, [=] { return new FRuntimeTypeEnum(Enum); });
	};
	return *Result;
}

void FRuntimeTypeEnum::AppendDiagnosticString(FUtf8StringBuilderBase& Builder, const void* Data, uint32 RecursionDepth) const
{
	const EVerseAnyEnum& Value = *static_cast<const EVerseAnyEnum*>(Data);
	if (UVerseEnum* VerseEnum = Cast<UVerseEnum>(Enum))
	{
		Builder.Append(VerseEnum->QualifiedName);
	}
	else
	{
		Builder.Append(Enum->GetName());
	}
	Builder.AppendChar(UTF8TEXT('.'));
	Builder.Append(Enum->GetNameStringByValue(static_cast<int64>(Value)));
}

void FRuntimeTypeEnum::MarkReachable(FReferenceCollector& Collector)
{
	if (!IsReachable())
	{
		FRuntimeType::MarkReachable(Collector);
		Collector.AddReferencedObject<UEnum>(Enum);
	}
}

bool FRuntimeTypeEnum::TryInitializeValueFrom(void* DestData, const void* SourceData, const FRuntimeType& SourceType, const FProperty* DestProperty) const
{
	const FRuntimeType* UnwrappedType = &SourceType;
	if (UnwrapDynamicSource(SourceData, UnwrappedType) && this == UnwrappedType)
	{
		const EVerseAnyEnum EnumValue = *static_cast<const EVerseAnyEnum*>(SourceData);
		if (!DestProperty || Enum->IsValidEnumValue(static_cast<int64>(EnumValue)))
		{
			new(DestData) EVerseAnyEnum(EnumValue);
			return true;
		}
	}
	InitializeValue(DestData);
	return false;
}

#if WITH_VERSE_VM
::Verse::VValue FRuntimeTypeEnum::ToVValue(::Verse::FAllocationContext Context, const void* Data) const
{
	const EVerseAnyEnum& Value = *static_cast<const EVerseAnyEnum*>(Data);
	UVerseEnum* VerseEnum = CastChecked<UVerseEnum>(Enum);
	return VerseEnum->Enumeration->GetEnumeratorChecked(static_cast<int32>(Value));
}

bool FRuntimeTypeEnum::InitializeFromVValue(::Verse::FAllocationContext Context, void* DestData, ::Verse::VValue Value) const
{
	::Verse::VEnumerator* Enumerator = Value.DynamicCast<::Verse::VEnumerator>();
	if (!Enumerator)
	{
		return false;
	}
	::Verse::VEnumeration* Enumeration = Enumerator->GetEnumeration();
	UEnum* ValueEnum = Enumeration ? Enumeration->GetOrCreateUEType<UEnum>(Context) : nullptr;
	if (ValueEnum != Enum)
	{
		return false;
	}
	new (DestData) EVerseAnyEnum(static_cast<EVerseAnyEnum>(Enumerator->GetIntValue()));
	return true;
}
#endif

void FRuntimeTypeEnum::SerializeValue(FStructuredArchive::FSlot Slot, void* Data, const void* DefaultData) const
{
	EVerseAnyEnum& Value = *static_cast<EVerseAnyEnum*>(Data);
	if (Slot.GetUnderlyingArchive().IsLoading())
	{
		FName Name;
		Slot << Name;
		const int64 Value64 = Enum->GetValueByName(Name, EGetByNameFlags::CaseSensitive);
		checkSlow(Value64 < int64(std::numeric_limits<VerseEnumIntType>::max()));
		Value = static_cast<EVerseAnyEnum>(Value64);
	}
	else
	{
		FName Name = Enum->GetNameByValue(static_cast<int64>(Value));
		Slot << Name;
	}
}

void FRuntimeTypeEnum::ExportValueToText(FString& OutputString, const void* Data, const void* DefaultData, UObject* Parent, UObject* ExportRootScope) const
{
	const EVerseAnyEnum& Value = *static_cast<const EVerseAnyEnum*>(Data);
	OutputString += TEXT('"');
	OutputString += Enum->GetNameStringByValue(static_cast<int64>(Value));
	OutputString += TEXT('"');
}

bool FRuntimeTypeEnum::ImportValueFromText(const TCHAR*& InputCursor, void* Data, UObject* Parent, FOutputDevice* ErrorText) const
{
	EVerseAnyEnum& Value = *static_cast<EVerseAnyEnum*>(Data);

	if (*InputCursor != TEXT('\"'))
	{
		return false;
	}
	++InputCursor;

	const TCHAR* NameStart = InputCursor;
	while (*InputCursor && *InputCursor != TEXT('\"'))
	{
		++InputCursor;
	}
	if (InputCursor == NameStart)
	{
		return false;
	}

	SIZE_T NumTCHARs = InputCursor - NameStart;
	const FName EnumeratorName(FStringView(NameStart, IntCastChecked<int32>(NumTCHARs)));

	if (*InputCursor != TEXT('\"'))
	{
		return false;
	}
	++InputCursor;

	const int64 Value64 = Enum->GetValueByName(EnumeratorName, EGetByNameFlags::CaseSensitive);
	checkSlow(Value64 < int64(std::numeric_limits<VerseEnumIntType>::max()));

	Value = static_cast<EVerseAnyEnum>(Value64);
	return true;
}

} // namespace UE::Verse
