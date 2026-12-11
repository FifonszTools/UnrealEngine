// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "VerseVM/VVMProgram.h"
#include "VerseVM/Inline/VVMMarkStackVisitorInline.h"
#include "VerseVM/Inline/VVMPackageInline.h"
#include "VerseVM/VVMCppClassInfo.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMIntrinsics.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseModuleClass.h"

namespace Verse
{

DEFINE_DERIVED_VCPPCLASSINFO(VProgram);
TGlobalTrivialEmergentTypePtr<&VProgram::StaticCppClassInfo> VProgram::GlobalTrivialEmergentType;

template <typename TVisitor>
void VProgram::VisitReferencesImpl(TVisitor& Visitor)
{
	// Lock while reading PackageMap/LoadingImportMap/ImportMap/ShapeMap from the GC thread
	FCellUniqueLock Lock(Mutex);

	Visitor.Visit(PackageMap, TEXT("PackageMap"));
	for (TPair<FTopLevelAssetPath, TWriteBarrier<VValue>>& Entry : LoadingImportMap)
	{
		Visitor.Visit(Entry.Value, TEXT("LoadingImportMap"));
	}
	Visitor.Visit(ImportMap.begin(), ImportMap.end(), TEXT("ImportMap"));
	Visitor.Visit(ShapeMap.begin(), ShapeMap.end(), TEXT("ShapeMap"));
	Visitor.Visit(Intrinsics, TEXT("Intrinsics"));
}

void VProgram::ConductCensusImpl()
{
	// Lock while modifying WeakTupleTypeMap from the GC thread
	FCellUniqueLock Lock(Mutex);

	for (auto It = WeakTupleTypeMap.CreateIterator(); It; ++It)
	{
		if (!FHeap::IsMarked(It->Value))
		{
			It.RemoveCurrent();
		}
	}
	for (auto It = ModuleClassMap.CreateIterator(); It; ++It)
	{
		if (!It->Value.IsValid())
		{
			It.RemoveCurrent();
		}
	}
}

void VProgram::AddPackage(FAllocationContext Context, VUniqueString& Name, VPackage& Package)
{
	{
		// Lock while modifying PackageMap from the async loading thread
		FCellUniqueLock Lock(Mutex);
		PackageMap.AddValue(Context, Name, VValue(Package));
	}

	Package.ForEachUsedTupleType(Context, [Context, this](VTupleType* UsedTupleType) {
		AddTupleType(Context, UsedTupleType->GetMangledName(), *UsedTupleType);
	});
	Package.ForEachUsedImport([Context, this](VNamedType* TypeWithImport) {
		AddImport(Context, *TypeWithImport); // Will overwrite existing entry if exists
	});
}

void VProgram::RemovePackage(FAccessContext Context, FUtf8StringView VersePackageName)
{
	TOptional<VValue> RemovedValue;
	{
		// Lock while modifying PackageMap/LoadingImportMap/ImportMap/ShapeMap from the main thread
		FCellUniqueLock Lock(Mutex);

		RemovedValue = PackageMap.RemoveValue(Context, VersePackageName);
		if (!RemovedValue)
		{
			return;
		}

		VPackage& RemovedPackage = RemovedValue->StaticCast<VPackage>();
		RemovedPackage.ForEachUsedImport([this](VNamedType* TypeWithImport) {
			UField* ImportedType = TypeWithImport->GetUETypeChecked<UField>();
			LoadingImportMap.Remove(FTopLevelAssetPath(ImportedType));
			ImportMap.Remove(ImportedType);
			ShapeMap.Remove(ImportedType);
		});
	}

	VPackage& RemovedPackage = RemovedValue->StaticCast<VPackage>();
	RemovedPackage.ResetRedirects();

	// TODO(SOL-8667): These should be weak maps so we don't have to iterate through them here.
	RemovedPackage.ForEachUsedTupleType(Context, [Context, &RemovedPackage](VTupleType* UsedTupleType) {
		UsedTupleType->RemoveUStruct(Context, RemovedPackage.GetUPackage());
	});
}

VPackage* VProgram::LookupPackage(FUtf8StringView VersePackageName) const
{
	// Lock reads against package additions and removals on the main thread.
	FCellUniqueLock Lock(Mutex);
	return PackageMap.LookupCell<VPackage>(VersePackageName);
}

VPackage* VProgram::LookupPackageByFName(FName VersePackageName) const
{
	// Lock reads against package additions and removals on the main thread.
	FCellUniqueLock Lock(Mutex);
	return PackageMap.LookupCellByFName<VPackage>(VersePackageName);
}

void VProgram::AddTupleType(FAllocationContext Context, VUniqueString& MangledName, VTupleType& TupleType)
{
	// Lock while modifying WeakTupleTypeMap from the main thread or async loading thread
	FCellUniqueLock Lock(Mutex);
	WeakTupleTypeMap.Add(&MangledName, &TupleType);
}

VTupleType* VProgram::LookupTupleType(FAccessContext Context, VUniqueString& MangledName) const
{
	// Lock while reading WeakTupleTypeMap from the main thread or async loading thread
	FCellUniqueLock Lock(Mutex);
	if (VTupleType* const* Element = WeakTupleTypeMap.Find(&MangledName))
	{
		return static_cast<VTupleType*>(Context.RunWeakReadBarrier(*Element));
	}
	return nullptr;
}

void VProgram::Reset(FAllocationContext Context)
{
	// Lock while reading and modifying PackageMap/WeakTupleTypeMap/LoadingImportMap/ImportMap/ShapeMap from the main thread
	FCellUniqueLock Lock(Mutex);

	for (int32 Index = 0; Index < PackageMap.Num(); ++Index)
	{
		VPackage& VersePackage = GetPackage(Index);
		VersePackage.ResetUETypes();
	}
	PackageMap.Reset(Context);
	WeakTupleTypeMap.Reset();
	LoadingImportMap.Empty();
	ImportMap.Empty();
	ShapeMap.Empty();
	ModuleClassMap.Empty();
}

void VProgram::PrepareImport(FAllocationContext Context, FTopLevelAssetPath ImportPath, VNamedType& TypeWithImport)
{
	// Lock while modifying LoadingImportMap from the main thread
	FCellUniqueLock Lock(Mutex);
	LoadingImportMap.Add(ImportPath, {Context, TypeWithImport});
}

void VProgram::AddImport(FAllocationContext Context, VNamedType& TypeWithImport)
{
	UField* ImportedType = TypeWithImport.GetUETypeChecked<UField>();
	if (UStruct* Struct = Cast<UStruct>(ImportedType))
	{
		V_DIE_IF_MSG(Cast<UVerseClass>(ImportedType) || Cast<UVerseStruct>(ImportedType), "AddImport should only run for non-Verse imports");

		VClass& Class = TypeWithImport.StaticCast<VClass>();
		// clang-format off
		if (Class.NumInherited > 0 && Class.Inherited[0]->GetKind() == VClass::EKind::Class &&
			Class.Inherited[0]->NativeType.Get() != Struct->GetSuperStruct())
		// clang-format on
		{
			// TODO(SOL-9782): Prefabs always declare their superclass as `entity`, which can be wrong.
			// When this doesn't match the Blueprint's actual superclass, creating a shape here is also wrong.
			// Leaving these prefabs out of ShapeMap causes the VM to use the superstruct's shape instead.
			// This is safe because prefabs are always reflected with no additional members.
			V_DIE_UNLESS(Class.GetArchetype().NumEntries == 0);
		}
		else
		{
			VShape* StructShape = Class.CreateShapeForExistingUStruct(Context);

			// Lock while modifying ShapeMap from the main thread
			FCellUniqueLock Lock(Mutex);
			ShapeMap.Add(ImportedType, {Context, *StructShape});
		}
	}

	// Lock while modifying ImportMap from the main thread
	FCellUniqueLock Lock(Mutex);
	LoadingImportMap.Remove(FTopLevelAssetPath(ImportedType));
	ImportMap.Add(ImportedType, {Context, TypeWithImport});
}

VNamedType* VProgram::LookupImport(FAllocationContext Context, UField* ImportedType) const
{
	// Lock while reading ImportMap/LoadingImportMap from the main thread or async loading thread
	FCellUniqueLock Lock(Mutex);

	if (const TWriteBarrier<VValue>* FoundImport = ImportMap.Find(ImportedType))
	{
		return &FoundImport->Get().StaticCast<VNamedType>();
	}
	else if (const TWriteBarrier<VValue>* FoundLoadingImport = LoadingImportMap.Find(FTopLevelAssetPath(ImportedType)))
	{
		return &FoundLoadingImport->Get().StaticCast<VNamedType>();
	}
	return nullptr;
}

VShape* VProgram::LookupShape(FAllocationContext Context, UField* ImportedType) const
{
	// Lock while reading ShapeMap from the main thread
	FCellUniqueLock Lock(Mutex);

	if (const TWriteBarrier<VValue>* FoundShape = ShapeMap.Find(ImportedType))
	{
		return &FoundShape->Get().StaticCast<VShape>();
	}
	return nullptr;
}

VPackage* VProgram::LookupPackage(FAllocationContext Context, UPackage* Package)
{
	// Lock while reading PackageMap from the main thread
	FCellUniqueLock Lock(Mutex);

	for (int32 Index = 0; Index < PackageMap.Num(); ++Index)
	{
		VPackage& VersePackage = GetPackage(Index);
		if (VersePackage.GetUPackage() == Package)
		{
			return &VersePackage;
		}
	}
	return nullptr;
}

UVerseModuleClass* VProgram::LookupModuleClass(FUtf8StringView ScopePath)
{
	FCellUniqueLock Lock(Mutex);

	if (const TWeakObjectPtr<UVerseModuleClass>* Cached = ModuleClassMap.FindByHash(GetTypeHash(ScopePath), ScopePath))
	{
		if (UVerseModuleClass* ModuleClass = Cached->Get())
		{
			return ModuleClass;
		}
	}

	for (uint32 Index = 0; Index < NumPackages(); ++Index)
	{
		VPackage& Package = GetPackage(Index);
		if (UVerseModuleClass* ModuleClass = Cast<UVerseModuleClass>(Package.LookupDefinition(ScopePath).Follow().ExtractUObject()))
		{
			ModuleClassMap.Emplace(FUtf8String(ScopePath), ModuleClass);
			return ModuleClass;
		}
	}
	return nullptr;
}

} // namespace Verse
#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)
