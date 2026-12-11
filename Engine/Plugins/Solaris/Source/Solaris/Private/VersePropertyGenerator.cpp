// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_COMPILER || WITH_VERSE_VM

#include "VersePropertyGenerator.h"
#include "Containers/StringConv.h"
#include "Logging/LogMacros.h"
#include "Misc/Optional.h"
#include "PropertyReference.h"
#include "UObject/VerseClassProperty.h"
#include "UObject/VerseStringProperty.h"
#include "UObject/Field.h"
#include "UObject/NameTypes.h"
#include "UObject/PropertyOptional.h"
#include "UObject/UnrealType.h"
#include "UObject/VerseValueProperty.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseStruct.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMPackageTypes.h"
#include "VerseInteropTypes.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Semantics/SemanticTypes.h"
#include "uLang/Semantics/TypeVariable.h"
#include "ULangUEUtils.h"
#include "VVMULangNames.h"
#include "VVMULangUtils.h"

#include "SolBuildDiagnostic.h"
#include "SolarisClassGenerator.h"
#include "VerseNameStorage.h"
#include "uLang/CompilerPasses/CompilerTypes.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/LegacyFunctionProperty.h"
#include "VerseUObjectGenerator.h"

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "UObject/VerseValueProperty.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMFloatType.h"
#include "VerseVM/VVMIntType.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMTupleType.h"
#include "VerseVM/VVMType.h"
#include "VVMCodeGenerator.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogVersePropertyGenerator, Log, All);

namespace Verse
{

namespace Private 
{

#if WITH_VERSE_BPVM
AUTORTFM_DISABLE static uLang::ETypeKind GetTypeKind(const uLang::CTypeBase* Type)
{
	const uLang::CNormalType& NormalType = Type->GetNormalType();
	return NormalType.GetKind();
}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
AUTORTFM_DISABLE static uLang::ETypeKind GetTypeKind(VType* Type)
{
	if (Type == &GlobalFalse()) { return uLang::ETypeKind::False; }
	if (Type == &GlobalTrue()) { return uLang::ETypeKind::True; }
	if (Type == VVoidType::Singleton.Get()) { return uLang::ETypeKind::Void; }
	if (Type == VAnyType::Singleton.Get()) { return uLang::ETypeKind::Any; }
	if (Type == VComparableType::Singleton.Get()) { return uLang::ETypeKind::Comparable; }
	if (Type == VLogicType::Singleton.Get()) { return uLang::ETypeKind::Logic; }
	if (Type->IsA<VIntType>()) { return uLang::ETypeKind::Int; }
	if (Type == VRationalType::Singleton.Get()) { return uLang::ETypeKind::Rational; }
	if (Type->IsA<VFloatType>()) { return uLang::ETypeKind::Float; }
	if (Type == VChar8Type::Singleton.Get()) { return uLang::ETypeKind::Char8; }
	if (Type == VChar32Type::Singleton.Get()) { return uLang::ETypeKind::Char32; }
	if (Type == VRangeType::Singleton.Get()) { return uLang::ETypeKind::Range; }
	if (Type->IsA<VTypeType>()) { return uLang::ETypeKind::Type; }
	if (Type->IsA<VClass>()) { return uLang::ETypeKind::Class; }
	if (Type->IsA<VEnumeration>()) { return uLang::ETypeKind::Enumeration; }
	if (Type->IsA<VArrayType>()) { return uLang::ETypeKind::Array; }
	if (Type->IsA<VGeneratorType>()) { return uLang::ETypeKind::Generator; }
	if (Type->IsA<VMapType>()) { return uLang::ETypeKind::Map; }
	if (Type->IsA<VPointerType>()) { return uLang::ETypeKind::Pointer; }
	if (Type == VReferenceType::Singleton.Get()) { return uLang::ETypeKind::Reference; }
	if (Type->IsA<VOptionType>()) { return uLang::ETypeKind::Option; }
	if (Type->IsA<VTupleType>()) { return uLang::ETypeKind::Tuple; }
	if (Type == VFunctionType::Singleton.Get()) { return uLang::ETypeKind::Function; }
	if (Type == VPersistableType::Singleton.Get()) { return uLang::ETypeKind::Persistable; }

	return uLang::ETypeKind::Unknown;
}
#endif

bool ShouldUseInstancedReferenceSemantics(const uLang::SBuildParams* BuildParams)
{
	ULANG_ASSERT(BuildParams);
	return Verse::uLangUtils::ShouldUseInstancedReferenceSemantics(*BuildParams);
}

// Generic method to create a property of the given type and initialize the property flags as needed.
// This avoids the need to inspect the property type after creation to adjust the flags
template<typename PropertyType>
static PropertyType* CreateProperty(FFieldVariant Outer, const FName& Name, EPropertyFlags PropertyFlags)
{
	PropertyType* NewProperty = new PropertyType(Outer, Name);
	NewProperty->PropertyFlags |= PropertyFlags;
	return NewProperty;
}

// Helper methods to create common types that require more initialization
static FEnumProperty* CreateEnumProperty(FFieldVariant Outer, const FName& Name, EPropertyFlags PropertyFlags, UEnum* Enum)
{
	FEnumProperty* EnumProperty = CreateProperty<FEnumProperty>(Outer, Name, PropertyFlags);
	FNumericProperty* UnderlyingProperty = CreateProperty<FByteProperty>(EnumProperty, "UnderlyingType", EPropertyFlags::CPF_None);
	EnumProperty->AddCppProperty(UnderlyingProperty);
	EnumProperty->SetEnum(Enum);
	return EnumProperty;
}

// object properties need to be flagged as 'instanced', so that reinstancing
// properly handles non-default subobjects
static EPropertyFlags InstancedPropertyFlags = CPF_PersistentInstance | CPF_ExportObject | CPF_InstancedReference;

static FVerseClassProperty* CreateClassProperty(FFieldVariant Outer, const FName& Name, EPropertyFlags PropertyFlags, bool bIsInstanced)
{
	if (bIsInstanced)
	{
		PropertyFlags |= InstancedPropertyFlags;
	}

	return CreateProperty<FVerseClassProperty>(Outer, Name, PropertyFlags);
}

static FObjectProperty* CreateTypeProperty(FFieldVariant Outer, const FName& Name, EPropertyFlags PropertyFlags, bool bIsInstanced)
{
	if (bIsInstanced)
	{
		PropertyFlags |= InstancedPropertyFlags;
	}

	return CreateProperty<FObjectProperty>(Outer, Name, PropertyFlags);
}

static FObjectProperty* CreateObjectProperty(FFieldVariant Outer, const FName& Name, EPropertyFlags PropertyFlags, bool bIsInstanced)
{
	// all FObjectProperty properties generated from Verse must be flagged
	// non-nullable. In particular this ensures that when we deserialize an
	// object but a class data member has changed type, we don't set null to the
	// property, and we can't deserialize the old value, but instead we will
	// retain the new default value
	PropertyFlags |= CPF_NonNullable;

	if (bIsInstanced)
	{
		PropertyFlags |= InstancedPropertyFlags;
	}

	return CreateProperty<FObjectProperty>(Outer, Name, PropertyFlags);
}

#if WITH_EDITORONLY_DATA
static bool ValidateMetaData(const FProperty* Property, FName MetaDataName, const FString& MetaDataValue, bool bShouldExist)
{
	const FString* Value = Property->FindMetaData(MetaDataName);

	if (bShouldExist)
	{
		if (Value == nullptr)
		{
			UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' doesn't have the expected '%ls' metadata.  Expected '%ls'",
				*Property->GetName(), *MetaDataName.ToString(), *MetaDataValue);
			return false;
		}

		if (!Value->Equals(MetaDataValue, ESearchCase::IgnoreCase))
		{
			UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' doesn't have the expected '%ls' metadata.  Got '%ls', expected '%ls'",
				*Property->GetName(), *MetaDataName.ToString(), **Value, *MetaDataValue);
			return false;
		}
	}
	else
	{
		if (Value != nullptr)
		{
			UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' unexpectedly has the '%ls' metadata.  Expected '%ls'",
				*Property->GetName(), *MetaDataName.ToString(), *MetaDataValue);
			return false;
		}
	}
	return true;
}
#endif

bool ValidateIsNative(const FProperty* ExistingProperty, bool bIsNative)
{
	bool bExistingIsNative = !EnumHasAnyFlags(ExistingProperty->PropertyFlags, CPF_VerseOnly);
#if !WITH_VERSE_VM_LAYOUT
	// When WITH_VERSE_VM_LAYOUT is 0, UE_VERSE_FIELD declares non-native fields of UHT-native types with native representation.
	if (bIsNative && !bExistingIsNative)
	{
		return true;
	}
#endif
	if (bIsNative != bExistingIsNative)
	{
		if (bIsNative)
		{
			UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' native status isn't correct.  Do not wrap native properties in the UE_VERSE_FIELD macro.", *ExistingProperty->GetName());
		}
		else
		{
			UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' native status isn't correct.  Non-native properties must be wrapped in the UE_VERSE_FIELD macro.", *ExistingProperty->GetName());
		}
		return false;
	}
	return true;
}

