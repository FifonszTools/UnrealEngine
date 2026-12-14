// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/Utf8String.h"
#include "Misc/Optional.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/TopLevelAssetPath.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VVMCell.h"
#include "VerseVM/VVMNameValueMap.h"

class UPackage;
struct FCoreRedirect;

namespace Verse
{
struct VNamedType;
struct VProgram;
struct VTupleType;
struct VMutableArray;
struct VWeakCellMap;

struct AUTORTFM_DISABLE FVersionedDigest
{
	TWriteBarrier<VArray> Code;
	uint32 EffectiveVerseVersion;
	TArray<FName> DependencyPackageNames;
};

struct FAssetManifest
{
	FUtf8String Code;
	TArray<FUtf8String> DependencyPackages;
	TArray<FSoftObjectPath> ClassImports;
};

struct FImportAsClassImports
{
	TArray<FTopLevelAssetPath> InstancedClasses;
	TArray<FTopLevelAssetPath> ReferencedClasses;
};

struct FImportAsDependencies
{
	TMap<FTopLevelAssetPath, FImportAsClassImports> Prefabs;
};

struct AUTORTFM_DISABLE VPackage : VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(COREUOBJECT_API, VCell);
	COREUOBJECT_API static TGlobalTrivialEmergentTypePtr<&StaticCppClassInfo> GlobalTrivialEmergentType;

	TOptional<FVersionedDigest> Digest;
	TOptional<FAssetManifest> AssetManifest;
	TOptional<FImportAsDependencies> ImportAsDependencies;

	VUniqueString& GetName() const { return *Name; }
	AUTORTFM_ENABLE VUniqueString& GetRootPath() const { return *RootPath; }

	uint32 NumDefinitions() const { return Definitions.Num(); }
	VUniqueString& GetDefinitionName(uint32 Index) const { return Definitions.GetName(Index); }
	VValue GetDefinition(uint32 Index) const { return Definitions.GetValue(Index).Follow(); }
	void AddDefinition(FAllocationContext Context, VUniqueString& Path, VValue Definition) { Definitions.AddValue(Context, Path, Definition); }
	VValue LookupDefinition(FUtf8StringView Path) const { return Definitions.Lookup(Path); }
	template <typename CellType>
	CellType* LookupDefinition(FUtf8StringView Path) const { return Definitions.LookupCell<CellType>(Path); }

	COREUOBJECT_API void NotifyUsedTupleType(FAllocationContext Context, VTupleType* TupleType);
	template <typename FunctorType> // FunctorType is (VTupleType*) -> void
	void ForEachUsedTupleType(FAccessContext Context, FunctorType&& Functor);

	COREUOBJECT_API void NotifyUsedImport(FAllocationContext Context, VNamedType* TypeWithImport);
	template <typename FunctorType> // FunctorType is (VNamedType*) -> void
	void ForEachUsedImport(FunctorType&& Functor);

	void AddSessionMap(FAllocationContext Context, VRef& SessionMap);

	COREUOBJECT_API UPackage* GetUPackage() const;
	COREUOBJECT_API UPackage* GetOrCreateUPackage(FAllocationContext Context);
	COREUOBJECT_API void AddRedirect(FCoreRedirect&& Redirect);
	COREUOBJECT_API void ApplyRedirects();
	COREUOBJECT_API void ResetRedirects();

	COREUOBJECT_API void ResetUETypes();

	static VPackage& New(FAllocationContext Context, VUniqueString& Name, VUniqueString& RootPath, uint32 Capacity)
	{
		return *new (Context.Allocate(FHeap::DestructorAndCensusSpace, sizeof(VPackage))) VPackage(Context, &Name, &RootPath, Capacity);
	}

	COREUOBJECT_API void RecordCells(FAllocationContext Context);

	void ConductCensusImpl();

	static void SerializeLayout(FAllocationContext Context, VPackage*& This, FStructuredArchiveVisitor& Visitor);
	void SerializeImpl(FAllocationContext Context, FStructuredArchiveVisitor& Visitor);

private:
	friend struct VIntrinsics;

	COREUOBJECT_API VPackage(FAllocationContext Context, VUniqueString* InName, VUniqueString* InRootPath, uint32 Capacity);
	~VPackage();

	TWriteBarrier<VUniqueString> Name;
	TWriteBarrier<VUniqueString> RootPath;

	VNameValueMap Definitions;

	// Keep track of tuple types and imports here in addition to the corresponding global maps in VProgram
	// so that during incremental compilation we can populate the global maps with these
	TSet<VTupleType*> WeakUsedTupleTypes;
	TWriteBarrier<VMutableArray> UsedImports;

	TWriteBarrier<VMutableArray> SessionMaps;

	TWriteBarrier<VValue> AssociatedUPackage;
	TArray<FCoreRedirect> Redirects;
};
} // namespace Verse
#endif // WITH_VERSE_VM
