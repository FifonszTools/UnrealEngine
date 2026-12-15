// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AutoRTFM.h"
#include "Concepts/PointerConvertibleTo.h"
#include "Misc/AssertionMacros.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Object.h"
#include "UObject/StructOpsTypeTraits.h"
#include "UObject/ScriptMacros.h"
#include "Serialization/StructuredArchiveSlots.h"
#include "UObject/PropertyOptional.h"
#include "Templates/AlignmentTemplates.h"
#include "UObject/VerseStringProperty.h"
#include "VerseFunctionReport.h" // IWYU pragma: keep
#include "VerseRuntimeType.h"
#include "VerseInteropStatics.h" // IWYU pragma: keep
#include "VerseVM/VVMNativeTuple.h"
#include "VerseVM/VVMNativeType.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseNativeTypeDesc.h" // IWYU pragma: keep
#include "VerseScope.h" // IWYU pragma: keep

#include <memory> // For `std::addressof`, needed to take the address of template instantiations of incomplete types
#include <type_traits> // For `std::void_t`
#include <utility> // For `std::index_sequence`

#if !WITH_VERSE_BPVM
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMNativeConverter.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMNativeRef.h"
#include "VerseVM/VVMNativeStruct.h"
#include "VerseVM/VVMTransaction.h"
#include "VerseVM/VVMEnumeration.h"
#include "VerseVM/VVMGlobalProgram.h"
#endif

#define V_ASSERTF(Condition,...) checkf(Condition, ##__VA_ARGS__)

#define V_CONCAT_IMPL(X, Y) X ## Y

#define V_CONCAT(X, Y) V_CONCAT_IMPL(X, Y)

// Expands to the parameter list of the macro - used for when you need to pass a comma-separated identifier to another macro as a single parameter
#define V_COMMA_SEPARATED(First, ...) First, ##__VA_ARGS__

#define V_EXEC_NAME(MangledFunctionName)		_exec_##MangledFunctionName##___
#define V_IMPL_NAME(MangledFunctionName)		_impl_##MangledFunctionName##___

// *****************************************************************************
// Binding/Aliasing

#if WITH_VERSE_BPVM

#define V_BINDING_FUNC()					static bool _V_STRUCT_BINDING_FUNC_NAME(UField* _V_BINDING_STRUCT_PARAM, const TSharedRef<ISolarisRuntime>& _V_BINDING_RUNTIME_PARAM)
#define V_BIND_STRUCT(NameString)			::_Verse_Private___::FInteropUtils::BindUScriptStruct<ThisClass>(CastChecked<UVerseStruct>(_V_BINDING_STRUCT_PARAM), _V_BINDING_RUNTIME_PARAM, *Registrar::Registration)
#define V_BIND_CLASS(NameString)			::_Verse_Private___::FInteropUtils::BindUClass<ThisClass>(CastChecked<UVerseClass>(_V_BINDING_STRUCT_PARAM), _V_BINDING_RUNTIME_PARAM, *Registrar::Registration)
#define V_BIND_FUNCTION(Name, Member)		static_cast<UVerseClass*>(_V_BINDING_STRUCT_PARAM)->BindVerseFunction(Name, &V_EXEC_NAME(Member))
#define V_BIND_COROUTINE(Name, Member)		static_cast<UVerseClass*>(_V_BINDING_STRUCT_PARAM)->BindVerseCoroClass(Name, &V_EXEC_NAME(Member))
#define V_BIND_FIELD(Name, CrcName, Member)	::_Verse_Private___::FInteropUtils::BindDataProperty(CastChecked<UStruct>(_V_BINDING_STRUCT_PARAM), Name, CrcName, offsetof(ThisClass, Member))
#define V_BIND_INTERFACE(NameString)		::_Verse_Private___::FInteropUtils::BindInterface(CastChecked<UVerseClass>(_V_BINDING_STRUCT_PARAM), _V_BINDING_RUNTIME_PARAM, *Registrar::Registration)

// Todo SOL-1117: This check needs to be revisited with reinstancing
#define V_VALIDATE_STRUCT_BINDING() \
	true

#define V_VALIDATE_CLASS_BINDING() \
	_V_BINDING_STRUCT_PARAM->IsA<UClass>()

#else // !WITH_VERSE_BPVM

#define V_BINDING_FUNC()					AUTORTFM_DISABLE static bool _V_STRUCT_BINDING_FUNC_NAME(::Verse::VPackage* VersePackage, FUtf8StringView VerseScopePath, UStruct* UeStruct)
#define V_BIND_STRUCT(NameString)			::_Verse_Private___::FInteropUtils::BindVScriptStruct<ThisClass>(CastChecked<UVerseStruct>(UeStruct), *Registrar::Registration)
#define V_BIND_CLASS(NameString)			::_Verse_Private___::FInteropUtils::BindVClass<ThisClass>(CastChecked<UVerseClass>(UeStruct, ECastCheckedType::NullAllowed), *Registrar::Registration)
#define V_BIND_FUNCTION(Name, Member)		::Verse::VNativeProcedure::SetThunk(VersePackage, VerseScopePath,  Name, &V_EXEC_NAME(Member))
#define V_BIND_COROUTINE(Name, Member)		V_BIND_FUNCTION(Name, Member)
#define V_BIND_FIELD(Name, CrcName, Member)	::_Verse_Private___::FInteropUtils::BindDataProperty(UeStruct, Name, CrcName, offsetof(ThisClass, Member))
#define V_BIND_INTERFACE(NameString)		::_Verse_Private___::FInteropUtils::BindVInterface<ThisClass>(CastChecked<UVerseClass>(UeStruct), *Registrar::Registration)

#define V_VALIDATE_STRUCT_BINDING() true
#define V_VALIDATE_CLASS_BINDING() true

#endif // WITH_VERSE_BPVM

#define _V_STRUCT_BINDING_FUNC_NAME BindStruct
#define _V_ENUM_BINDING_FUNC_NAME BindEnum
#define _V_BINDING_STRUCT_PARAM InScriptStruct
#define _V_BINDING_ENUM_PARAM InScriptEnum
#define _V_BINDING_RUNTIME_PARAM InRuntime

#define V_CPP_MODULE_REGISTRAR_NAME(StaticPrefix, CppModuleName) StaticPrefix##AutoModule_##CppModuleName
#define V_CPP_MODULE_PACKAGEDESC_NAME(StaticPrefix, CppModuleName) StaticPrefix##AutoModule_##CppModuleName##_PackageDesc

// *****************************************************************************
// Auto-Binding

#define _V_AUTO_REGISTER_NAMESPACE_NAME _VerseInterop___

// On COFF platforms the registrar's static data members are imported/exported through the module's API
// macro. On ELF/Mach-O platforms with merged modules the API macros are empty and the members instead get
// promoted into the dynamic symbol table when another binary imports them - but that requires the symbols
// to have default visibility, and -fvisibility-inlines-hidden poisons the instantiation's computed
// visibility (an instantiation's visibility is the minimum across its template arguments, and the
// binding accessor type's only member is an inline function). Force default visibility explicitly so
// cross-binary references can resolve.
#if defined(_MSC_VER)
	#define V_AUTOBINDING_MEMBER_VISIBILITY
#else
	#define V_AUTOBINDING_MEMBER_VISIBILITY __attribute__((visibility("default")))
#endif

