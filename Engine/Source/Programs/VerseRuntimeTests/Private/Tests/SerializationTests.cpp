// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/StringConv.h"
#include "Containers/Utf8String.h"
#include "HAL/IConsoleManager.h"
#include "HAL/Thread.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "Serialization/ArchiveUObject.h"
#include "Serialization/Formatters/BinaryArchiveFormatter.h"
#include "Serialization/Formatters/JsonArchiveInputFormatter.h"
#include "Serialization/Formatters/JsonArchiveOutputFormatter.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/StructuredArchiveAdapters.h"
#include "TestHelpers.h"
#include "Tests/EnsureScope.h"
#include "UObject/Class.h"
#include "UObject/GCObject.h"
#include "UObject/GarbageCollectionSchema.h"
#include "Misc/VersePath.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Verse/VersePathRegistry.h"
#include "VerseRuntimeTests.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/Inline/VVMMapInline.h"
#include "VerseVM/Inline/VVMObjectInline.h"
#include "VerseVM/Inline/VVMPackageInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMBytecode.h"
#include "VerseVM/VVMBytecodeEmitter.h"
#include "VerseVM/VVMBytecodesAndCaptures.h"
#include "VerseVM/VVMCell.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMFloat.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMInt.h"
#include "VerseVM/VVMMap.h"
#include "VerseVM/VVMMutableArray.h"
#include "VerseVM/VVMNativeProcedure.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMProgram.h"
#include "VerseVM/VVMVerseFunction.h"
#include "VerseVM/VVMRational.h"
#include "VerseVM/VVMRef.h"
#include "VerseVM/VVMStructuredArchiveVisitor.h"
#include "VerseVM/VVMTupleType.h"
#include "VerseVM/VVMType.h"
#include "VerseVM/VVMUniqueString.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMValuePrinting.h"
#include "uLang/Common/Common.h"

ULANG_THIRD_PARTY_INCLUDES_START
#include "Misc/AutomationTest.h"
ULANG_THIRD_PARTY_INCLUDES_END

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

BEGIN_DEFINE_SPEC(FVerseVMSerializationTestFixture,
	"VerseVMSerialization",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMSerializationTestFixture)

// Intrinsic classes outside CoreUObject aren't supported in constinit-UObject builds.
#if !UE_WITH_CONSTINIT_UOBJECT
class USerializationTestUObject : public UObject
{
	DECLARE_CLASS_INTRINSIC_NO_CTOR(USerializationTestUObject,
		UObject,
		CLASS_Transient,
		TEXT("/Script/CoreUObject"));

public:
	USerializationTestUObject(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get())
	{
	}

	USerializationTestUObject(FVTableHelper& Helper)
	{
	}

	~USerializationTestUObject()
	{
	}

	DECLARE_FARCHIVE_SERIALIZER(USerializationTestUObject, NO_API)

	virtual void Serialize(FStructuredArchive::FRecord Record) override
	{
		UObject::Serialize(Record);

		Verse::FRunningContext Context = Verse::FRunningContextPromise{};
		Verse::FStructuredArchiveVisitor Visitor(Context, Record.EnterField(TEXT("RestValue")));
		Visitor.Visit(RestValue, TEXT(""));
	}

	Verse::VRestValue RestValue{Verse::VRestValue::UnreachableIfClosed, 0};
};

IMPLEMENT_FARCHIVE_SERIALIZER(USerializationTestUObject)

IMPLEMENT_INTRINSIC_CLASS(USerializationTestUObject, NO_API, UObject, COREUOBJECT_API, TEXT("/Script/CoreUObject"),
	{
		Class->CppClassStaticFunctions = UOBJECT_CPPCLASS_STATICFUNCTIONS_FORCLASS(USerializationTestUObject);
		UE::GC::DeclareIntrinsicMembers(Class, {UE_GC_MEMBER(USerializationTestUObject, RestValue)});
	});
#endif // !UE_WITH_CONSTINIT_UOBJECT

namespace SerializerTest
{
using namespace Verse;

template <typename TCellType>
AUTORTFM_DISABLE TCellType& CreateSample(FRunningContext Context);

template <>
VUniqueString& CreateSample<VUniqueString>(FRunningContext Context)
{
	return VUniqueString::New(Context, FUtf8StringView("A UniqueString"));
}

template <>
VRef& CreateSample<VRef>(FRunningContext Context)
{
	VRef& VarValue = VRef::New(Context);
	VarValue.SetNonTransactionally(Context, VValue(VInt(124)));
	return VarValue;
}

template <>
VRational& CreateSample<VRational>(FRunningContext Context)
{
	return VRational::New(Context, VInt(3), VInt(8));
}

template <>
VArray& CreateSample<VArray>(FRunningContext Context)
{
	return VArray::New(Context, {VValue(VArray::New(Context, FUtf8StringView("One"))),
									VValue(VArray::New(Context, FUtf8StringView("Two"))),
									VValue(VArray::New(Context, FUtf8StringView("Three"))),
									VValue(VArray::New(Context, FUtf8StringView("Four"))),
									VValue(VArray::New(Context, FUtf8StringView("Five")))});
}

template <>
VMutableArray& CreateSample<VMutableArray>(FRunningContext Context)
{
	VRef& Six = VRef::New(Context);
	Six.SetNonTransactionally(Context, VArray::New(Context, FUtf8StringView("Six")));
	return VMutableArray::New(Context, {VValue(VArray::New(Context, FUtf8StringView("One"))),
										   VValue(VArray::New(Context, FUtf8StringView("Two"))),
										   VValue(VArray::New(Context, FUtf8StringView("Three"))),
										   VValue(VArray::New(Context, FUtf8StringView("Four"))),
										   VValue(VArray::New(Context, FUtf8StringView("Five"))),
										   VValue::TransparentRef(Six)});
}

template <>
VMap& CreateSample<VMap>(FRunningContext Context)
{
	TArray<TPair<VValue, VValue>> Pairs = {
		{VValue(VArray::New(Context,   FUtf8StringView("One"))), VValue(VInt(1))},
		{VValue(VArray::New(Context,   FUtf8StringView("Two"))), VValue(VInt(2))},
		{VValue(VArray::New(Context, FUtf8StringView("Three"))), VValue(VInt(3))},
		{VValue(VArray::New(Context,  FUtf8StringView("Four"))), VValue(VInt(4))},
		{VValue(VArray::New(Context,  FUtf8StringView("Five"))), VValue(VInt(5))}
    };
	return VMapBase::New<VMap>(Context, Pairs.Num(), [&](uint32 I) { return Pairs[I]; }).StaticCast<VMap>();
}

template <>
VMutableMap& CreateSample<VMutableMap>(FRunningContext Context)
{
	VRef& Six = VRef::New(Context);
	Six.SetNonTransactionally(Context, VInt(6));
	TArray<TPair<VValue, VValue>> Pairs = {
		{VValue(VArray::New(Context,   FUtf8StringView("One"))),             VValue(VInt(1))},
		{VValue(VArray::New(Context,   FUtf8StringView("Two"))),             VValue(VInt(2))},
		{VValue(VArray::New(Context, FUtf8StringView("Three"))),             VValue(VInt(3))},
		{VValue(VArray::New(Context,  FUtf8StringView("Four"))),             VValue(VInt(4))},
		{VValue(VArray::New(Context,  FUtf8StringView("Five"))),             VValue(VInt(5))},
		{VValue(VArray::New(Context,   FUtf8StringView("Six"))), VValue::TransparentRef(Six)}
    };
	return VMapBase::New<VMutableMap>(Context, Pairs.Num(), [&](uint32 I) { return Pairs[I]; }).StaticCast<VMutableMap>();
}

template <>
VArchetype& CreateSample<VArchetype>(FRunningContext Context)
{
	TArray<VArchetype::VEntry> Entries{
		VArchetype::VEntry::Field(Context, VUniqueString::New(Context, "A"), VValue()),
		VArchetype::VEntry::Constant(Context, VUniqueString::New(Context, "B"), VValue(), VInt{128}),
		VArchetype::VEntry::Field(Context, VUniqueString::New(Context, "C"), VValue()),
	};
	return VArchetype::New(Context, VValue(), Entries);
}

template <>
VProcedure& CreateSample<VProcedure>(FRunningContext Context)
{
	// This test just tests having immediate/variadic operands in the bytecode pass serialization.
	// It does not represent how the actual bytecode would be generated under normal circumstances.

	// TODO: (yiliang.siew) At some point, we should have the serialization tests just roundtrip by having it
	// go from Verse source -> bytecode -> serialization testing instead of hard-coding the bytecode operations like this.
	// It increases the amount of friction to making sweeping changes to the bytecode convention when working on new VM features.
	FEmptyLocationOpEmitter Emitter(Context, 0, 0);

	FRegisterIndex Dest = Emitter.AllocateRegister();
	FConstantIndex ArrayElementA = Emitter.AllocateConstant(VInt{1});
	FConstantIndex ArrayElementB = Emitter.AllocateConstant(VInt{2});
	Emitter.NewArray(Dest, TArray<FValueOperand>{ArrayElementA, ArrayElementB});

	FRegisterIndex Dest2 = Emitter.AllocateRegister();
	FRegisterIndex ObjectRegister = Emitter.AllocateRegister();
	VArchetype& DummyConstructor = VArchetype::New(Context, VValue(), {});
	VProcedure& DummyProc = VProcedure::NewUninitialized(Context, 0, 0, 0, 0, 0, 0, 0, 0);
	VClass& DummyClass = VClass::New(
		Context,
		nullptr,
		&VArray::New(Context, ""),
		&VArray::New(Context, "dummy_class"),
		nullptr,
		nullptr,
		VValue(),
		false,
		VClass::EKind::Class,
		VClass::EFlags::None,
		VClass::EExtraFlags::None,
		{},
		DummyConstructor,
		DummyProc,
		&DummyProc);
	FConstantIndex DummyConstructorRegister = Emitter.AllocateConstant(DummyConstructor);
	FConstantIndex DummyClassRegister = Emitter.AllocateConstant(DummyClass);
	Emitter.NewObject(ObjectRegister, DummyConstructorRegister, DummyClassRegister);
	Emitter.LoadField(Context, Dest2, ObjectRegister, VUniqueString::New(Context, "DummyField"));
	Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));
	return Emitter.MakeProcedure(Context);
}