template <typename ClassType>
const ClassType* ValidatePropertyType(const FProperty* ExistingProperty, const TCHAR* FieldName = nullptr)
{
	if (ExistingProperty->GetClass() != ClassType::StaticClass())
	{
		if (FieldName != nullptr)
		{
			UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' field '%ls' is of unexpected type.  Got '%ls', expected '%ls'",
				*ExistingProperty->GetOwnerProperty()->GetName(), FieldName, *ExistingProperty->GetClass()->GetName(), *ClassType::StaticClass()->GetName());
		}
		else
		{
			UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' is of unexpected type.  Got '%ls', expected '%ls'",
				*ExistingProperty->GetOwnerProperty()->GetName(), *ExistingProperty->GetClass()->GetName(), *ClassType::StaticClass()->GetName());
		}
		return nullptr;
	}
	return CastField<ClassType>(ExistingProperty);
}

bool ValidateFieldType(const FProperty* ExistingProperty, const UField* ExistingFieldClass, const UField* ExpectedClass, const TCHAR* FieldName)
{
	if (ExistingFieldClass != ExpectedClass)
	{
		UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' field '%ls' is of unexpected type.  Got '%ls', expected '%ls'",
			*ExistingProperty->GetOwnerProperty()->GetName(), FieldName, *ExistingFieldClass->GetName(), *ExpectedClass->GetName());
		return false;
	}
	return true;
}

template<typename TypeArg>
bool ValidateFieldValue(const FProperty* ExistingProperty, const TypeArg ExistingValue, const TypeArg ExpectedValue, const TCHAR* FieldName)
{
	if (ExistingValue != ExpectedValue)
	{
		UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' field '%ls' is of unexpected type.  Got '%ls', expected '%ls'",
			*ExistingProperty->GetOwnerProperty()->GetName(), FieldName, *TTypeToString<TypeArg>::ToString(ExistingValue), *TTypeToString<TypeArg>::ToString(ExpectedValue));
		return false;
	}
	return true;
}

#if WITH_VERSE_BPVM
struct AUTORTFM_DISABLE ValidateArgsBPVM
{
	FPropertyGenerator& Generator;
	FName Name;
	const uLang::CTypeBase* Type;
	const FProperty* ExistingProperty;
	bool bIsNative;

	template<typename TypeTraits>
	bool Execute() const
	{
		TypeTraits Traits{Generator};
		auto Data = Traits.FetchData(Type);
		return Traits.Validate(Name, ExistingProperty, bIsNative, Data);
	}
};

struct AUTORTFM_DISABLE GeneratePropertyArgsBPVM
{
	FPropertyGenerator& Generator;
	FName Name;
	const uLang::CTypeBase* Type;
	EPropertyFlags PropertyFlags;
	FFieldVariant Outer;

	template<typename TypeTraits>
	FProperty* Execute() const
	{
		TypeTraits Traits{Generator};
		auto Data = Traits.FetchData(Type);
		return Traits.GenerateProperty(Name, PropertyFlags, Outer, Data);
	}
};
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
struct AUTORTFM_DISABLE ValidateArgs
{
	FPropertyGenerator& Generator;
	FName Name;
	Verse::VType* Type;
	const FProperty* ExistingProperty;
	bool bIsNative;

	template<typename TypeTraits>
	bool Execute() const
	{
		TypeTraits Traits{Generator};
		auto Data = Traits.FetchData(Type);
		return Traits.Validate(Name, ExistingProperty, bIsNative, Data);
	}
};

struct AUTORTFM_DISABLE GeneratePropertyArgs
{
	FPropertyGenerator& Generator;
	FName Name;
	Verse::VType* Type;
	EPropertyFlags PropertyFlags;
	FFieldVariant Outer;

	template<typename TypeTraits>
	FProperty* Execute() const
	{
		TypeTraits Traits{Generator};
		auto Data = Traits.FetchData(Type);
		return Traits.GenerateProperty(Name, PropertyFlags, Outer, Data);
	}
};
#endif

// The property type traits provides a structure definition for each ETypeKind.  The structure provides the following implementations:
//
// FetchData - Extract data from either the uLang or VType definitions. 
// 
//		Two possible implementations.  If the traits contain no data, then a single templated implementation can be created.
//		However, when data needs to be extracted, one implementation extracts from uLang::CTypeBase and one from Verse::VType.
// 
//		The goal of FetchData is to eliminate the need for multiple implementations of GenerateProperty and ValidateProperty.
// 
// ValidateProperty, GenerateProperty - Validate or create a property from the extracted data.
// 
//		Two possible implementations.  Since this method relies on a prior call to FetchData, it should be rare that two unique
//		implementations need to exist.

namespace VersePropertyTypeTraits
{

// Defines the TypeKind associated with this struct
#define UE_VERSE_TYPE_PROPERTY_TRAITS(InTypeKind) \
	FPropertyGenerator& Generator; \
	static constexpr uLang::ETypeKind TypeKind = InTypeKind;

// Helper macro that defines the types and methods needed for property types with no data
#define UE_VERSE_TYPE_PROPERTY_TRAITS_NO_DATA(InTypeKind) \
	UE_VERSE_TYPE_PROPERTY_TRAITS(InTypeKind) \
	struct Data {}; \
	template <typename InputType> \
	Data FetchData(InputType* Type) \
	{ \
		return Data{}; \
	}

#define UE_VERSE_TYPE_PROPERTY_TRAITS_SIMPLE(InTypeKind) \
	UE_VERSE_TYPE_PROPERTY_TRAITS(InTypeKind) \
	template <typename InputType> \
	struct Data { InputType* Type; }; \
	template <typename InputType> \
	Data<InputType> FetchData(InputType* Type) \
	{ \
		return Data<InputType>{ Type }; \
	}

// Property that creates a FEnumProperty with the given enumeration type
template<uLang::ETypeKind InTypeKind, typename EnumType>
struct AUTORTFM_DISABLE FEnumTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS_NO_DATA(InTypeKind);

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data& Data)
	{
		return CreateEnumProperty(Outer, Name, PropertyFlags, StaticEnum<EnumType>());
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data& Data)
	{
		const FEnumProperty* AsEnumProperty = ValidatePropertyType<FEnumProperty>(ExistingProperty);
		if (AsEnumProperty == nullptr)
		{
			return false;
		}

		const FNumericProperty* UnderlyingProperty = AsEnumProperty->GetUnderlyingProperty();
		if (UnderlyingProperty == nullptr || CastField<FByteProperty>(UnderlyingProperty) == nullptr)
		{
			return false;
		}
		if (AsEnumProperty->GetEnum() != StaticEnum<EnumType>())
		{
			return false;
		}
		return true;
	}
};

using FFalseTraits = FEnumTraits<uLang::ETypeKind::False, EVerseFalse>;
using FTrueTraits = FEnumTraits<uLang::ETypeKind::True, EVerseTrue>;
using FVoidTraits = FEnumTraits<uLang::ETypeKind::Void, EVerseTrue>;

// Traits for dynamically-typed properties.
template<uLang::ETypeKind InTypeKind, typename PropertyType>
struct AUTORTFM_DISABLE FDynamicTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS_NO_DATA(InTypeKind);

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data& Data)
	{
		if (Generator.bIsInstanced)
		{
			PropertyFlags |= CPF_InstancedReference;
		}

		return CreateProperty<PropertyType>(Outer, Name, PropertyFlags);
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data& Data)
	{
		return ValidatePropertyType<PropertyType>(ExistingProperty) != nullptr;
	}
};

#if !WITH_VERSE_VM_LAYOUT
using FAnyTraits = FDynamicTraits<uLang::ETypeKind::Any, FVerseDynamicProperty>;
using FComparableTraits = FDynamicTraits<uLang::ETypeKind::Comparable, FVerseDynamicProperty>;
using FPersistableTraits = FDynamicTraits<uLang::ETypeKind::Persistable, FVerseDynamicProperty>;
#else
using FAnyTraits = FDynamicTraits<uLang::ETypeKind::Any, FVRestValueProperty>;
using FComparableTraits = FDynamicTraits<uLang::ETypeKind::Comparable, FVRestValueProperty>;
using FPersistableTraits = FDynamicTraits<uLang::ETypeKind::Persistable, FVRestValueProperty>;
#endif

// Simple property than creates the templated property type
template<uLang::ETypeKind InTypeKind, typename PropertyType>
struct AUTORTFM_DISABLE FSimpleTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS_NO_DATA(InTypeKind);

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data& Data)
	{
		return CreateProperty<PropertyType>(Outer, Name, PropertyFlags);
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data& Data)
	{
		return ValidatePropertyType<PropertyType>(ExistingProperty) != nullptr;
	}
};

using FChar8Traits = FSimpleTraits<uLang::ETypeKind::Char8, FByteProperty>;
using FChar32Traits = FSimpleTraits<uLang::ETypeKind::Char32, FIntProperty>;
using FReferenceTraits = FSimpleTraits<uLang::ETypeKind::Reference, FReferenceProperty>;

// Traits the create a FStructProperty with the given structure type
template<uLang::ETypeKind InTypeKind, typename StructType>
struct AUTORTFM_DISABLE FStructTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS_NO_DATA(InTypeKind);

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data& Data)
	{
		FStructProperty* StructProperty = CreateProperty<FStructProperty>(Outer, Name, PropertyFlags);
		StructProperty->Struct = StructType::StaticStruct();
		return StructProperty;
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data& Data)
	{
		const FStructProperty* AsStructProperty = ValidatePropertyType<FStructProperty>(ExistingProperty);
		if (AsStructProperty == nullptr)
		{
			return false;
		}

		if (!ValidateFieldType(ExistingProperty, AsStructProperty->Struct, StructType::StaticStruct(), TEXT("Struct")))
		{
			return false;
		}
		return true;
	}
};

