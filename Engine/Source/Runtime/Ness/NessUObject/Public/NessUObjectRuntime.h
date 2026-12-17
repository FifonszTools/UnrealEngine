// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessBindCpp.h"
#include "NessDeclare.h"
#include "NessIndexUE.h"
#include "NessThreadCheck.h"
#include "NessTypes.h"
#include "NessBindUECore.h"
#include "Containers/Array.h"
#include "Containers/BitArray.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Memory/MemoryView.h"
#include "Misc/EnumClassFlags.h"
#include "HAL/PreprocessorHelpers.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"
#include "UObject/ScriptDelegateFwd.h"

#define UE_API NESSUOBJECT_API

class UScriptStruct;
struct FFieldPath;

namespace Ness::UE
{

struct FDefaultInstance { uint64 Ptr; };

// A struct's default instance and what FDefaultStructs needs to bind it, carried from where the default is
// built to where it is committed. Owns the instance until then
class FPreparedDefault
{
public:
	bool IsValid() const
	{
		return (Kind != EKind::None) && (Kind != EKind::Owned || Owned.IsValid());
	}

private:
	friend class FDefaultStructs;
	enum class EKind : uint8 { None, Zeroes, Static, Owned };
	struct FDeleter { void operator()(uint8* Instance) const; };

	EKind								Kind = EKind::None;
	uint32								Alignment = 0;
	SIZE_T								Size = 0;
	const void*							Static = nullptr;
	TUniquePtr<uint8, FDeleter>			Owned;
};

class FDefaultStructs final : public IDefaultStructs
{
public:
	~FDefaultStructs();
	static FPreparedDefault				Prepare(const UScriptStruct* Struct);
	void								Commit(FBindId Id, FPreparedDefault&& Default);
	void								Bind(FBindId Id, const UScriptStruct* Struct);
	UE_API void							BindZeroes(FBindId Id, SIZE_T Size, uint32 Alignment);
	UE_API void							BindStatic(FBindId Id, const void* Struct);
	UE_API void							Drop(FBindId Id);
	virtual const void*					Find(FBindId Id) override;
	bool								IsBound(FBindId Id) const;

	template<class T>
	void								BindZeroes(FBindId Id) { BindZeroes(Id, sizeof(T), alignof(T)); }

private:
	FMutableMemoryView					Zeroes;
	uint32								MaxZeroSize = 0;
	uint32								MaxZeroAlignment = 16;
	TArray<void*>						RetiredZeroes;
	TBitArray<>							Instanced;
	TMap<FBindId, FDefaultInstance>		Instances;
	TBitArray<>							Bound;

	void								ReserveFlags(uint32 Idx);
	void								ReserveZeroes(SIZE_T Size, uint32 Alignment);
};

enum class EMemberFlags : uint8
{
	None						= 0,
	Transient					= 1 << 0,
	DuplicateTransient			= 1 << 1,
	NonPIEDuplicateTransient	= 1 << 2,
	NonTransactional			= 1 << 3,
	EditorOnly					= 1 << 4,
	SaveGame					= 1 << 5,
	NeverOverriden				= 1 << 6,
	AlwaysOverriden				= 1 << 7,
};
ENUM_CLASS_FLAGS(EMemberFlags);

enum class EGUELock : uint8 { None, Read, Write };

class FGUELockScope
{
public:
	UE_NONCOPYABLE(FGUELockScope);
	UE_API explicit FGUELockScope(EGUELock InMode);
	UE_API			~FGUELockScope();

private:
	EGUELock		Mode;
};

UE_API bool AreGUELocksBypassed();
UE_API bool IsGUELockHeld();

struct FDefaultRuntime
{
	using Ids = FIds;
	template<class T> using CustomBindings = TCustomBind<T>;

	UE_API static FEnumDeclarations&		GetEnums();
	UE_API static FPredeclarations&			GetPredeclarations();
	UE_API static FSchemaBindings&			GetSchemas();
	UE_API static FCustomBindings&			GetCustoms();
	UE_API static FDefaultStructs*			EditDefaults();
	UE_API static FStaticRegistrations&		GetStaticRegistrations();
	UE_API static FBindContext				MakeBindContext();
	UE_API static FBindContext				MakeBindContext(const FCustomBindings& Customs);
};

//////////////////////////////////////////////////////////////////////////

static constexpr ESizeType DefaultRangeMax = RangeSizeOf(FDefaultAllocator::SizeType{});

inline FMemberSpec DefaultRangeOf(FMemberSpec Item) { return FMemberSpec(DefaultRangeMax, Item); }

template<uint32 N>
using TPropertySpecifier = TCustomSpecifier<FIds, N>;

//////////////////////////////////////////////////////////////////////////

struct FFieldPathBinding : ICustomBinding
{
	using Type = FFieldPath;
	const FMemberId MemberIds[2];

	FFieldPathBinding(TPropertySpecifier<2>& Spec);

	void			Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext&) const;
	void			Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool		Diff(const Type& A, const Type& B, const FBindContext&);
};

struct FDelegateBinding : ICustomBinding
{
	using Type = FScriptDelegate;
	const FMemberId MemberIds[2];

	FDelegateBinding(TPropertySpecifier<2>& Spec);
	
	void			Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext&) const;
	void			Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool		Diff(const Type& A, const Type& B, const FBindContext&);
};

struct FMulticastInlineDelegateBinding : ICustomBinding
{
	using Type = FMulticastScriptDelegate;
	const FMemberId MemberIds[1];

	FMulticastInlineDelegateBinding(TPropertySpecifier<1>& Spec);
	
	void			Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext&) const;
	void			Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	static bool		Diff(const Type& A, const Type& B, const FBindContext&);
};
} // namespace Ness::UE
namespace Ness
{
template<> struct TCustomBind<FFieldPath> { using Type = Ness::UE::FFieldPathBinding; };
template<> struct TCustomBind<FScriptDelegate> { using Type = Ness::UE::FDelegateBinding; };
template<> struct TCustomBind<FMulticastScriptDelegate> { using Type = Ness::UE::FMulticastInlineDelegateBinding; };

template<> struct TExternallyBound<FColor, Ness::UE::FDefaultRuntime> : std::true_type {};
template<> struct TExternallyBound<FGuid, Ness::UE::FDefaultRuntime> : std::true_type {};
template<> struct TExternallyBound<FLinearColor, Ness::UE::FDefaultRuntime> : std::true_type {};
template<> struct TExternallyBound<FTransform, Ness::UE::FDefaultRuntime> : std::true_type {};
template<> struct TExternallyBound<FFrameNumber, Ness::UE::FDefaultRuntime> : std::true_type {};
} // namespace Ness

#undef UE_API

#define NESS_TRACE_LOCK_(x,y)	TRACE_CPUPROFILER_EVENT_SCOPE(NessLock_##x##_##y)

// These take lock GUE for and establish an appropriate region with the thread
// checking machinery (if enabled - see NessThreadCheck.h).
#define NESS_READ_LOCK(x)		NESS_TRACE_LOCK_(Read, x);	::Ness::UE::FGUELockScope UE_JOIN(NessLock, __COUNTER__)(::Ness::UE::EGUELock::Read); NESS_READ_PROBE()
#define NESS_WRITE_LOCK(x)		NESS_TRACE_LOCK_(Write, x);	::Ness::UE::FGUELockScope UE_JOIN(NessLock, __COUNTER__)(::Ness::UE::EGUELock::Write); NESS_WRITE_PROBE()