AUTORTFM_DISABLE void TestToString(FRunningContext Context, VCell& Cell, const TCHAR* ExpectedToString)
{
	FString Result = FString(Cell.ToString(Context, EValueStringFormat::Cells));
	checkf(Result == ExpectedToString, TEXT("Result=\"%s\", ExpectedToString=\"%s\""), *Result, ExpectedToString);
}

template <typename TCellType>
AUTORTFM_DISABLE void TestToString(FRunningContext Context, const TCHAR* ExpectedToString)
{
	TestToString(Context, CreateSample<TCellType>(Context), ExpectedToString);
}

struct FVCellBatch
{
	// Used while saving.
	TMap<VCell*, FPackageIndex> CellToPackageIndex;

	// Used while saving or loading.
	TArray<VCell*> ExportMap;
	FPackageIndex RootCell;

	// The batch identifies cells by their index in the export map, which duplicates any cell whose identity
	// has to survive the round trip. The few such cells the tests reach are referenced by import index
	// instead. Both ends build this table the same way, so it isn't serialized. The real linker resolves
	// these by Verse path.
	TArray<VCell*> ImportMap;

	AUTORTFM_DISABLE FVCellBatch()
		: ImportMap{&*GlobalProgram->GetIntrinsics().MissingProcedure}
	{
		for (int32 Index = 0; Index < ImportMap.Num(); ++Index)
		{
			CellToPackageIndex.Add(ImportMap[Index], FPackageIndex::FromImport(Index));
		}
	}

	AUTORTFM_DISABLE VCell* Resolve(FPackageIndex Index) const
	{
		if (Index.IsNull())
		{
			return nullptr;
		}
		return Index.IsImport() ? ImportMap[Index.ToImport()] : ExportMap[Index.ToExport()];
	}

	AUTORTFM_DISABLE void Serialize(FAllocationContext Context, FStructuredArchiveRecord Record)
	{
		Record.EnterField(TEXT("Root")) << RootCell;

		int32 Num = ExportMap.Num();
		Record.EnterField(TEXT("Num")) << Num;
		if (Record.GetUnderlyingArchive().IsLoading())
		{
			ExportMap.SetNum(Num);
		}

		{
			FStructuredArchiveStream Stream = Record.EnterStream(TEXT("Layouts"));
			for (VCell*& Cell : ExportMap)
			{
				FStructuredArchiveRecord StreamRecord = Stream.EnterElement().EnterRecord();

				const VCppClassInfo* CppClassInfo = nullptr;
				if (StreamRecord.GetUnderlyingArchive().IsLoading())
				{
					FName TypeName;
					StreamRecord.EnterField(TEXT("CellType")) << TypeName;

					CppClassInfo = VCppClassInfoRegistry::GetCppClassInfo(*TypeName.ToString());
					V_DIE_UNLESS_MSG(CppClassInfo != nullptr, "Unable to find class information %ls", *TypeName.ToString());
				}
				else
				{
					CppClassInfo = Cell->GetCppClassInfo();

					FName TypeName(CppClassInfo->Name);
					StreamRecord.EnterField(TEXT("CellType")) << TypeName;
				}

				FStructuredArchiveVisitor Visitor(Context, StreamRecord);
				CppClassInfo->SerializeLayout(Context, Cell, Visitor);
			}
		}

		{
			FStructuredArchiveStream Stream = Record.EnterStream(TEXT("Cells"));
			for (VCell* Cell : ExportMap)
			{
				FStructuredArchiveVisitor Visitor(Context, Stream.EnterElement().EnterRecord());
				Cell->Serialize(Context, Visitor);
			}
		}
	}
};

struct AUTORTFM_DISABLE FVCellBatchArchive : public FArchiveProxy
{
	FVCellBatch& Batch;

	FVCellBatchArchive(FVCellBatch& InBatch, FArchive& Ar)
		: FArchiveProxy(Ar)
		, Batch(InBatch)
	{
	}

	FArchive& operator<<(VCell*& Cell) override
	{
		FPackageIndex PackageIndex;
		if (IsLoading())
		{
			*this << PackageIndex;
			Cell = Batch.Resolve(PackageIndex);
		}
		else
		{
			PackageIndex = Cell ? Batch.CellToPackageIndex[Cell] : FPackageIndex();
			*this << PackageIndex;
		}
		return *this;
	}

	FArchive& operator<<(FSoftObjectPath& Value) override
	{
		return FArchiveUObject::SerializeSoftObjectPath(*this, Value);
	}
};

struct AUTORTFM_DISABLE FVCellBatchHarvester : FArchiveUObject
{
	struct FStackEntry
	{
		VCell* Source;
		VCell* Target;
		int32 Preorder;
		int32 ComponentStart;
	};
	TArray<FStackEntry> Stack;

	TMap<VCell*, int32> Roots;
	TArray<VCell*> ComponentStack;

	VCell* Source = nullptr;

	// Export cells in postorder so non-cyclic values can inspect their children when loaded.
	// Report cycle errors with an iterative implementation of Tarjan's SCC algorithm.
	// TODO: Handle these cycles using placeholders.
	FVCellBatch Harvest(FAllocationContext Context, VCell* RootCell)
	{
		FVCellBatch Batch;

		// Marking imports as completed makes the traversal below skip them, like any other cross edge.
		for (VCell* Cell : Batch.ImportMap)
		{
			Roots.Add(Cell, INT32_MAX);
		}

		int32 Index = 0;
		Stack.Emplace(nullptr, RootCell, 0, 0);
		while (Stack.Num() > 0)
		{
			FStackEntry& Entry = Stack.Top();
			int32& TargetRoot = Roots.FindOrAdd(Entry.Target, 0);

			// 1) When pushed for the first time, assign preorder number and push children.
			if (Entry.Preorder == 0 && TargetRoot == 0)
			{
				Entry.Preorder = TargetRoot = ++Index;
				Entry.ComponentStart = ComponentStack.Num();

				TGuardValue<VCell*> GuardSource(Source, Entry.Target);
				Entry.Target->Serialize(Context, *this);

				continue;
			}

			// 2) After popping children pushed in (1), add to the current component.
			if (Entry.Preorder > 0)
			{
				ComponentStack.Push(Entry.Target);
				if (Roots[Entry.Target] == Entry.Preorder)
				{
					TArrayView<VCell*> Component = MakeArrayView(ComponentStack).RightChop(Entry.ComponentStart);
					for (VCell* Cell : Component)
					{
						// Further incoming edges to this component are forward/cross edges, not back edges.
						Roots[Cell] = INT32_MAX;
					}

					ReportComponent(Batch, Component);

					ComponentStack.SetNum(Entry.ComponentStart, EAllowShrinking::No);
				}
			}

			// 3) Remember the lowest preorder number reachable by back edges.
			if (Entry.Source != nullptr)
			{
				int32& SourceRoot = Roots[Entry.Source];
				if (TargetRoot < SourceRoot)
				{
					SourceRoot = TargetRoot;
				}
			}

			Stack.Pop(EAllowShrinking::No);
		}

		Batch.RootCell = Batch.CellToPackageIndex[RootCell];
		return Batch;
	}

	FArchive& operator<<(VCell*& Target) override
	{
		if (Target)
		{
			Stack.Emplace(Source, Target, 0, 0);
		}
		return *this;
	}

	void ReportComponent(FVCellBatch& Batch, TArrayView<VCell*> Component)
	{
		for (VCell* Cell : Component)
		{
			FPackageIndex PackageIndex = FPackageIndex::FromExport(Batch.ExportMap.Num());
			Batch.CellToPackageIndex.Add(Cell, PackageIndex);
			Batch.ExportMap.Emplace(Cell);
		}
	}
};

void SetCellIndicesMap(FJsonArchiveOutputFormatter& Formatter, TMap<VCell*, FPackageIndex>* CellIndicesMap)
{
	Formatter.SetCellIndicesMap(CellIndicesMap);
}
void SetCellIndicesMap(FBinaryArchiveFormatter& Formatter, TMap<VCell*, FPackageIndex>* CellIndicesMap) {}

template <typename TOutput>
TArray<uint8> TestSerializationOut(FRunningContext Context, VCell* Cell)
{
	FVCellBatch Batch = FVCellBatchHarvester{}.Harvest(Context, Cell);

	TArray<uint8> Buffer;
	FMemoryWriter MemWriter(Buffer);
	FVCellBatchArchive BatchWriter(Batch, MemWriter);

	TOutput Formatter(BatchWriter);
	SetCellIndicesMap(Formatter, &Batch.CellToPackageIndex);

	FStructuredArchive StructuredArchive(Formatter);
	Batch.Serialize(Context, StructuredArchive.Open().EnterRecord());

	return Buffer;
}

void SetResolveCell(FJsonArchiveInputFormatter& Formatter, TFunction<VCell*(const FPackageIndex)>&& ResolveCell)
{
	Formatter.SetResolveCell(MoveTemp(ResolveCell));
}
void SetResolveCell(FBinaryArchiveFormatter& Formatter, TFunction<VCell*(const FPackageIndex)>&& ResolveCell) {}

template <typename TInput>
AUTORTFM_DISABLE VCell* TestSerializationIn(FRunningContext Context, const TArray<uint8>& Buffer)
{
	FVCellBatch Batch;

	FMemoryReader MemReader(Buffer);
	FVCellBatchArchive BatchReader(Batch, MemReader);

	TInput Formatter(BatchReader);
	SetResolveCell(Formatter, [&Batch](const FPackageIndex Index) -> VCell* {
		return Batch.Resolve(Index);
	});

	FStructuredArchive StructuredArchive(Formatter);
	Batch.Serialize(Context, StructuredArchive.Open().EnterRecord());

	return Batch.Resolve(Batch.RootCell);
}

// Perform a persistence test by going: "value -> archive -> value -> archive" and verifying the that stream matches
template <typename TOutput, typename TInput>
AUTORTFM_DISABLE void TestSerialization(FRunningContext Context, VCell* Cell)
{
	TArray<uint8> Buffer = TestSerializationOut<TOutput>(Context, Cell);
	VCell* DupCell = TestSerializationIn<TInput>(Context, Buffer);
	TArray<uint8> DupBuffer = TestSerializationOut<TOutput>(Context, DupCell);

	if (Buffer != DupBuffer)
	{
		FAnsiStringView InputText((char*)Buffer.GetData(), Buffer.Num());
		FAnsiStringView OutputText((char*)DupBuffer.GetData(), DupBuffer.Num());
		UE_LOGF(LogVerseVM, Display, "Input:  %.*s", InputText.Len(), InputText.GetData());
		UE_LOGF(LogVerseVM, Display, "Output: %.*s", OutputText.Len(), OutputText.GetData());

		V_DIE("Buffers should be the same");
	}
}