using FRationalTraits = FStructTraits<uLang::ETypeKind::Rational, FVerseRational>;
using FRangeTraits = FStructTraits<uLang::ETypeKind::Range, FVerseIntRange>;

struct AUTORTFM_DISABLE FIntTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Int);

	struct Data
	{
		TOptional<int64> ClampMin;
		TOptional<int64> ClampMax;
	};

#if WITH_VERSE_BPVM
	Data FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::CIntType& IntType = NormalType.AsChecked<uLang::CIntType>();
		return Data{
			IntType.GetMin().IsFinite() ? TOptional<int64>{IntType.GetMin().GetFiniteInt()} : TOptional<int64>{},
			IntType.GetMax().IsFinite() ? TOptional<int64>{IntType.GetMax().GetFiniteInt()} : TOptional<int64>{}
		};
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data FetchData(const VType* Type)
	{
		const VIntType& IntType = Type->StaticCast<VIntType>();
		return Data{
			IntType.GetMin().IsInt64() ? TOptional<int64>{IntType.GetMin().AsInt64()} : TOptional<int64>{},
			IntType.GetMax().IsInt64() ? TOptional<int64>{IntType.GetMax().AsInt64()} : TOptional<int64>{},
		};
	}
#endif

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data& Data)
	{
		FInt64Property* IntProperty = CreateProperty<FInt64Property>(Outer, Name, PropertyFlags);
#if WITH_EDITORONLY_DATA
		FProperty* OwnerProperty = IntProperty->GetOwnerProperty();
		// Some editor UI breaks when you explicitly clamp to numeric limits. A implicit clamp to limits is already assumed and supported.
		if (Data.ClampMin)
		{
			OwnerProperty->SetMetaData("ClampMin", FString::Printf(TEXT("%lld"), *Data.ClampMin));
		}
		if (Data.ClampMax)
		{
			OwnerProperty->SetMetaData("ClampMax", FString::Printf(TEXT("%lld"), *Data.ClampMax));
		}
#endif // WITH_EDITORONLY_DATA
		AddIntConstraints(IntProperty->GetOwnerStruct(), IntProperty, Data);
		return IntProperty;
	}

	void AddIntConstraints(UStruct* OwnerStruct, FInt64Property* IntProperty, const Data& Data)
	{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		if (Generator.bIsGeneratingLegacyProperty)
		{
			// Constraint meta-data is never read from LegacyProp's and writing it causes
			// a race on accessing the meta-data map in concurrent loading threads which 
			// generate LegacyProp's on-demand.
			return;
		}
#endif

		if (Data.ClampMin || Data.ClampMax)
		{
			if (UVerseClass* VerseClass = Cast<UVerseClass>(OwnerStruct))
			{
				VerseClass->PropertyMetadata.FindOrAdd(IntProperty).IntConstraints = { Data.ClampMin, Data.ClampMax };
			}
			else if (UVerseStruct* VerseStruct = Cast<UVerseStruct>(OwnerStruct))
			{
				VerseStruct->PropertyMetadata.FindOrAdd(IntProperty).IntConstraints = { Data.ClampMin, Data.ClampMax };
			}
		}
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data& Data)
	{
		return ValidatePropertyType<FInt64Property>(ExistingProperty) != nullptr;
	}
};

// Boolean property traits
struct AUTORTFM_DISABLE FLogicTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS_NO_DATA(uLang::ETypeKind::Logic);

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data& Data)
	{
		FBoolProperty* property = CreateProperty<FBoolProperty>(Outer, Name, PropertyFlags);
		property->SetBoolSize(sizeof(bool), true);
		return property;
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data& Data)
	{
		return ValidatePropertyType<FBoolProperty>(ExistingProperty) != nullptr;
	}
};

struct AUTORTFM_DISABLE FFloatTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Float);

	struct Data
	{
		double ClampMin;
		double ClampMax;
	};

#if WITH_VERSE_BPVM
	Data FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::CFloatType& FloatType = NormalType.AsChecked<uLang::CFloatType>();
		double ClampMin = FloatType.GetMin();
		double ClampMax = FloatType.GetMax();
		return Data{ ClampMin, ClampMax };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data FetchData(const VType* Type)
	{
		const VFloatType& FloatType = Type->StaticCast<VFloatType>();
		double ClampMin = FloatType.GetMin().AsDouble();
		double ClampMax = FloatType.GetMax().AsDouble();
		return Data{ ClampMin, ClampMax };
	}
#endif

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data& Data)
	{
		FDoubleProperty* DoubleProperty = CreateProperty<FDoubleProperty>(Outer, Name, PropertyFlags);
#if WITH_EDITORONLY_DATA
		FProperty* OwnerProperty = DoubleProperty->GetOwnerProperty();
		// According to https://en.wikipedia.org/wiki/IEEE_754-1985 the longest float is -2.2250738585072020E-308 which has 24 characters 
		// Some editor UI breaks when you explicitly clamp to numeric limits. A implicit clamp to limits is already assumed and supported.
		if (!std::isnan(Data.ClampMin) && !std::isinf(Data.ClampMin))
		{
			OwnerProperty->SetMetaData("ClampMin", FString::Printf(TEXT("%24.24f"), Data.ClampMin));
		}
		if (!std::isnan(Data.ClampMax) && !std::isinf(Data.ClampMax))
		{
			OwnerProperty->SetMetaData("ClampMax", FString::Printf(TEXT("%24.24f"), Data.ClampMax));
		}
#endif // WITH_EDITORONLY_DATA
		AddDoubleConstraints(DoubleProperty->GetOwnerStruct(), DoubleProperty, Data);
		return DoubleProperty;
	}

	void AddDoubleConstraints(UStruct* OwnerStruct, FDoubleProperty* DoubleProperty, const Data& Data)
	{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		if (Generator.bIsGeneratingLegacyProperty)
		{
			// Constraint meta-data is never read from LegacyProp's and writing it causes
			// a race on accessing the meta-data map in concurrent loading threads which 
			// generate LegacyProp's on-demand.
			return;
		}
#endif

		if (UVerseClass* VerseClass = Cast<UVerseClass>(OwnerStruct))
		{
			VerseClass->PropertyMetadata.FindOrAdd(DoubleProperty).DoubleConstraints = {Data.ClampMin, Data.ClampMax};
		}
		else if (UVerseStruct* VerseStruct = Cast<UVerseStruct>(OwnerStruct))
		{
			VerseStruct->PropertyMetadata.FindOrAdd(DoubleProperty).DoubleConstraints = {Data.ClampMin, Data.ClampMax};
		}
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data& Data)
	{
		return ValidatePropertyType<FDoubleProperty>(ExistingProperty) != nullptr;
	}
};

struct AUTORTFM_DISABLE FSubclassOfTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Type);

	struct Data
	{
		FUtf8String PackageName;
		FUtf8String ClassName;
		bool bIsClass;
		
		// Only used in BPVM otherwise false
		bool bRequiresConcrete;
		bool bRequiresCastable;
	};

#if WITH_VERSE_BPVM
	Data FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CTypeType& TypeType = Type->GetNormalType().AsChecked<uLang::CTypeType>();
		bool bRequiresConcrete = TypeType.IsConcrete();
		bool bRequiresCastable = TypeType.IsCastable();
		// Only a class may be concrete or castable.
		bool bIsClass = bRequiresConcrete || bRequiresCastable;
		const uLang::CTypeBase* PositiveType = TypeType.PositiveType();

		const uLang::CNormalType& PositiveNormalType = PositiveType->GetNormalType();
		const uLang::CAstPackage* Package = nullptr;
		const uLang::CScope* Scope = nullptr;

		if (const uLang::CClass* PositiveClassType = PositiveNormalType.AsNullable<uLang::CClass>())
		{
			Package = PositiveClassType->GetPackage();
			Scope = &PositiveClassType->GetParametricTypeScope();
			bIsClass = !PositiveClassType->IsStruct();
		}

		FUtf8String PackageName;
		FUtf8String ClassName;
		if (Package != nullptr)
		{
			FUtf8StringView VersePackageName = FULangConversionUtils::ULangStrToFUtf8StringView(Package->_Name);
			EVersePackageType PackageType;
			PackageName = FUtf8String(Verse::Names::GetUPackagePath(VersePackageName, &PackageType));
			uLang::UTF8Char ModuleSeparator = PackageType == EVersePackageType::VNI ? '_' : '-';
			ClassName = FULangConversionUtils::ULangStrToFUtf8String(Scope->GetScopePath(ModuleSeparator, uLang::CScope::EPathMode::PackageRelative));
		}

		return Data{ 
			.PackageName = MoveTemp(PackageName), 
			.ClassName = MoveTemp(ClassName),
            .bIsClass = bIsClass,
			.bRequiresConcrete = bRequiresConcrete,
			.bRequiresCastable = bRequiresCastable };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	// TODO: Call VClass::GetOrCreateUEType to ensure the UClass exists?
	Data FetchData(const VType* Type)
	{
		const VTypeType& TypeType = Type->StaticCast<VTypeType>();
		bool bRequiresConcrete = EnumHasAnyFlags(TypeType.Constraints, ETypeConstraintFlags::Concrete);
		bool bRequiresCastable = EnumHasAnyFlags(TypeType.Constraints, ETypeConstraintFlags::Castable);
		VValue UpperBound = TypeType.PositiveType.GetChecked();
		FUtf8String PackageName;
		FUtf8String ClassName;
		// Only a class may be concrete or castable.
		bool bIsClass = bRequiresConcrete || bRequiresCastable;
		if (const VClass* ClassType = UpperBound.DynamicCast<VClass>())
		{
			FUtf8StringView VersePackageName = ClassType->GetPackage().GetName().AsStringView();
			EVersePackageType PackageType;
			PackageName = FUtf8String(Verse::Names::GetUPackagePath(VersePackageName, &PackageType));

			TUtf8StringBuilder<Verse::Names::DefaultNameLength> ClassNameBuilder;
			UTF8CHAR ModuleSeparator = PackageType == EVersePackageType::VNI ? UTF8CHAR('_') : UTF8CHAR('-');
			ClassType->AppendMangledName(ClassNameBuilder, ModuleSeparator);
			ClassName = ClassNameBuilder;
			bIsClass = !ClassType->IsStruct();
		}
		return Data{
			.PackageName = MoveTemp(PackageName),
			.ClassName = MoveTemp(ClassName),
			.bIsClass = bIsClass,
			.bRequiresConcrete = bRequiresConcrete,
			.bRequiresCastable = bRequiresCastable };
	}
