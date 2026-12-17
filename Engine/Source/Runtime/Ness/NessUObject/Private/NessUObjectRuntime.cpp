// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessUObjectRuntime.h"
#include "NessBindEnum.h"
#include "NessBindStruct.h"
#include "NessLog.h"
#include "NessPropertyBindingFactories.h"
#include "NessThreadCheck.h"
#include "NessUObjectDynamicIdsInternal.h"
#include "NessUObjectGlobals.h"
#include "Logging/StructuredLog.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "StructUtils/UserDefinedStruct.h"
#include "UObject/Class.h"

namespace Ness::UE
{

// Allocated with padding in front that aligns the instance
struct FDefaultStruct
{
	UScriptStruct::ICppStructOps&		Ops;
	uint8								Instance[0];

	uint32								GetAlignment() const	{ return FMath::Max<uint32>(Ops.GetAlignment(), alignof(FDefaultStruct)); }
	uint32								GetPadding() const		{ return Align(static_cast<uint32>(sizeof(FDefaultStruct)), GetAlignment()) - sizeof(FDefaultStruct); }
};
static_assert(offsetof(FDefaultStruct, Instance) == sizeof(FDefaultStruct));

static FDefaultStruct* NewDefaultStruct(UScriptStruct::ICppStructOps& Ops)
{
	FDefaultStruct Header = {Ops};
	uint32 Padding = Header.GetPadding();
	uint32 Size = Padding + sizeof(FDefaultStruct) + Ops.GetSize();
	uint8* Memory = static_cast<uint8*>(FMemory::MallocZeroed(Size, Header.GetAlignment()));
	FDefaultStruct* Out = new (Memory + Padding) FDefaultStruct(Header);
	Ops.Construct(Out->Instance);
	return Out;
}

inline void	DeleteDefaultStruct(uint8* Instance)
{
	FDefaultStruct* Struct = reinterpret_cast<FDefaultStruct*>(Instance - offsetof(FDefaultStruct, Instance));
	if (Struct->Ops.HasDestructor())
	{
		Struct->Ops.Destruct(Instance);
	}
	FMemory::Free(reinterpret_cast<uint8*>(Struct) - Struct->GetPadding());
}

static constexpr uint64			DefaultInstanceStaticMask = 1;
inline FDefaultInstance			MakeStaticInstance(const void* Static)			{ return { reinterpret_cast<uint64>(Static) | DefaultInstanceStaticMask }; }
inline FDefaultInstance			MakeDefaultInstance(FDefaultStruct* Default)	{ return { reinterpret_cast<uint64>(Default->Instance) }; }
inline uint8*					GetInstance(FDefaultInstance Instance)			{ return reinterpret_cast<uint8*>(Instance.Ptr & ~DefaultInstanceStaticMask); }
inline void						DeleteInstance(FDefaultInstance Instance)
{
	if (!(Instance.Ptr & DefaultInstanceStaticMask))
	{
		DeleteDefaultStruct(reinterpret_cast<uint8*>(Instance.Ptr));
	}
}

void FDefaultStructs::ReserveZeroes(SIZE_T Size, uint32 Alignment)
{
	MaxZeroSize = FMath::Max(MaxZeroSize, IntCastChecked<uint32>(Size));
	MaxZeroAlignment = FMath::Max(MaxZeroAlignment, Alignment);
	Size = MaxZeroSize + MaxZeroAlignment - 16;
	Size = FMath::Max<SIZE_T>(FMath::RoundUpToPowerOfTwo64(Size), 4096);
	if (Zeroes.GetSize() < Size)
	{
		if (Zeroes.GetData())
		{
			RetiredZeroes.Add(Zeroes.GetData());
		}
		Zeroes = FMutableMemoryView(FMemory::MallocZeroed(Size, 16), Size);
	}
}

FDefaultStructs::~FDefaultStructs()
{
	for (TPair<FBindId, FDefaultInstance> Instance : Instances)
	{
		DeleteInstance(Instance.Value);
	}

	for (void* Retired : RetiredZeroes)
	{
		FMemory::Free(Retired);
	}
	FMemory::Free(Zeroes.GetData());
}

inline bool Flip(FBitReference Bit)
{
	Bit = !Bit;
	return Bit;
}

void FDefaultStructs::ReserveFlags(uint32 Idx)
{
	if (Idx >= static_cast<uint32>(Instanced.Num()))
	{
		Instanced.SetNum(FMath::RoundUpToPowerOfTwo(Idx + 1), false);
		Bound.SetNum(Instanced.Num(), false);
	}
}

void FPreparedDefault::FDeleter::operator()(uint8* Instance) const
{
	// Runs the struct's destructor
	if (Instance)
	{
		NESS_ASSERT_UNLOCKED();
		DeleteDefaultStruct(Instance);
	}
}

void FDefaultStructs::Bind(FBindId Id, const UScriptStruct* Struct)
{
	NESS_ASSERT_WRITING();
	Commit(Id, Prepare(Struct));
}

FPreparedDefault FDefaultStructs::Prepare(const UScriptStruct* Struct)
{
	const SIZE_T Size = Struct->GetStructureSize();
	UScriptStruct::ICppStructOps* Ops = Struct->GetCppStructOps();

	FPreparedDefault Out;

	if (const UUserDefinedStruct* UserStruct = Cast<UUserDefinedStruct>(Struct))
	{
		const void* DefaultInstance = UserStruct->GetDefaultInstance();
		check(DefaultInstance);
		if (FMemory::MemIsZero(DefaultInstance, Size))
		{
			Out.Kind = FPreparedDefault::EKind::Zeroes;
		}
		else
		{
			Out.Kind = FPreparedDefault::EKind::Static;
			Out.Static = DefaultInstance;
		}
	}
	else if (!!(Struct->StructFlags & STRUCT_ZeroConstructor))
	{
		Out.Kind = FPreparedDefault::EKind::Zeroes;
	}
	else if (Ops == nullptr)
	{
		// Todo: InitializeStruct() can make non-zero members, e.g. a native struct in a property bag
		Out.Kind = FPreparedDefault::EKind::Zeroes;
	}
	else
	{
		check(Ops->GetSize() == Size);
		NESS_ASSERT_UNLOCKED();
		FDefaultStruct* Default = NewDefaultStruct(*Ops);
		if (FMemory::MemIsZero(Default->Instance, Size))
		{
			DeleteDefaultStruct(Default->Instance);
			Out.Kind = FPreparedDefault::EKind::Zeroes;
		}
		else
		{
			Out.Kind = FPreparedDefault::EKind::Owned;
			Out.Owned.Reset(Default->Instance);
		}
	}

	Out.Size = Struct->GetStructureSize();
	Out.Alignment = Struct->GetMinAlignment();
	return Out;
}

void FDefaultStructs::Commit(FBindId Id, FPreparedDefault&& Default)
{
	NESS_ASSERT_WRITING();
	check(Default.IsValid());

	ReserveFlags(Id.Idx);
	verifyf(Flip(Bound[Id.Idx]), TEXT("'%s' already bound"), *GIds.Debug.Print(Id));

	switch (Default.Kind)
	{
	case FPreparedDefault::EKind::Zeroes:
		ReserveZeroes(Default.Size, Default.Alignment);
		break;
	case FPreparedDefault::EKind::Static:
		Instanced[Id.Idx] = true;
		Instances.Emplace(Id, MakeStaticInstance(Default.Static));
		break;
	case FPreparedDefault::EKind::Owned:
		Instanced[Id.Idx] = true;
		Instances.Add(Id, FDefaultInstance{reinterpret_cast<uint64>(Default.Owned.Release())});
		break;
	default:
		checkNoEntry();
	}
	Default.Kind = FPreparedDefault::EKind::None;
}

void FDefaultStructs::BindZeroes(FBindId Id, SIZE_T Size, uint32 Alignment)
{
	NESS_ASSERT_WRITING();
	ReserveFlags(Id.Idx);
	verifyf(Flip(Bound[Id.Idx]), TEXT("'%s' already bound"), *GIds.Debug.Print(Id));
	ReserveZeroes(Size, Alignment);
}

void FDefaultStructs::BindStatic(FBindId Id, const void* Struct)
{
	NESS_ASSERT_WRITING();
	ReserveFlags(Id.Idx);
	verifyf(Flip(Bound[Id.Idx]), TEXT("'%s' already bound"), *GIds.Debug.Print(Id));
	check(!Instanced[Id.Idx]);
	check(GetInstance(MakeStaticInstance(Struct)) == Struct);

	Instanced[Id.Idx] = true;
	Instances.Add(Id, MakeStaticInstance(Struct));
}

void FDefaultStructs::Drop(FBindId Id)
{
	NESS_ASSERT_WRITING();
	verifyf(!Flip(Bound[Id.Idx]), TEXT("'%s' isn't bound"), *GIds.Debug.Print(Id));
	if (Instanced[Id.Idx])
	{
		Instanced[Id.Idx] = false;
		DeleteInstance(Instances.FindAndRemoveChecked(Id));
	}
}

bool FDefaultStructs::IsBound(FBindId Id) const
{
	NESS_ASSERT_READING();
	return Id.Idx < uint32(Bound.Num()) && Bound[Id.Idx];
}

const void* FDefaultStructs::Find(FBindId Id)
{
	NESS_ASSERT_READING();

	if (Id.Idx < static_cast<uint32>(Bound.Num()) && Bound[Id.Idx])
	{
		return Instanced[Id.Idx] ? GetInstance(Instances.FindChecked(Id)) : Align(Zeroes.GetData(), MaxZeroAlignment);
	}
	static thread_local TSet<FBindId> MissingDefaults;
	if (!MissingDefaults.Contains(Id))
	{
		UE_LOGFMT(LogNessUObject, Display, "'{Struct}' lacks default", *GIds.Debug.Print(Id));
		MissingDefaults.Add(Id);
	}
	return nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////

// temporary non-intrusive mapping from UEnum->FEnumId and UStruct->FBindId,
// these ids will be owned directly by UEnum and UStruct in a future integration
// Private to this file, everyone else resolves ids through IDynamicIds on FBindContext
struct FGlobalDynamicIds final : IDynamicIds
{
	void			AddEnum(const UEnum* Enum, FEnumId Id);
	void			AddStruct(const UStruct* Struct, FBindId Id);

	FEnumId			GetEnum(const UEnum* Enum) const;
	FDualStructId	GetStruct(const UStruct* Struct) const;

	void			DropTypes(TConstArrayView<const UStruct*> InStructs, TConstArrayView<const UEnum*> InEnums, TArray<FIndexedStruct>& OutStructs, TArray<FEnumId>& OutEnums);

	FOptionalBindId	FindStruct(const UStruct* Struct) const;
	FOptionalEnumId	FindEnum(const UEnum* Enum) const;

	const UStruct*	FindStructOwner(FBindId Id) const;
	const UEnum*	FindEnumOwner(FEnumId Id) const;

private:
	virtual FDualStructId	GetStruct(const void* Struct) const override;
	virtual FEnumId			GetEnum(const void* Enum) const override;

	TMap<const UEnum*, FEnumId> Enums;
	TMap<const UStruct*, FDualStructId> Structs;
	TMap<FEnumId, const UEnum*> EnumOwners;
	TMap<FBindId, const UStruct*> StructOwners;
};

void FGlobalDynamicIds::AddEnum(const UEnum* Enum, FEnumId Id)
{
	NESS_ASSERT_WRITING();
	checkf(!Enums.Contains(Enum), TEXT("'%s' already has a dynamic id"), *Enum->GetPathName());
	checkf(!EnumOwners.Contains(Id), TEXT("'%s' takes the id of '%s'"), *Enum->GetPathName(), *EnumOwners.FindChecked(Id)->GetPathName());
	Enums.Add(Enum, Id);
	EnumOwners.Add(Id, Enum);
}

void FGlobalDynamicIds::AddStruct(const UStruct* Struct, FBindId Id)
{
	NESS_ASSERT_WRITING();
	checkf(!Structs.Contains(Struct), TEXT("'%s' already has a dynamic id"), *Struct->GetPathName());
	checkf(!StructOwners.Contains(Id), TEXT("'%s' takes the id of '%s'"), *Struct->GetPathName(), *StructOwners.FindChecked(Id)->GetPathName());
	Structs.Add(Struct, FDualStructId(Id));
	StructOwners.Add(Id, Struct);
}

FEnumId FGlobalDynamicIds::GetEnum(const UEnum* Enum) const
{
	NESS_ASSERT_READING();
	return Enums.FindChecked(Enum);
}

FDualStructId FGlobalDynamicIds::GetStruct(const UStruct* Struct) const
{
	NESS_ASSERT_READING();
	return Structs.FindChecked(Struct);
}

void FGlobalDynamicIds::DropTypes(TConstArrayView<const UStruct*> InStructs, TConstArrayView<const UEnum*> InEnums, TArray<FIndexedStruct>& OutStructs, TArray<FEnumId>& OutEnums)
{
	NESS_ASSERT_WRITING();

	for (const UEnum* Enum : InEnums)
	{
		FEnumId Id;
		if (Enums.RemoveAndCopyValue(Enum, Id))
		{
			EnumOwners.Remove(Id);
			OutEnums.Add(Id);
		}
	}

	for (const UStruct* Struct : InStructs)
	{
		FDualStructId Id(FStructId{});
		if (Structs.RemoveAndCopyValue(Struct, Id))
		{
			StructOwners.Remove(Id);
			OutStructs.Add({ FBindId(Id), Struct });
		}
	}
}

FOptionalBindId FGlobalDynamicIds::FindStruct(const UStruct* Struct) const
{
	NESS_ASSERT_READING();

	if (const FDualStructId* Id = Structs.Find(Struct))
	{
		return FBindId(*Id);
	}
	return NoId;
}

FOptionalEnumId FGlobalDynamicIds::FindEnum(const UEnum* Enum) const
{
	NESS_ASSERT_READING();

	if (const FEnumId* Id = Enums.Find(Enum))
	{
		return *Id;
	}
	return NoId;
}

const UStruct* FGlobalDynamicIds::FindStructOwner(FBindId Id) const
{
	NESS_ASSERT_READING();
	return StructOwners.FindRef(Id);
}

const UEnum* FGlobalDynamicIds::FindEnumOwner(FEnumId Id) const
{
	NESS_ASSERT_READING();
	return EnumOwners.FindRef(Id);
}

FDualStructId FGlobalDynamicIds::GetStruct(const void* Struct) const
{
	NESS_ASSERT_READING();
	return Structs.FindChecked(static_cast<const UStruct*>(Struct));
}

FEnumId FGlobalDynamicIds::GetEnum(const void* Enum) const
{
	NESS_ASSERT_READING();
	return Enums.FindChecked(static_cast<const UEnum*>(Enum));
}

static FGlobalDynamicIds GUEDynamicIds;

void			AddDynamicEnum(const UEnum* Enum, FEnumId Id) { GUEDynamicIds.AddEnum(Enum, Id); }
FOptionalEnumId	FindDynamicEnum(const UEnum* Enum) { return GUEDynamicIds.FindEnum(Enum); }
const UEnum*	FindDynamicEnumOwner(FEnumId Id) { return GUEDynamicIds.FindEnumOwner(Id); }
void			AddDynamicStruct(const UStruct* Struct, FBindId Id) { GUEDynamicIds.AddStruct(Struct, Id); }
FOptionalBindId	FindDynamicStruct(const UStruct* Struct) { return GUEDynamicIds.FindStruct(Struct); }
const UStruct*	FindDynamicStructOwner(FBindId Id) { return GUEDynamicIds.FindStructOwner(Id); }
void			DropDynamicTypes(TConstArrayView<const UStruct*> Structs, TConstArrayView<const UEnum*> Enums, TArray<FIndexedStruct>& OutStructs, TArray<FEnumId>& OutEnums) { GUEDynamicIds.DropTypes(Structs, Enums, OutStructs, OutEnums); }

const IDynamicIds& GetUEDynamicIds() { return GUEDynamicIds; }

////////////////////////////////////////////////////////////////////////////////////////////////

FGlobals::FGlobals(const FGlobalIds& Ids)
: Enums(Ids.Debug)
, Schemas(Ids.Debug, Predeclarations)
, Customs(Ids.Debug, Predeclarations)
, Factories(MakeUnique<FPropertyBindingFactories>())
{}

FGlobals::~FGlobals() = default;

constinit FStaticRegistrations GStaticRegistrations = {};

// Keep these definitions together so the global ids outlive the global runtime bindings
FGlobalIds GIds;
FGlobals GUE(GIds);

FEnumDeclarations& FDefaultRuntime::GetEnums()
{
	return GUE.Enums;
}

FPredeclarations& FDefaultRuntime::GetPredeclarations()
{
	return GUE.Predeclarations;
}

FSchemaBindings& FDefaultRuntime::GetSchemas()
{
	return GUE.Schemas;
}

FCustomBindings& FDefaultRuntime::GetCustoms()
{
	return GUE.Customs;
}

FDefaultStructs* FDefaultRuntime::EditDefaults()
{
	return &GUE.Defaults;
}

FStaticRegistrations& FDefaultRuntime::GetStaticRegistrations()
{
	return GStaticRegistrations;
}

FBindContext FDefaultRuntime::MakeBindContext()
{
	return MakeBindContext(GUE.Customs);
}

static thread_local EGUELock TlsGUELock = EGUELock::None;

bool AreGUELocksBypassed()
{
#if NESS_THREAD_CHECKS
	static const bool bBypassed = FParse::Param(FCommandLine::Get(), TEXT("NessThreadCheckNoLocks"));
	return bBypassed;
#else
	return false;
#endif
}

static void AcquireGUELock(EGUELock Mode)
{
	if (AreGUELocksBypassed())
	{
		return;
	}
	if (Mode == EGUELock::Read)
	{
		GUE.Lock.LockShared();
	}
	else
	{
		GUE.Lock.Lock();
	}
}

static void ReleaseGUELock(EGUELock Mode)
{
	if (AreGUELocksBypassed())
	{
		return;
	}
	if (Mode == EGUELock::Read)
	{
		GUE.Lock.UnlockShared();
	}
	else
	{
		GUE.Lock.Unlock();
	}
}

FGUELockScope::FGUELockScope(EGUELock InMode)
: Mode(InMode)
{
	check(InMode != EGUELock::None);
	if (UNLIKELY(TlsGUELock != EGUELock::None))
	{
		UE_LOGFMT(LogNessUObject, Fatal, "GUE.Lock is neither recursive nor upgradable and this thread already holds it for {Held}, requested {Requested}",
			TlsGUELock == EGUELock::Read ? TEXT("read") : TEXT("write"), Mode == EGUELock::Read ? TEXT("read") : TEXT("write"));
	}
	AcquireGUELock(Mode);
	TlsGUELock = Mode;
}

FGUELockScope::~FGUELockScope()
{
	TlsGUELock = EGUELock::None;
	ReleaseGUELock(Mode);
}

bool IsGUELockHeld()
{
	return TlsGUELock != EGUELock::None;
}

FBindContext FDefaultRuntime::MakeBindContext(const FCustomBindings& Customs)
{
	NESS_ASSERT_READING();
	return FBindContext{FBindings{GUE.Schemas, Customs}, GUEDynamicIds};
}

////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace Ness::UE
