// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "AutoRTFM.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMEmergentType.h"
#include "VerseVM/VVMNativeStruct.h"
#include "VerseVM/VVMObject.h"

namespace Verse
{

template <class CppStructType>
inline CppStructType& VNativeStruct::GetStruct()
{
	checkSlow(GetUScriptStruct(*GetEmergentType()) == StaticStruct<CppStructType>());

	return *BitCast<CppStructType*>(GetStruct());
}

inline void* VNativeStruct::GetStruct()
{
	return VObject::GetData(*GetEmergentType()->CppClassInfo);
}

inline UScriptStruct* VNativeStruct::GetUScriptStruct(VEmergentType& EmergentType)
{
	return EmergentType.Type->StaticCast<VClass>().GetUETypeChecked<UScriptStruct>();
}

template <class CppStructType>
inline VNativeStruct& VNativeStruct::New(FAllocationContext Context, VEmergentType& InEmergentType, CppStructType&& InStruct)
{
	UScriptStruct* ScriptStruct = GetUScriptStruct(InEmergentType);
	bool bHasDestructor = (ScriptStruct->StructFlags & STRUCT_NoDestructor) == 0;
	return *new (AllocateCell(Context, ScriptStruct->GetStructureSize(), bHasDestructor)) VNativeStruct(Context, InEmergentType, Forward<CppStructType>(InStruct));
}

inline VNativeStruct& VNativeStruct::NewUninitialized(FAllocationContext Context, VEmergentType& InEmergentType)
{
	UScriptStruct* ScriptStruct = GetUScriptStruct(InEmergentType);
	bool bHasDestructor = (ScriptStruct->StructFlags & STRUCT_NoDestructor) == 0;
	return *new (AllocateCell(Context, ScriptStruct->GetStructureSize(), bHasDestructor)) VNativeStruct(Context, InEmergentType);
}

inline std::byte* VNativeStruct::AllocateCell(FAllocationContext Context, size_t Size, bool bHasDestructor)
{
	const size_t ByteSize = DataOffset(StaticCppClassInfo) + Size;
	if (!bHasDestructor)
	{
		return Context.AllocateFastCell(ByteSize);
	}
	// Only the external controller destroys these during termination, while the UScriptStructs are intact, which lets the
	// collector run its destructors concurrently with the game thread.
	FSubspace* Space = GConcurrentPostMarking ? FHeap::ExternalDestructorSpace : FHeap::DestructorSpace;
	return Context.Allocate(Space, ByteSize);
}

template <class CppStructType>
inline VNativeStruct::VNativeStruct(FAllocationContext Context, VEmergentType& InEmergentType, CppStructType&& InStruct)
	: VObject(Context, InEmergentType)
{
	SetIsStruct();

	using StructType = typename TDecay<CppStructType>::Type;
	checkSlow(sizeof(StructType) == GetUScriptStruct(InEmergentType)->GetStructureSize());

	void* Data = GetData(*InEmergentType.CppClassInfo);

	// If the constructor below is rolled back, the struct must remain legible to the GC.
	FMemory::Memzero(Data, sizeof(StructType));

	// Run the constructor closed so rollback undoes ownership transfers and restores the GC-safe zeroed state.
	FOpResult Result = Context.CloseIfTransactional([&] {
		new (Data) StructType(Forward<CppStructType>(InStruct));
	});
	V_DIE_UNLESS(Result.IsReturn());
}

inline VNativeStruct::VNativeStruct(FAllocationContext Context, VEmergentType& InEmergentType)
	: VObject(Context, InEmergentType)
{
	SetIsStruct();
	InitializeStruct(Context, GetUScriptStruct(InEmergentType));
}

inline void VNativeStruct::InitializeStruct(FAllocationContext Context, UScriptStruct* ScriptStruct)
{
	void* Data = GetStruct();

	// If the constructor below is rolled back, the struct must remain legible to the GC.
	FMemory::Memzero(Data, ScriptStruct->GetStructureSize());

	if (GUObjectLeniency)
	{
		ScriptStruct->InitializeStruct(Data);
	}
	else
	{
		FOpResult Result = Context.CloseIfTransactional([&] {
			ScriptStruct->InitializeStruct(Data);
		});
		V_DIE_UNLESS(Result.IsReturn());
	}
}

inline VNativeStruct::VNativeStruct(FAllocationContext Context)
	: VObject(Context, GlobalTrivialEmergentType.Get(Context))
{
	SetIsStruct();
}

inline VNativeStruct::~VNativeStruct()
{
	VEmergentType* EmergentType = GetEmergentType();
	UScriptStruct* ScriptStruct = GetUScriptStruct(*EmergentType);

	// Only the GC destroys cells, once marking terminates, which FrankenGC only allows outside of transactions.
	ScriptStruct->DestroyStruct(VObject::GetData(*EmergentType->CppClassInfo));
}

} // namespace Verse
#endif // WITH_VERSE_VM