#endif

	bool ResolveData(const Data& Data, UClass*& OutMetaClass)
	{
		if (!Data.PackageName.IsEmpty() && !Data.ClassName.IsEmpty())
		{
			if (UPackage* ClassPackage = FindPackage(nullptr, StringCast<TCHAR>(*Data.PackageName).Get()))
			{
				if (UVerseClass* ExistingClass = FindObject<UVerseClass>(ClassPackage, StringCast<TCHAR>(*Data.ClassName).Get()))
				{
					OutMetaClass = ExistingClass;
					return true;
				}
			}
		}
		OutMetaClass = UObject::StaticClass();
		return false;
	}

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data& Data)
	{
		if (Data.bIsClass)
		{
			UClass* MetaClass;
			bool bResolved = ResolveData(Data, MetaClass);

			FVerseClassProperty* ClassProperty = CreateClassProperty(Outer, Name, PropertyFlags, Generator.bIsInstanced);
			ClassProperty->SetPropertyClass(UClass::StaticClass());

			if (MetaClass->HasAnyClassFlags(EClassFlags::CLASS_Interface))
			{
	#if WITH_EDITORONLY_DATA
				FProperty* OwnerProperty = ClassProperty->GetOwnerProperty();
				OwnerProperty->SetMetaData(TEXT("MustImplement"), MetaClass->GetPathName());
	#endif
				MetaClass = UObject::StaticClass();
			}

			ClassProperty->SetMetaClass(MetaClass);

			if (bResolved)
			{
	#if WITH_EDITORONLY_DATA
				FProperty* OwnerProperty = ClassProperty->GetOwnerProperty();
				OwnerProperty->SetMetaData(TEXT("AllowAbstract"), TEXT("True"));
	#endif
			}

			ClassProperty->bRequiresConcrete = Data.bRequiresConcrete;
			ClassProperty->bRequiresCastable = Data.bRequiresCastable;

			return ClassProperty;
		}
		else
		{
			FObjectProperty* ObjectProperty = CreateTypeProperty(Outer, Name, PropertyFlags, Generator.bIsInstanced);
			ObjectProperty->SetPropertyClass(UStruct::StaticClass());
			return ObjectProperty;
		}
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data& Data)
	{
		if (!Data.bIsClass)
		{
			if (const FVerseClassProperty* AsClassProperty = CastField<FVerseClassProperty>(ExistingProperty))
			{
				return ValidateFieldType(ExistingProperty, AsClassProperty->PropertyClass, UClass::StaticClass(), TEXT("PropertyClass"));
			}
			const FObjectProperty* AsObjectProperty = ValidatePropertyType<FObjectProperty>(ExistingProperty);
			if (AsObjectProperty == nullptr)
			{
				return false;
			}
			return ValidateFieldType(ExistingProperty, AsObjectProperty->PropertyClass, UStruct::StaticClass(), TEXT("PropertyClass"));
		}

		UClass* MetaClass;
		ResolveData(Data, MetaClass);

		const FVerseClassProperty* AsClassProperty = ValidatePropertyType<FVerseClassProperty>(ExistingProperty);
		if (AsClassProperty == nullptr)
		{
			return false;
		}

		if (!ValidateFieldType(ExistingProperty, AsClassProperty->PropertyClass, UClass::StaticClass(), TEXT("PropertyClass")))
		{
			return false;
		}

		if (!ValidateFieldType(ExistingProperty, AsClassProperty->MetaClass, MetaClass, TEXT("MetaClass")))
		{
			return false;
		}

		if (!ValidateFieldValue(ExistingProperty, AsClassProperty->bRequiresConcrete, Data.bRequiresConcrete, TEXT("bRequiresConcrete")))
		{
			return false;
		}

		if (!ValidateFieldValue(ExistingProperty, AsClassProperty->bRequiresCastable, Data.bRequiresCastable, TEXT("bRequiresCastable")))
		{
			return false;
		}

#if WITH_EDITORONLY_DATA
		const FProperty* OwnerProperty = AsClassProperty->GetOwnerProperty();
		if (!ValidateMetaData(OwnerProperty, TEXT("MustImplement"), MetaClass->GetPathName(), MetaClass->HasAnyClassFlags(EClassFlags::CLASS_Interface)))
		{
			return false;
		}

		if (!ValidateMetaData(OwnerProperty, TEXT("AllowAbstract"), TEXT("True"), true))
		{
			return false;
		}
#endif
		return true;
	}
};

#if !WITH_VERSE_VM_LAYOUT
using FTypeTraits = FSubclassOfTraits;
#else
struct AUTORTFM_DISABLE FVerseTypeTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS_SIMPLE(uLang::ETypeKind::Type)

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<VType>& Data)
	{
		return CreateProperty<FVRestValueProperty>(Outer, Name, PropertyFlags);
	}

	template <typename InputType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<InputType>& Data)
	{
		return ValidatePropertyType<FVRestValueProperty>(ExistingProperty) != nullptr;
	}
};

using FTypeTraits = FVerseTypeTraits;
#endif

struct AUTORTFM_DISABLE FObjectTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS_NO_DATA(uLang::ETypeKind::Object);

	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data&)
	{
		FObjectProperty* ObjectProperty = CreateObjectProperty(Outer, Name, PropertyFlags, Generator.bIsInstanced);
		ObjectProperty->SetPropertyClass(UObject::StaticClass());
		return ObjectProperty;
	}

	bool Validate(FName, const FProperty* ExistingProperty, bool, const Data&)
	{
		const FObjectProperty* ObjectProperty = ValidatePropertyType<FObjectProperty>(ExistingProperty);
		if (!ObjectProperty)
		{
			return false;
		}
		if (!ValidateFieldType(ExistingProperty, ObjectProperty->PropertyClass, UObject::StaticClass(), TEXT("PropertyClass")))
		{
			return false;
		}
		return true;
	}
};

struct AUTORTFM_DISABLE FClassTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Class);

	template <typename ClassType>
	struct Data
	{
		uLang::EClassKind ClassKind;
		int DelayedImportAsIndex;
		ClassType* ClassValue;
		// In the BPVerse dialect, an FName is exposed as a struct to the Verse compiler, but the
		// backend stores it as a FNameProperty rather than an FStructProperty.
		bool bIsName = false;
	};

#if WITH_VERSE_BPVM
	Data<UStruct> FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		uLang::CClass* TypeClass = NormalType.AsChecked<uLang::CClass>()._Generalized;

		const FSolarisScopeBindingData* BindingData = Generator.ClassGenerator->FindBindingDataForScope(TypeClass);
		ULANG_ASSERTF(BindingData, "Missing binding information for class/struct/interface!");
		ULANG_ASSERTF(BindingData->UEObject, "Corresponding UClass/UScriptStruct should have been mapped during reflection!");

		// The BPVerse mapping of the reflected FName type. Only a BPVerse package reaches a reflected type, and the program
		// is BPVerse if any of its packages is.
		const bool bIsName = BindingData->UEObject == FVerseNameStorage::StaticStruct()
			&& TypeClass->GetProgram()._Dialect == uLang::EVerseDialect::BPVerse;
		return Data<UStruct>{ TypeClass->GetClassKind(), BindingData->DelayedImportAsIndex, BindingData->UEObject, bIsName };
	}

	static UStruct* GetUStruct(UStruct* Value) { return Value; }
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data<VClass> FetchData(VType* Type)
	{
		VClass& ClassType = Type->StaticCast<VClass>();
		uLang::EClassKind ClassKind;
		switch (ClassType.GetKind())
		{
		case VClass::EKind::Class: ClassKind = uLang::EClassKind::Class; break;
		case VClass::EKind::Struct: ClassKind = uLang::EClassKind::Struct; break;
		case VClass::EKind::Interface: ClassKind = uLang::EClassKind::Interface; break;
		default: VERSE_UNREACHABLE();
		}
		return Data<VClass>{ ClassKind, INDEX_NONE, &ClassType };
	}

	UStruct* GetUStruct(VClass* Class)
	{
		// If an imported class is not yet resolved, just use a less precise type.
		// This can only be the case for legacy properties used for loading uncooked assets.
		// If necessary, these could be patched later like the BPVM path, or via ULinkerPlaceholderExportObject
		if (Class->IsImportAsPlaceholder())
		{
			return UObject::StaticClass();
		}
		return Class->GetOrCreateNativeType(Generator.Context);
	}