#define V_DECLARE_AUTOBINDING_REGISTRAR(CppName, APIMacro) \
	namespace _V_AUTO_REGISTER_NAMESPACE_NAME::CppName \
	{ \
		APIMacro bool GetRegistrationSingleton(_Verse_Private___::BindingFuncPtr, FVniTypeRegistration*& OutRegistration); \
	} \
	template<typename TBindAccess> \
	struct ::_Verse_Private___::TBindingAutoRegistrar<::CppName, TBindAccess> \
	{ \
		static APIMacro V_AUTOBINDING_MEMBER_VISIBILITY bool bRegistered; \
		static APIMacro V_AUTOBINDING_MEMBER_VISIBILITY FVniTypeRegistration* Registration; \
	};

#define V_IMPLEMENT_AUTOBINDING_REGISTRAR(CppModuleName, CppName, VTypeNameString, UTypeNameString) \
	extern const FVniPackageDesc V_CPP_MODULE_PACKAGEDESC_NAME(VNI, CppModuleName); \
	namespace _V_AUTO_REGISTER_NAMESPACE_NAME::CppName \
	{ \
		bool GetRegistrationSingleton(_Verse_Private___::BindingFuncPtr InBindFunc, FVniTypeRegistration*& OutRegistration) \
		{ \
			static FVniTypeRegistration Registration { \
				.TypeDesc { \
					.UEPackageName = TEXT(VNI_UEPACKAGE), \
					.UEName = UTypeNameString, \
					.VersePackageDesc = &V_CPP_MODULE_PACKAGEDESC_NAME(VNI, CppModuleName), \
					.VersePackageName = TEXT(VNI_PACKAGE), \
					.VerseModulePath = TEXT(VNI_MODULE), \
					.VerseScopeName = VTypeNameString, \
				}, \
			}; \
			static ::_Verse_Private___::FVniTypeAutoRegistrar AutoBinder(&Registration, InBindFunc); \
			OutRegistration = &Registration; \
			return true; \
		} \
	} \
	template<typename TBindAccess> \
	FVniTypeRegistration* ::_Verse_Private___::TBindingAutoRegistrar<::CppName, TBindAccess>::Registration; \
	template<typename TBindAccess> \
	bool ::_Verse_Private___::TBindingAutoRegistrar<::CppName, TBindAccess>::bRegistered \
		= _V_AUTO_REGISTER_NAMESPACE_NAME::CppName::GetRegistrationSingleton(TBindAccess::Get(), Registration);

// The binding function is passed through an accessor type instead of as a function pointer template
// argument; see TBindingAutoRegistrar.
#define V_DEFINE_AUTOBINDING_REGISTRAR() \
	struct _V_BindAccess___ \
	{ \
		static ::_Verse_Private___::BindingFuncPtr Get() { return &ThisClass::_V_STRUCT_BINDING_FUNC_NAME; } \
	}; \
	using Registrar = ::_Verse_Private___::TBindingAutoRegistrar<ThisClass, _V_BindAccess___>; \
	friend class ::_Verse_Private___::FInteropUtils

#define V_IMPLEMENT_STRUCT(CppModuleName, VStructName, VStructNameString, UStructNameString) \
	V_IMPLEMENT_AUTOBINDING_REGISTRAR(CppModuleName, VStructName, VStructNameString, UStructNameString)

#define V_IMPLEMENT_CLASS(CppModuleName, VClassName, VClassNameString, UClassNameString) \
	V_IMPLEMENT_AUTOBINDING_REGISTRAR(CppModuleName, VClassName, VClassNameString, UClassNameString)

#define V_IMPLEMENT_INTERFACE(CppModuleName, VInterfaceName, VInterfaceNameString, UClassNameString) \
	V_IMPLEMENT_AUTOBINDING_REGISTRAR(CppModuleName, VInterfaceName, VInterfaceNameString, UClassNameString)

#define V_DECLARE_STRUCT(VStructNamespace, VStructName) \
	namespace VStructNamespace { \
		struct VStructName; \
	}

#define V_DECLARE_CLASS(VClassNamespace, VClassName) \
	namespace VClassNamespace { \
		class VClassName; \
	}

#if WITH_VERSE_BPVM
#define V_DECLARE_ENUM(VEnumName) \
	enum class VEnumName : uint8
#else
#define V_DECLARE_ENUM(VEnumName) \
	enum class VEnumName : uint8; \
	template<> ::Verse::VEnumeration& ::Verse::StaticVEnumeration<::VEnumName>()
#endif // WITH_VERSE_BPVM

#define V_DEFINE_DEFERRED_CPP_STRUCT_OPS(UStructPackageString, UStructNameString) \
	static inline bool bDeferredCppStructOps = _Verse_Private___::FInteropUtils::DeferCppStructOps<ThisClass>(FTopLevelAssetPath(UStructPackageString, UStructNameString))

#if WITH_VERSE_BPVM
#define V_DECLARE_STRUCT_RUNTIME_TRAITS(CppNamespace, CppName, VersePackageName, DecoratedName) \
	template<> struct UE::Verse::TRuntimeTypeTraits<CppNamespace::CppName> \
	{ \
		static FRuntimeType& GetType() \
		{ \
			return FRuntimeTypeStruct::Get(CastChecked<UScriptStruct>(StaticStruct<CppNamespace::CppName>())); \
		} \
	};
#define V_DECLARE_IMPORTED_STRUCT(CppNamespace, CppName, VersePackageName, DecoratedName)
#else
#define V_DECLARE_STRUCT_RUNTIME_TRAITS(CppNamespace, CppName, VersePackageName, DecoratedName) \
	template<> inline ::Verse::VClass& ::Verse::StaticVClass<CppNamespace::CppName>() \
	{ \
		return ::_Verse_Private___::FInteropUtils::FindDefinition(FUtf8StringView(VersePackageName), FUtf8StringView(DecoratedName)).StaticCast<::Verse::VClass>(); \
	} \
	template<> struct ::Verse::TIsNativeStruct<CppNamespace::CppName> { static constexpr bool Value = true; };
#define V_DECLARE_IMPORTED_STRUCT(CppNamespace, CppName, VersePackageName, DecoratedName) \
	V_DECLARE_STRUCT_RUNTIME_TRAITS(CppNamespace, CppName, VersePackageName, DecoratedName)
#endif

#define V_DECLARE_STRUCT_INTEROP_STRUCT(CppNamespace, CppName) \
	template<> struct ::_Verse_Private___::TIsInteropStruct<CppNamespace::CppName> { static constexpr bool Value = true; };