AUTORTFM_DISABLE void TestSerialization(FRunningContext Context, VCell* Cell)
{
	TestSerialization<FJsonArchiveOutputFormatter, FJsonArchiveInputFormatter>(Context, Cell);
	TestSerialization<FBinaryArchiveFormatter, FBinaryArchiveFormatter>(Context, Cell);
}

template <typename TCellType>
AUTORTFM_DISABLE void TestSerialization(FRunningContext Context)
{
	TestSerialization(Context, &CreateSample<TCellType>(Context));
}

// Round-trips a package that uses a tuple type, then verifies that unloading the loaded package
// unregisters the tuple's UStruct for that package.
AUTORTFM_DISABLE void TestPackageUsedTupleTypes(FRunningContext Context)
{
	VUniqueString& PackageName = VUniqueString::New(Context, "VerseRuntimeTests/SerializationUsedTupleTypesBinary");
	check(GlobalProgram->LookupPackage(PackageName.AsStringView()) == nullptr);

	VPackage& Package = VPackage::New(Context, PackageName, VUniqueString::New(Context, "/VerseRuntimeTests"), 0);
	UPackage* const UEPackage = Package.GetOrCreateUPackage(Context);
	check(UEPackage != nullptr);

	bool bNew = false;
	VTupleType& TupleType = VTupleType::New(Context, *GlobalProgram, VUniqueString::New(Context, "SerializationTestTupleBinary"), 2, bNew);
	check(bNew);
	TupleType.GetElements()[0].Set(Context, *VLogicType::Singleton);
	TupleType.GetElements()[1].Set(Context, *VChar8Type::Singleton);
	Package.NotifyUsedTupleType(Context, &TupleType);

	const TArray<uint8> Buffer = TestSerializationOut<FBinaryArchiveFormatter>(Context, &Package);
	VCell* const LoadedCell = TestSerializationIn<FBinaryArchiveFormatter>(Context, Buffer);
	VPackage& LoadedPackage = LoadedCell->StaticCast<VPackage>();
	check(&LoadedPackage != &Package);
	check(GlobalProgram->LookupPackage(PackageName.AsStringView()) == &LoadedPackage);
	check(LoadedPackage.GetUPackage() == UEPackage);

	TArray<VTupleType*> LoadedUsedTupleTypes;
	LoadedPackage.ForEachUsedTupleType(Context, [&LoadedUsedTupleTypes](VTupleType* UsedTupleType) {
		LoadedUsedTupleTypes.Add(UsedTupleType);
	});
	checkf(LoadedUsedTupleTypes.Num() == 1 && LoadedUsedTupleTypes[0] == &TupleType,
		TEXT("Expected the loaded package to use exactly the original tuple type, found %d used tuple type(s)"), LoadedUsedTupleTypes.Num());

	// Registers through UVerseStruct::Link, the same path a tuple struct loaded from cooked data takes.
	TupleType.GetOrCreateUStruct(Context, UEPackage, /*bIsInstanced*/ false);
	check(TupleType.HasUStruct(Context, UEPackage));

	GlobalProgram->RemovePackage(Context, PackageName.AsStringView());
	check(GlobalProgram->LookupPackage(PackageName.AsStringView()) == nullptr);
	check(!TupleType.HasUStruct(Context, UEPackage));
}

template <typename OutputFormatter, typename InputFormatter>
AUTORTFM_DISABLE void TestPackageMetadataRoundTripWithFormatter(FRunningContext Context, const char* PackageNameChars)
{
	VUniqueString& PackageName = VUniqueString::New(Context, PackageNameChars);
	check(GlobalProgram->LookupPackage(PackageName.AsStringView()) == nullptr);

	VPackage& Package = VPackage::New(Context, PackageName, VUniqueString::New(Context, "/VerseRuntimeTests"), 0);
	Package.GetOrCreateUPackage(Context);

	FVersionedDigest& PublicDigest = Package.Digest.Emplace();
	const FUtf8String PublicDigestCode("TestPublicDigest := module {}");
	PublicDigest.Code.Set(Context, VArray::New(Context, PublicDigestCode));
	PublicDigest.EffectiveVerseVersion = 1;
	PublicDigest.DependencyPackageNames = {FName(TEXT("Verse/Verse"))};

	FAssetManifest& Manifest = Package.AssetManifest.Emplace();
	Manifest.Code = FUtf8String("TestAssetManifest := module {}");
	Manifest.DependencyPackages = {FUtf8String("Verse/Verse"), FUtf8String("VerseEngine/VerseAssets")};
	Manifest.ClassImports = {
		FSoftObjectPath(TEXT("/Game/Test/BP_First.BP_First_C")),
		FSoftObjectPath(TEXT("/Game/Test/BP_Second.BP_Second_C")),
	};

	FImportAsDependencies& Dependencies = Package.ImportAsDependencies.Emplace();
	const FTopLevelAssetPath PrefabPath(TEXT("/Game/Test/PrefabA"), TEXT("PrefabA_C"));
	FImportAsClassImports& PrefabImports = Dependencies.Prefabs.Add(PrefabPath);
	PrefabImports.InstancedClasses = {FTopLevelAssetPath(TEXT("/Game/Test/_Verse"), TEXT("my_device"))};
	PrefabImports.ReferencedClasses = {FTopLevelAssetPath(TEXT("/Game/Test/_Verse"), TEXT("my_tag"))};

	const TArray<uint8> Buffer = TestSerializationOut<OutputFormatter>(Context, &Package);
	VCell* const LoadedCell = TestSerializationIn<InputFormatter>(Context, Buffer);
	VPackage& LoadedPackage = LoadedCell->StaticCast<VPackage>();
	check(&LoadedPackage != &Package);

	check(LoadedPackage.Digest.IsSet());
	const FVersionedDigest& LoadedPublicDigest = LoadedPackage.Digest.GetValue();
	check(LoadedPublicDigest.Code.Get() != nullptr);
	check(LoadedPublicDigest.Code->AsStringView() == FUtf8StringView(PublicDigestCode));
	check(LoadedPublicDigest.EffectiveVerseVersion == PublicDigest.EffectiveVerseVersion);
	check(LoadedPublicDigest.DependencyPackageNames == PublicDigest.DependencyPackageNames);

	check(LoadedPackage.AssetManifest.IsSet());
	check(LoadedPackage.AssetManifest->Code == Manifest.Code);
	check(LoadedPackage.AssetManifest->DependencyPackages == Manifest.DependencyPackages);
	check(LoadedPackage.AssetManifest->ClassImports == Manifest.ClassImports);

	check(LoadedPackage.ImportAsDependencies.IsSet());
	check(LoadedPackage.ImportAsDependencies->Prefabs.Num() == 1);
	const FImportAsClassImports* LoadedPrefab = LoadedPackage.ImportAsDependencies->Prefabs.Find(PrefabPath);
	check(LoadedPrefab != nullptr);
	check(LoadedPrefab->InstancedClasses == PrefabImports.InstancedClasses);
	check(LoadedPrefab->ReferencedClasses == PrefabImports.ReferencedClasses);

	GlobalProgram->RemovePackage(Context, PackageName.AsStringView());
}

AUTORTFM_DISABLE void TestPackageMetadataRoundTrip(FRunningContext Context)
{
	TestPackageMetadataRoundTripWithFormatter<FBinaryArchiveFormatter, FBinaryArchiveFormatter>(Context, "VerseRuntimeTests/SerializationMetadataBinary/Assets");
	TestPackageMetadataRoundTripWithFormatter<FJsonArchiveOutputFormatter, FJsonArchiveInputFormatter>(Context, "VerseRuntimeTests/SerializationMetadataJson/Assets");
}

struct FContextDepthTestVistor : Verse::FAbstractVisitor
{
	AUTORTFM_DISABLE virtual void VisitNonNull(Verse::VCell* InCell, const TCHAR* ElementName) override
	{
		if (!InCell->IsA<Verse::VEmergentType>())
		{
			UpdateContextDepth();
			const_cast<Verse::VCell*>(InCell)->VisitReferences(*this);
		}
	}

	virtual void VisitNonNull(UObject* InObject, const TCHAR* ElementName) override
	{
		UpdateContextDepth();
	}

	virtual void VisitAuxNonNull(void* InAux, const TCHAR* ElementName) override
	{
		UpdateContextDepth();
	}

	virtual bool IsMarked(VCell* InCell, const TCHAR* ElementName) override { return true; }
	virtual void ReportNativeBytes(size_t Bytes) override {}
	virtual void MarkNativeStructAsReachable(VNativeStruct* NativeStruct) override {}

	void UpdateContextDepth()
	{
		int Depth = 0;
		for (Verse::FAbstractVisitor::FReferrerContext* RefCtx = GetContext(); RefCtx != nullptr; RefCtx = RefCtx->GetPrevious())
		{
			++Depth;
		}
		if (Depth > MaxContextDepth)
		{
			MaxContextDepth = Depth;
		}
	}

	int MaxContextDepth = 0;
};

enum class ESerializationMode : uint8
{
	Text,
	Binary,
	UnversionedBinary,
};

class FSerializationTestArchiveProxy : public FArchiveProxy
{
public:
	FSerializationTestArchiveProxy(FArchive& InnerArchive,
		ESerializationMode Mode,
		TMap<TObjectPtr<UObject>, FPackageIndex> const* InObjectToIndexMap,
		TMap<FPackageIndex, TObjectPtr<UObject>> const* InIndexToObjectMap)
		: FArchiveProxy(InnerArchive)
		, ObjectToIndexMap(InObjectToIndexMap)
		, IndexToObjectMap(InIndexToObjectMap)
	{
		SetIsTextFormat(Mode == ESerializationMode::Text);
		SetUseUnversionedPropertySerialization(Mode == ESerializationMode::UnversionedBinary);

		SetUEVer(FPackageFileVersion(VER_UE4_AUTOMATIC_VERSION, EUnrealEngineObjectUE5Version::AUTOMATIC_VERSION));

		// This tells the archive to use whatever custom versions we're explicitly specifying instead of latest.
		SetShouldSkipUpdateCustomVersion(true);
	}

