// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessBind.h"
#include "NessDeclare.h"
#include "NessIndexUE.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/LazyObjectPtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectHandle.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/WeakObjectPtr.h"
#include <type_traits>

class UScriptStruct;

namespace Ness
{
class FMemberBuilder;
struct FMemcpyLoadPlan;
struct FSaveContext;
struct FStructLoadView;
} // namespace Ness
namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////

template <typename T>
bool DiffProperty(const T& A, const T& B)
{
	static_assert(!sizeof(T), "Unsupported type for DiffProperty");
	return false;
}

template <> inline bool DiffProperty(const FName& A, const FName& B) { return !A.IsEqual(B, ENameCase::CaseSensitive); }
template <> inline bool DiffProperty(const FObjectHandle& A, const FObjectHandle& B) { return A != B; }
template <> inline bool DiffProperty(const TObjectPtr<const UScriptStruct>& A, const TObjectPtr<const UScriptStruct>& B) { return A != B; }
template <> inline bool DiffProperty(const FSoftObjectPath& A, const FSoftObjectPath& B) { return A != B; }
template <> inline bool DiffProperty(const FWeakObjectPtr& A, const FWeakObjectPtr& B) { return A != B; }
template <> inline bool DiffProperty(const FSoftObjectPtr& A, const FSoftObjectPtr& B) { return A != B; }
template <> inline bool DiffProperty(const FLazyObjectPtr& A, const FLazyObjectPtr& B) { return A != B; }

////////////////////////////////////////////////////////////////////////////////

// TCustomPropertyBinding, saves and loads one property type through its batch serializer
template<class Type, class BatchType>
struct TCustomPropertyBinding final
	: public ICustomBinding
{
	static constexpr bool bFastLoad = requires(FMemcpyLoadPlan& Out) { BatchType::Plan(typename BatchType::template Tag<Type>{}, Out); };

	TCustomPropertyBinding(BatchType& InBatch) : Batch(InBatch) {}

	BatchType& Batch;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override
	{
		Batch.Save(Dst, *static_cast<const Type*>(Src), Ctx);
	}

	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod) const override
	{
		if constexpr (bFastLoad)
		{
			unimplemented();
		}
		else
		{
			Batch.Load(*static_cast<Type*>(Dst), Src);
		}
	}

	virtual bool DiffCustom(const void* A, const void* B, const FBindContext&) const override
	{
		return DiffProperty(*static_cast<const Type*>(A), *static_cast<const Type*>(B));
	}

	virtual void PlanCustom(FMemcpyLoadPlan& Out) const override
	{
		if constexpr (bFastLoad)
		{
			Batch.Plan(typename BatchType::template Tag<Type>{}, Out);
		}
	}
};

// A batch custom property serializer binds exactly the property types it specifies
template<class Type, class BatchType>
concept BatchBound = requires(FDeclId Id) { BatchType::Spec(typename BatchType::template Tag<Type>{}, Id); };

template<class BatchType>
struct TUnboundCustomPropertyBinding
{
	explicit TUnboundCustomPropertyBinding(BatchType&) {}
};

template<class Type, class BatchType>
using TOptionalCustomPropertyBinding =
	std::conditional_t<BatchBound<Type, BatchType>,
	TCustomPropertyBinding<Type, BatchType>,
	TUnboundCustomPropertyBinding<BatchType>>;

////////////////////////////////////////////////////////////////////////////////

// TCustomPropertyBindings, owns its batch custom property serializer
// and overlays the property types it specifies on top of the shared custom bindings.
template<class BatchType>
struct TCustomPropertyBindings
{
	template<typename... Ts>
	explicit TCustomPropertyBindings(const FCustomBindings& Customs, Ts&&... BatchArgs)
	: Batch(Forward<Ts>(BatchArgs)...)
	, Overlay(Customs)
	, Name(Batch)
	, ObjectPtr(Batch)
	, ScriptStructPtr(Batch)
	, SoftObjectPath(Batch)
	, SoftObjectPtr(Batch)
	, WeakObjectPtr(Batch)
	, LazyObjectPtr(Batch)
	{
		Bind(GIds.Structs.Name, Name);
		Bind(GIds.Structs.ClassPtr, ObjectPtr); // TSubclassOf<> is essentially a TObjectPtr
		Bind(GIds.Structs.ObjectPtr, ObjectPtr);
		Bind(GIds.Structs.ScriptStructPtr, ScriptStructPtr);
		Bind(GIds.Structs.SoftObjectPath, SoftObjectPath);
		Bind(GIds.Structs.SoftObjectPtr, SoftObjectPtr);
		Bind(GIds.Structs.WeakObjectPtr, WeakObjectPtr);
		Bind(GIds.Structs.LazyObjectPtr, LazyObjectPtr);
	}

	BatchType				Batch;
	FCustomBindingsOverlay	Overlay;

private:
	template<class Type>
	void Bind(FDualStructId Id, TCustomPropertyBinding<Type, BatchType>& Binding)
	{
		Overlay.BindStruct(Id, Binding, Declare(BatchType::Spec(typename BatchType::template Tag<Type>{}, Id)), {});
	}

	void Bind(FDualStructId, TUnboundCustomPropertyBinding<BatchType>&) {}

	TOptionalCustomPropertyBinding<FName, BatchType>								Name;
	TOptionalCustomPropertyBinding<FObjectHandle, BatchType>						ObjectPtr;
	TOptionalCustomPropertyBinding<TObjectPtr<const UScriptStruct>, BatchType>		ScriptStructPtr;
	TOptionalCustomPropertyBinding<FSoftObjectPath, BatchType>						SoftObjectPath;
	TOptionalCustomPropertyBinding<FSoftObjectPtr, BatchType>						SoftObjectPtr;
	TOptionalCustomPropertyBinding<FWeakObjectPtr, BatchType>						WeakObjectPtr;
	TOptionalCustomPropertyBinding<FLazyObjectPtr, BatchType>						LazyObjectPtr;
};

} // namespace Ness::UE