#endif

	template <typename ClassType>
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<ClassType>& Data)
	{
		if (Data.ClassKind == uLang::EClassKind::Interface)
		{
			// Generate the interface property as if it's just a UObject*.
			// Keep this in sync with the handling above for optional interface instances.
			FObjectProperty* ObjectProperty = CreateObjectProperty(Outer, Name, PropertyFlags, Generator.bIsInstanced);
			ObjectProperty->SetPropertyClass(UObject::StaticClass());

#if WITH_EDITORONLY_DATA
			// Since we're not storing a meaningful PropertyClass, remember the interface type via metadata
			FProperty* OwnerProperty = ObjectProperty->GetOwnerProperty();
			OwnerProperty->SetMetaData(TEXT("ObjectMustImplement"), GetUStruct(Data.ClassValue)->GetPathName());
#endif

			return ObjectProperty;
		}
		else if (Data.bIsName)
		{
			return CreateProperty<FNameProperty>(Outer, Name, PropertyFlags);
		}
		else if (Data.ClassKind == uLang::EClassKind::Struct)
		{
			// When using instanced reference semantics, generate the property as if it contains at least one
			// instanced reference. This ensures the struct properties will be included in subobject instancing.
			if (Generator.bIsInstanced)
			{
				PropertyFlags |= CPF_ContainsInstancedReference;
			}

			FStructProperty* StructProperty = CreateProperty<FStructProperty>(Outer, Name, PropertyFlags);
#if WITH_VERSE_BPVM
			if (Data.DelayedImportAsIndex != INDEX_NONE)
			{
				Generator.ClassGenerator->GetUObjectGenerator().AddStructPropertyPatch(Data.DelayedImportAsIndex, StructProperty);
				StructProperty->Struct = Generator.ClassGenerator->DummyStruct;
			}
			else
#endif
			{
				ULANG_ASSERT(Data.DelayedImportAsIndex == INDEX_NONE);
				StructProperty->Struct = CastChecked<UScriptStruct>(GetUStruct(Data.ClassValue));
			}
			return StructProperty;
		}
		else
		{
			FObjectProperty* ObjectProperty = CreateObjectProperty(Outer, Name, PropertyFlags, Generator.bIsInstanced);
#if WITH_VERSE_BPVM
			if (Data.DelayedImportAsIndex != INDEX_NONE)
			{
				Generator.ClassGenerator->GetUObjectGenerator().AddObjectPropertyPatch(Data.DelayedImportAsIndex, ObjectProperty);
				ObjectProperty->SetPropertyClass(UObject::StaticClass());
			}
			else
#endif
			{
				ULANG_ASSERT(Data.DelayedImportAsIndex == INDEX_NONE);
				ObjectProperty->SetPropertyClass(CastChecked<UClass>(GetUStruct(Data.ClassValue)));
			}
			return ObjectProperty;
		}
	}

	template <typename ClassType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<ClassType>& Data)
	{
		if (Data.ClassKind == uLang::EClassKind::Interface)
		{
			const FObjectProperty* AsObjectProperty = ValidatePropertyType<FObjectProperty>(ExistingProperty);
			if (AsObjectProperty == nullptr)
			{
				return false;
			}

			if (!ValidateFieldType(ExistingProperty, AsObjectProperty->PropertyClass, UObject::StaticClass(), TEXT("PropertyClass")))
			{
				return false;
			}

#if WITH_EDITORONLY_DATA
			const FProperty* OwnerProperty = ExistingProperty->GetOwnerProperty();
			if (!ValidateMetaData(OwnerProperty, TEXT("ObjectMustImplement"), GetUStruct(Data.ClassValue)->GetPathName(), true))
			{
				return false;
			}
#endif
			return true;
		}

		if (Data.DelayedImportAsIndex != INDEX_NONE)
		{
			UE_LOGF(LogVersePropertyGenerator, Warning, "Property '%ls' references a delayed import object which is not allowed.",
				*ExistingProperty->GetName());
			return false;
		}

		if (Data.bIsName)
		{
			return ValidatePropertyType<FNameProperty>(ExistingProperty) != nullptr;
		}

		if (Data.ClassKind == uLang::EClassKind::Struct)
		{
			const FStructProperty* AsStructProperty = ValidatePropertyType<FStructProperty>(ExistingProperty);
			if (AsStructProperty == nullptr)
			{
				return false;
			}

			if (!ValidateFieldType(ExistingProperty, AsStructProperty->Struct, GetUStruct(Data.ClassValue), TEXT("Struct")))
			{
				return false;
			}
			return true;
		}
		else
		{
			const FObjectProperty* AsObjectProperty = ValidatePropertyType<FObjectProperty>(ExistingProperty);
			if (AsObjectProperty == nullptr)
			{
				return false;
			}

			if (!ValidateFieldType(ExistingProperty, AsObjectProperty->PropertyClass, GetUStruct(Data.ClassValue), TEXT("PropertyClass")))
			{
				return false;
			}
			return true;
		}
	}
};

struct AUTORTFM_DISABLE FEnumerationTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Enumeration);

	template <typename InputType>
	struct Data
	{
		InputType* Type;
	};

#if WITH_VERSE_BPVM
	Data<const uLang::CTypeBase> FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::CEnumeration& Enumeration = NormalType.AsChecked<uLang::CEnumeration>();
		return Data<const uLang::CTypeBase>{ &Enumeration };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data<VEnumeration> FetchData(VType* Type)
	{
		VEnumeration& EnumerationType = Type->StaticCast<VEnumeration>();
		return Data<VEnumeration>{ &EnumerationType };
	}
#endif

	template <typename InputType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<InputType>& Data)
	{
		const FEnumProperty* EnumProperty = ValidatePropertyType<FEnumProperty>(ExistingProperty);
		if (EnumProperty == nullptr)
		{
			return false;
		}

		if (ValidatePropertyType<FByteProperty>(EnumProperty->GetUnderlyingProperty(), TEXT("UnderlyingProperty")) == nullptr)
		{
			return false;
		}
		return true;
	}

#if WITH_VERSE_BPVM
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<const uLang::CTypeBase>& Data)
	{
		const uLang::CNormalType& NormalType = Data.Type->GetNormalType();
		const uLang::CEnumeration* Enumeration = &NormalType.AsChecked<uLang::CEnumeration>();

		// Find or create the matching UEnum
		const FSolarisEnumerationBindingData* BindingData = Generator.ClassGenerator->EnumBindingDatas.Find(Enumeration);
		ULANG_ASSERTF(BindingData && BindingData->UEObject, "Enumeration missing expected subclass data!");

		// Then create the new property
		return CreateEnumProperty(Outer, Name, PropertyFlags, BindingData->UEObject);
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<VEnumeration>& Data)
	{
		return CreateEnumProperty(Outer, Name, PropertyFlags, Data.Type->GetOrCreateUEType<UEnum>(Generator.Context));
	}
#endif
};

struct AUTORTFM_DISABLE FArrayTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Array);

	template <typename InputType>
	struct Data
	{
		bool bIsString;
		InputType* Inner;
	};

#if WITH_VERSE_BPVM
	Data<const uLang::CTypeBase> FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::CArrayType& ArrayType = NormalType.AsChecked<uLang::CArrayType>();
		return Data<const uLang::CTypeBase>{ ArrayType.IsStringType(), ArrayType.GetElementType() };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data<VType> FetchData(VType* Type)
	{
		VArrayType& ArrayType = Type->StaticCast<VArrayType>();
		VType& ElementType = ArrayType.ElementType.GetChecked().StaticCast<VType>();
		return Data<VType>{ &ElementType == VChar8Type::Singleton.Get(), &ElementType };
	}
#endif

	template <typename InputType>
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<InputType>& Data)
	{
		if (Data.bIsString)
		{
			FVerseStringProperty* StringProperty = CreateProperty<FVerseStringProperty>(Outer, Name, PropertyFlags);
			StringProperty->Inner = Generator.GenerateProperty(Name, Data.Inner, CPF_None, StringProperty);
			return StringProperty;
		}
		else
		{
			FArrayProperty* ArrayProperty = CreateProperty<FArrayProperty>(Outer, Name, PropertyFlags);
			ArrayProperty->Inner = Generator.GenerateProperty(Name, Data.Inner, CPF_None, ArrayProperty);
			if (ArrayProperty->Inner->ContainsInstancedObjectProperty())
			{
				ArrayProperty->SetPropertyFlags(CPF_ContainsInstancedReference);
			}
			return ArrayProperty;
		}
	}

	template <typename InputType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<InputType>& Data)
	{
		if (Data.bIsString)
		{
			const FVerseStringProperty* AsStringProperty = ValidatePropertyType<FVerseStringProperty>(ExistingProperty);
			if (AsStringProperty == nullptr)
			{
				return false;
			}

			return Generator.ValidateProperty(Name, Data.Inner, AsStringProperty->Inner, true);
		}
		else
		{
			const FArrayProperty* AsArrayProperty = ValidatePropertyType<FArrayProperty>(ExistingProperty);
			if (AsArrayProperty == nullptr)
			{
				return false;
			}

			return Generator.ValidateProperty(Name, Data.Inner, AsArrayProperty->Inner, true);
		}
	}
};

struct AUTORTFM_DISABLE FGeneratorTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Generator);

	template <typename InputType>
	struct Data
	{
		InputType* Inner;
	};

#if WITH_VERSE_BPVM
	Data<const uLang::CTypeBase> FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::CGeneratorType& GeneratorType = NormalType.AsChecked<uLang::CGeneratorType>();
		return Data<const uLang::CTypeBase>{ GeneratorType.GetElementType() };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data<VType> FetchData(VType* Type)
	{
		VGeneratorType& GeneratorType = Type->StaticCast<VGeneratorType>();
		VType& ElementType = GeneratorType.ElementType.GetChecked().StaticCast<VType>();
		return Data<VType>{ &ElementType };
	}