	virtual FArchive& operator<<(FName& Value) override
	{
		check(!IsTextFormat());

		// Serialize names as strings.
		if (IsLoading())
		{
			FString String;
			InnerArchive << String;
			Value = FName(String);
		}
		else
		{
			FString String = Value.ToString();
			InnerArchive << String;
		}
		return *this;
	}

	virtual FArchive& operator<<(UObject*& Value) override
	{
		check(!IsTextFormat());

		// Serialize object pointers by simply saving their path as a string and assuming the same object can be found
		// at that path on load.
		if (IsLoading())
		{
			FPackageIndex Index;
			InnerArchive << Index;

			check(IndexToObjectMap);
			const TObjectPtr<UObject>* Object = IndexToObjectMap->Find(Index);
			checkf(Object, TEXT("Trying to load reference to unknown object with index: %i"), Index.ForDebugging());
			Value = Object->Get();
		}
		else
		{
			check(ObjectToIndexMap);
			const FPackageIndex* Index = ObjectToIndexMap->Find(TObjectPtr<UObject>(Value));
			checkf(Index,
				TEXT("Trying to save reference to unknown object: %s"),
				Value ? *Value->GetFullName() : TEXT("nullptr"));
			InnerArchive << *const_cast<FPackageIndex*>(Index);
		}
		return *this;
	}

	virtual FArchive& operator<<(FObjectPtr& Value) override
	{
		return FArchiveUObject::SerializeObjectPtr(*this, Value);
	}
	virtual FArchive& operator<<(FLazyObjectPtr& Value) override
	{
		return FArchiveUObject::SerializeLazyObjectPtr(*this, Value);
	}
	virtual FArchive& operator<<(FSoftObjectPtr& Value) override
	{
		return FArchiveUObject::SerializeSoftObjectPtr(*this, Value);
	}
	virtual FArchive& operator<<(FSoftObjectPath& Value) override
	{
		return FArchiveUObject::SerializeSoftObjectPath(*this, Value);
	}
	virtual FArchive& operator<<(FWeakObjectPtr& Value) override
	{
		return FArchiveUObject::SerializeWeakObjectPtr(*this, Value);
	}

private:
	TMap<TObjectPtr<UObject>, FPackageIndex> const* ObjectToIndexMap;
	TMap<FPackageIndex, TObjectPtr<UObject>> const* IndexToObjectMap;
};

TArray<uint8> TestUObjectSerializationOut(ESerializationMode Mode, UObject* Object)
{
	TMap<TObjectPtr<UObject>, FPackageIndex> ObjectToIndexMap;
	ObjectToIndexMap.Add(TObjectPtr<UObject>(), FPackageIndex());
	ObjectToIndexMap.Add(TObjectPtr<UObject>(Object), FPackageIndex::FromExport(0));

	TArray<uint8> Buffer;
	FMemoryWriter WriterAr(Buffer, true);
	FSerializationTestArchiveProxy TestSerializationArchiveProxy(WriterAr, Mode, &ObjectToIndexMap, nullptr);
	UE_AUTORTFM_OPEN
	{
		if (Mode == ESerializationMode::Text)
		{
			FJsonArchiveOutputFormatter JsonArchiveFormatter(TestSerializationArchiveProxy);
			FStructuredArchive StructuredArchive(JsonArchiveFormatter);
			JsonArchiveFormatter.SetObjectIndicesMap(&ObjectToIndexMap);

			// Serialize the instance.
			FStructuredArchive::FSlot RootSlot = StructuredArchive.Open();
			Object->Serialize(RootSlot.EnterRecord());
		}
		else
		{
			FBinaryArchiveFormatter BinaryArchiveFormatter(TestSerializationArchiveProxy);
			FStructuredArchive StructuredArchive(BinaryArchiveFormatter);

			// Serialize the instance.
			FStructuredArchive::FSlot RootSlot = StructuredArchive.Open();
			Object->Serialize(RootSlot.EnterRecord());
		}
	};

	return Buffer;
}

UObject* TestUObjectSerializationIn(ESerializationMode Mode, UClass* Class, const TArray<uint8>& Buffer)
{
	UObject* OutObject = NewObject<UObject>(GetTransientPackage(), Class);

	TMap<FPackageIndex, TObjectPtr<UObject>> IndexToObjectMap;
	IndexToObjectMap.Add(FPackageIndex(), TObjectPtr<UObject>());
	IndexToObjectMap.Add(FPackageIndex::FromExport(0), TObjectPtr<UObject>(OutObject));

	UE_AUTORTFM_OPEN
	{
		FMemoryReader ReaderAr(Buffer, true);
		FSerializationTestArchiveProxy TestSerializationArchiveProxy(ReaderAr, Mode, nullptr, &IndexToObjectMap);

		if (Mode == ESerializationMode::Text)
		{
			FJsonArchiveInputFormatter JsonArchiveFormatter(
				TestSerializationArchiveProxy,
				[OutObject, &IndexToObjectMap](const FPackageIndex Index) FORCENOINLINE -> UObject* {
					if (Index.IsNull())
					{
						return nullptr;
					}
					else
					{
						check(Index.IsExport());
						TObjectPtr<UObject>* Found = IndexToObjectMap.Find(Index);
						check(Found != nullptr);
						return (*Found).Get();
					}
				});
			FStructuredArchive StructuredArchive(JsonArchiveFormatter);

			// Deserialize the instance.
			FStructuredArchive::FSlot RootSlot = StructuredArchive.Open();
			OutObject->Serialize(RootSlot.EnterRecord());
		}
		else
		{
			FBinaryArchiveFormatter BinaryArchiveFormatter(TestSerializationArchiveProxy);
			FStructuredArchive StructuredArchive(BinaryArchiveFormatter);

			// Deserialize the instance.
			FStructuredArchive::FSlot RootSlot = StructuredArchive.Open();
			OutObject->Serialize(RootSlot.EnterRecord());
		}
	};

	return OutObject;
}

// Perform a persistence test by going: "value -> archive -> value -> archive" and verifying the that stream matches
void TestUObjectSerialization(ESerializationMode Mode, UObject* Object)
{
	TArray<uint8> Buffer = TestUObjectSerializationOut(Mode, Object);
	FAnsiStringView Text((char*)Buffer.GetData(), Buffer.Num());

	UObject* DupObject = TestUObjectSerializationIn(Mode, Object->GetClass(), Buffer);

	TArray<uint8> DupBuffer = TestUObjectSerializationOut(Mode, DupObject);

	check(Buffer == DupBuffer);
}

#if !UE_WITH_CONSTINIT_UOBJECT
template <typename TCreateValueFunc>
void TestUObjectSerialization(FRunningContext Context, const TCreateValueFunc& CreateValueFunc)
{
	USerializationTestUObject* RootObject = NewObject<USerializationTestUObject>();
	RootObject->AddToRoot();

	RootObject->RestValue.Set(Context, CreateValueFunc());

	TestUObjectSerialization(ESerializationMode::Text, RootObject);
	TestUObjectSerialization(ESerializationMode::Binary, RootObject);
	TestUObjectSerialization(ESerializationMode::UnversionedBinary, RootObject);

	RootObject->RemoveFromRoot();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
}
#endif // !UE_WITH_CONSTINIT_UOBJECT

// Helper cell similar to VFailureContext that allows for complicated circular references
struct AUTORTFM_DISABLE VCycleTest : VCell
{
	DECLARE_DERIVED_VCPPCLASSINFO(COREUOBJECT_API, VCell);
	COREUOBJECT_API static TGlobalTrivialEmergentTypePtr<&StaticCppClassInfo> GlobalTrivialEmergentType;

	TWriteBarrier<VCycleTest> FirstChild;
	TWriteBarrier<VCycleTest> Next;
	TWriteBarrier<VCycleTest> Prev;
	TWriteBarrier<VCycleTest> Parent;
	TWriteBarrier<VValue> Index;

	static VCycleTest& New(FAllocationContext Context, int InIndex)
	{
		return *new (Context.AllocateFastCell(sizeof(VCycleTest))) VCycleTest(Context, InIndex);
	}

	static void SerializeLayout(FAllocationContext Context, VCycleTest*& This, FStructuredArchiveVisitor& Visitor)
	{
		if (Visitor.IsLoading())
		{
			This = &VCycleTest::New(Context, 0);
		}
	}

	void SerializeImpl(FAllocationContext Context, FStructuredArchiveVisitor& Visitor)
	{
		VisitReferencesImpl(Visitor);
	}

private:
	VCycleTest(FAllocationContext Context, int InIndex)
		: VCell(Context, &GlobalTrivialEmergentType.Get(Context))
		, Index(Context, VInt(InIndex))
	{
	}
};

DEFINE_DERIVED_VCPPCLASSINFO(VCycleTest);
TGlobalTrivialEmergentTypePtr<&VCycleTest::StaticCppClassInfo> VCycleTest::GlobalTrivialEmergentType;

template <typename TVisitor>
void VCycleTest::VisitReferencesImpl(TVisitor& Visitor)
{
	Visitor.Visit(FirstChild, TEXT("FirstChild"));
	Visitor.Visit(Next, TEXT("Next"));
	Visitor.Visit(Prev, TEXT("Prev"));
	Visitor.Visit(Parent, TEXT("Parent"));
	Visitor.Visit(Index, TEXT("Index"));
}

AUTORTFM_DISABLE void ForceGC()
{
	// Delete what we have created
	FIOContext::Create([](FIOContext Context) {
		FHeap::EnableExternalControl(Context);
		FHeap::ExternallySynchronouslyStartGC(Context);
		while (!FHeap::IsGCTerminationPendingExternalSignal(Context))
			;
		FHeap::ExternallySynchronouslyTerminateGC(Context);
		FHeap::DisableExternalControl();
	});
}

AUTORTFM_DISABLE TArray<VCycleTest*> CreateCycleCells(FRunningContext Context, int Count)
{
	TArray<VCycleTest*> Cells;
	for (int Index = 0; Index < Count; ++Index)
	{
		Cells.Emplace(&VCycleTest::New(Context, Index));
	}
	return Cells;
}

