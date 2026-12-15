// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "UObject/UnrealType.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "Templates/SharedPointer.h"
#include "Async/Future.h"
#include "VerseInteropTypes.h"
#include "ISolarisRuntime.h"

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "Containers/Utf8String.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMVerseClass.h"
#endif

namespace Vni
{

/** Helper type for metaprogramming -- nominally depends on T but always evaluates to false **/
template<typename T> struct AlwaysFalse
{
public:
	static constexpr bool False = false;
};

/** Specializations of this template provide the count of verse enums **/
/** Usage would look like: CountOfEnum<Esome_enumeration>::Count **/
template<typename T> class CountOfEnum
{
public:
	// Use "AlwaysFalse<T>" to create a false dependency on T so the compiler only asserts if someone *uses* the unspecialized CountOfEnum
	// All Verse enums provide a specialization that exposes their count
	static_assert(AlwaysFalse<T>::False, "CountOfEnum can only be used on Verse enums.");

	// Here for reference only (the assert above prevents you from ever actually getting this default value)
	static constexpr size_t Count = 0;
};

}

namespace _Verse_Private___
{
/** 
 * Static lib of util methods used in interop binding -- leveraged so that issues
 * are debuggable and break within inspectable code (and not just within a macro). 
 */
class FInteropUtils
{
public:

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	AUTORTFM_OPEN VERSENATIVE_API static Verse::VValue FindDefinition(FUtf8StringView VersePackageName, FUtf8StringView DecoratedDefinitionName);
#endif

	/** Resets/Overrides the property's generated offset with the actual offset of the native data-member. */
	VERSENATIVE_API static void BindDataProperty(const UStruct*, const char* VersePropertyName, const char* CrcVersePropertyName, const int32 NativeOffset);

	/**
	 * Properties size of a struct bound to the C++ type TType. A class below UCLASS(Partial) classes keeps their
	 * partial memory in front of the object (negative PropertiesStartOffset), and PropertiesSize covers that memory
	 * as well as the object, so StaticAllocateObject allocates room for both.
	 */
	template<typename TType>
	static int32 GetBoundPropertiesSize(const UStruct* Struct)
	{
		const UClass* Class = Cast<UClass>(Struct);
		return DataSizeOf<TType>() - (Class ? Class->GetPropertiesStartOffset() : 0);
	}

#if WITH_VERSE_BPVM

	/** Checks to see if there are any instances (other than CDOs) of the specified class. */
	static bool VerifyNoCdoInstances(UClass* UeClass)
	{
		bool bInstancesExist = false;
		if (UeClass && UeClass->GetDefaultObject(false))
		{
			TArray<UObject*> Instances;
			UeClass->GetDefaultObject(false)->GetArchetypeInstances(Instances);

			for (UObject* Inst : Instances)
			{
				// Other CDOs are OK, they'll get fixed up in the same way
				bInstancesExist |= !ensureAlwaysMsgf(Inst->HasAnyFlags(RF_ClassDefaultObject), TEXT("Improper class instance (%s) -- instantiated before the CDO was fully formed (before the VNI was bound)."), *UeClass->GetName());
			}
		}
		return !bInstancesExist;
	}

	template<typename TEnum>
	static void BindUEnum(UVerseEnum* Enum, const TSharedRef<ISolarisRuntime>& BindingRuntime, FVniTypeRegistration& Registration)
	{
		checkf(Enum != nullptr, TEXT("Attempting to bind a nullptr native VNI enum"));
		Registration.BoundRuntime = BindingRuntime;
		Registration.BoundType = Enum;
	}

	template<typename TClass>
	static void BindUStruct(UStruct* Struct, const TSharedRef<ISolarisRuntime>& BindingRuntime, FVniTypeRegistration& Registration)
	{
		checkf(Struct != nullptr, TEXT("Attempting to bind a nullptr native VNI class"));
		Registration.BoundRuntime = BindingRuntime;
		Registration.BoundType = Struct;

		Struct->SetPropertiesSize(GetBoundPropertiesSize<TClass>(Struct));
		Struct->MinAlignment = FMath::Max(Struct->MinAlignment, IntCastChecked<int16>(alignof(TClass)));
	}

	template<typename TClass>
	static void BindUScriptStruct(UVerseStruct* Struct, const TSharedRef<ISolarisRuntime>& BindingRuntime, FVniTypeRegistration& Registration)
	{
		BindUStruct<TClass>(Struct, BindingRuntime, Registration);
	}

	/**
	 * Associates the specified script class with a native C++ object (fills out 
	 * its specified binding info). Also sets up the UClass's constructor, data-size, etc.
	 * Overall, makes it safe to instantiate one of these objects (checks to see 
	 * if there were any mistakes, instantiating one of these before it was ready).
	 */
	template<typename TClass>
	static void BindUClass(UVerseClass* UeClass, const TSharedRef<ISolarisRuntime>& BindingRuntime, FVniTypeRegistration& Registration)
	{
		BindUStruct<TClass>(UeClass, BindingRuntime, Registration);

		UeClass->ClassConstructor = InternalConstructor<TClass>;
		UeClass->CppClassStaticFunctions = UOBJECT_CPPCLASS_STATICFUNCTIONS_FORCLASS(TClass);
		// The Verse class is the UClass of this native type, so it carries the class flags derived from the C++ type
		UeClass->ClassFlags |= TCppClassTypeTraits<TClass>::ClassFlags;

		if (!ensureAlwaysMsgf(!UeClass->GetDefaultObject(false), TEXT("CDO generated prior to class \'%s\' binding -- this is bad, and may indicate that there are malformed instances."), *UeClass->GetName()))
		{
#if !UE_BUILD_TEST && !UE_BUILD_SHIPPING
			const bool bSafeToReinstance = VerifyNoCdoInstances(UeClass);
			check(bSafeToReinstance);
			if (bSafeToReinstance)
#endif
			{
				// @TODO: Ensure this doesn't just find the prior CDO
				UeClass->SetDefaultObject(nullptr);
				UeClass->GetDefaultObject(/*bCreateIfNeeded =*/true);
			}
		}
	}

