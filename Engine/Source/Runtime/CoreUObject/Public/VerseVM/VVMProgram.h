// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "Containers/Map.h"
#include "VerseVM/VVMCell.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMIntrinsics.h"
#include "VerseVM/VVMNameValueMap.h"
#include "VerseVM/VVMPackage.h"

class UVerseModuleClass;

namespace Verse
{
struct VTupleType;

struct AUTORTFM_DISABLE VProgram : VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(COREUOBJECT_API, VCell);
	COREUOBJECT_API static TGlobalTrivialEmergentTypePtr<&StaticCppClassInfo> GlobalTrivialEmergentType;

	uint32 NumPackages() const { return PackageMap.Num(); }
	const VUniqueString& GetPackageName(uint32 Index) const { return PackageMap.GetName(Index); }
	VPackage& GetPackage(uint32 Index) const { return PackageMap.GetCell<VPackage>(Index); }
	COREUOBJECT_API void AddPackage(FAllocationContext Context, VUniqueString& Name, VPackage& Package);
	COREUOBJECT_API void RemovePackage(FAccessContext, FUtf8StringView VersePackageName);
	COREUOBJECT_API VPackage* LookupPackage(FUtf8StringView VersePackageName) const;
	COREUOBJECT_API VPackage* LookupPackageByFName(FName VersePackageName) const;

	// Will overwrite existing entry if exists
	COREUOBJECT_API void AddTupleType(FAllocationContext Context, VUniqueString& MangledName, VTupleType& TupleType);
	COREUOBJECT_API VTupleType* LookupTupleType(FAccessContext Context, VUniqueString& MangledName) const;

	// Will overwrite existing entry if exists
	COREUOBJECT_API void PrepareImport(FAllocationContext Context, FTopLevelAssetPath ImportPath, VNamedType& TypeWithImport);
	COREUOBJECT_API void AddImport(FAllocationContext Context, VNamedType& TypeWithImport);
	COREUOBJECT_API VNamedType* LookupImport(FAllocationContext Context, UField* ImportedType) const;
	COREUOBJECT_API VShape* LookupShape(FAllocationContext Context, UField* ImportedType) const;
	VPackage* LookupPackage(FAllocationContext Context, UPackage* Package);
	COREUOBJECT_API UVerseModuleClass* LookupModuleClass(FUtf8StringView ScopePath);

	VIntrinsics& GetIntrinsics() const { return *Intrinsics.Get(); }
	void AddIntrinsics(FAllocationContext Context, VIntrinsics& InIntrinsics) { Intrinsics.Set(Context, InIntrinsics); }

	COREUOBJECT_API void Reset(FAllocationContext Context);

	static VProgram& New(FAllocationContext Context, uint32 Capacity)
	{
		return *new (Context.Allocate(FHeap::DestructorAndCensusSpace, sizeof(VProgram))) VProgram(Context, Capacity);
	}

	void ConductCensusImpl();

private:
	VProgram(FAllocationContext Context, uint32 Capacity)
		: VCell(Context, &GlobalTrivialEmergentType.Get(Context))
		, PackageMap(Context, Capacity)
	{
	}

	VNameValueMap PackageMap;
	TMap<VUniqueString*, VTupleType*> WeakTupleTypeMap; // Kept alive by VClass archetype entries
	TMap<FTopLevelAssetPath, TWriteBarrier<VValue>> LoadingImportMap;
	TMap<TObjectPtr<UField>, TWriteBarrier<VValue>> ImportMap; // For reverse lookup UField -> VNamedType
	TMap<TObjectPtr<UField>, TWriteBarrier<VValue>> ShapeMap;  // For reverse lookup UStruct -> VShape
	TMap<FUtf8String, TWeakObjectPtr<UVerseModuleClass>> ModuleClassMap;
	TWriteBarrier<VIntrinsics> Intrinsics;
};
} // namespace Verse
#endif // WITH_VERSE_VM