AUTORTFM_DISABLE VCycleTest* CreateSimpleChain(FRunningContext Context)
{
	TArray<VCycleTest*> Cells = CreateCycleCells(Context, 7);
	for (int Index = 0; Index < Cells.Num() - 1; ++Index)
	{
		Cells[Index]->Next.Set(Context, Cells[Index + 1]);
	}
	return Cells[0];
}

AUTORTFM_DISABLE VCycleTest* CreateSingleCycle(FRunningContext Context)
{
	TArray<VCycleTest*> Cells = CreateCycleCells(Context, 7);
	for (int Index = 0; Index < Cells.Num(); ++Index)
	{
		Cells[Index]->Next.Set(Context, Cells[(Index + 1) % Cells.Num()]);
	}
	return Cells[0];
}

AUTORTFM_DISABLE VCycleTest* CreateDoubleCycle(FRunningContext Context)
{
	TArray<VCycleTest*> Cells = CreateCycleCells(Context, 7);
	for (int Index = 0; Index < Cells.Num(); ++Index)
	{
		Cells[Index]->Next.Set(Context, Cells[(Index + 1) % Cells.Num()]);
		Cells[Index]->Prev.Set(Context, Cells[(Index + Cells.Num() - 1) % Cells.Num()]);
	}
	return Cells[0];
}

AUTORTFM_DISABLE VCycleTest* CreateComplexTreeWithParentPointers(FRunningContext Context)
{
	TArray<VCycleTest*> Cells = CreateCycleCells(Context, 7);
	Cells[0]->FirstChild.Set(Context, Cells[1]);
	Cells[1]->Parent.Set(Context, Cells[0]);
	Cells[1]->Next.Set(Context, Cells[2]);
	Cells[2]->Parent.Set(Context, Cells[0]);
	Cells[2]->Next.Set(Context, Cells[3]);
	Cells[2]->Prev.Set(Context, Cells[1]);
	Cells[2]->FirstChild.Set(Context, Cells[5]);
	Cells[3]->Parent.Set(Context, Cells[0]);
	Cells[3]->Next.Set(Context, Cells[4]);
	Cells[3]->Prev.Set(Context, Cells[2]);
	Cells[4]->Parent.Set(Context, Cells[0]);
	Cells[4]->Prev.Set(Context, Cells[3]);
	Cells[5]->Parent.Set(Context, Cells[2]);
	Cells[5]->Next.Set(Context, Cells[6]);
	Cells[6]->Parent.Set(Context, Cells[2]);
	Cells[6]->Prev.Set(Context, Cells[5]);
	return Cells[0];
}

AUTORTFM_DISABLE VCycleTest* CreateComplexTreeWithoutParentPointers(FRunningContext Context)
{
	TArray<VCycleTest*> Cells = CreateCycleCells(Context, 7);
	Cells[0]->FirstChild.Set(Context, Cells[1]);
	Cells[1]->Next.Set(Context, Cells[2]);
	Cells[2]->Next.Set(Context, Cells[3]);
	Cells[2]->Prev.Set(Context, Cells[1]);
	Cells[2]->FirstChild.Set(Context, Cells[5]);
	Cells[3]->Next.Set(Context, Cells[4]);
	Cells[3]->Prev.Set(Context, Cells[2]);
	Cells[4]->Prev.Set(Context, Cells[3]);
	Cells[5]->Next.Set(Context, Cells[6]);
	Cells[6]->Prev.Set(Context, Cells[5]);
	return Cells[0];
}

#if !UE_WITH_CONSTINIT_UOBJECT
// Roots a holder object, plus an old and a new object to replace references to it with, for the lifetime of the scope.
struct FReplaceReferencesTestObjects
{
	FReplaceReferencesTestObjects()
		: Holder(NewObject<USerializationTestUObject>())
		, Old(NewObject<USerializationTestUObject>())
		, New(NewObject<USerializationTestUObject>())
	{
		Holder->AddToRoot();
		Old->AddToRoot();
		New->AddToRoot();
	}

	~FReplaceReferencesTestObjects()
	{
		Holder->RemoveFromRoot();
		Old->RemoveFromRoot();
		New->RemoveFromRoot();
	}

	USerializationTestUObject* Holder;
	USerializationTestUObject* Old;
	USerializationTestUObject* New;
};

// Runs the kind of archive that object replacement (e.g. on reinstancing) uses over the holder.
AUTORTFM_DISABLE void ReplaceObjectReferences(UObject* Holder, UObject* Old, UObject* New)
{
	const TMap<UObject*, UObject*> ReplacementMap{
		{Old, New}
    };
	FArchiveReplaceObjectRef<UObject> ReplaceAr(Holder, ReplacementMap);
}

// Creates an instance of the Verse struct `s := struct{ObjectField:UObject, IntField:int}`.
AUTORTFM_DISABLE VValueObject& CreateStructWithObjectField(FRunningContext Context, UObject* ObjectField, int32 IntField)
{
	VPackage& Package = VPackage::New(Context, VUniqueString::New(Context, ""), VUniqueString::New(Context, ""), 0);

	TArray<VArchetype::VEntry> Entries{
		VArchetype::VEntry::Field(Context, VUniqueString::New(Context, "(s:)ObjectField"), VValue()),
		VArchetype::VEntry::Field(Context, VUniqueString::New(Context, "(s:)IntField"), VValue()),
	};

	FEmptyLocationOpEmitter Emitter(Context, 0, 0);
	Emitter.Return(Emitter.AllocateConstant(GlobalFalse()));
	VProcedure& Constructor = Emitter.MakeProcedure(Context);

	VArchetype& NewArchetype = VArchetype::New(Context, VValue(), Entries);
	VClass& NewClass = VClass::New(
		Context,
		&Package,
		&VArray::New(Context, ""),
		&VArray::New(Context, "s"),
		nullptr,
		nullptr,
		VValue(),
		false,
		VClass::EKind::Struct,
		VClass::EFlags::None,
		VClass::EExtraFlags::None,
		{},
		NewArchetype,
		Constructor);

	VValueObject& Struct = NewClass.NewVObject(Context, NewClass.GetArchetype());
	Struct.SetField(Context, VUniqueString::New(Context, "(s:)ObjectField"), VValue(ObjectField));
	Struct.SetField(Context, VUniqueString::New(Context, "(s:)IntField"), VValue::FromInt32(IntField));
	return Struct;
}

AUTORTFM_DISABLE VValue LoadStructField(FRunningContext Context, VValueObject& Struct, const char* FieldName)
{
	FOpResult Result = Struct.LoadField(Context, VUniqueString::New(Context, FieldName));
	check(Result.IsReturn());
	return Result.Value.Follow();
}

AUTORTFM_DISABLE VMap& CreateMapOfOneEntry(FRunningContext Context, VValue Key, VValue Value)
{
	TArray<TPair<VValue, VValue>> Pairs = {
		{Key, Value}
    };
	return VMapBase::New<VMap>(Context, Pairs.Num(), [&](uint32 I) { return Pairs[I]; }).StaticCast<VMap>();
}
#endif // !UE_WITH_CONSTINIT_UOBJECT

} // namespace SerializerTest