#endif

	template <typename InputType>
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<InputType>& Data)
	{
		// A generator becomes an FArrayProperty for now - eventually they'll need a real implementation that doesn't use a snapshot
		FArrayProperty* GeneratorProperty = CreateProperty<FArrayProperty>(Outer, Name, PropertyFlags);
		GeneratorProperty->Inner = Generator.GenerateProperty(Name, Data.Inner, CPF_None, GeneratorProperty);
		if (GeneratorProperty->Inner->ContainsInstancedObjectProperty())
		{
			GeneratorProperty->SetPropertyFlags(CPF_ContainsInstancedReference);
		}
		return GeneratorProperty;
	}

	template <typename InputType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<InputType>& Data)
	{
		const FArrayProperty* AsArrayProperty = ValidatePropertyType<FArrayProperty>(ExistingProperty);
		if (AsArrayProperty == nullptr)
		{
			return false;
		}

		return Generator.ValidateProperty(Name, Data.Inner, AsArrayProperty->Inner, true);
	}
};

struct AUTORTFM_DISABLE FMapTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Map);

	template <typename InputType>
	struct Data
	{
		InputType* Key;
		InputType* Value;
	};

#if WITH_VERSE_BPVM
	Data<const uLang::CTypeBase> FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::CMapType& MapType = NormalType.AsChecked<uLang::CMapType>();
		return Data<const uLang::CTypeBase>{ MapType.GetKeyType(), MapType.GetValueType() };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data<VType> FetchData(VType* Type)
	{
		VMapType& MapType = Type->StaticCast<VMapType>();
		VType& KeyType = MapType.KeyType.GetChecked().StaticCast<VType>();
		VType& ValueType = MapType.ValueType.GetChecked().StaticCast<VType>();
		return Data<VType> { &KeyType, &ValueType };
	}
#endif

	template <typename InputType>
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<InputType>& Data)
	{
		FMapProperty* MapProperty = CreateProperty<FMapProperty>(Outer, Name, PropertyFlags);
		MapProperty->KeyProp = Generator.GenerateProperty(Name, Data.Key, CPF_None, MapProperty);
		MapProperty->ValueProp = Generator.GenerateProperty(Name, Data.Value, CPF_None, MapProperty);
		if (MapProperty->KeyProp->ContainsInstancedObjectProperty()
			|| MapProperty->ValueProp->ContainsInstancedObjectProperty())
		{
			MapProperty->SetPropertyFlags(CPF_ContainsInstancedReference);
		}
		return MapProperty;
	}

	template <typename InputType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<InputType>& Data)
	{
		const FMapProperty* AsMapProperty = ValidatePropertyType<FMapProperty>(ExistingProperty);
		if (AsMapProperty == nullptr)
		{
			return false;
		}

		return
			Generator.ValidateProperty(Name, Data.Value, AsMapProperty->GetValueProperty(), true) &&
			Generator.ValidateProperty(Name, Data.Key, AsMapProperty->GetKeyProperty(), true);
	}
};

struct AUTORTFM_DISABLE FPointerTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Pointer);

	template <typename InputType>
	struct Data
	{
		InputType* Inner;
	};

#if WITH_VERSE_BPVM
	Data<const uLang::CTypeBase> FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::CPointerType& PointerType = NormalType.AsChecked<uLang::CPointerType>();
		return Data<const uLang::CTypeBase>{ PointerType.PositiveValueType() };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data<VType> FetchData(VType* Type)
	{
		VPointerType& PointerType = Type->StaticCast<VPointerType>();
		VType& ValueType = PointerType.ValueType.GetChecked().StaticCast<VType>();
		return Data<VType>{ &ValueType };
	}
#endif

	template <typename InputType>
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<InputType>& Data)
	{
		return Generator.GenerateProperty(Name, Data.Inner, PropertyFlags, Outer);
	}

	template <typename InputType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<InputType>& Data)
	{
#if WITH_VERSE_BPVM
		return Generator.ValidateProperty(Name, Data.Inner, ExistingProperty, bIsNative);
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		return Generator.ValidateProperty(Name, Data.Inner, ExistingProperty, bIsNative);
#endif
	}
};

struct AUTORTFM_DISABLE FOptionTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Option);

	template <typename InputType>
	struct Data
	{
		InputType* Inner;
	};

#if WITH_VERSE_BPVM
	Data<const uLang::CTypeBase> FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::COptionType& OptionType = NormalType.AsChecked<uLang::COptionType>();
		return Data<const uLang::CTypeBase>{ OptionType.GetValueType() };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data<VType> FetchData(VType* Type)
	{
		VOptionType& OptionType = Type->StaticCast<VOptionType>();
		VType& ValueType = OptionType.ValueType.GetChecked().StaticCast<VType>();
		return Data<VType>{ &ValueType };
	}
#endif

	template <typename InputType>
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<InputType>& Data)
	{
		FOptionalProperty* OptionProperty = CreateProperty<FOptionalProperty>(Outer, Name, PropertyFlags);
		FProperty* InnerType = Generator.GenerateProperty(Name, Data.Inner, PropertyFlags, OptionProperty);
		OptionProperty->SetValueProperty(InnerType);
		return OptionProperty;
	}

	template <typename InputType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<InputType>& Data)
	{
		const FOptionalProperty* AsOptionalProperty = ValidatePropertyType<FOptionalProperty>(ExistingProperty);
		if (AsOptionalProperty == nullptr)
		{
			return false;
		}

		return Generator.ValidateProperty(Name, Data.Inner, AsOptionalProperty->GetValueProperty(), true);
	}
};

struct AUTORTFM_DISABLE FTupleTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Tuple);

	template <typename InputType>
	struct Data
	{
		InputType* TupleType;
	};

#if WITH_VERSE_BPVM
	Data<const uLang::CTypeBase> FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::CTupleType& TupleType = NormalType.AsChecked<uLang::CTupleType>();
		return Data<const uLang::CTypeBase>{ &TupleType };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data<VTupleType> FetchData(VType* Type)
	{
		VTupleType& TupleType = Type->StaticCast<VTupleType>();
		return Data<VTupleType>{ &TupleType };
	}
#endif

#if WITH_VERSE_BPVM
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<const uLang::CTypeBase>& Data)
	{
		FStructProperty* StructProperty = CreateProperty<FStructProperty>(Outer, Name, PropertyFlags);

		// Find the matching UScriptStruct
		const uLang::CNormalType& NormalType = Data.TupleType->GetNormalType();
		const uLang::CTupleType* TupleType = &NormalType.AsChecked<uLang::CTupleType>();
		const FSolarisScopeBindingDataSimple* BindingData = Generator.ClassGenerator->FindBindingDataForTuple(Outer.GetOutermost(), TupleType);
		ULANG_ASSERTF(BindingData, "Backend binding data missing for tuple type!");
		StructProperty->Struct = (UScriptStruct*)BindingData->UEObject;
		return StructProperty;
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<const uLang::CTypeBase>& Data)
	{
		const FStructProperty* AsStructProperty = ValidatePropertyType<FStructProperty>(ExistingProperty);
		if (AsStructProperty == nullptr)
		{
			return false;
		}

		const uLang::CNormalType& NormalType = Data.TupleType->GetNormalType();
		const uLang::CTupleType* TupleType = &NormalType.AsChecked<uLang::CTupleType>();
		const uLang::CTupleType& CanonicalTupleType = uLang::SemanticTypeUtils::Canonicalize(*TupleType);
		const uLang::CUTF8String TupleNameUtf8 = Verse::Private::GenerateQualifiedFNameStringFromType(&CanonicalTupleType);
		const FString TupleName = FULangConversionUtils::ULangStrToFString(TupleNameUtf8);
		// This does a caseless compare which could still fail.  However, this is a long standing issue with how Verse 
		// interfaces with UE types and not specific to this code.
		if (AsStructProperty->Struct->GetFName() != FName(*TupleName, FNAME_Find))
		{
			UE_LOGF(LogVersePropertyGenerator, Warning, "Tuple Property '%ls' field 'Struct' doesn't have the expected name.  Got '%ls', expected '%ls'",
				*ExistingProperty->GetOwnerProperty()->GetName(), *AsStructProperty->Struct->GetName(), *TupleName);
			return false;
		}
		return true;
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<VTupleType>& Data)
	{
		FStructProperty* StructProperty = CreateProperty<FStructProperty>(Outer, Name, PropertyFlags);
		StructProperty->Struct = CastChecked<UScriptStruct>(Data.TupleType->GetOrCreateUStruct(Generator.Context, Generator.Package, Generator.bIsInstanced));
		return StructProperty;
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<VTupleType>& Data)
	{
		const FStructProperty* AsStructProperty = ValidatePropertyType<FStructProperty>(ExistingProperty);
		if (AsStructProperty == nullptr)
		{
			return false;
		}

		if (!ValidateFieldType(ExistingProperty, AsStructProperty->Struct, Data.TupleType->GetOrCreateUStruct(Generator.Context, Generator.Package, Generator.bIsInstanced), TEXT("Struct")))
		{
			return false;
		}
		return true;
	}
#endif
};

struct AUTORTFM_DISABLE FFunctionTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS_SIMPLE(uLang::ETypeKind::Function);