	static void BindInterface(UClass* UeClass, const TSharedRef<ISolarisRuntime>& BindingRuntime, FVniTypeRegistration& Registration)
	{
		Registration.BoundRuntime = BindingRuntime;
		Registration.BoundType = UeClass;
	}
#endif

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	template<typename TType>
	static bool BindVType(UStruct* UeStruct, FVniTypeRegistration& Registration)
	{
		if (!UeStruct) { return false; }

		UeStruct->MinAlignment = FMath::Max<int16>(UeStruct->MinAlignment, IntCastChecked<int16>(alignof(TType)));

		Registration.BoundType = UeStruct;

		return true;
	}

	template<typename TStruct>
	static bool BindVStruct(UStruct* UeStruct, FVniTypeRegistration& Registration)
	{
		if (!BindVType<TStruct>(UeStruct, Registration)) { return false; }

		UeStruct->SetPropertiesSize(GetBoundPropertiesSize<TStruct>(UeStruct));

		return true;
	}

	template<typename TStruct>
	static bool BindVScriptStruct(UVerseStruct* UeStruct, FVniTypeRegistration& Registration)
	{
		return BindVStruct<TStruct>(UeStruct, Registration);
	}

	template<typename TClass>
	static bool BindVClass(UVerseClass* UeStruct, FVniTypeRegistration& Registration)
	{
		if (!BindVStruct<TClass>(UeStruct, Registration)) { return false; }

		UClass* UeClass = CastChecked<UClass>(UeStruct);

		UeClass->ClassConstructor = InternalConstructor<TClass>;
		UeClass->CppClassStaticFunctions = UOBJECT_CPPCLASS_STATICFUNCTIONS_FORCLASS(TClass);
		// The Verse class is the UClass of this native type, so it carries the class flags derived from the C++ type
		UeClass->ClassFlags |= TCppClassTypeTraits<TClass>::ClassFlags;

		return true;
	}

	template<typename TInterface>
	static bool BindVInterface(UVerseClass* UeStruct, FVniTypeRegistration& Registration)
	{
		return BindVType<TInterface>(UeStruct, Registration);
	}

#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)

	template <typename T>
	static bool DeferCppStructOps(FTopLevelAssetPath Target)
	{
#if UE_MERGED_MODULES

		// When using merged modules, we will need to load multiple times, and the guard prevents that.
		UScriptStruct::DeferCppStructOps<T>(Target);
		
#else

		TSet<FTopLevelAssetPath>& DeferredCppStructOps = GetDeferredCppStructOps();
		// Need to guard against repeated `DeferCppStructOps` calls due to
		// https://developercommunity.visualstudio.com/t/static-inline-variable-gets-destroyed-multiple-tim/297876
		if (DeferredCppStructOps.Contains(Target))
		{
			return true;
		}
		UScriptStruct::DeferCppStructOps<T>(Target);
		DeferredCppStructOps.Emplace(Target);
		
#endif
		
		return true;
	}

	VERSENATIVE_API static void AddPropertyToSubobjectExclusionList(FObjectInstancingGraph*, const UStruct*, const TCHAR* VersePropertyName, const TCHAR* CrcVersePropertyName);

	// Patches a class at runtime to correctly support UINTERFACE implementations, calling this should be moved to code generation
	template<typename TClass, typename TInterface>
	static void BindClassToNativeInterface(UClass* Class)
	{
		UClass* InterfaceClass = TInterface::UClassType::StaticClass();
		int32 VTableOffset = (int32)VTABLE_OFFSET(TClass, TInterface);
		int32 FoundIndex = -1;
		for (FoundIndex = Class->Interfaces.Num() - 1; FoundIndex >= 0; FoundIndex--)
		{
			// Update the offset for any interfaces that were saved in cooked data
			if (Class->Interfaces[FoundIndex].Class == InterfaceClass)
			{
				Class->Interfaces[FoundIndex].PointerOffset = VTableOffset;
				break;
			}
		}
		if (FoundIndex < 0)
		{
			Class->Interfaces.Emplace(InterfaceClass, VTableOffset, false);
		}
	}

	// Hacky method to bind class at runtime from a class CDO, this should be removed once it is moved to code generation
	template<typename TClass, typename TInterface>
	static void BindObjectToNativeInterface(UObject* Object)
	{
		if (Object->HasAnyFlags(RF_ClassDefaultObject) && Object->GetClass() == TClass::StaticClass())
		{
			BindClassToNativeInterface<TClass, TInterface>(Object->GetClass());
		}
	}

private:
	VERSENATIVE_API static TSet<FTopLevelAssetPath>& GetDeferredCppStructOps();
};

} // namespace _Verse_Private___