void FVerseVMSerializationTestFixture::Define()
{
	using namespace Verse;
	using namespace UE;

	Describe("ToString and serialization tests", [this]() FORCENOINLINE {
		It("Test VCell types", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) FORCENOINLINE {
				SerializerTest::TestToString<VUniqueString>(Context,
					TEXT("UniqueString(\"A UniqueString\")"));
				SerializerTest::TestSerialization<VUniqueString>(Context);

				SerializerTest::TestToString<VRef>(Context,
					TEXT("Ref(124)"));

				SerializerTest::TestToString<VRational>(Context,
					TEXT("Rational(3/8)"));
				SerializerTest::TestSerialization<VRational>(Context);

				SerializerTest::TestToString(Context,
					GlobalFalse(),
					TEXT("false"));
				SerializerTest::TestSerialization(Context, &GlobalFalse());

				SerializerTest::TestToString(Context,
					GlobalTrue(),
					TEXT("true"));
				SerializerTest::TestSerialization(Context, &GlobalTrue());

				SerializerTest::TestToString(Context,
					VHeapInt::FromInt64(Context, 0),
					TEXT("HeapInt(+0h)"));
				SerializerTest::TestSerialization(Context, &VHeapInt::FromInt64(Context, 0));

				SerializerTest::TestToString(Context,
					VHeapInt::FromInt64(Context, -12345),
					TEXT("HeapInt(- 00003039h)"));
				SerializerTest::TestSerialization(Context, &VHeapInt::FromInt64(Context, -12345));

				SerializerTest::TestToString(Context,
					VHeapInt::FromInt64(Context, 12345),
					TEXT("HeapInt(+ 00003039h)"));
				SerializerTest::TestSerialization(Context, &VHeapInt::FromInt64(Context, +12345));

				SerializerTest::TestToString(Context,
					VHeapInt::FromInt64(Context, 123456789012345ll),
					TEXT("HeapInt(+ 00007048 860DDF79h)"));
				SerializerTest::TestSerialization(Context, &VHeapInt::FromInt64(Context, 123456789012345ll));

				SerializerTest::TestToString<VArray>(Context,
					TEXT("Array(Array(\"One\"), Array(\"Two\"), Array(\"Three\"), Array(\"Four\"), Array(\"Five\"))"));
				SerializerTest::TestSerialization<VArray>(Context);

				SerializerTest::TestToString<VMutableArray>(Context,
					TEXT("MutableArray(Array(\"One\"), Array(\"Two\"), Array(\"Three\"), Array(\"Four\"), Array(\"Five\"), TransparentRef(Array(\"Six\")))"));
				SerializerTest::TestSerialization<VMutableArray>(Context);

				{
					VMutableArray& Array = VMutableArray::New(Context);
					SerializerTest::TestToString(Context, Array,
						TEXT("MutableArray()"));
					SerializerTest::TestSerialization(Context, &Array);
				}

				SerializerTest::TestToString<VArchetype>(Context,
					TEXT("Archetype(\n\tUniqueString(\"A\") : Entry(Value: Uninitialized, IsConstant: false, HasDefaultValueExpression: false, IsNative: false))\n\tUniqueString(\"B\") : Entry(Value: 128, IsConstant: true, HasDefaultValueExpression: true, IsNative: false))\n\tUniqueString(\"C\") : Entry(Value: Uninitialized, IsConstant: false, HasDefaultValueExpression: false, IsNative: false))\n)"));

				SerializerTest::TestToString<VMap>(Context,
					TEXT("Map(Array(\"One\") => 1, Array(\"Two\") => 2, Array(\"Three\") => 3, Array(\"Four\") => 4, Array(\"Five\") => 5)"));
				SerializerTest::TestSerialization<VMap>(Context);

				SerializerTest::TestToString<VMutableMap>(Context,
					TEXT("MutableMap(Array(\"One\") => 1, Array(\"Two\") => 2, Array(\"Three\") => 3, Array(\"Four\") => 4, Array(\"Five\") => 5, Array(\"Six\") => TransparentRef(6))"));
				SerializerTest::TestSerialization<VMutableMap>(Context);

				SerializerTest::TestSerialization<VProcedure>(Context);

				{
					VArray& Array = VArray::New(Context, {VValue::FromInt32(1), VValue::FromInt32(2), VValue::FromInt32(3)});
					SerializerTest::TestSerialization(Context, &Array);
				}

				{
					VArray& Array = VArray::New(Context, {VValue::Char(0x0), VValue::Char(0x12), VValue::Char(0xff)});
					SerializerTest::TestSerialization(Context, &Array);
				}

				{
					VArray& Array = VArray::New(Context, {VValue::Char32(0x0), VValue::Char32(0x1234), VValue::Char32(0xffffffff)});
					SerializerTest::TestSerialization(Context, &Array);
				}

				{
					VArray& Array = VArray::New(Context, {VValue::Char(0x0), VValue::Char(0x12), VValue::Char(0xff),
															 VValue::Char32(0x0), VValue::Char32(0x1234), VValue::Char32(0xffffffff),
															 VValue::Char(0x0), VValue::Char(0x12), VValue::Char(0xff)});
					SerializerTest::TestSerialization(Context, &Array);
				}

				{
					VArray& Array = VArray::New(Context, {VValue::FromInt32(1), VValue::FromInt32(2), VValue(SerializerTest::CreateSample<VArray>(Context))});
					SerializerTest::TestSerialization(Context, &Array);
				}

				{
					VMutableArray& Array = VMutableArray::New(Context, {VValue::FromInt32(1), VValue::FromInt32(2)});
					Array.AddValue(Context, VValue(SerializerTest::CreateSample<VArray>(Context)));
					SerializerTest::TestSerialization(Context, &Array);
				}
			});
		});
	});

	Describe("FAbstractVisitor", [this]() FORCENOINLINE {
		It("Test context depth", [this]() FORCENOINLINE {
			static constexpr int TestDepth = 5;
			VMutableArray* RootArray = nullptr;
			WithRunningContextAndFrankenGC([this, &RootArray](FRunningContext Context) FORCENOINLINE {
				RootArray = &VMutableArray::New(Context);
				VMutableArray* Current = RootArray;
				for (int I = 0; I < TestDepth - 1; ++I)
				{
					VMutableArray* Next = &VMutableArray::New(Context);
					Current->AddValue(Context, VValue(*Next));
					Current = Next;
				}
				SerializerTest::FContextDepthTestVistor Visitor;
				RootArray->VisitReferences(Visitor);

				// The context depth will be one shy of the actual cell/uobject depth
				TestEqual("Depth of visitor contexts", Visitor.MaxContextDepth, TestDepth - 1);
			});
			SerializerTest::ForceGC();
		});
	});

	Describe("Cycle Tests", [this]() FORCENOINLINE {
		It("Simple chain reference", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) FORCENOINLINE {
				VCell* Cell = SerializerTest::CreateSimpleChain(Context);
				SerializerTest::TestSerialization(Context, Cell);
			});
			SerializerTest::ForceGC();
		});

		It("Simple single circular reference", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) FORCENOINLINE {
				VCell* Cell = SerializerTest::CreateSingleCycle(Context);
				SerializerTest::TestSerialization(Context, Cell);
			});
			SerializerTest::ForceGC();
		});

		It("Simple double circular reference", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) FORCENOINLINE {
				VCell* Cell = SerializerTest::CreateDoubleCycle(Context);
				SerializerTest::TestSerialization(Context, Cell);
			});
			SerializerTest::ForceGC();
		});

		It("Complex list with parent pointers", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) FORCENOINLINE {
				VCell* Cell = SerializerTest::CreateComplexTreeWithParentPointers(Context);
				SerializerTest::TestSerialization(Context, Cell);
			});
			SerializerTest::ForceGC();
		});

		It("Complex list without parent pointers", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VCell* Cell = SerializerTest::CreateComplexTreeWithoutParentPointers(Context);
				SerializerTest::TestSerialization(Context, Cell);
			});
			SerializerTest::ForceGC();
		});
	});

#if !UE_WITH_CONSTINIT_UOBJECT
	Describe("UObject and VCell Serialization", [this]() FORCENOINLINE {
		It("UObject and simple values", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				SerializerTest::TestUObjectSerialization(Context, []() { return VValue::Char(0x0); });
				SerializerTest::TestUObjectSerialization(Context, []() { return VValue::Char(0x12); });
				SerializerTest::TestUObjectSerialization(Context, []() { return VValue::Char(0xff); });
				SerializerTest::TestUObjectSerialization(Context, []() { return VValue::Char32(0x0); });
				SerializerTest::TestUObjectSerialization(Context, []() { return VValue::Char32(0x1234); });
				SerializerTest::TestUObjectSerialization(Context, []() { return VValue::Char32(0xffffffff); });

				SerializerTest::TestUObjectSerialization(Context, []() { return VValue(); });
			});
		});
	});

	Describe("Reference-replacing archives", [this]() FORCENOINLINE {
		It("replaces an object reference held by a struct field", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) FORCENOINLINE {
				SerializerTest::FReplaceReferencesTestObjects Objects;
				VValueObject& Struct = SerializerTest::CreateStructWithObjectField(Context, Objects.Old, 42);
				Objects.Holder->RestValue.Set(Context, VValue(Struct));

				SerializerTest::ReplaceObjectReferences(Objects.Holder, Objects.Old, Objects.New);

				VValue ObjectField = SerializerTest::LoadStructField(Context, Struct, "(s:)ObjectField");
				TestTrue("Object field is still an object", ObjectField.IsUObject());
				TestTrue("Object field holds the replacement", ObjectField.ExtractUObject() == Objects.New);
				VValue IntField = SerializerTest::LoadStructField(Context, Struct, "(s:)IntField");
				TestTrue("Int field is unchanged", IntField.IsInt32() && IntField.AsInt32() == 42);

				Objects.Holder->RestValue.Set(Context, VValue());
			});
			SerializerTest::ForceGC();
		});

		It("replaces an object reference held by a map value", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) FORCENOINLINE {
				SerializerTest::FReplaceReferencesTestObjects Objects;
				VMap& Map = SerializerTest::CreateMapOfOneEntry(Context, VValue(VInt(1)), VValue(Objects.Old));
				Objects.Holder->RestValue.Set(Context, VValue(Map));

				SerializerTest::ReplaceObjectReferences(Objects.Holder, Objects.Old, Objects.New);

				TestEqual("Map size is unchanged", Map.Num(), 1u);
				VValue Value = Map.Find(Context, VValue(VInt(1)));
				TestTrue("Map value is an object", Value.IsUObject());
				TestTrue("Map value holds the replacement", Value.ExtractUObject() == Objects.New);

				Objects.Holder->RestValue.Set(Context, VValue());
			});
			SerializerTest::ForceGC();
		});

		It("ensures and leaves a map key unchanged when the archive replaces it", [this]() FORCENOINLINE {
			// Replacing a key would change its hash, so keys are not written back. The value in the same entry still is.
			WithRunningContextAndFrankenGC([this](FRunningContext Context) FORCENOINLINE {
				SerializerTest::FReplaceReferencesTestObjects Objects;
				VMap& Map = SerializerTest::CreateMapOfOneEntry(Context, VValue(Objects.Old), VValue(Objects.Old));
				Objects.Holder->RestValue.Set(Context, VValue(Map));

				{
					// Re-arm ensures so the expected one fires even if this test already ran in this process, and keep a
					// handled ensure from breaking into an attached debugger.
					ResetEnsureState();
					IConsoleVariable* EnsureBreakCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("core.EnsureBreakEnabled"));
					const bool bEnsureBreakEnabled = EnsureBreakCVar && EnsureBreakCVar->GetBool();
					if (EnsureBreakCVar)
					{
						EnsureBreakCVar->Set(false);
					}

					{
						// Captures the expected ensure, so it isn't counted as a failure by the test program.
						FEnsureScope EnsureScope([](const FEnsureHandlerArgs& Args) {
							return Args.Message && FCString::Strstr(Args.Message, TEXT("replaced a Verse map key"));
						});
						SerializerTest::ReplaceObjectReferences(Objects.Holder, Objects.Old, Objects.New);
#if DO_ENSURE
						TestEqual("Replacing a map key ensures", EnsureScope.GetCount(), 1);
#endif
					}

					if (EnsureBreakCVar)
					{
						EnsureBreakCVar->Set(bEnsureBreakEnabled);
					}
				}

				TestEqual("Map size is unchanged", Map.Num(), 1u);
				TestTrue("Stored key is unchanged", Map.GetKey(0).ExtractUObject() == Objects.Old);
				VValue OldKeyLookup = Map.Find(Context, VValue(Objects.Old));
				TestTrue("Lookup by the original key finds the entry", OldKeyLookup.IsUObject());
				TestTrue("Value in the same entry holds the replacement", OldKeyLookup.ExtractUObject() == Objects.New);
				VValue NewKeyLookup = Map.Find(Context, VValue(Objects.New));
				TestTrue("Lookup by the replacement key finds nothing", NewKeyLookup.IsUninitialized());

				Objects.Holder->RestValue.Set(Context, VValue());
			});
			SerializerTest::ForceGC();
		});

		It("replaces an object reference held by an array element", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) FORCENOINLINE {
				SerializerTest::FReplaceReferencesTestObjects Objects;
				VArray& Array = VArray::New(Context, {VValue::FromInt32(7), VValue(Objects.Old)});
				Objects.Holder->RestValue.Set(Context, VValue(Array));

				SerializerTest::ReplaceObjectReferences(Objects.Holder, Objects.Old, Objects.New);

				TestEqual("Array size is unchanged", Array.Num(), 2u);
				TestTrue("Non-object element is unchanged", Array.GetValue(0).IsInt32() && Array.GetValue(0).AsInt32() == 7);
				TestTrue("Object element holds the replacement", Array.GetValue(1).ExtractUObject() == Objects.New);

				Objects.Holder->RestValue.Set(Context, VValue());
			});
			SerializerTest::ForceGC();
		});
	});