#if WITH_VERSE_BPVM
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<const uLang::CTypeBase>& Data)
	{
		const uLang::CNormalType& NormalType = Data.Type->GetNormalType();
		const uLang::CFunctionType* FunctionType = &NormalType.AsChecked<uLang::CFunctionType>();

		FVerseFunctionProperty* FunctionProperty = CreateProperty<FVerseFunctionProperty>(Outer, Name, PropertyFlags | CPF_ExperimentalAlwaysOverriden);
		FunctionProperty->SignatureFunction = Generator.ClassGenerator->MakeSignatureFunction(Outer.GetOutermost(), Generator.LocusExpr);
		FSolDiagnosticLocus Locus = Verse::MakeDiagnosticLocus(Generator.LocusExpr);
		Generator.ClassGenerator->GetUObjectGenerator().AddBindAndLinkTask(FunctionProperty->SignatureFunction, Locus);
		// Helper lambda to reflect and append a parameter
		auto AppendParameter = [this](
			UStruct* Context,
			const uLang::CUTF8String& ParamName,
			const uLang::CTypeBase* Type,
			EPropertyFlags PropertyFlags)
			{
				FProperty* NewProperty = Generator.GenerateProperty(ParamName, ParamName, Type, PropertyFlags, Context);
				FField::FLinkedListBuilder PropertyListBuilder(&Context->ChildProperties);
				PropertyListBuilder.MoveToEnd();
				PropertyListBuilder.AppendNoTerminate(*NewProperty);
			};

		// Reflect async methods' intrinsic parameters.
		// Note: these parameters need to be kept in sync with the actual UFunctions that the delegate will reference.
		if (FunctionType->GetEffects()[uLang::EEffect::suspends])
		{
			ULANG_ASSERTF(Generator.ClassGenerator->GenericTaskClass, "Missing task type");
			AppendParameter(
				FunctionProperty->SignatureFunction,
				"CallingTask",
				Generator.ClassGenerator->GenericTaskClass,
				CPF_Parm);
			AppendParameter(
				FunctionProperty->SignatureFunction,
				"CallerResumeState",
				Generator.ClassGenerator->SemanticProgram->_intType,
				CPF_Parm);
			AppendParameter(
				FunctionProperty->SignatureFunction,
				"CallerCancelState",
				Generator.ClassGenerator->SemanticProgram->_intType,
				CPF_Parm);
		}

		// Reflect the method's parameters
		AppendParameter(
			FunctionProperty->SignatureFunction,
			"Argument",
			&FunctionType->GetParamsType(),
			CPF_Parm);

		// And reflect async task spawn result or non-async return value if present
		const uLang::CTypeBase* FallibleResultType = FunctionType->GetEffects()[uLang::EEffect::decides]
			? &Generator.ClassGenerator->SemanticProgram->GetOrCreateOptionType(&FunctionType->GetReturnType())
			: &FunctionType->GetReturnType();
		if (FunctionType->GetEffects()[uLang::EEffect::suspends])
		{
			const uLang::CTypeBase* TaskType = Generator.ClassGenerator->SemanticProgram->InstantiateTaskType(FallibleResultType);
			ULANG_ASSERTF(TaskType, "Missing task type");

			AppendParameter(
				FunctionProperty->SignatureFunction,
				"RetVal",
				TaskType,
				CPF_Parm | CPF_ReturnParm | CPF_OutParm);
			FunctionProperty->SignatureFunction->FunctionFlags |= FUNC_HasOutParms;
		}
		else if (!FallibleResultType->GetNormalType().IsA<uLang::CVoidType>())
		{
			AppendParameter(
				FunctionProperty->SignatureFunction,
				"RetVal",
				FallibleResultType,
				CPF_Parm | CPF_ReturnParm | CPF_OutParm);
			FunctionProperty->SignatureFunction->FunctionFlags |= FUNC_HasOutParms;
		}
		return FunctionProperty;
	}

	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<const uLang::CTypeBase>& Data)
	{
		// TODO: compare SignatureFunction's parameters against Data's; this only checks the class.
		return ValidatePropertyType<FVerseFunctionProperty>(ExistingProperty) != nullptr;
	}
#endif

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<VType>& Data)
	{
#if !WITH_VERSE_VM_LAYOUT
		return CreateProperty<FVerseFunctionProperty>(Outer, Name, PropertyFlags | CPF_ExperimentalAlwaysOverriden);
#else
		// VerseVM keeps a function value in the VFunction itself, so a VRestValue is the whole
		// representation; there is no signature UFunction to build because VFunctionType does not
		// carry one. Unlike BPVM above, nothing here needs reflecting into UE.
		return CreateProperty<FVRestValueProperty>(Outer, Name, PropertyFlags);
#endif
	}

	template <typename InputType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<InputType>& Data)
	{
#if !WITH_VERSE_VM_LAYOUT
		return ValidatePropertyType<FVerseFunctionProperty>(ExistingProperty) != nullptr;
#else
		// The class is all there is to check: VFunctionType carries no signature to compare.
		return ValidatePropertyType<FVRestValueProperty>(ExistingProperty) != nullptr;
#endif
	}
#endif
};

struct AUTORTFM_DISABLE FNamedTraits
{
	UE_VERSE_TYPE_PROPERTY_TRAITS(uLang::ETypeKind::Named);

	template <typename InputType>
	struct Data
	{
		InputType* Inner;
	};

#if WITH_VERSE_BPVM
	Data<const uLang::CTypeBase> FetchData(const uLang::CTypeBase* Type)
	{
		const uLang::CNormalType& NormalType = Type->GetNormalType();
		const uLang::CNamedType& NamedType = NormalType.AsChecked<uLang::CNamedType>();
		return Data<const uLang::CTypeBase>{ NamedType.GetValueType() };
	}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Data<VType> FetchData(VType* Type)
	{
		// Not yet implemented.
		VERSE_UNREACHABLE();
	}
#endif

	template <typename InputType>
	FProperty* GenerateProperty(FName Name, EPropertyFlags PropertyFlags, FFieldVariant Outer, const Data<InputType>& Data)
	{
		FOptionalProperty* OptionProperty = CreateProperty<FOptionalProperty>(Outer, Name, PropertyFlags);
		FProperty* InnerType = Generator.GenerateProperty(Name, Data.Inner, PropertyFlags, OptionProperty);
		OptionProperty->SetValueProperty(InnerType);
		return OptionProperty;
	}

	template <typename InputType>
	bool Validate(FName Name, const FProperty* ExistingProperty, bool bIsNative, const Data<InputType>& Data)
	{
		const FOptionalProperty* AsOptionalProperty = ValidatePropertyType<FOptionalProperty>(ExistingProperty);
		if (AsOptionalProperty == nullptr)
		{
			return false;
		}

		return Generator.ValidateProperty(Name, Data.Inner, AsOptionalProperty->GetValueProperty(), true);
	}
};

#undef UE_VERSE_TYPE_PROPERTY_TRAITS
#undef UE_VERSE_TYPE_PROPERTY_TRAITS_NO_DATA
#undef UE_VERSE_TYPE_PROPERTY_TRAITS_SIMPLE

// Based on the type of the property, generate the property.  This method can return nullptr and does not
// generate any error messages.
template<typename ArgsType, typename ReturnType>
AUTORTFM_DISABLE ReturnType SwitchType(const ArgsType& InArgs)
{
#define UE_SWITCH_TYPE_EXECUTE(InTypeKind) \
	case uLang::ETypeKind::InTypeKind: \
		static_assert(F ## InTypeKind ## Traits::TypeKind == uLang::ETypeKind::InTypeKind); \
		Result = InArgs.template Execute<F ## InTypeKind ## Traits>(); \
		break;

	ReturnType Result{};
	switch (GetTypeKind(InArgs.Type))
	{
	UE_SWITCH_TYPE_EXECUTE(False);
	UE_SWITCH_TYPE_EXECUTE(True);
	UE_SWITCH_TYPE_EXECUTE(Void);
	UE_SWITCH_TYPE_EXECUTE(Any);
	UE_SWITCH_TYPE_EXECUTE(Comparable);
	UE_SWITCH_TYPE_EXECUTE(Object);
	UE_SWITCH_TYPE_EXECUTE(Persistable);
	UE_SWITCH_TYPE_EXECUTE(Logic);
	UE_SWITCH_TYPE_EXECUTE(Int);
	UE_SWITCH_TYPE_EXECUTE(Rational);
	UE_SWITCH_TYPE_EXECUTE(Float);
	UE_SWITCH_TYPE_EXECUTE(Char8);
	UE_SWITCH_TYPE_EXECUTE(Char32);
	UE_SWITCH_TYPE_EXECUTE(Type);
	UE_SWITCH_TYPE_EXECUTE(Range);
	UE_SWITCH_TYPE_EXECUTE(Class);
	UE_SWITCH_TYPE_EXECUTE(Tuple);
	UE_SWITCH_TYPE_EXECUTE(Enumeration);
	UE_SWITCH_TYPE_EXECUTE(Array);
	UE_SWITCH_TYPE_EXECUTE(Generator);
	UE_SWITCH_TYPE_EXECUTE(Map);
	UE_SWITCH_TYPE_EXECUTE(Pointer);
	UE_SWITCH_TYPE_EXECUTE(Reference);
	UE_SWITCH_TYPE_EXECUTE(Option);
	UE_SWITCH_TYPE_EXECUTE(Function);
	UE_SWITCH_TYPE_EXECUTE(Named);

	// These types should not make it to this stage.
	case uLang::ETypeKind::Unknown:
	case uLang::ETypeKind::Path:
	case uLang::ETypeKind::Module:
	case uLang::ETypeKind::Variable:
		checkf(false, TEXT("Cannot convert type kind %hs to an FProperty"), TypeKindAsCString(GetTypeKind(InArgs.Type)));
		break;
	}

	if (!Result)
	{
#if WITH_VERSE_BPVM
		const uLang::CNormalType& NormalType = InArgs.Type->GetNormalType();
		ULANG_ASSERTF(false, "Failed to convert to a FProperty class. Unhandled type %s %s",
			TypeKindAsCString(NormalType.GetKind()),
			NormalType.AsCode().AsCString());
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		ULANG_ASSERTF(false, "Failed to convert to a FProperty class. Unhandled type %s", TypeKindAsCString(GetTypeKind(InArgs.Type)));
#endif
	}

	return Result;
#undef UE_SWITCH_TYPE_EXECUTE
}

} // namespace VersePropertyTypeTraits
} // namespace Private

