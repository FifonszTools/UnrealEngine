// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

// IWYU pragma: begin_exports

#include "CoreMinimal.h"
#include "IVerseNativeModule.h"
#include "ISolarisRuntime.h"
#include "InterfaceInstance.h"
#include "VerseField.h"
#include "VersePointer.h"
#include "VerseRange.h"
#include "VerseRational.h"
#include "VerseString.h"
#include "VerseTuple.h"
#include "VerseType.h"
#include "VerseValue.h"
#include "VerseVM/VVMCoroutine.h"
#include "VerseVM/VVMExecutionContext.h"
#include "VerseVM/VVMIfNoRuntimeError.h"
#include "VerseVM/VVMNativeFunction.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMVerseNativeTypeDesc.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/VVMVerseStruct.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Misc/Optional.h"
#include "Templates/NonNullPointer.h"
#include "Templates/NonNullSubclassOf.h"
#include "Templates/SharedPointer.h"
#include "VerseScope.h"
#include "AutoRTFM.h"

#if !WITH_VERSE_BPVM
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMNativeConverter.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMUniqueString.h"
#include "VerseVM/VVMWriteBarrier.h"
#endif

// IWYU pragma: end_exports

class UStruct;
class UEnum;
namespace Verse
{
struct VPackage; 
}

// This structure isn't in _Verse_Private__ due to complications with the generated code.
struct FVniTypeRegistration
{
	const FVniTypeDesc TypeDesc;
	TWeakPtr<ISolarisRuntime> BoundRuntime;

	// This is safe as a hard pointer because it will never change after initial binding, 
	// unless the module streams out which would also destroy this struct
	UField* BoundType = nullptr;

	VERSENATIVE_API UScriptStruct* GetBoundScriptStruct() const;
	VERSENATIVE_API UClass* GetBoundClass() const;
	VERSENATIVE_API UEnum* GetBoundEnum() const;
	VERSENATIVE_API void Unbind();

#if WITH_VERSE_BPVM || defined(__INTELLISENSE__)
	VERSENATIVE_API UObject* SafeContext(UObject* TargetObj) const;
#endif

private:
	bool IsSafeToExecute() const
	{
		TSharedPtr<ISolarisRuntime> Pinned(BoundRuntime.Pin());
		return Pinned.IsValid() && Pinned->IsFullyLinked();
	}
};

namespace _Verse_Private___
{
#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
/** Register before UObject processing, which can compile a module's Verse before StartupModule. */
struct FExtraIntrinsicAutoRegistrar
{
	// Called during code generation, not registration. The callback must not retain the program or output map.
	// Bind only synchronous, infallible module functions with the same flattened parameter and return layout
	// (the native UFunction may omit trailing empty-tuple parameters, such as a zero-argument extension method's `()`).
	using FBind = void (*)(const uLang::CSemanticProgram&, IVerseNativeModule::FExtraIntrinsicMap&);

	FExtraIntrinsicAutoRegistrar* Prev = nullptr;
	FExtraIntrinsicAutoRegistrar* Next = nullptr;
	const FBind Bind;

	explicit FExtraIntrinsicAutoRegistrar(FBind InBind)
		: Bind(InBind)
	{
		IVerseNativeModule::RegisterExtraIntrinsics(this);
	}

	~FExtraIntrinsicAutoRegistrar()
	{
		IVerseNativeModule::UnregisterExtraIntrinsics(this);
	}

	FExtraIntrinsicAutoRegistrar(const FExtraIntrinsicAutoRegistrar&) = delete;
	FExtraIntrinsicAutoRegistrar& operator=(const FExtraIntrinsicAutoRegistrar&) = delete;
};
#endif

/** Structure which registers itself for C++ module registration. */
struct FVniPackageAutoRegistrar 
{
	FVniPackageAutoRegistrar* Prev = nullptr;
	FVniPackageAutoRegistrar* Next = nullptr;
	const FVniPackageDesc* PackageDesc = nullptr;

	FVniPackageAutoRegistrar(
		const FVniPackageDesc* InPackageDesc,
		bool const* const InDebugReferencesToAllDefinitions)
		: PackageDesc{ InPackageDesc }
		, DebugReferencesToAllDefinitions{ InDebugReferencesToAllDefinitions }
	{
		IVerseNativeModule::RegisterVniPackage(this);
	}

	~FVniPackageAutoRegistrar()
	{
		IVerseNativeModule::UnregisterVniPackage(this);
	}

private:
	bool const* const DebugReferencesToAllDefinitions;
};

#if WITH_VERSE_BPVM
using BindingFuncPtr = bool(*)(UField*, const TSharedRef<ISolarisRuntime>&);
#else
using BindingFuncPtr = bool(*)(Verse::VPackage* Package, FUtf8StringView VerseScopePath, UStruct* UeStruct);
#endif

/** Structure which registers itself for native script class binding. */
struct FVniTypeAutoRegistrar
{
	FVniTypeAutoRegistrar* Prev = nullptr;
	FVniTypeAutoRegistrar* Next = nullptr;
	FVniTypeRegistration* Registration = nullptr;
	const BindingFuncPtr BindingFunc;

	FVniTypeAutoRegistrar(FVniTypeRegistration* InRegistration, BindingFuncPtr InBindingFunc)
		: Registration(InRegistration)
		, BindingFunc(InBindingFunc)
	{
		IVerseNativeModule::RegisterVniType(this);
	}

	~FVniTypeAutoRegistrar()
	{
		IVerseNativeModule::UnregisterVniType(this);
	}
};

/**
Registrar declaration, specialized by each type to specify its binding func pointer.
The function is included for cases when the type is defined only in a CPP file and the
ipp file is getting included before it.  As the macros are currently setup, specialization
is created inside the type definition and thus has access to the bind function regardless
of it is is defined in the H or CPP file.

TBindAccess is a type with a static Get() returning the binding function, rather than the
function pointer itself. A function pointer template argument forces clang (CodeView debug
info) to emit the inline binding function, and everything it references, in every TU that
names the Registrar typedef.
*/
template<typename T, typename TBindAccess>
struct TBindingAutoRegistrar;

#if WITH_VERSE_BPVM
using FObjectInstancingGraphProperty = TProperty<FObjectInstancingGraph*, FProperty>;

template <typename T>
struct FCons
{
	template <typename U>
	FCons(U&& InHead, const FCons* InTail)
		: Head(::Forward<U>(InHead))
		, Tail(InTail)
	{
	}

	T Head;
	const FCons* Tail;
};

/** Utility `struct` used by marshaling macros.  Both a location for pushing
 * onto a single-linked list and updates the argument `InTail` to point to that
 * location. */
template <typename T>
struct FPush : FCons<T>
{
	template <typename U>
	FPush(U&& InHead, const FCons<T>*& InTail)
		: FCons<T>(::Forward<U>(InHead), InTail)
	{
		InTail = this;
	}
};

template <typename T>
inline void Pop(const FCons<T>*& List)
{
	List = List->Tail;
}
#endif

} // namespace _Verse_Private___