#endif // !UE_WITH_CONSTINIT_UOBJECT

	Describe("VPackage", [this]() FORCENOINLINE {
		It("keeps used tuple types across a round trip so unloading removes their UStructs", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				SerializerTest::TestPackageUsedTupleTypes(Context);
			});
		});

		It("round-trips AssetManifest and ImportAsDependencies across binary and JSON formatters", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				SerializerTest::TestPackageMetadataRoundTrip(Context);
			});
		});
	});

	Describe("Named Parameter Serialization", [this]() FORCENOINLINE {
		It("Named Parameter Serialization", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 0, 2);

				VUniqueString& V0Str = VUniqueString::New(Context, "V0");
				VUniqueString& V1Str = VUniqueString::New(Context, "V1");

				FRegisterIndex ArgReg0 = Emitter.Argument(0);
				Emitter.NamedParameters.Emplace(Context, V0Str, ArgReg0);
				FRegisterIndex ArgReg1 = Emitter.Argument(1);
				Emitter.NamedParameters.Emplace(Context, V1Str, ArgReg1);

				FRegisterIndex ResReg = Emitter.AllocateRegister();
				Emitter.Sub(ResReg, ArgReg0, ArgReg1);
				Emitter.Return(ResReg);

				VFunction& OrigFunc = MakeFunction(Context, Emitter);
				VProcedure& OrigProc = OrigFunc.Procedure.Get().StaticCast<VProcedure>();
				SerializerTest::TestSerialization(Context, &OrigProc);

				// serialize, then deserialize the procedure and reconstruct the function, first from Json, then Binary data.
				TArray<uint8> BuffJson = SerializerTest::TestSerializationOut<FJsonArchiveOutputFormatter>(Context, &OrigProc);
				VProcedure* ProcJson = (VProcedure*)SerializerTest::TestSerializationIn<FJsonArchiveInputFormatter>(Context, BuffJson);
				VFunction& FuncJson = VFunction::New(Context, *ProcJson, GlobalFalse());

				TArray<uint8> BuffBinary = SerializerTest::TestSerializationOut<FBinaryArchiveFormatter>(Context, &OrigProc);
				VProcedure* ProcBinary = (VProcedure*)SerializerTest::TestSerializationIn<FBinaryArchiveFormatter>(Context, BuffBinary);
				VFunction& FuncBinary = VFunction::New(Context, *ProcBinary, GlobalFalse());

				TArray<TWriteBarrier<VUniqueString>> NamedArgs{
					{Context, V0Str},
					{Context, V1Str}
                };
				for (int32 I = 0; I < 32; ++I)
				{
					TArray<VValue, TInlineAllocator<8>> NamedArgVals;

					if (I & 1)
					{
						NamedArgVals.Add(VInt(I));
						NamedArgVals.Add(VInt(100));
					}
					else
					{
						NamedArgVals.Add(VInt(100));
						NamedArgVals.Add(VInt(I));
					}

					// run the original, json and binary functions, and compare their outputs
					FOpResult ResultOrig = TransactThenInvoke(Context, OrigFunc, TArray<VValue, TInlineAllocator<8>>{}, NamedArgs, NamedArgVals);
					FOpResult ResultJson = TransactThenInvoke(Context, FuncJson, TArray<VValue, TInlineAllocator<8>>{}, NamedArgs, NamedArgVals);
					FOpResult ResultBinary = TransactThenInvoke(Context, FuncBinary, TArray<VValue, TInlineAllocator<8>>{}, NamedArgs, NamedArgVals);
					check(ResultOrig.IsReturn() && ResultOrig.Value.IsInt() && VInt::Eq(Context, ResultOrig.Value.AsInt(), I & 1 ? VInt(Context, I - 100) : VInt(Context, 100 - I)));
					check(ResultJson.IsReturn() && ResultJson.Value == ResultOrig.Value);
					check(ResultBinary.IsReturn() && ResultBinary.Value == ResultOrig.Value);
				}
			});
		});
	});

	Describe("Function with no procedure serialization", [this]() FORCENOINLINE {
		It("should still be detected, and still error, after a round trip", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VFunction& OrigFunc = VFunction::NewWithoutProcedure(Context);
				check(!OrigFunc.HasProcedure());

				TArray<uint8> BuffJson = SerializerTest::TestSerializationOut<FJsonArchiveOutputFormatter>(Context, &OrigFunc);
				VFunction* FuncJson = (VFunction*)SerializerTest::TestSerializationIn<FJsonArchiveInputFormatter>(Context, BuffJson);

				TArray<uint8> BuffBinary = SerializerTest::TestSerializationOut<FBinaryArchiveFormatter>(Context, &OrigFunc);
				VFunction* FuncBinary = (VFunction*)SerializerTest::TestSerializationIn<FBinaryArchiveFormatter>(Context, BuffBinary);

				// `HasProcedure` is identity-based, so the round trip hands back the singleton as-is.
				check(FuncJson == &OrigFunc && FuncBinary == &OrigFunc);
				check(!FuncJson->HasProcedure());
				check(!FuncBinary->HasProcedure());

				// After a round trip, they still raise a runtime error.
				FScopedRuntimeErrorRecorder Recorder{
					ERuntimeDiagnostic::ErrRuntime_InvalidFunctionCall,
					ERuntimeDiagnostic::ErrRuntime_InvalidFunctionCall};
				check(TransactThenInvoke(Context, *FuncJson, VFunction::Args{}).IsError());
				check(TransactThenInvoke(Context, *FuncBinary, VFunction::Args{}).IsError());
			});
		});
	});

	Describe("Verse path index serialization", [this]() FORCENOINLINE {
		It("round-trips the VProcedure PathBlobIndex", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VProcedure& Proc = SerializerTest::CreateSample<VProcedure>(Context);
				Proc.VersePathData.PathStorage.SetBlobIndex(7);

				TArray<uint8> BuffBinary = SerializerTest::TestSerializationOut<FBinaryArchiveFormatter>(Context, &Proc);
				VProcedure* ProcBinary = (VProcedure*)SerializerTest::TestSerializationIn<FBinaryArchiveFormatter>(Context, BuffBinary);
				check(ProcBinary->VersePathData.PathStorage.GetBlobIndex() == 7);

				TArray<uint8> BuffJson = SerializerTest::TestSerializationOut<FJsonArchiveOutputFormatter>(Context, &Proc);
				VProcedure* ProcJson = (VProcedure*)SerializerTest::TestSerializationIn<FJsonArchiveInputFormatter>(Context, BuffJson);
				check(ProcJson->VersePathData.PathStorage.GetBlobIndex() == 7);
			});
		});

		It("round-trips the VNativeProcedure PathBlobIndex", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VUniqueString& Name = VUniqueString::New(Context, "NativeFn");
				VNativeProcedure& Proc = VNativeProcedure::New(Context, /*NumPositionalParameters*/ 0, /*Thunk*/ nullptr, Name);
				Proc.VersePathData.PathStorage.SetBlobIndex(9);

				TArray<uint8> BuffBinary = SerializerTest::TestSerializationOut<FBinaryArchiveFormatter>(Context, &Proc);
				VNativeProcedure* ProcBinary = (VNativeProcedure*)SerializerTest::TestSerializationIn<FBinaryArchiveFormatter>(Context, BuffBinary);
				check(ProcBinary->VersePathData.PathStorage.GetBlobIndex() == 9);

				TArray<uint8> BuffJson = SerializerTest::TestSerializationOut<FJsonArchiveOutputFormatter>(Context, &Proc);
				VNativeProcedure* ProcJson = (VNativeProcedure*)SerializerTest::TestSerializationIn<FJsonArchiveInputFormatter>(Context, BuffJson);
				check(ProcJson->VersePathData.PathStorage.GetBlobIndex() == 9);
			});
		});

		// GetVersePathHandle() resolves PathBlobIndex -> this object's Verse path (via the payload) -> a live FPathHandle
		// in the global registry. Registering into the global registry goes through the compiler / payload-load path so positive resolution 
		// against a live registry is covered end-to-end in VerseNativeTests. Here we cover the structural behaviour without registration. Specifically,
		// a pathless object returns a null handle, and an object whose path isn't registered resolves to null without crashing,
		// exercising the full ExtractUObject -> GetCommittedPath -> FindPath path for both cell and UObject carriers.
		It("returns a null VersePath handle when the object's path is not registered", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				using namespace UE::Core;
				using namespace UE::VersePathRegistry;

				const FStrongVersePath Module("/me@fortnite.com");
				const FStrongVersePath FunctionPath("/me@fortnite.com/Class/Function");

				FRegistryBuilder Builder(TEXT("me@fortnite.com-PackageA"));
				Builder.RegisterPath({ .Path { Module }, .Kind = EPathKind::Module, .ReadAccess = EVerseAccessLevel::Public });
				Builder.RegisterPath({ .Path { FunctionPath }, .Parent { Module }, .Kind = EPathKind::Function, .ReadAccess = EVerseAccessLevel::Public });

				TStrongObjectPtr<UVersePathRegistryPayload> Payload(NewObject<UVersePathRegistryPayload>());
				Payload->SetBuilder(Builder);
				const int32 Index = Payload->GetPathIndex(FunctionPath);
				check(Index != INDEX_NONE);

				// Pathless cell (no recorded index) -> null handle.
				check(SerializerTest::CreateSample<VProcedure>(Context).VersePathData.GetVersePathHandle().IsNull());

				// Cell with an index + payload, but the path isn't registered in the global registry -> null (no crash).
				VProcedure& Proc = SerializerTest::CreateSample<VProcedure>(Context);
				Proc.VersePathData.PathRegistryPayload = Payload.Get();
				Proc.VersePathData.PathStorage.SetBlobIndex(Index);
				check(Proc.VersePathData.GetVersePathHandle().IsNull());

				// UObject carrier (UVerseFunction) behaves identically.
				TStrongObjectPtr<UVerseFunction> Func(NewObject<UVerseFunction>(GetTransientPackage()));
				Func->VersePathData.PathRegistryPayload = Payload.Get();
				Func->VersePathData.PathStorage.SetBlobIndex(Index);
				check(Func->GetVersePathHandle().IsNull());

				TStrongObjectPtr<UVerseFunction> Anon(NewObject<UVerseFunction>(GetTransientPackage()));
				check(Anon->GetVersePathHandle().IsNull());
			});
		});
	});

	Describe("Inline cache serialization", [this]() FORCENOINLINE {
		It("serializes the same bytecode before and after inline cache fills", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
				VUniqueString& Constant = VUniqueString::New(Context, "(cache_test:)Constant");
				VUniqueString& MethodName = VUniqueString::New(Context, "(cache_test:)Method");
				FEmptyLocationOpEmitter MethodEmitter(Context, 0, 0);
				MethodEmitter.Return(MethodEmitter.AllocateConstant(VInt(1)));
				VProcedure& MethodProcedure = MethodEmitter.MakeProcedure(Context);
				VClass& Class = MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue()),
														   VArchetype::VEntry::Constant(Context, Constant, VValue(), VInt(4242)),
														   VArchetype::VEntry::Constant(Context, MethodName, VValue(), MethodProcedure)});
				VArchetype& EmptyArchetype = VArchetype::New(Context, VValue(), {});

				// Argument 0 is the class, and argument 1 is an object of it whose field is not created yet.
				FEmptyLocationOpEmitter Emitter(Context, 2, 0);
				const auto NewObjectRegister = Emitter.AllocateRegister();
				const auto ConstantRegister = Emitter.AllocateRegister();
				const auto MethodRegister = Emitter.AllocateRegister();
				const auto Leniency = Emitter.AllocateRegister();
				const auto After = Emitter.AllocateLabel();
				const TPair<int32, EOpcode> CachedOps[] = {
					{Emitter.NewObject(NewObjectRegister, Emitter.AllocateConstant(EmptyArchetype), Emitter.Argument(0)), EOpcode::NewObject},
					{Emitter.LoadField(Context, ConstantRegister, Emitter.Argument(1), Constant), EOpcode::LoadField},
					{Emitter.LoadFieldForCall(Context, MethodRegister, Emitter.Argument(1), MethodName), EOpcode::LoadFieldForCall},
					{Emitter.CreateField(Context, Leniency, Emitter.AllocateConstant(VValue::CreateFieldMarker()), Emitter.Argument(1), Field, After), EOpcode::CreateField}
                };
				Emitter.EndFastFailureContext(Emitter.AllocateRegister(), Leniency, After);
				Emitter.UnifyField(Context, Emitter.Argument(1), Field, ConstantRegister);
				Emitter.BindLabel(After);
				Emitter.Return(ConstantRegister);
				VFunction& Function = MakeFunction(Context, Emitter);
				VProcedure& Procedure = Function.Procedure.Get().StaticCast<VProcedure>();

				const TArray<uint8> ColdBytes = SerializerTest::TestSerializationOut<FBinaryArchiveFormatter>(Context, &Procedure);
				const FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{VValue(Class), VValue(Class.NewVObject(Context, Class.GetArchetype()))});
				check(Result.IsReturn());
				for (const TPair<int32, EOpcode>& CachedOp : CachedOps)
				{
					checkf(Procedure.GetPCForOffset(CachedOp.Key)->Opcode != CachedOp.Value, TEXT("Opcode %u at %d was not specialized"),
						static_cast<FOpcodeInt>(CachedOp.Value), CachedOp.Key);
				}
				const TArray<uint8> FilledBytes = SerializerTest::TestSerializationOut<FBinaryArchiveFormatter>(Context, &Procedure);
				checkf(ColdBytes == FilledBytes, TEXT("Filled inline caches changed the serialized bytecode"));
			});
		});

		// SanitizeOpCodes copies the stream while workers fill and census caches.
		// Hold the filled state, then flip each cached instruction between its filled and reset forms from another thread.
		// Only TSan detects the race itself; on other builds this checks that the sanitized bytes stay equal.
		It("SanitizeOpCodes matches cold bytes while caches fill concurrently", [this]() FORCENOINLINE {
			WithRunningContextAndFrankenGC([this](FRunningContext Context) {
				VUniqueString& Field = VUniqueString::New(Context, "(cache_test:)Value");
				VUniqueString& Constant = VUniqueString::New(Context, "(cache_test:)Constant");
				VUniqueString& MethodName = VUniqueString::New(Context, "(cache_test:)Method");
				FEmptyLocationOpEmitter MethodEmitter(Context, 0, 0);
				MethodEmitter.Return(MethodEmitter.AllocateConstant(VInt(1)));
				VProcedure& MethodProcedure = MethodEmitter.MakeProcedure(Context);
				VClass& Class = MakeTestClass(Context, {VArchetype::VEntry::Field(Context, Field, VValue()),
														   VArchetype::VEntry::Constant(Context, Constant, VValue(), VInt(4242)),
														   VArchetype::VEntry::Constant(Context, MethodName, VValue(), MethodProcedure)});
				VArchetype& EmptyArchetype = VArchetype::New(Context, VValue(), {});

				FEmptyLocationOpEmitter Emitter(Context, 2, 0);
				const auto NewObjectRegister = Emitter.AllocateRegister();
				const auto ConstantRegister = Emitter.AllocateRegister();
				const auto MethodRegister = Emitter.AllocateRegister();
				const auto Leniency = Emitter.AllocateRegister();
				const auto After = Emitter.AllocateLabel();
				const int32 NewObjectOffset = Emitter.NewObject(NewObjectRegister, Emitter.AllocateConstant(EmptyArchetype), Emitter.Argument(0));
				const int32 LoadFieldOffset = Emitter.LoadField(Context, ConstantRegister, Emitter.Argument(1), Constant);
				const int32 LoadFieldForCallOffset = Emitter.LoadFieldForCall(Context, MethodRegister, Emitter.Argument(1), MethodName);
				const int32 CreateFieldOffset = Emitter.CreateField(Context, Leniency, Emitter.AllocateConstant(VValue::CreateFieldMarker()), Emitter.Argument(1), Field, After);
				Emitter.EndFastFailureContext(Emitter.AllocateRegister(), Leniency, After);
				Emitter.UnifyField(Context, Emitter.Argument(1), Field, ConstantRegister);
				Emitter.BindLabel(After);
				Emitter.Return(ConstantRegister);
				VFunction& Function = MakeFunction(Context, Emitter);
				VProcedure& Procedure = Function.Procedure.Get().StaticCast<VProcedure>();

				const TArray<uint8> ColdBytes = SerializerTest::TestSerializationOut<FBinaryArchiveFormatter>(Context, &Procedure);
				const FOpResult Result = TransactThenInvoke(Context, Function, VFunction::Args{VValue(Class), VValue(Class.NewVObject(Context, Class.GetArchetype()))});
				check(Result.IsReturn());

				auto& NewObjectOp = *BitCast<FOpNewObjectICClass*>(Procedure.GetPCForOffset(NewObjectOffset));
				auto& LoadFieldOp = *BitCast<FOpLoadField*>(Procedure.GetPCForOffset(LoadFieldOffset));
				auto& LoadFieldForCallOp = *BitCast<FOpLoadFieldForCall*>(Procedure.GetPCForOffset(LoadFieldForCallOffset));
				auto& CreateFieldOp = *BitCast<FOpCreateField*>(Procedure.GetPCForOffset(CreateFieldOffset));
				VEmergentType* const FilledType = NewObjectOp.CachedEmergentType;
				const VLoadFieldCacheEntry* const FilledLoadField = LoadFieldOp.Cache;
				const VLoadFieldCacheEntry* const FilledLoadFieldForCall = LoadFieldForCallOp.Cache;
				const VCreateFieldCacheEntry* const FilledCreateField = CreateFieldOp.Cache;
				const EOpcode FilledOpcodes[] = {NewObjectOp.Opcode, LoadFieldOp.Opcode, LoadFieldForCallOp.Opcode, CreateFieldOp.Opcode};
				check(FilledType && FilledLoadField && FilledLoadFieldForCall && FilledCreateField);
				check(FilledOpcodes[0] != EOpcode::NewObject && FilledOpcodes[1] != EOpcode::LoadField
					&& FilledOpcodes[2] != EOpcode::LoadFieldForCall && FilledOpcodes[3] != EOpcode::CreateField);

				std::atomic<bool> bStop = false;
				FThread Filler(TEXT("VerseSanitizeFiller"), [&] {
					while (!bStop.load(std::memory_order_relaxed))
					{
						// Reset, then fill the way the interpreter does: publish the pointer before the opcode.
						NewObjectOp.Opcode = EOpcode::NewObject;
						NewObjectOp.CachedEmergentType = nullptr;
						LoadFieldOp.Opcode = EOpcode::LoadField;
						LoadFieldOp.Cache = nullptr;
						LoadFieldForCallOp.Opcode = EOpcode::LoadFieldForCall;
						LoadFieldForCallOp.Cache = nullptr;
						CreateFieldOp.Opcode = EOpcode::CreateField;
						CreateFieldOp.Cache = nullptr;

						NewObjectOp.CachedEmergentType = FilledType;
						NewObjectOp.Opcode = FilledOpcodes[0];
						LoadFieldOp.Cache = FilledLoadField;
						LoadFieldOp.Opcode = FilledOpcodes[1];
						LoadFieldForCallOp.Cache = FilledLoadFieldForCall;
						LoadFieldForCallOp.Opcode = FilledOpcodes[2];
						CreateFieldOp.Cache = FilledCreateField;
						CreateFieldOp.Opcode = FilledOpcodes[3];
					}
				});
				int32 Mismatches = 0;
				for (int32 Iteration = 0; Iteration < 500; ++Iteration)
				{
					Mismatches += SerializerTest::TestSerializationOut<FBinaryArchiveFormatter>(Context, &Procedure) != ColdBytes;
				}
				bStop = true;
				Filler.Join();
				TestEqual(TEXT("Serializing while caches fill concurrently matches the cold bytes"), Mismatches, 0);
			});
		});
	});
}
#endif
