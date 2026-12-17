// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MetasoundDataTypeGetTraits.h"
#include "Concepts/DerivedFrom.h"
#include "Misc/TransactionallySafeRWLock.h"

#include <type_traits>

namespace Metasound
{
	class FOperatorSettings;

	template<typename T>
	struct TPolymorphicTraits
	{
		static constexpr bool bIsPolymorphic = false;
		static constexpr bool bIsAbstract = false;
		using BaseType = void;
	};

	struct FPolyTypeInfo
	{
		FName TypeName = NAME_None;
		FName BaseTypeName = NAME_None;
		bool bIsPolymorphic = false;
	};

	template<typename DataType>
	concept CIsPolymorphic = TPolymorphicTraits<DataType>::bIsPolymorphic;

	template<typename DataType>
	concept CIsNotPolymorphic = !TPolymorphicTraits<DataType>::bIsPolymorphic;

	template<typename DataType>
	concept CIsPolymorphicAndAbstract = TPolymorphicTraits<DataType>::bIsPolymorphic && TPolymorphicTraits<DataType>::bIsAbstract;

	// Declared with DECLARE_METASOUND_ABSTRACT_POLY_TYPE.
	template<typename DataType>
	concept CHasPolymorphicDefaultConcreteType = requires { typename TPolymorphicTraits<DataType>::DefaultConcreteType; };

	// Declared with DECLARE_METASOUND_ABSTRACT_POLY_TYPE_BY_NAME.
	template<typename DataType>
	concept CHasPolymorphicDefaultConcreteDataTypeName = requires { TPolymorphicTraits<DataType>::DefaultConcreteDataTypeName; };

	template<typename DataType, typename... ArgTypes>
	concept CHasFactoryFunction = requires(ArgTypes&&... Args)
	{
		{ DataType::CreateNew(Forward<ArgTypes>(Args)...) } -> UE::CDerivedFrom<TSharedRef<DataType>>;
	};

	// Checks if the Constructor is public and accessible (std::is_constructable does not do that).
	template <class DataType, class... ArgTypes>
	concept CHasPublicConstructor =
	requires(ArgTypes&&... Args)
	{
		requires std::is_constructible_v<DataType, ArgTypes...>;
		::new DataType(Forward<ArgTypes>(Args)...);
	};

	template<typename DataType>
	concept CHasFactoryFunctionWithSettings = CHasFactoryFunction<DataType, const FOperatorSettings&>;
	template<typename DataType, typename... ArgTypes>
	concept CHasFactoryFunctionWithSettingsAndArgs = CHasFactoryFunction<DataType, const FOperatorSettings&, ArgTypes...>;
	template<typename DataType, typename... ArgTypes>
	concept CHasFactoryFunctionWithArgs = CHasFactoryFunction<DataType, ArgTypes...>;
	template<typename DataType>
	concept CHasFactoryFunctionDefaultConstruction = CHasFactoryFunction<DataType>;

	template <typename T>
	concept CHasPolymorphicTypeGetter =
	requires(const T& t)
	{
		{ t.GetDataTypeName() } -> UE::CSameAs<const FName&>;
	};

	template <typename T>
	concept CHasPolymorphicTypeIdGetter =
	requires(const T& t)
	{
		{ t.GetDataTypeId() } -> UE::CSameAs<const void*>;
	};

	template <typename T>
	concept CHasPolymorphicTypeFunctions = CHasPolymorphicTypeIdGetter<T> && CHasPolymorphicTypeGetter<T>;

	class FPolyRegistry
	{
	public:
		UE_EXPERIMENTAL(5.7, "Metasound Polymorphism is still under development")
		METASOUNDGRAPHCORE_API static FPolyRegistry& Get();

		UE_EXPERIMENTAL(5.7, "Metasound Polymorphism is still under development")
		METASOUNDGRAPHCORE_API void Register(const FPolyTypeInfo& Info);