#define V_DECLARE_STRUCT_TRAITS(CppNamespace, CppName, VersePackageName, DecoratedName, APIMacro) \
	namespace CppNamespace { UScriptStruct* _VerseInterop___StaticStruct##CppName(); }; \
	V_DECLARE_STRUCT_INTEROP_STRUCT(CppNamespace, CppName) \
	template<> inline UScriptStruct* StaticStruct<CppNamespace::CppName>() \
	{ \
		return CppNamespace::_VerseInterop___StaticStruct##CppName(); \
	} \
	V_DECLARE_STRUCT_RUNTIME_TRAITS(CppNamespace, CppName, VersePackageName, DecoratedName)
#define V_DEFINE_STRUCT_TRAITS(CppNamespace, CppName, APIMacro) \
	friend UScriptStruct* _VerseInterop___StaticStruct##CppName() \
	{ \
		return Registrar::Registration->GetBoundScriptStruct(); \
	}


// *****************************************************************************
// Data marshalling

#if WITH_VERSE_BPVM

#define V_DECLARE_EXEC(MangledFunctionName)                      DECLARE_FUNCTION(V_EXEC_NAME(MangledFunctionName))
#define V_DECLARE_EXEC_SUSPENDS(MangledFunctionName)             DECLARE_FUNCTION(V_EXEC_NAME(MangledFunctionName))
#define V_DECLARE_EXEC_NOROLLBACK(MangledFunctionName)           DECLARE_FUNCTION(V_EXEC_NAME(MangledFunctionName))
#define V_DEFINE_EXEC(ClassName, MangledFunctionName)            DEFINE_FUNCTION(ClassName::V_EXEC_NAME(MangledFunctionName))
#define V_DEFINE_EXEC_SUSPENDS(ClassName, MangledFunctionName)   DEFINE_FUNCTION(ClassName::V_EXEC_NAME(MangledFunctionName))
#define V_DEFINE_EXEC_NOROLLBACK(ClassName, MangledFunctionName) DEFINE_FUNCTION(ClassName::V_EXEC_NAME(MangledFunctionName))

#define V_DECLARE_IMPL(Function, Predicate)                      template <typename _Verse_Private___This> static typename TEnableIf<Predicate>::Type V_IMPL_NAME(Function)(UObject* Context, FFrame& Stack, RESULT_DECL)
#define V_CALL_IMPL(ClassName, Function)                         V_IMPL_NAME(Function)<ClassName>(Context, Stack, RESULT_PARAM)

#define V_DECLARE_IMPL_NO_PRED(Function)                         DECLARE_FUNCTION(V_IMPL_NAME(Function))
#define V_DEFINE_IMPL_NO_PRED(ClassName, Function)               DEFINE_FUNCTION(ClassName::V_IMPL_NAME(Function))
#define V_CALL_IMPL_NO_PRED(Function)                            V_IMPL_NAME(Function)(Context, Stack, RESULT_PARAM)

#define V_PARAM_PROPERTY _Verse_Private___ParamProperty

#define V_PARAM _Verse_Private___Param

#define V_CURRENT_FIELD _Verse_Private___CurrentField

#define V_FIELD_LIST _Verse_Private___FieldList

#define V_INSTANCING_GRAPH _Verse_Private___InstancingGraph

#define V_CURRENTLY_INSTANTIATED_OBJECT _Verse_Private___CurrentlyInstantiatedObject

#define V_REQUIRE_CONCRETE_EFFECT_TOKEN
#define V_BUMP_NATIVE_WRITE_EPOCH

namespace _Verse_Private___
{
	template <typename ParamType, typename = void>
	struct TCastableNativeTypeValidator
	{
		static constexpr bool bNeedsValidation = false;

		static bool HasParametricType(const ParamType&)
		{
			return false;
		}
	};

	template <typename ParamType>
	struct TCastableNativeTypeValidator<ParamType, std::enable_if_t<std::is_convertible_v<ParamType*, ::Verse::FNativeCastableType*>>>
	{
		static constexpr bool bNeedsValidation = true;

		static bool HasParametricType(const ParamType& Value)
		{
			return Value.IsParametric();
		}
	};

	template <typename ElementType, typename AllocatorType>
	struct TCastableNativeTypeValidator<TArray<ElementType, AllocatorType>>
	{
		static constexpr bool bNeedsValidation = TCastableNativeTypeValidator<ElementType>::bNeedsValidation;

		static bool HasParametricType(const TArray<ElementType, AllocatorType>& Array)
		{
			for (const ElementType& Element : Array)
			{
				if (TCastableNativeTypeValidator<ElementType>::HasParametricType(Element))
				{
					return true;
				}
			}
			return false;
		}
	};

	template <typename ValueType>
	struct TCastableNativeTypeValidator<TOptional<ValueType>>
	{
		static constexpr bool bNeedsValidation = TCastableNativeTypeValidator<ValueType>::bNeedsValidation;

		static bool HasParametricType(const TOptional<ValueType>& Option)
		{
			return Option.IsSet() && TCastableNativeTypeValidator<ValueType>::HasParametricType(Option.GetValue());
		}
	};

	template <typename KeyType, typename ValueType, typename SetAllocator, typename KeyFuncs>
	struct TCastableNativeTypeValidator<TMap<KeyType, ValueType, SetAllocator, KeyFuncs>>
	{
		static constexpr bool bNeedsValidation =
			TCastableNativeTypeValidator<KeyType>::bNeedsValidation || TCastableNativeTypeValidator<ValueType>::bNeedsValidation;

		static bool HasParametricType(const TMap<KeyType, ValueType, SetAllocator, KeyFuncs>& Map)
		{
			for (const auto& [Key, Value] : Map)
			{
				if (TCastableNativeTypeValidator<KeyType>::HasParametricType(Key)
					|| TCastableNativeTypeValidator<ValueType>::HasParametricType(Value))
				{
					return true;
				}
			}
			return false;
		}
	};

	template <typename... ElementTypes>
	struct TCastableNativeTypeValidator<::Verse::TNativeTuple<ElementTypes...>>
	{
		static constexpr bool bNeedsValidation = (TCastableNativeTypeValidator<ElementTypes>::bNeedsValidation || ...);

		template <size_t... Indices>
		static bool HasParametricTypeImpl(const ::Verse::TNativeTuple<ElementTypes...>& Tuple, std::index_sequence<Indices...>)
		{
			return (TCastableNativeTypeValidator<ElementTypes>::HasParametricType(Tuple.template Get<Indices>()) || ...);
		}

		static bool HasParametricType(const ::Verse::TNativeTuple<ElementTypes...>& Tuple)
		{
			return HasParametricTypeImpl(Tuple, std::index_sequence_for<ElementTypes...>{});
		}
	};
} // namespace _Verse_Private___

#define V_VALIDATE_MARSHALLED_PARAM(ParamName) \
	if constexpr (::_Verse_Private___::TCastableNativeTypeValidator<std::decay_t<decltype(ParamName)>>::bNeedsValidation) \
	{ \
		if (UNLIKELY(::_Verse_Private___::TCastableNativeTypeValidator<std::decay_t<decltype(ParamName)>>::HasParametricType(ParamName))) \
		{ \
			RAISE_VERSE_RUNTIME_ERROR(::Verse::ERuntimeDiagnostic::ErrRuntime_GeneratedNativeInternal, TEXT("Attempted to pass a parametric type as a castable type parameter.")); \
			P_FINISH; \
			return; \
		} \
	}

#define V_MARSHAL_PARAM_TYPED(ParamName, CppType) \
	CppType& ParamName = *reinterpret_cast<CppType*>(V_PARAM + static_cast<const FProperty*>(V_CURRENT_FIELD)->GetOffset_ForUFunction()); \
	V_CURRENT_FIELD = V_CURRENT_FIELD->Next; \
	V_VALIDATE_MARSHALLED_PARAM(ParamName)

/// @see P_GET_UBOOL
#define V_MARSHAL_PARAM_BOOL(ParamName) \
	uint32 ParamName##32 = 0; \
	static_cast<const FProperty*>(V_CURRENT_FIELD)->CopyCompleteValue(&ParamName##32, V_PARAM + static_cast<const FProperty*>(V_CURRENT_FIELD)->GetOffset_ForUFunction()); \
	bool ParamName = !!ParamName##32; \
	V_CURRENT_FIELD = V_CURRENT_FIELD->Next;

#define V_MARSHAL_PARAM_ANY(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, FVerseValue)
#define V_MARSHAL_PARAM_INT(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, int64)
#define V_MARSHAL_PARAM_FLOAT(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, double)
#define V_MARSHAL_PARAM_STRING(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, verse::string)
// NOTE: This is slightly different than new VM which has TNonNullPtr<ObjectType>
#define V_MARSHAL_PARAM_TASK(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, FVerseTask)
#define V_MARSHAL_PARAM_OBJECT(ObjectType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, ObjectType*)
#define V_MARSHAL_PARAM_STRUCT(StructType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, StructType)
#define V_MARSHAL_PARAM_TUPLE(TupleType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TupleType))
#define V_MARSHAL_PARAM_CHAR8(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, verse::char8)
#define V_MARSHAL_PARAM_CHAR32(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, verse::char32)
#define V_MARSHAL_PARAM_ENUM(EnumType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, EnumType)
#define V_MARSHAL_PARAM_ARRAY(ElementType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TArray<ElementType>))
#define V_MARSHAL_PARAM_MAP(KeyType, ValueType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TMap<KeyType, ValueType>))
#define V_MARSHAL_PARAM_OPTION(ValueType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TOptional<ValueType>))
#define V_MARSHAL_PARAM_TYPE(TypeType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, TypeType)
#define V_MARSHAL_PARAM_INTERFACE(InterfaceType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, TInterfaceInstance<InterfaceType>)
#define V_MARSHAL_PARAM_FUNCTION(Type, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TVerseFunction<Type>))

#define V_MARSHAL_PARAM_NAMED(ValueType, ParamName) \
	ValueType& ParamName = reinterpret_cast<TOptional<ValueType>*>(V_PARAM + static_cast<const FProperty*>(V_CURRENT_FIELD)->GetOffset_ForUFunction())->GetValue(); \
	V_CURRENT_FIELD = V_CURRENT_FIELD->Next; \
	V_VALIDATE_MARSHALLED_PARAM(ParamName)

#define V_MARSHALLING_PARAM_BEGIN \
	const _Verse_Private___::FCons<const FField*>* V_FIELD_LIST = nullptr; \
	const FProperty* V_PARAM_PROPERTY = static_cast<const FProperty*>(Stack.CurrentNativeFunction->ChildProperties); \
	const int32 _Verse_Private___Size = V_PARAM_PROPERTY->GetSize(); \
	const int32 _Verse_Private___MinAlignment = V_PARAM_PROPERTY->GetMinAlignment(); \
	V_ASSERTF(0 != _Verse_Private___Size, TEXT("Param had zero size!")); \
	V_ASSERTF(0 != _Verse_Private___MinAlignment, TEXT("Param had zero alignment!")); \
	char* V_PARAM = static_cast<char*>(FMemory_Alloca_Aligned(_Verse_Private___Size, _Verse_Private___MinAlignment)); \
	_Verse_Private___::FPropertyGuard _Verse_Private___Guard(V_PARAM_PROPERTY, V_PARAM); \
	Stack.StepCompiledIn<FProperty>(V_PARAM); \
	const FField* V_CURRENT_FIELD = V_PARAM_PROPERTY;

#define V_MARSHAL_TUPLE_BEGIN \
	_Verse_Private___::FPush V_CONCAT(_Verse_Private___Push, __COUNTER__){V_CURRENT_FIELD, V_FIELD_LIST}; \
	V_PARAM += static_cast<const FProperty*>(V_CURRENT_FIELD)->GetOffset_ForUFunction(); \
	V_CURRENT_FIELD = static_cast<const FStructProperty*>(V_CURRENT_FIELD)->Struct->ChildProperties;

#define V_MARSHAL_TUPLE_END \
	V_CURRENT_FIELD = V_FIELD_LIST->Head->Next; \
	V_PARAM -= static_cast<const FProperty*>(V_FIELD_LIST->Head)->GetOffset_ForUFunction(); \
	_Verse_Private___::Pop(V_FIELD_LIST);

#define V_MARSHAL_PARAM_INSTANCING_GRAPH \
	FObjectInstancingGraph* V_INSTANCING_GRAPH; \
	Stack.StepCompiledIn<_Verse_Private___::FObjectInstancingGraphProperty>(std::addressof(V_INSTANCING_GRAPH));

#define V_MARSHAL_PARAM_CURRENTLY_INSTANTIATED_OBJECT(Class) \
	Class V_CURRENTLY_INSTANTIATED_OBJECT{EDefaultConstructNonNullPtr::UnsafeDoNotUse}; \
	Stack.StepCompiledIn<FObjectPropertyBase>(std::addressof(V_CURRENTLY_INSTANTIATED_OBJECT));

#define V_ADD_PROPERTY_TO_SUBOBJECT_EXCLUSION_LIST(Class, PropertyName, CrcPropertyName) \
	_Verse_Private___::FInteropUtils::AddPropertyToSubobjectExclusionList(V_INSTANCING_GRAPH, Class::StaticClass(), TEXT(PropertyName), TEXT(CrcPropertyName));

#define V_MARSHALLING_END \
	P_FINISH

#define V_NATIVE_BEGIN(ClassName, bAlwaysOpen, NativeReturnType)        { using VThisClass = ClassName; NativeReturnType* __NativeReturnValue = static_cast<NativeReturnType*>(RESULT_PARAM);
#define V_THIS_CLASS                                       VThisClass
#define V_THIS                                             P_THIS_CAST(VThisClass)
#define V_NATIVE_END(bAlwaysOpen)                          }

#else // !WITH_VERSE_BPVM

#define V_FUNCTION_NAME_AND_ARGS(FullName)                       FullName(::Verse::FRunningContext __Context, ::Verse::VValue __Self, TArrayView<::Verse::VValue> __Arguments)
#define V_DECLARE_FUNCTION(FullName)                             AUTORTFM_DISABLE static ::Verse::FNativeCallResult V_FUNCTION_NAME_AND_ARGS(FullName)
#define V_DEFINE_FUNCTION(ClassName, FullName)                   ::Verse::FNativeCallResult ClassName::V_FUNCTION_NAME_AND_ARGS(FullName)

#define V_DECLARE_EXEC(MangledFunctionName)                      V_DECLARE_FUNCTION(V_EXEC_NAME(MangledFunctionName))
#define V_DECLARE_EXEC_SUSPENDS(MangledFunctionName)             V_DECLARE_FUNCTION(V_EXEC_NAME(MangledFunctionName))
#define V_DECLARE_EXEC_NOROLLBACK(MangledFunctionName)           V_DECLARE_FUNCTION(V_EXEC_NAME(MangledFunctionName))
#define V_DEFINE_EXEC(ClassName, MangledFunctionName)            V_DEFINE_FUNCTION(ClassName, V_EXEC_NAME(MangledFunctionName))
#define V_DEFINE_EXEC_SUSPENDS(ClassName, MangledFunctionName)   V_DEFINE_FUNCTION(ClassName, V_EXEC_NAME(MangledFunctionName))
#define V_DEFINE_EXEC_NOROLLBACK(ClassName, MangledFunctionName) V_DEFINE_FUNCTION(ClassName, V_EXEC_NAME(MangledFunctionName))

#define V_DECLARE_IMPL(Function, Predicate)                      template <typename _Verse_Private___This> AUTORTFM_DISABLE static typename TEnableIf<Predicate, ::Verse::FNativeCallResult>::Type V_FUNCTION_NAME_AND_ARGS(V_IMPL_NAME(Function))
#define V_CALL_IMPL(ClassName, Function)                         return V_IMPL_NAME(Function)<ClassName>(__Context, __Self, __Arguments)

#define V_DECLARE_IMPL_NO_PRED(Function)                         V_DECLARE_FUNCTION(V_IMPL_NAME(Function))
#define V_DEFINE_IMPL_NO_PRED(ClassName, Function)               V_DEFINE_FUNCTION(ClassName, V_IMPL_NAME(Function))
#define V_CALL_IMPL_NO_PRED(Function)                            return V_IMPL_NAME(Function)(__Context, __Self, __Arguments)

#define V_CURRENT_ARGUMENT _Verse_Private___CurrentArgument

#define V_MARSHALLING_PARAM_BEGIN \
	const ::Verse::VValue* V_CURRENT_ARGUMENT = __Arguments.GetData();

#define V_MARSHALLING_END

// In the VerseVM interpreter, argument tuples are unboxed before calling
// so there's no special marshalling code needed to handle a tuple-based invocation
#define V_MARSHAL_TUPLE_BEGIN
#define V_MARSHAL_TUPLE_END

#define V_REQUIRE_CONCRETE_EFFECT_TOKEN \
	{ \
		using ::Verse::VValue; \
		V_REQUIRE_CONCRETE(__Context.NativeFrame()->EffectToken.Follow()); \
		V_DIE_UNLESS(__Context.NativeFrame()->IsCurrent(__Context)); \
	}

#define V_BUMP_NATIVE_WRITE_EPOCH \
	__Context.BumpWriteEpoch();

#define V_MARSHAL_PARAM_INSTANCING_GRAPH \
	V_DIE("Native constructors are not yet supported for VerseVM");
#define V_MARSHAL_PARAM_CURRENTLY_INSTANTIATED_OBJECT(Class) \
	Class V_CURRENTLY_INSTANTIATED_OBJECT{EDefaultConstructNonNullPtr::UnsafeDoNotUse}; \
	V_DIE("Native constructors are not yet supported for VerseVM");

#define V_MARSHAL_PARAM_TYPED(ParamName, CppType) \
	::Verse::TFromVValue<CppType> _Verse_Private___##ParamName; \
	const ::Verse::FOpResult _Verse_Private___OpResult_##ParamName = ::Verse::FNativeConverter::FromVValue(__Context, *V_CURRENT_ARGUMENT, _Verse_Private___##ParamName); \
	if (!_Verse_Private___OpResult_##ParamName.IsReturn()) return _Verse_Private___OpResult_##ParamName; \
	decltype(auto) ParamName = _Verse_Private___##ParamName.GetValue(); /* decltype(auto) deduces `const my_struct&` for TIsNativeStruct types. */ \
	++V_CURRENT_ARGUMENT;

#define V_MARSHAL_PARAM_ANY(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, FVerseValue)
#define V_MARSHAL_PARAM_BOOL(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, bool)
#define V_MARSHAL_PARAM_INT(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, int64)
#define V_MARSHAL_PARAM_FLOAT(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, double)
#define V_MARSHAL_PARAM_STRING(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, verse::string)
#define V_MARSHAL_PARAM_TASK(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, FVerseTask)
#define V_MARSHAL_PARAM_OBJECT(ObjectType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, TNonNullPtr<ObjectType>)
#define V_MARSHAL_PARAM_STRUCT(StructType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, StructType)
#define V_MARSHAL_PARAM_TUPLE(TupleType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TupleType))
#define V_MARSHAL_PARAM_CHAR8(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, verse::char8)
#define V_MARSHAL_PARAM_CHAR32(ParamName) V_MARSHAL_PARAM_TYPED(ParamName, verse::char32)
#define V_MARSHAL_PARAM_ENUM(EnumType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, EnumType)
#define V_MARSHAL_PARAM_ARRAY(ElementType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TArray<ElementType>))
#define V_MARSHAL_PARAM_MAP(KeyType, ValueType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TMap<KeyType, ValueType>))
#define V_MARSHAL_PARAM_OPTION(ValueType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TOptional<ValueType>))
#define V_MARSHAL_PARAM_TYPE(TypeType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, TypeType)
#define V_MARSHAL_PARAM_INTERFACE(InterfaceType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, TInterfaceInstance<InterfaceType>)
#define V_MARSHAL_PARAM_FUNCTION(Type, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, V_COMMA_SEPARATED(TVerseFunction<Type>))
#define V_MARSHAL_PARAM_NAMED(ValueType, ParamName) V_MARSHAL_PARAM_TYPED(ParamName, ValueType)

#define V_NATIVE_BEGIN(ClassName, bAlwaysOpen, NativeReturnType) \
	::Verse::FOpResult __ReturnValue{::Verse::FOpResult::Error}; \
	auto __Impl = [&] AUTORTFM_ENABLE_IF(!bAlwaysOpen) \
	{ \
		using __VThisClass = ClassName; \
		FVerseResult __ControlFlow{FVerseResult::Return}; \
		::Verse::TToVValue<NativeReturnType> __NativeReturnValue;

#define V_THIS_CLASS __VThisClass

#define V_THIS ((__VThisClass*)__Self.AsUObject())

#define V_NATIVE_END(bAlwaysOpen) \
		AutoRTFM::Open<AutoRTFM::EOpenFlags::CallableFromNonEnabled>([&] \
		{ \
			if (__Context.IsUnwinding()) \
			{ \
				__ReturnValue = {::Verse::FOpResult::Error}; \
				return; \
			} \
			if (__ControlFlow.Kind == FVerseResult::Return) \
			{ \
				if (__NativeReturnValue.Value.IsSet()) \
				{ \
					__ReturnValue = {::Verse::FOpResult::Return, ::Verse::FNativeConverter::ToVValue(__Context, MoveTemp(__NativeReturnValue.Value.GetValue()))}; \
				} \
				else \
				{ \
					__ReturnValue = {::Verse::FOpResult::Fail}; \
				} \
			} \
			else \
			{ \
				if (__ControlFlow.Kind == FVerseResult::Resume) \
				{ \
					__ReturnValue = {::Verse::FOpResult::Return, __ControlFlow.Value}; \
				} \
				else if (__ControlFlow.Kind == FVerseResult::Yield) \
				{ \
					__ReturnValue = {::Verse::FOpResult::Yield}; \
				} \
			} \
		}); \
	}; \
	V_CONCAT(_V_NATIVE_CALL_IMPL_, bAlwaysOpen) \
	return __ReturnValue;

// Both UHT and VNI pass a literal true or false for bAlwaysOpen. Dispatch in the preprocessor because
// outside a template even a discarded if constexpr branch instantiates AutoRTFM::Close with a disabled lambda.
#define _V_NATIVE_CALL_IMPL_true \
	{ \
		__Impl(); \
		/* Raising a Verse runtime error aborts all transactions; report Error regardless of __ReturnValue. */ \
		if (__Context.IsUnwinding()) \
		{ \
			return {::Verse::FOpResult::Error}; \
		} \
	}

#define _V_NATIVE_CALL_IMPL_false \
	{ \
		::Verse::FOpResult __CloseResult = __Context.Close(__Impl); \
		if (!__CloseResult.IsReturn()) \
		{ \
			return {__CloseResult}; \
		} \
	}

#endif // WITH_VERSE_BPVM

/* Verse function reporting for analytics */ 
#define V_CHECK_REPORT_FUNCTION_CVAR FVerseFunctionReport::CheckFunctionReportCVar()
#define V_REPORT_FUNCTION_CALL(FuncNameString, FuncQualifierString) \
    if(V_CHECK_REPORT_FUNCTION_CVAR) \
    { \
        static FName FuncName = TEXT(FuncNameString); \
        static FName FuncQualifier = TEXT(FuncQualifierString); \
        FVerseFunctionReport::GetRuntime().ReportFunction(FuncName, FuncQualifier); \
    }

// *****************************************************************************
// Execution

#define _V_EXEC_CONTEXT_PARAM_NAME _Exec_Context___
#define V_EXEC_CONTEXT_PARAM verse::FExecutionContext _V_EXEC_CONTEXT_PARAM_NAME

#if WITH_VERSE_BPVM
#define V_SAFE_STATIC_CONTEXT()		Registrar::Registration->SafeContext(GetMutableDefault<ThisClass>())
#define V_SAFE_INTERFACE_CONTEXT()	Registrar::Registration->SafeContext(Self)
#else
#define V_SAFE_INTERFACE_CONTEXT()	Self
#endif

// *****************************************************************************
// Structure validation

namespace _Verse_Private___
{
	struct TFalseType 
	{ 
		enum { Value = false }; 
	};

	struct TTrueType 
	{ 
		enum { Value = true }; 
	};

	template <typename Typedef, typename Type>
	struct TIsExpectedType : TFalseType {};

	template <typename Type>
	struct TIsExpectedType<Type, Type> : TTrueType {};

	template <typename T, typename = void>
	struct TIsIsDefaultConstructable : TFalseType {};

	template<typename T>
	struct TIsIsDefaultConstructable<T, std::void_t<decltype(T())>> : TTrueType {};

	template <typename T>
	struct TIsInteropStruct
	{
		static constexpr bool Value = false;
	};
} // namespace _Verse_Private___

// Interop structs store UObject references in plain TNonNullPtr fields, so the implicit copy assignment that
// TCppStructOps::Copy runs writes those pointers without the TObjectPtr garbage collector barrier. The native copy
// has to stay (interop structs can carry C++-only members that have no FProperty), so ask CopyScriptStruct to apply
// the barrier to the copied references afterwards instead.
template <typename CppStruct>
	requires (::_Verse_Private___::TIsInteropStruct<CppStruct>::Value)
struct TStructOpsTypeTraits<CppStruct> : TStructOpsTypeTraitsBase2<CppStruct>
{
	enum
	{
		WithCopyGCBarrier = true
	};
};

#define V_DECLARE_HAS_METHOD(FunctionName, MangledFunctionName, FunctionPointerType) \
	template<class C> struct THasFunction_##MangledFunctionName \
	{ \
		template <typename T> static uint8_t Test(...); \
		template <typename T> static uint8_t TestConst(...); \
		template <typename T, typename = decltype(static_cast<FunctionPointerType>(&T::FunctionName))> static uint16_t Test(T*); \
		template <typename T, typename = decltype(static_cast<FunctionPointerType const>(&T::FunctionName))> static uint16_t TestConst(T*); \
		enum { Value = (sizeof(Test<C>(0)) != sizeof(TestConst<C>(0))) }; \
	};

#define V_DECLARE_HAS_DECIDES_METHOD(FunctionName, MangledFunctionName, FunctionPointerType, DecidesFunctionPointerType) \
	template<class C> struct THasFunction_##MangledFunctionName \
	{ \
		template <typename T> static uint8_t Test(...); \
		template <typename T> static uint8_t TestConst(...); \
		template <typename T> static uint8_t TestDecides(...); \
		template <typename T> static uint8_t TestDecidesConst(...); \
		template <typename T, typename = decltype(static_cast<FunctionPointerType>(&T::FunctionName))> static uint16_t Test(T*); \
		template <typename T, typename = decltype(static_cast<FunctionPointerType const>(&T::FunctionName))> static uint16_t TestConst(T*); \
		template <typename T, typename = decltype(static_cast<DecidesFunctionPointerType>(&T::FunctionName))> static uint16_t TestDecides(T*); \
		template <typename T, typename = decltype(static_cast<DecidesFunctionPointerType const>(&T::FunctionName))> static uint16_t TestDecidesConst(T*); \
		enum { CountWithoutDecides = (sizeof(Test<C>(0)) == sizeof(uint16_t)) + (sizeof(TestConst<C>(0)) == sizeof(uint16_t)) }; \
		enum { CountWithDecides = (sizeof(TestDecides<C>(0)) == sizeof(uint16_t)) + (sizeof(TestDecidesConst<C>(0)) == sizeof(uint16_t)) }; \
		enum { Value = (CountWithoutDecides + CountWithDecides == 1) }; \
		enum { HasDecidesContext = (Value && CountWithDecides == 1) }; \
	};

#define V_HAS_METHOD(ClassName, MangledFunctionName) THasFunction_##MangledFunctionName<ClassName>::Value
#define V_HAS_METHOD_DECIDES_CONTEXT(ClassName, MangledFunctionName) THasFunction_##MangledFunctionName<ClassName>::HasDecidesContext
#define V_STATIC_ASSERT_HAS_METHOD(ClassName, MangledFunctionName, DeclString)    static_assert(V_HAS_METHOD(ClassName, MangledFunctionName), #ClassName " is missing the following method declaration: " DeclString ";")

#define V_DECLARE_HAS_DATA(DataName, MangledDataName, DataType) \
	template<class C> struct THasData_##DataName \
	{ \
		template <typename T> static uint8_t Test(...); \
		template <typename T, typename = typename TEnableIf<std::is_same_v<decltype(T::MangledDataName), DataType>>::Type> static uint16_t Test(T*); \
		enum { Value = sizeof(Test<C>(0)) - 1 }; \
	};

#define V_HAS_DATA(ClassName, DataName) THasData_##DataName<ClassName>::Value
#define V_STATIC_ASSERT_HAS_DATA(ClassName, DataName, DeclString) static_assert(V_HAS_DATA(ClassName, DataName), #ClassName " is missing the following data member declaration: " DeclString ";")

#define V_VALIDATE_STRUCT(VStructName) \
	private: \
		bool Validate() \
		{ \
			using namespace _Verse_Private___; \
			using ThisType = std::remove_reference_t<decltype(*this)>; \
			\
			static_assert(std::is_class_v<ThisType>, "It's expected that this block of code be placed inside a struct."); \
			static_assert(TIsExpectedType<ThisType, struct VStructName>::Value, "It's expected that the implementing struct be named `" #VStructName "`"); \
			static_assert(TIsIsDefaultConstructable<ThisType>::Value, "It's expected that the implementing struct defines a default constructor."); \
			return ensureAlways(bDeferredCppStructOps) && ensureAlways(Registrar::bRegistered); \
		}

#define V_VALIDATE_CLASS(VClassName, SuperVName) \
	private: \
		bool Validate() \
		{ \
			using namespace _Verse_Private___; \
			using ThisType = std::remove_reference_t<decltype(*this)>; \
			\
			static_assert(std::is_class_v<ThisType>, "It's expected that this block of code be placed inside a class."); \
			static_assert(TIsExpectedType<ThisType, class VClassName>::Value, "It's expected that the implementing class be named `" #VClassName "`"); \
			static_assert(UE::CPointerConvertibleTo<ThisType, SuperVName>, "It's expected that the implementing class is a sub-class of `" #SuperVName "`"); \
			static_assert(TIsIsDefaultConstructable<ThisType>::Value, "It's expected that the implementing class defines a default constructor."); \
			return ensureAlways(Registrar::bRegistered); \
		} \

#define V_THISCLASS_STRUCT(VStructName) \
	private: \
		typedef VStructName ThisClass;

#define V_THISCLASS_CLASS(VClassName, SuperVName) \
	private: \
		typedef VClassName ThisClass; \
		typedef SuperVName Super;

#define V_DECLARE_INTERFACE(VInterfaceName, InterfaceNameString) \
	public: \
	using StaticClassType = VInterfaceName; \
	private: \
	using ThisClass = VInterfaceName; \
	V_BINDING_FUNC() \
	{ \
		if (!V_VALIDATE_CLASS_BINDING()) { \
			return false; \
		} \
		V_BIND_INTERFACE(InterfaceNameString); \
		return true; \
	} \
	V_DEFINE_AUTOBINDING_REGISTRAR(); \
	bool Validate() \
	{ \
		return ensureAlways(Registrar::bRegistered); \
	}

// *****************************************************************************
// API definition

#define V_STATICCLASS_API() \
	public: \
		static UClass* StaticClass() \
		{ \
			UClass* BoundClass = Registrar::Registration->GetBoundClass(); \
			return BoundClass ? BoundClass : UObject::StaticClass(); \
		}

#define V_UOBJECT_API() \
	V_STATICCLASS_API() \
	private: \
		static void __DefaultConstructor(const FObjectInitializer& X) \
		{ \
			new((EInternal*)X.GetObj())ThisClass; \
		} \
		friend void ::InternalConstructor<ThisClass>(const FObjectInitializer& X);

#define V_UOBJECT_BLOCK_CUSTOM_SERIALIZATION() \
	public: \
		virtual void Serialize(class FArchive& Ar) override final \
		{ \
			Super::Serialize(Ar);	 \
		} \
		virtual void Serialize(FStructuredArchiveRecord Record) override final \
		{ \
			Super::Serialize(Record); \
		}

// *****************************************************************************
// DEF/IMPL API definition

#define V_VALIDATE_CLASS_DEF(ApiMacro)	\
	private:							\
		ApiMacro bool Validate();

#define V_VALIDATE_CLASS_IMPL(VClassName, SuperVName)				\
	bool VClassName::Validate()										\
	{																\
		using namespace _Verse_Private___;							\
		using ThisType = std::remove_reference_t<decltype(*this)>;	\
																	\
		static_assert(std::is_class_v<ThisType>, "It's expected that this block of code be placed inside a class."); \
		static_assert(TIsExpectedType<ThisType, class VClassName>::Value, "It's expected that the implementing class be named `" #VClassName "`"); \
		static_assert(UE::CPointerConvertibleTo<ThisType, SuperVName>, "It's expected that the implementing class is a sub-class of `" #SuperVName "`"); \
		static_assert(TIsIsDefaultConstructable<ThisType>::Value, "It's expected that the implementing class defines a default constructor."); \
		static_assert(std::is_same_v<decltype(&VClassName::PostInitProperties), decltype(&SuperVName::PostInitProperties)>, \
			"\n Verse classes are forbidden from overriding PostInitProperties; the Verse constructor runs " \
			"\n afterwards. Instead, you can add a block constructor into your Verse class which invokes a " \
			"\n native function. For example:                                                              " \
			"\n                                                                                            " \
			"\n my_verse_class<native> := class(my_superclass):                                            " \
			"\n     OnMyVerseClassConstructed<private><native>()<transacts>:void                           " \
			"\n     block:  # automatically runs as part of Verse construction                             " \
			"\n         OnMyVerseClassConstructed()                                                        " \
			"\n                                                                                            "); \
		return ensureAlways(Registrar::bRegistered);				\
	}

#define V_UOBJECT_API_DEF(ApiMacro)													\
	public:																			\
		ApiMacro static UClass* StaticClass();										\
	private:																		\
		ApiMacro static void __DefaultConstructor(const FObjectInitializer& X);		\
		friend void ::InternalConstructor<ThisClass>(const FObjectInitializer& X);	\
		friend struct ::UE::CoreUObject::Private::FSerializerClassTraits;

#define V_UOBJECT_API_IMPL(VClassName)									\
	UClass* VClassName::StaticClass()									\
	{																	\
		UClass* BoundClass = Registrar::Registration->GetBoundClass();	\
		return BoundClass ? BoundClass : UObject::StaticClass();		\
	}																	\
	void VClassName::__DefaultConstructor(const FObjectInitializer& X)	\
	{																	\
		new(reinterpret_cast<EInternal*>(X.GetObj()))VClassName;		\
	}

#define V_UOBJECT_BLOCK_CUSTOM_SERIALIZATION_DEF(ApiMacro)					\
	public:																	\
		ApiMacro virtual void Serialize(class FArchive& Ar) override final;	\
		ApiMacro virtual void Serialize(FStructuredArchiveRecord Record) override final;

#define V_UOBJECT_BLOCK_CUSTOM_SERIALIZATION_IMPL(VClassName)	\
	void VClassName::Serialize(class FArchive& Ar)				\
	{															\
		Super::Serialize(Ar);									\
	}															\
	void VClassName::Serialize(FStructuredArchiveRecord Record)	\
	{															\
		Super::Serialize(Record);								\
	}

// *****************************************************************************
// C++ module registration

#define V_DEFINE_CPP_MODULE_REGISTRAR(StaticPrefix, CppModuleName, InName, InPublicName, InVersePath, InVerseScope, InVerseDirectoryPath, InDependencies, InNumDependencies, DebugReferencesToAllDefinitions, bInEnableVNI) \
	extern const FVniPackageDesc V_CPP_MODULE_PACKAGEDESC_NAME(StaticPrefix, CppModuleName); \
	const FVniPackageDesc V_CPP_MODULE_PACKAGEDESC_NAME(StaticPrefix, CppModuleName) { \
		.Name = InName, \
		.PublicName = InPublicName, \
		.VersePath = InVersePath, \
		.VerseScope = InVerseScope, \
		.VerseDirectoryPath = InVerseDirectoryPath, \
		.Dependencies = InDependencies, \
		.NumDependencies = InNumDependencies, \
		.bEnableVNI = bInEnableVNI, \
	}; \
	const ::_Verse_Private___::FVniPackageAutoRegistrar V_CPP_MODULE_REGISTRAR_NAME(StaticPrefix, CppModuleName) (&V_CPP_MODULE_PACKAGEDESC_NAME(StaticPrefix, CppModuleName), DebugReferencesToAllDefinitions);

// *****************************************************************************
// Utility macro for providing specializations of CountOfEnum and TRuntimeTypeTraits

#if WITH_VERSE_BPVM

#define V_DEFINE_ENUM(APIMacro, CppName, UEnumNameString, EnumerationCount) \
	V_DECLARE_AUTOBINDING_REGISTRAR(CppName, APIMacro); \
	namespace _V_AUTO_REGISTER_NAMESPACE_NAME::CppName \
	{ \
		APIMacro bool _V_ENUM_BINDING_FUNC_NAME(UField*, const TSharedRef<ISolarisRuntime>&); \
		struct _V_BindAccess___ \
		{ \
			static ::_Verse_Private___::BindingFuncPtr Get() { return &_V_ENUM_BINDING_FUNC_NAME; } \
		}; \
		using Registrar = ::_Verse_Private___::TBindingAutoRegistrar<::CppName, _V_BindAccess___>; \
	} \
	template<> inline UEnum* StaticEnum<::CppName>() \
	{ \
		return _V_AUTO_REGISTER_NAMESPACE_NAME::CppName::Registrar::Registration->GetBoundEnum(); \
	} \
	template<> class Vni::CountOfEnum<::CppName> \
	{ \
	public: \
		static constexpr size_t Count = EnumerationCount; \
	}; \
	template<> struct UE::Verse::TRuntimeTypeTraits<::CppName> \
	{ \
		static FRuntimeType& GetType() \
		{ \
			return FRuntimeTypeEnum::Get(StaticEnum<::CppName>()); \
		} \
	};

#define V_IMPLEMENT_ENUM(CppModuleName, CppName, VEnumNameString, UEnumNameString) \
	namespace _V_AUTO_REGISTER_NAMESPACE_NAME::CppName \
	{ \
		bool _V_ENUM_BINDING_FUNC_NAME(UField* _V_BINDING_ENUM_PARAM, const TSharedRef<ISolarisRuntime>& _V_BINDING_RUNTIME_PARAM) \
		{ \
			::_Verse_Private___::FInteropUtils::BindUEnum<::CppName>(CastChecked<UVerseEnum>(_V_BINDING_ENUM_PARAM), _V_BINDING_RUNTIME_PARAM, *Registrar::Registration); \
			return true; \
		} \
	} \
	V_IMPLEMENT_AUTOBINDING_REGISTRAR(CppModuleName, CppName, TEXT(VEnumNameString), UEnumNameString) \
	namespace _V_AUTO_REGISTER_NAMESPACE_NAME::CppName \
	{ \
		void Dummy() \
		{ \
			ensureAlways(Registrar::bRegistered); \
		} \
	}

#define V_DECLARE_IMPORTED_ENUM(APIMacro, CppName)
#define V_DEFINE_IMPORTED_ENUM(APIMacro, VersePackageName, VersePath, CppName)

#else // WITH_VERSE_BPVM

#define V_DECLARE_ENUM_RUNTIME_TRAITS(APIMacro, CppName) \
	template<> APIMacro ::Verse::VEnumeration& ::Verse::StaticVEnumeration<::CppName>()

#define V_DEFINE_ENUM_RUNTIME_TRAITS(APIMacro, VersePackageName, DecoratedName, CppName) \
	template<> APIMacro ::Verse::VEnumeration& ::Verse::StaticVEnumeration<::CppName>() \
	{ \
		return ::_Verse_Private___::FInteropUtils::FindDefinition(FUtf8StringView(VersePackageName), FUtf8StringView(DecoratedName)).StaticCast<::Verse::VEnumeration>(); \
	}

#define V_DEFINE_ENUM(APIMacro, CppName, UEnumNameString, EnumerationCount) \
	V_DECLARE_ENUM_RUNTIME_TRAITS(APIMacro, CppName); \
	template<> APIMacro UEnum* StaticEnum<::CppName>()

#define V_IMPLEMENT_ENUM(CppModuleName, CppName, VEnumNameString, UEnumNameString) \
	V_DEFINE_ENUM_RUNTIME_TRAITS(, VNI_PACKAGE, "(" VNI_MODULE ":)" VEnumNameString, CppName); \
	template<> UEnum* StaticEnum<::CppName>() \
	{ \
		return ::Verse::StaticVEnumeration<::CppName>().GetUETypeChecked<UEnum>(); \
	}

#define V_DECLARE_IMPORTED_ENUM(APIMacro, CppName) \
	V_DECLARE_ENUM_RUNTIME_TRAITS(APIMacro, CppName)

#define V_DEFINE_IMPORTED_ENUM(APIMacro, VersePackageName, DecoratedName, CppName) \
	V_DEFINE_ENUM_RUNTIME_TRAITS(APIMacro, VersePackageName, DecoratedName, CppName)

#endif // WITH_VERSE_BPVM

#if WITH_EDITOR

//Create verse property event variables
#define V_DEFINE_EDIT_PROPERTY(Base, Property) \
	const FName UEName_##Property = ::Verse::Names::VersePropToUEFName(TEXT(#Property)); \
	FProperty* Property_##Property = Base->GetClass()->FindPropertyByName(UEName_##Property); \
	ensureMsgf(Property_##Property, TEXT("Failed to find the verse property %s. Was it renamed?"), TEXT(#Property));

//Find the property by name/crc and call pre edit change
#define V_CALL_PRE_EDIT_CHANGE(OwnerEntity, Base, Property) \
	if (ensure(OwnerEntity) && Property_##Property) \
	{ \
		check(!OwnerEntity->HasAnyFlags(RF_ArchetypeObject | RF_ClassDefaultObject)); \
		TWeakObjectPtr<UObject> WeakBase = Base; \
		OwnerEntity->RunOrPendOperation([Property_##Property, WeakBase](TNotNull<verse::entity*>, const bool bRanImmediately) \
		{ \
			if (WeakBase.IsValid()) \
			{ \
				FEditPropertyChain PropertyChain; \
				PropertyChain.AddTail(Property_##Property); \
				bRanImmediately ? WeakBase->PreEditChange(PropertyChain) : WeakBase->UObject::PreEditChange(PropertyChain); \
			} \
		}); \
	}

//Call post edit change
#define V_CALL_POST_EDIT_CHANGE(OwnerEntity, Base, Property) \
	if (ensure(OwnerEntity) && Property_##Property) \
	{ \
		check(!OwnerEntity->HasAnyFlags(RF_ArchetypeObject | RF_ClassDefaultObject)); \
		TWeakObjectPtr<UObject> WeakBase = Base; \
		OwnerEntity->RunOrPendOperation([Property_##Property, WeakBase](TNotNull<verse::entity*>, const bool bRanImmediately) \
		{ \
			if (WeakBase.IsValid()) \
			{ \
				FEditPropertyChain PropertyChain; \
				PropertyChain.AddTail(Property_##Property); \
				FPropertyChangedEvent PropertyChangedEvent(Property_##Property, EPropertyChangeType::ValueSet); \
				FPropertyChangedChainEvent PropertyChangedChainEvent(PropertyChain, PropertyChangedEvent); \
				bRanImmediately ? WeakBase->PostEditChangeChainProperty(PropertyChangedChainEvent) : WeakBase->UObject::PostEditChangeChainProperty(PropertyChangedChainEvent); \
			} \
		}); \
	}

#endif //WITH_EDITOR