#if WITH_VERSE_BPVM
bool FPropertyGenerator::ValidateProperty(const FName& Name, const uLang::CTypeBase* Type, const FProperty* ExistingProperty, bool bIsNative)
{
	using namespace Private;
	using namespace Private::VersePropertyTypeTraits;
	ULANG_ASSERT(Type);
	const uLang::CTypeBase* CanonicalizedType = &uLang::SemanticTypeUtils::Canonicalize(*Type);
	bool bResults = ValidateIsNative(ExistingProperty, bIsNative);
	TOptional<bool> Result = SwitchType<ValidateArgsBPVM, TOptional<bool>>(ValidateArgsBPVM{ *this, Name, CanonicalizedType, ExistingProperty, bIsNative });
	bResults &= Result && Result.GetValue();
	return bResults;
}

FProperty* FPropertyGenerator::GenerateProperty(uLang::CUTF8StringView Name, uLang::CUTF8StringView CrcName, const uLang::CTypeBase* Type, EPropertyFlags PropertyFlags, FFieldVariant Outer)
{
	bool bWasVerseName;
	FName UEVerseName = Verse::Names::VersePropToUEFName(ClassGenerator->Diagnostics, LocusExpr, Name, CrcName, &bWasVerseName);

	FProperty* Property = GenerateProperty(UEVerseName, Type, PropertyFlags, Outer);

#if WITH_METADATA
	if (bWasVerseName && Property)
	{
		Property->SetMetaData(TEXT("DisplayName"), FULangConversionUtils::ULangStrToFString(Name));
	}
#endif
	return Property;
}

FProperty* FPropertyGenerator::GenerateProperty(const FName& Name, const uLang::CTypeBase* Type, EPropertyFlags PropertyFlags, FFieldVariant Outer)
{
	using namespace Private;
	using namespace Private::VersePropertyTypeTraits;
	ULANG_ASSERT(Type);
	return SwitchType<GeneratePropertyArgsBPVM, FProperty*>(GeneratePropertyArgsBPVM{ 
		.Generator=*this, 
		.Name=Name,
		.Type=Type,
		.PropertyFlags=PropertyFlags,
		.Outer=Outer });
}
#endif

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
bool FPropertyGenerator::ValidateProperty(const FName& Name, VType* Type, const FProperty* ExistingProperty, bool bIsNative)
{
	using namespace Private;
	using namespace Private::VersePropertyTypeTraits;
	ULANG_ASSERT(Type);

	// For all VRestValues, set the type
	FVRestValueProperty* RestValueProperty = CastField<FVRestValueProperty>(const_cast<FProperty*>(ExistingProperty));
	if (RestValueProperty != nullptr)
	{
		RestValueProperty->Type.Set(Context, *Type);
	}

	// Make sure we are properly marked as native or verse only
	bool bResults = ValidateIsNative(ExistingProperty, bIsNative);

	// For now, we assume that anything that is a VRestValue could be a non-native field.
	if (!bIsNative)
	{
		if (ValidatePropertyType<FVRestValueProperty>(ExistingProperty) == nullptr)
		{
			return false;
		}

		bResults &= ValidateFieldValue(RestValueProperty, RestValueProperty->bNativeRepresentation, false, TEXT("bNativeRepresentation"));

		bResults &= ValidateLegacyProperty(RestValueProperty);
		return bResults;
	}

	TOptional<bool> Result = SwitchType<ValidateArgs, TOptional<bool>>(ValidateArgs{ *this, Name, Type, ExistingProperty, bIsNative });
	bResults &= Result && Result.GetValue();
	return bResults;
}

FProperty* FPropertyGenerator::GenerateProperty(uLang::CUTF8StringView Name, uLang::CUTF8StringView CrcName, VValue Type, EPropertyFlags PropertyFlags, FFieldVariant Outer, bool bIsNative)
{
	bool bWasVerseName;
	FName UEVerseName = Verse::Names::VersePropToUEFName(Name, CrcName, &bWasVerseName);

	FProperty* Property;
	if (bIsNative)
	{
		V_DIE_IF(Type.IsUninitialized() || Type.IsPlaceholder());
		Property = GenerateProperty(UEVerseName, &Type.StaticCast<VType>(), PropertyFlags, Outer);
	}
	else
	{
		FVRestValueProperty* RestValueProperty;
		Property = RestValueProperty = Private::CreateProperty<FVRestValueProperty>(Outer, UEVerseName, PropertyFlags);
		RestValueProperty->Type.Set(Context, Type);
		RestValueProperty->bNativeRepresentation = false;
	}

#if WITH_METADATA
	if (bWasVerseName && Property)
	{
		Property->SetMetaData(TEXT("DisplayName"), FULangConversionUtils::ULangStrToFString(Name));
	}
#endif
	return Property;
}

bool FPropertyGenerator::ValidateLegacyProperty(const FVRestValueProperty* Property)
{
	FProperty* LegacyProperty = Property->LegacyProperty;
	if (LegacyProperty == nullptr)
	{
		UE_LOGF(LogVersePropertyGenerator, Warning, "Verse only property '%ls' field '%ls' doesn't have the legacy property set",
			*Property->GetOwnerProperty()->GetName(), *Property->GetName());
		return false;
	}

	//-----
	//NOTE: Keep GenerateLegacyProperty and ValidateLegacyProperty in sync
	//-----
	VType* Type = &Property->Type.Follow().StaticCast<VType>();
	if (VPointerType* PointerType = Type->DynamicCast<VPointerType>())
	{
		Type = &PointerType->ValueType.GetChecked().StaticCast<VType>();
	}

	FName UEVerseName = Property->GetFName();
	if (Type == VFunctionType::Singleton.Get())
	{
		return Private::ValidatePropertyType<FVerseFunctionProperty>(LegacyProperty) != nullptr;
	}
	else if (Type == VAnyType::Singleton.Get() || Type == VComparableType::Singleton.Get() || Type == VPersistableType::Singleton.Get())
	{
		return Private::ValidatePropertyType<FVerseDynamicProperty>(LegacyProperty) != nullptr;
	}
	else if (Type && Type->IsA<VTypeType>())
	{
		Private::ValidateArgs Args{ *this, UEVerseName, Type, LegacyProperty, true };
		return Args.Execute<Private::VersePropertyTypeTraits::FSubclassOfTraits>();
	}
	else
	{
		return ValidateProperty(UEVerseName, Type, LegacyProperty, true);
	}
}

FProperty* FPropertyGenerator::GenerateLegacyProperty(FVRestValueProperty* Property)
{
	TGuardValue<bool> LegacyPropertyGenerationGuard(bIsGeneratingLegacyProperty, true);

	//-----
	//NOTE: Keep GenerateLegacyProperty and ValidateLegacyProperty in sync
	//-----
	VType* Type = &Property->Type.Follow().StaticCast<VType>();
	if (VPointerType* PointerType = Type->DynamicCast<VPointerType>())
	{
		Type = &PointerType->ValueType.GetChecked().StaticCast<VType>();
	}

	FName UEVerseName = Property->GetFName();
	if (Type == VFunctionType::Singleton.Get())
	{
		return Private::CreateProperty<FVerseFunctionProperty>(Property, UEVerseName, CPF_None);
	}
	else if (Type == VAnyType::Singleton.Get() || Type == VComparableType::Singleton.Get() || Type == VPersistableType::Singleton.Get())
	{
		return Private::CreateProperty<FVerseDynamicProperty>(Property, UEVerseName, CPF_None);
	}
	else if (Type && Type->IsA<VTypeType>())
	{
		Private::GeneratePropertyArgs Args{ *this, UEVerseName, Type, CPF_None, Property };
		return Args.Execute<Private::VersePropertyTypeTraits::FSubclassOfTraits>();
	}
	else
	{
		return GenerateProperty(UEVerseName, Type, CPF_None, Property);
	}
}

FProperty* FPropertyGenerator::GenerateProperty(const FName& Name, VType* Type, EPropertyFlags PropertyFlags, FFieldVariant Outer)
{
	using namespace Private;
	using namespace Private::VersePropertyTypeTraits;
	ULANG_ASSERT(Type);
	FProperty* Property = SwitchType<GeneratePropertyArgs, FProperty*>(GeneratePropertyArgs{ *this, Name, Type, PropertyFlags, Outer });
	if (FVRestValueProperty* RestValueProperty = CastField<FVRestValueProperty>(Property))
	{
		RestValueProperty->Type.Set(Context, *Type);
	}
	return Property;
}
#endif

} // namespace Verse

#endif // WITH_VERSE_COMPILER || WITH_VERSE_VM