		/** Copies the entry out instead of lending a pointer into the map, which would outlive the
		 *  lock that made reading it safe.
		 */
		UE_EXPERIMENTAL(5.7, "Metasound Polymorphism is still under development")
		METASOUNDGRAPHCORE_API bool Find(const FName Type, FPolyTypeInfo& OutInfo) const;

		/** True when InDataType is InPotentialBase or descends from it. The whole ancestor walk
		 *  happens under one lock so a registration cannot land part way through it.
		 */
		UE_EXPERIMENTAL(5.7, "Metasound Polymorphism is still under development")
		METASOUNDGRAPHCORE_API bool IsChildOf(const FName InDataType, const FName InPotentialBase) const;

		UE_EXPERIMENTAL(5.7, "Metasound Polymorphism is still under development")
		METASOUNDGRAPHCORE_API void Unregister(const FPolyTypeInfo& Info);

		METASOUNDGRAPHCORE_API void GetAllRegisteredTypes(TArray<FPolyTypeInfo>& Out) const;

	private:
		/** The ancestor walk itself, for callers that already hold the lock. Register needs this:
		 *  the lock is not reentrant, so its cycle check cannot go back through IsChildOf.
		 */
		bool IsChildOfNoLock(const FName InDataType, const FName InPotentialBase) const;

		// Registration is not confined to startup: activating a GameFeature plugin registers data
		// types while graphs are already rendering on other threads.
		mutable FTransactionallySafeRWLock Lock;
		TMap<FName, FPolyTypeInfo> Map;
	};

	template <typename T>
	FName GetPolymorphicBaseDataTypeName()
	{
		using Base = typename TPolymorphicTraits<T>::BaseType;
		if constexpr (TPolymorphicTraits<T>::bIsPolymorphic && !std::is_void_v<Base>)
		{
			static_assert(!std::is_same_v<Base, T>, "Polymorphic BaseType must not equal T");
			return GetMetasoundDataTypeName<Base>();
		}
		else
		{
			return NAME_None;
		}
	}

	// The compile-time form of FPolyRegistry::IsChildOf, where a void BaseType ends the chain as NAME_None does there. Unlike IsChildOf,
	// T is not its own descendant, because a default concrete data type must be a different data type.
	template <typename T, typename TAncestor>
	constexpr bool IsPolymorphicDescendant()
	{
		using FBase = typename TPolymorphicTraits<T>::BaseType;
		if constexpr (std::is_void_v<FBase>)
		{
			return false;
		}
		else if constexpr (std::is_same_v<FBase, TAncestor>)
		{
			return true;
		}
		else
		{
			return IsPolymorphicDescendant<FBase, TAncestor>();
		}
	}

	// Fails to compile if T is abstract and names no default concrete data type, or names one that does not descend from T.
	template <typename T>
	consteval bool CheckPolymorphicDefaultConcreteType()
	{
		if constexpr (CIsPolymorphicAndAbstract<T>)
		{
			if constexpr (CHasPolymorphicDefaultConcreteType<T>)
			{
				using FDefault = typename TPolymorphicTraits<T>::DefaultConcreteType;
				static_assert(IsPolymorphicDescendant<FDefault, T>(), "An abstract polymorphic data type's default concrete data type must descend from it.");
				return CheckPolymorphicDefaultConcreteType<FDefault>();
			}
			else
			{
				static_assert(CHasPolymorphicDefaultConcreteDataTypeName<T>,
					"An abstract polymorphic data type must name its default concrete data type. Declare it with DECLARE_METASOUND_ABSTRACT_POLY_TYPE.");
				return true;
			}
		}
		else
		{
			return true;
		}
	}

	template <typename T>
	FName GetPolymorphicDefaultConcreteDataTypeName()
	{
		return NAME_None;
	}

	template <CHasPolymorphicDefaultConcreteType T>
	FName GetPolymorphicDefaultConcreteDataTypeName()
	{
		return GetMetasoundDataTypeName<typename TPolymorphicTraits<T>::DefaultConcreteType>();
	}

	template <CHasPolymorphicDefaultConcreteDataTypeName T>
	FName GetPolymorphicDefaultConcreteDataTypeName()
	{
		return FName(TPolymorphicTraits<T>::DefaultConcreteDataTypeName);
	}

	template <typename T>
	struct TPolyRegistrar
	{
		TPolyRegistrar()
		{
			static const FName ThisName = GetMetasoundDataTypeName<T>();
			FPolyTypeInfo Info;
			Info.TypeName = ThisName;
			Info.bIsPolymorphic = TPolymorphicTraits<T>::bIsPolymorphic;

			Info.BaseTypeName = GetPolymorphicBaseDataTypeName<T>();
			PRAGMA_DISABLE_INTERNAL_WARNINGS
			FPolyRegistry::Get().Register(Info);
			PRAGMA_ENABLE_INTERNAL_WARNINGS
		}
	};

	UE_EXPERIMENTAL(5.7, "Metasound Polymorphism is still under development")
	METASOUNDGRAPHCORE_API bool IsChildOfByName(const FName InDataType, const FName InPotentialBase);

	UE_EXPERIMENTAL(5.7, "Metasound Polymorphism is still under development")
	METASOUNDGRAPHCORE_API bool IsCastable(const FName InType, const FName InPotentialBase);


}

#define METASOUND_POLY_TYPE_TRAITS_BODY(TYPE, BASE, IS_ABSTRACT)\
		static constexpr bool bIsPolymorphic = true;\
		static constexpr bool bIsAbstract = IS_ABSTRACT || std::is_abstract_v<TYPE>;\
		using BaseType = BASE;\
		static_assert((CHasFactoryFunctionWithSettings<TYPE> && bIsAbstract && bIsPolymorphic) || !bIsAbstract, "Abstract Types Must Define a Factory Function 'CreateNew'"); \
		static_assert(CHasPolymorphicTypeFunctions<TYPE>);

// An abstract TYPE does not register. Declare it with DECLARE_METASOUND_ABSTRACT_POLY_TYPE.
#define DECLARE_METASOUND_POLY_TYPE(TYPE, BASE, IS_ABSTRACT)\
	template<>\
	struct Metasound::TPolymorphicTraits<TYPE>\
	{\
		METASOUND_POLY_TYPE_TRAITS_BODY(TYPE, BASE, IS_ABSTRACT)\
	};

// DEFAULT_TYPE is the data type a vertex takes when it is set to TYPE. It descends from TYPE and can be abstract too.
// Registering TYPE checks DEFAULT_TYPE, so declare DEFAULT_TYPE before TYPE registers.
#define DECLARE_METASOUND_ABSTRACT_POLY_TYPE(TYPE, BASE, DEFAULT_TYPE)\
	template<>\
	struct Metasound::TPolymorphicTraits<TYPE>\
	{\
		METASOUND_POLY_TYPE_TRAITS_BODY(TYPE, BASE, true)\
		using DefaultConcreteType = DEFAULT_TYPE;\
	};

// As DECLARE_METASOUND_ABSTRACT_POLY_TYPE, for a default data type with no C++ type. Only the registry can check it.
#define DECLARE_METASOUND_ABSTRACT_POLY_TYPE_BY_NAME(TYPE, BASE, DEFAULT_DATA_TYPE_NAME)\
	template<>\
	struct Metasound::TPolymorphicTraits<TYPE>\
	{\
		METASOUND_POLY_TYPE_TRAITS_BODY(TYPE, BASE, true)\
		static constexpr const TCHAR* DefaultConcreteDataTypeName = DEFAULT_DATA_TYPE_NAME;\
	};

#define REGISTER_METASOUND_POLY_TYPE(T) static Metasound::TPolyRegistrar<T> UE_JOIN(GPolyReg,__COUNTER__);