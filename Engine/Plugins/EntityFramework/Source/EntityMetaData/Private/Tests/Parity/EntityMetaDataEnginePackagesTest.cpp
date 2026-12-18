// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "AssetHeaderPatcher.h"
#include "AssetRegistry/PackageReader.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Read/EntityMetaDataReaders.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "EntityPrefab.h"
#include "HAL/FileManager.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataComponentLevelCodec.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "MeshEntityComponent.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/ObjectResource.h"
#include "UObject/Package.h"
#include "UObject/PackageStructuredMetadata.h"
#include "UObject/PackageStructuredMetadataFormat.h"
#include "UObject/UObjectGlobals.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "FileHelpers.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "UObject/UnrealType.h"

/*
 * Records against the asset header patcher (FAssetHeaderPatcher). The patcher renames and moves packages by rewriting the tables of their
 * headers only, and copies everything else byte for byte, the package structured metadata included.
 *
 * Why records survive the patch: every reference a record holds is in those tables (the classes in the export and import tables, the asset
 * paths in the soft object path table, the names in the name map), so the records of a patched copy follow the patch.
 *
 * Each test generates the test's truck prefab (MakeTruckPrefab: a prefab with a mesh component at its root and template children) in its
 * own folder and patches a copy of that prefab; the copies are deleted.
 */
namespace UE::EntityMetaData::Tests::HeaderPatching
{

using namespace UE::EntityMetaData::Generated;

/** The mount the tests' content folders are in (FScopedTestContentFolder), which holds the truck prefab a test patches. */
static const TCHAR* const SourceMount = TEXT("Game");

/** The records of a package file, read without loading anything, by entity path relative to the package, with their classes from its export table. */
struct FPackageRecords
{
	TMap<FString, FEntityMetaDataSavedRecord> Records;

	/** The export holding each record's entity's components: the objects whose classes the records take, by entity. */
	TMap<FString, TSet<FString>> ObjectPaths;
};

/** Reads the records of the package file InFilename (package InPackageName) and the classes of the objects each entity's package saves. */
static bool ReadRecords(const FString& InFilename, FName InPackageName, FPackageRecords& InOut)
{
	FPackageReader Reader;
	if (!Reader.OpenPackageFile(InFilename))
	{
		return false;
	}
	UE::PackageStructuredMetadata::FIndex Index;
	if (!UE::PackageStructuredMetadata::ReadIndex(Reader, Reader.GetPackageFileSummary(), Reader.GetOffsetTable(), Index) || Index.Entries.IsEmpty())
	{
		return false;
	}
	if (!(Reader.GetNamesView(Index.Names) && Reader.GetImportsView(Index.ImportMap) && Reader.GetExportsView(Index.ExportMap) && Reader.GetSoftObjectPathsView(Index.SoftObjectPaths)))
	{
		return false;
	}
	Index.PackageName = InPackageName;
	for (const UE::PackageStructuredMetadata::FEntry& Entry : Index.Entries)
	{
		UScriptStruct* Struct = UE::PackageStructuredMetadata::ResolveStruct(Index.GetStructPath(Entry));
		if (Struct != FEntityMetaDataSavedRecord::StaticStruct() || !Entry.ObjectIndex.IsExport())
		{
			continue;
		}
		// Keyed relative to the package, so the records of a renamed copy match the original's
		FString Entity = Index.GetObjectPathName(Entry.ObjectIndex);
		Entity.RemoveFromStart(InPackageName.ToString() + TEXT("."));
		FEntityMetaDataSavedRecord& Record = InOut.Records.Add(Entity);
		if (!UE::PackageStructuredMetadata::ReadPayload(Reader, Index, Entry, Struct, &Record))
		{
			return false;
		}
		// The classes of the objects below the entity, from the export table, as the scan gives them
		Record.Decoded.ExportClasses.Emplace();
		for (int32 Export = 0; Export < Index.ExportMap.Num(); ++Export)
		{
			TArray<FName, TInlineAllocator<8>> Names;
			bool bUnderEntity = false;
			for (FPackageIndex Outer = FPackageIndex::FromExport(Export); Outer.IsExport() && Names.Num() <= Index.ExportMap.Num(); Outer = Index.ExportMap[Outer.ToExport()].OuterIndex)
			{
				if (Outer.ToExport() == Entry.ObjectIndex.ToExport())
				{
					bUnderEntity = true;
					break;
				}
				Names.Add(Index.ExportMap[Outer.ToExport()].ObjectName);
			}
			if (bUnderEntity && !Names.IsEmpty())
			{
				FString Path;
				for (int32 Name = Names.Num() - 1; Name >= 0; --Name)
				{
					Path += (Path.IsEmpty() ? TEXT("") : TEXT(".")) + Names[Name].ToString();
				}
				Record.Decoded.ExportClasses->ClassesByExportKey.Add(Path, FSoftClassPath(Index.GetObjectPathName(Index.ExportMap[Export].ClassIndex)));
			}
		}
	}
	return !InOut.Records.IsEmpty();
}

/**
 * The objects a record lists whose classes it takes from its package (each component its delta adds or modifies, and their header entries'
 * objects), by path relative to the entity. InInheritedNames: the components of the record's inherited level (InheritedComponentNames).
 */
static TSet<FString> GetListedObjects(const FEntityMetaDataSavedRecord& InRecord, TConstArrayView<FName> InInheritedNames)
{
	TSet<FString> Paths;
	FEntityMetaDataSavedComponentLevelMap Map;
	TMap<FName, EOverriddenPropertyOperation> Operations;
	if (!Record::DecodeComponentsDelta(InRecord, InInheritedNames, Map, Operations))
	{
		return Paths;
	}
	const Record::FRecordTables Tables(InRecord.NameTable, InRecord.AssetPathTable);
	for (const TPair<FName, EOverriddenPropertyOperation>& Operation : Operations)
	{
		const FEntityMetaDataSavedComponentLevel* Component = Operation.Value != EOverriddenPropertyOperation::Remove ? Map.Components.Find(Operation.Key) : nullptr;
		if (Component == nullptr)
		{
			continue;
		}
		Paths.Add(Operation.Key.ToString());
		if (Component->Header.IsEmpty())
		{
			continue;
		}
		FInstancedStruct Header(GetHeaderStruct());
		const FInstancedStruct Empty(GetHeaderStruct());
		FOverriddenPropertySet Overrides;
		if (Record::DecodeStructDelta(*GetHeaderStruct(), Empty.GetMemory(), Component->Header.Bytes, Tables, Header.GetMutableMemory(), Overrides))
		{
			for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : Header.Get<FEntityMetaDataSavedComponentHeader>().SubObjects)
			{
				if (!Pair.Value.SubObjectNameChain.IsEmpty())
				{
					Paths.Add(Operation.Key.ToString() + TEXT(".") + FString::JoinBy(Pair.Value.SubObjectNameChain, TEXT("."), [](FName Name) { return Name.ToString(); }));
				}
			}
		}
	}
	return Paths;
}

/** InPath with its mount point ("/<Mount>/") replaced as InMounts says; InPath itself when its mount is not replaced. */
static FString RemapMount(const FString& InPath, const TMap<FString, FString>& InMounts)
{
	for (const TPair<FString, FString>& Mount : InMounts)
	{
		const FString Prefix = TEXT("/") + Mount.Key + TEXT("/");
		if (InPath.StartsWith(Prefix, ESearchCase::IgnoreCase))
		{
			return TEXT("/") + Mount.Value + TEXT("/") + InPath.Mid(Prefix.Len());
		}
	}
	return InPath;
}

/** The mount point of a long path ("Mount" for "/Mount/Folder/Asset.Asset"); empty for none. */
static FString GetMount(const FString& InPath)
{
	if (!InPath.StartsWith(TEXT("/")))
	{
		return FString();
	}
	int32 Slash = INDEX_NONE;
	return InPath.Mid(1).FindChar(TEXT('/'), Slash) ? InPath.Mid(1, Slash) : FString();
}

/** Whether InBytes hold InText (ASCII). */
static bool HoldsText(TConstArrayView<uint8> InBytes, const FString& InText)
{
	const FTCHARToUTF8 Utf8(*InText);
	for (int32 Index = 0; Index + Utf8.Length() <= InBytes.Num(); ++Index)
	{
		if (FMemory::Memcmp(InBytes.GetData() + Index, Utf8.Get(), Utf8.Length()) == 0)
		{
			return true;
		}
	}
	return false;
}

/** Every block of bytes a record holds: its components' delta and each component's header and payload (InInheritedNames as for GetListedObjects). */
static TArray<TArray<uint8>> GetBlocks(const FEntityMetaDataSavedRecord& InRecord, TConstArrayView<FName> InInheritedNames)
{
	TArray<TArray<uint8>> Blocks;
	Blocks.Add(InRecord.ComponentsDelta.Bytes);
	FEntityMetaDataSavedComponentLevelMap Map;
	TMap<FName, EOverriddenPropertyOperation> Operations;
	if (Record::DecodeComponentsDelta(InRecord, InInheritedNames, Map, Operations))
	{
		for (const TPair<FName, FEntityMetaDataSavedComponentLevel>& Pair : Map.Components)
		{
			Blocks.Add(Pair.Value.Header.Bytes);
			Blocks.Add(Pair.Value.Payload.Bytes);
		}
	}
	return Blocks;
}

/**
 * The payload struct of each component InRecord lists with a payload, by component name: the type its header resolves to over the component
 * class's defaults (the classes from the record's package, which must be in memory or loadable). InInheritedNames as for GetListedObjects.
 */
static TMap<FName, const UScriptStruct*> GetPayloadStructs(const FEntityMetaDataSavedRecord& InRecord, TConstArrayView<FName> InInheritedNames)
{
	TMap<FName, const UScriptStruct*> Types;
	FEntityMetaDataSavedComponentLevelMap Map;
	TMap<FName, EOverriddenPropertyOperation> Operations;
	if (!Record::DecodeComponentsDelta(InRecord, InInheritedNames, Map, Operations))
	{
		return Types;
	}
	const Record::FRecordTables Tables(InRecord.NameTable, InRecord.AssetPathTable);
	for (const TPair<FName, FEntityMetaDataSavedComponentLevel>& Pair : Map.Components)
	{
		const FSoftClassPath* ClassPath = Pair.Value.Payload.IsEmpty() ? nullptr : InRecord.Decoded.ExportClasses->ClassesByExportKey.Find(Pair.Key.ToString());
		const UClass* Class = ClassPath != nullptr ? ClassPath->TryLoadClass<UObject>() : nullptr;
		const FMetaDataUseScope UseScope;
		const Record::FComponentLevel* Defaults = Class != nullptr ? Record::GetDefaultsLevel(*Class) : nullptr;
		if (Class == nullptr || Defaults == nullptr)
		{
			continue;
		}
		Record::FComponentLevel Level;
		if (Record::DecodeComponentLevel(*Class, Pair.Value.Header.Bytes, Pair.Value.Payload.Bytes, *Defaults, *InRecord.Decoded.ExportClasses, Pair.Key, Record::EInheritedSubObjectClasses::FromParentLevel, Tables, Level) && Level.Payload.IsValid())
		{
			Types.Add(Pair.Key, Level.Payload.GetScriptStruct());
		}
	}
	return Types;
}

/**
 * The values every block of InRecord's bytes decodes to, in order, as text: the component map (each component's name and operation), then by
 * component name each listed component's header and its payload, read as InPayloadStructs gives its type. The names, read by index into the
 * record's names, end up in this text. InInheritedNames as for GetListedObjects.
 */
static TArray<FString> DescribeBlocks(const FEntityMetaDataSavedRecord& InRecord, TConstArrayView<FName> InInheritedNames, const TMap<FName, const UScriptStruct*>& InPayloadStructs)
{
	TArray<FString> Lines;
	FEntityMetaDataSavedComponentLevelMap Map;
	TMap<FName, EOverriddenPropertyOperation> Operations;
	if (!Record::DecodeComponentsDelta(InRecord, InInheritedNames, Map, Operations))
	{
		Lines.Add(TEXT("<component map not decoded>"));
		return Lines;
	}
	{
		TArray<FString> MapLines;
		for (const TPair<FName, EOverriddenPropertyOperation>& Operation : Operations)
		{
			MapLines.Add(FString::Printf(TEXT("%s %d"), *Operation.Key.ToString(), static_cast<int32>(Operation.Value)));
		}
		MapLines.Sort();
		Lines.Add(TEXT("map: ") + FString::Join(MapLines, TEXT(", ")));
	}
	const Record::FRecordTables Tables(InRecord.NameTable, InRecord.AssetPathTable);
	TArray<FName> Keys;
	Map.Components.GetKeys(Keys);
	Keys.Sort(FNameLexicalLess());
	for (const FName Key : Keys)
	{
		const FEntityMetaDataSavedComponentLevel& Component = Map.Components[Key];
		if (!Component.Header.IsEmpty())
		{
			FInstancedStruct Header(GetHeaderStruct());
			const FInstancedStruct Empty(GetHeaderStruct());
			FOverriddenPropertySet Overrides;
			// A block that does not decode is marked as such, never exported as its defaults: two undecodable blocks would compare equal
			FString Text = TEXT("<not decoded>");
			if (Record::DecodeStructDelta(*GetHeaderStruct(), Empty.GetMemory(), Component.Header.Bytes, Tables, Header.GetMutableMemory(), Overrides))
			{
				Text.Reset();
				GetHeaderStruct()->ExportText(Text, Header.GetMemory(), Empty.GetMemory(), nullptr, PPF_None, nullptr);
			}
			Lines.Add(FString::Printf(TEXT("%s header: %s"), *Key.ToString(), *Text));
		}
		const UScriptStruct* const* PayloadStruct = InPayloadStructs.Find(Key);
		if (!Component.Payload.IsEmpty() && PayloadStruct != nullptr)
		{
			FInstancedStruct Payload(*PayloadStruct);
			const FInstancedStruct Defaults(*PayloadStruct);
			FOverriddenPropertySet Overrides;
			FString Text = TEXT("<not decoded>");
			if (Record::DecodeStructDelta(**PayloadStruct, Defaults.GetMemory(), Component.Payload.Bytes, Tables, Payload.GetMutableMemory(), Overrides))
			{
				Text.Reset();
				(*PayloadStruct)->ExportText(Text, Payload.GetMemory(), Defaults.GetMemory(), nullptr, PPF_None, nullptr);
			}
			Lines.Add(FString::Printf(TEXT("%s payload: %s"), *Key.ToString(), *Text));
		}
	}
	return Lines;
}

/** InText with every occurrence of a replaced mount ("/Old/" anywhere in it) replaced, as RemapMount does for a path starting with one. */
static FString RemapMountsInText(const FString& InText, const TMap<FString, FString>& InMounts)
{
	FString Result = InText;
	for (const TPair<FString, FString>& Mount : InMounts)
	{
		Result.ReplaceInline(*(TEXT("/") + Mount.Key + TEXT("/")), *(TEXT("/") + Mount.Value + TEXT("/")), ESearchCase::IgnoreCase);
	}
	return Result;
}

/** A text dump of a resolved record's components (name, class, header and payload values), to compare two packages' records. */
static FString DumpComposed(const FEntityMetaDataComposedRecord& InComposed)
{
	TArray<FString> Lines;
	for (const TPair<FName, FEntityMetaDataComposedComponent>& Pair : InComposed.Components)
	{
		FString Header;
		FString Payload;
		if (Pair.Value.Header.IsSet())
		{
			FEntityMetaDataSavedComponentHeader::StaticStruct()->ExportText(Header, &Pair.Value.Header.GetValue(), nullptr, nullptr, PPF_None, nullptr);
		}
		if (Pair.Value.Payload.IsValid())
		{
			Pair.Value.Payload.GetScriptStruct()->ExportText(Payload, Pair.Value.Payload.GetMemory(), nullptr, nullptr, PPF_None, nullptr);
		}
		Lines.Add(FString::Printf(TEXT("%s=%s header %s payload %s"), *Pair.Key.ToString(), *Pair.Value.ClassPath.ToString(), *Header, *Payload));
	}
	Lines.Sort();
	return FString::Join(Lines, TEXT("\n"));
}

/**
 * The components each record of a prefab is read over, by the entity's full path (FSoftObjectPath::ToString): those of the record's inherited
 * level, from the prefab's class metadata (UE::EntityMetaData::Tests::Utils::GetInheritedComponentNames).
 */
static TMap<FString, TArray<FName>> InheritedComponentNames(const UE::EntityMetaData::FEntityClassMetaData& InPrefab, UEntityClassMetaData* InClassMetaData)
{
	TMap<FString, TArray<FName>> Names;
	for (const UE::EntityMetaData::FEntityMetaDataId Id : UE::EntityMetaData::Tests::Utils::GetAllEntityIds(InPrefab.Templates))
	{
		Names.Add(InPrefab.Templates.GetEntityPath(Id).ToString(), UE::EntityMetaData::Tests::Utils::GetInheritedComponentNames(InPrefab.Templates, Id, InClassMetaData));
	}
	return Names;
}

/** The full path (FSoftObjectPath::ToString) of the entity a record of InPackageName is keyed by in FPackageRecords. */
static FString GetEntityPathOfRecord(const FString& InPackageName, const FString& InEntity)
{
	return FSoftObjectPath(InPackageName + TEXT(".") + InEntity).ToString();
}

/** Deletes InFilename when it exists. */
static void DeleteFile(const FString& InFilename)
{
	IFileManager::Get().Delete(*InFilename, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
}

} // namespace UE::EntityMetaData::Tests::HeaderPatching

/**
 * A package rename within its mount (the truck prefab copied to another folder of its mount by the asset header patcher): the patched copy's
 * records read without loading give the same composed components as the original's (nothing they reference moved), and loading the patched
 * copy gives what its metadata composes (components and their classes, mesh visualization, mesh asset).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataHeaderPatchingRenameTest, UE_ENTITY_METADATA_MANUAL_TESTS ".HeaderPatching.PackageRename", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataHeaderPatchingRenameTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	using namespace UE::EntityMetaData::Tests::HeaderPatching;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("HeaderPatchingRename"));
	const UEntityPrefab* Truck = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, TestContent.GetPackagePath());
	if (Truck == nullptr)
	{
		return true;
	}
	const FString SourcePackage = Truck->GetPackage()->GetName();
	const FString CopyPackage = TestContent.GetPackagePath() / TEXT("Renamed") / FPackageName::GetShortName(SourcePackage);
	const FString CopyFile = FPackageName::LongPackageNameToFilename(CopyPackage, FPackageName::GetAssetPackageExtension());
	const FString ClassName = FPackageName::GetShortName(SourcePackage) + TEXT("_C");
	const FTopLevelAssetPath SourceClass{ FName(*SourcePackage), FName(*ClassName) };
	const FTopLevelAssetPath CopyClass{ FName(*CopyPackage), FName(*ClassName) };
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	DeleteFile(CopyFile);
	ON_SCOPE_EXIT
	{
		if (UPackage* Loaded = FindPackage(nullptr, *CopyPackage))
		{
			ResetLoaders(Loaded);
			ForEachObjectWithPackage(Loaded, [](UObject* Object)
			{
				Object->ClearFlags(RF_Public | RF_Standalone);
				Object->MarkAsGarbage();
				return true;
			});
			Loaded->ClearFlags(RF_Public | RF_Standalone);
			Loaded->MarkAsGarbage();
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		}
		ClassMetaData->InvalidatePackage(FName(*CopyPackage));
		DeleteFile(CopyFile);
	};

	TMap<FString, FString> Renames;
	Renames.Add(SourcePackage, CopyPackage);
	FAssetHeaderPatcher Patcher;
	Patcher.SetContext(FAssetHeaderPatcher::FContext(Renames, /*bInGatherDependentPackages*/ false));
	Patcher.PatchAsync().Wait();
	UTEST_EQUAL("The copy was patched", Patcher.GetPatchResult(), FAssetHeaderPatcher::EResult::Success);
	UTEST_TRUE("The patched copy is on disk", IFileManager::Get().FileExists(*CopyFile));

	// Without loading: the copy's records compose to the original's
	const UE::EntityMetaData::FEntityClassMetaData* Source = ClassMetaData->FindOrLoad(SourceClass);
	const UE::EntityMetaData::FEntityClassMetaData* Copy = ClassMetaData->FindOrLoad(CopyClass);
	UTEST_NOT_NULL("The original's metadata", Source);
	UTEST_NOT_NULL("The copy's metadata, read without loading it", Copy);
	UTEST_TRUE("The copy is not loaded", FindPackage(nullptr, *CopyPackage) == nullptr);
	// Each template entity read through its node of a resolved entity tree of the template store; a record the tree has no node for (loading
	// does not create it) through the store's own composed record
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> SourceTree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Source->Templates, ClassMetaData);
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> CopyTree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Copy->Templates, ClassMetaData);
	auto FindComposed = [](const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::FEntityMetaDataId InId)
	{
		const UE::EntityMetaData::Read::FResolvedEntityId Node = InTree.FindByStoreEntity(InId);
		return Node.IsSet() ? UE::EntityMetaData::Read::FindComposedRecord(InTree, Node) : InTree.GetStore().FindComposedRecord(InId);
	};
	TMap<FString, FString> SourceDumps;
	Source->Templates.ForEachEntityDepthFirst([&](UE::EntityMetaData::FEntityMetaDataId Id, int32 Depth)
	{
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const FEntityMetaDataComposedRecord* ComposedRecord = FindComposed(*SourceTree, Id);
		SourceDumps.Add(Source->Templates.GetEntityPath(Id).GetSubPathString(), ComposedRecord != nullptr ? DumpComposed(*ComposedRecord) : TEXT("<no record>"));
	});
	int32 NumCompared = 0;
	Copy->Templates.ForEachEntityDepthFirst([&](UE::EntityMetaData::FEntityMetaDataId Id, int32 Depth)
	{
		const FString Entity = Copy->Templates.GetEntityPath(Id).GetSubPathString();
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const FEntityMetaDataComposedRecord* ComposedRecord = FindComposed(*CopyTree, Id);
		TestTrue(*FString::Printf(TEXT("'%s': resolves in the copy"), *Entity), ComposedRecord != nullptr && ComposedRecord->UncomposedComponents.IsEmpty() && !ComposedRecord->bComponentListUnknown);
		const FString* SourceDump = SourceDumps.Find(Entity);
		if (TestNotNull(*FString::Printf(TEXT("'%s': in the original too"), *Entity), SourceDump))
		{
			TestEqual(*FString::Printf(TEXT("'%s': the copy's composed components are the original's"), *Entity), ComposedRecord != nullptr ? DumpComposed(*ComposedRecord) : FString(), *SourceDump);
			++NumCompared;
		}
	});
	TestTrue(TEXT("Entities compared"), NumCompared > 0);
	TestEqual(TEXT("Every entity of the original is in the copy and compared"), NumCompared, SourceDumps.Num());

	// Loading the copy gives what its metadata composes
	UEntityPrefab* Loaded = LoadObject<UEntityPrefab>(nullptr, *(CopyPackage + TEXT(".") + FPackageName::GetShortName(CopyPackage)));
	UTEST_NOT_NULL("The copy loads", Loaded);
	UTEST_TRUE("The copy loads with a generated class", Loaded->GeneratedClass != nullptr);
	Copy->Templates.ForEachEntityDepthFirst([&](UE::EntityMetaData::FEntityMetaDataId Id, int32 Depth)
	{
		const FSoftObjectPath EntityPath = Copy->Templates.GetEntityPath(Id);
		const verse::entity* Entity = Cast<verse::entity>(EntityPath.ResolveObject());
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const FEntityMetaDataComposedRecord* ComposedRecord = FindComposed(*CopyTree, Id);
		if (!TestNotNull(*FString::Printf(TEXT("'%s': loaded"), *EntityPath.ToString()), Entity) || ComposedRecord == nullptr)
		{
			return;
		}
		TArray<TPair<FName, FTopLevelAssetPath>> Composed;
		UE::EntityMetaData::Read::GetComponentClasses(*ComposedRecord, Composed);
		TArray<FString> ComposedText;
		for (const TPair<FName, FTopLevelAssetPath>& Pair : Composed)
		{
			ComposedText.Add(Pair.Key.ToString() + TEXT("=") + Pair.Value.ToString());
		}
		TArray<FString> LiveText;
		for (TNonNullPtr<verse::component> Component : Entity->GetComponents())
		{
			LiveText.Add(Component->GetName() + TEXT("=") + FTopLevelAssetPath(Component->GetClass()).ToString());
		}
		ComposedText.Sort();
		LiveText.Sort();
		TestEqual(*FString::Printf(TEXT("'%s': the composed components are the loaded ones"), *EntityPath.ToString()), FString::Join(ComposedText, TEXT(", ")), FString::Join(LiveText, TEXT(", ")));
		if (const verse::mesh_component* Mesh = UE::EntityMetaData::Tests::Utils::FindMeshComponent(*Entity))
		{
			FEntityMetaDataMeshComponentValues FromRecord;
			FEntityMetaDataMeshComponentValues Live;
			TestTrue(*FString::Printf(TEXT("'%s': the mesh values compose"), *EntityPath.ToString()), UE::EntityMetaData::Read::BuildMeshComponentValues(*ComposedRecord, FromRecord));
			UE::EntityMetaData::Read::ReadLiveMeshComponentValues(*Mesh, Live);
			TestEqual(*FString::Printf(TEXT("'%s': the mesh values are the loaded ones"), *EntityPath.ToString()), UE::EntityMetaData::Tests::Utils::MeshValuesText(FromRecord), UE::EntityMetaData::Tests::Utils::MeshValuesText(Live));
			TestEqual(*FString::Printf(TEXT("'%s': the mesh asset is the loaded one"), *EntityPath.ToString()), UE::EntityMetaData::Read::GetMeshAssetPathFromRecord(*ComposedRecord).ToString(), FSoftObjectPath(Mesh->GetUEAsset()).ToString());
		}
	});
	return true;
}

/**
 * A mount swap, as duplicating a plugin under another mount point does (Valkyrie.DuplicatePlugin: a file-based patch with mount point
 * replacements). The patched copy is not loaded (its classes and assets do not exist under the new mounts): its tables and records are read
 * directly. The truck prefab is generated in the test's folder of the Game mount; the patch swaps the Game mount along with every mount the
 * prefab's records reference.
 *
 * Outcome:
 * - every class a record takes from the export table, the entity class the record saved, and every asset path follow the remap;
 * - the record's names stay the same;
 * - nothing in the record names an old mount (not the classes, not the asset paths, not the bytes);
 * - the names the bytes refer to by index into the record's names (written as name map indices, which the patcher never removes or
 *   reorders) read back after the patch as before it: every block (the component map, each header, each payload read in the original's
 *   payload struct) decodes to the same values, remapped where they name a replaced mount.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataHeaderPatchingMountSwapTest, UE_ENTITY_METADATA_MANUAL_TESTS ".HeaderPatching.MountSwap", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataHeaderPatchingMountSwapTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	using namespace UE::EntityMetaData::Tests::HeaderPatching;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("HeaderPatchingMountSwap"));
	const UEntityPrefab* Truck = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, TestContent.GetPackagePath());
	if (Truck == nullptr)
	{
		return true;
	}
	const FString SourcePackage = Truck->GetPackage()->GetName();
	FString SourceFile;
	UTEST_TRUE("The truck prefab is on disk", FPackageName::DoesPackageExist(SourcePackage, &SourceFile));
	SourceFile = FPaths::ConvertRelativePathToFull(SourceFile);
	FPackageRecords Original;
	UTEST_TRUE("The original's records", ReadRecords(SourceFile, FName(*SourcePackage), Original));

	// Every record is decoded over its inherited level's components, from the original's class metadata; a patched copy's records over the
	// same ones (the patch changes no entity and no inheritance)
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::FEntityClassMetaData* SourcePrefab = ClassMetaData->FindOrLoad(FTopLevelAssetPath(FName(*SourcePackage), FName(*(FPackageName::GetShortName(SourcePackage) + TEXT("_C")))));
	UTEST_NOT_NULL("The original's class metadata", SourcePrefab);
	const TMap<FString, TArray<FName>> InheritedNames = InheritedComponentNames(*SourcePrefab, ClassMetaData);
	for (const TPair<FString, FEntityMetaDataSavedRecord>& Pair : Original.Records)
	{
		UTEST_TRUE(*FString::Printf(TEXT("'%s': in the original's class metadata"), *Pair.Key), InheritedNames.Contains(GetEntityPathOfRecord(SourcePackage, Pair.Key)));
	}
	auto InheritedOf = [&InheritedNames, &SourcePackage](const FString& Entity) -> TConstArrayView<FName>
	{
		return InheritedNames.FindChecked(GetEntityPathOfRecord(SourcePackage, Entity));
	};

	// Every mount the records reference (classes and asset paths) is replaced, the source's own included
	TMap<FString, FString> Mounts;
	auto AddMount = [&Mounts](const FString& Path)
	{
		const FString Mount = GetMount(Path);
		if (!Mount.IsEmpty() && Mount != TEXT("Script") && !Mounts.Contains(Mount))
		{
			Mounts.Add(Mount, TEXT("EntityMetaDataSwapped") + Mount);
		}
	};
	AddMount(TEXT("/") + FString(SourceMount) + TEXT("/"));
	for (const TPair<FString, FEntityMetaDataSavedRecord>& Pair : Original.Records)
	{
		for (const FString& Object : GetListedObjects(Pair.Value, InheritedOf(Pair.Key)))
		{
			if (const FSoftClassPath* Class = Pair.Value.Decoded.ExportClasses->ClassesByExportKey.Find(Object))
			{
				AddMount(Class->ToString());
			}
		}
		for (const FSoftObjectPath& Path : Pair.Value.AssetPathTable)
		{
			AddMount(Path.ToString());
		}
		AddMount(Pair.Value.ClassPath.ToString());
	}
	AddInfo(FString::Printf(TEXT("Mounts replaced: %s."), *FString::JoinBy(Mounts, TEXT(", "), [](const TPair<FString, FString>& Pair) { return Pair.Key + TEXT(" -> ") + Pair.Value; })));

	FString SourceBaseDir;
	UTEST_TRUE("The source mount's folder", FPackageName::TryConvertLongPackageNameToFilename(TEXT("/") + FString(SourceMount) + TEXT("/"), SourceBaseDir));
	SourceBaseDir = FPaths::ConvertRelativePathToFull(FPaths::GetPath(FPaths::GetPath(SourceBaseDir / TEXT("x"))));
	const FString DestinationRoot = Mounts[SourceMount];
	const FString DestinationBaseDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("EntityMetaDataHeaderPatching") / DestinationRoot);
	FString Relative = SourceFile;
	UTEST_TRUE("The source file is under its mount's Content folder", FPaths::MakePathRelativeTo(Relative, *(SourceBaseDir / TEXT("Content/"))));
	const FString DestinationFile = DestinationBaseDir / TEXT("Content") / Relative;
	const FString DestinationPackage = TEXT("/") + DestinationRoot + TEXT("/") + FPaths::ChangeExtension(Relative, TEXT(""));
	DeleteFile(DestinationFile);
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*DestinationBaseDir, /*RequireExists*/ false, /*Tree*/ true);
	};

	TMap<FString, FString> Files;
	Files.Add(SourceFile, DestinationFile);
	FAssetHeaderPatcher Patcher;
	Patcher.SetContext(FAssetHeaderPatcher::FContext(SourceMount, DestinationRoot, SourceBaseDir, DestinationBaseDir, Files, Mounts));
	Patcher.PatchAsync().Wait();
	UTEST_EQUAL("The copy was patched", Patcher.GetPatchResult(), FAssetHeaderPatcher::EResult::Success);
	FPackageRecords Patched;
	UTEST_TRUE("The patched copy's records, read without loading", ReadRecords(DestinationFile, FName(*DestinationPackage), Patched));
	UTEST_EQUAL("The same records", Patched.Records.Num(), Original.Records.Num());

	int32 NumClasses = 0;
	int32 NumEntityClasses = 0;
	int32 NumPaths = 0;
	int32 NumBlocks = 0;
	for (const TPair<FString, FEntityMetaDataSavedRecord>& Pair : Original.Records)
	{
		const FEntityMetaDataSavedRecord* Copy = Patched.Records.Find(Pair.Key);
		if (!TestNotNull(*FString::Printf(TEXT("'%s': in the copy"), *Pair.Key), Copy))
		{
			continue;
		}
		// Every block decodes to the values it decoded to before the patch (remapped where they name a replaced mount, as a renamed name map
		// entry would read), the names read by index into the record's names included
		const TMap<FName, const UScriptStruct*> PayloadStructs = GetPayloadStructs(Pair.Value, InheritedOf(Pair.Key));
		const TArray<FString> SourceBlocks = DescribeBlocks(Pair.Value, InheritedOf(Pair.Key), PayloadStructs);
		const TArray<FString> CopyBlocks = DescribeBlocks(*Copy, InheritedOf(Pair.Key), PayloadStructs);
		TestFalse(*FString::Printf(TEXT("'%s': every block of the original decodes"), *Pair.Key), SourceBlocks.ContainsByPredicate([](const FString& Line) { return Line.Contains(TEXT("not decoded>")); }));
		if (TestEqual(*FString::Printf(TEXT("'%s': as many blocks decoded"), *Pair.Key), CopyBlocks.Num(), SourceBlocks.Num()))
		{
			for (int32 Index = 0; Index < CopyBlocks.Num(); ++Index)
			{
				TestEqual(*FString::Printf(TEXT("'%s': block %d decodes to the same values after the patch"), *Pair.Key, Index), CopyBlocks[Index], RemapMountsInText(SourceBlocks[Index], Mounts));
				++NumBlocks;
			}
		}
		// The entity class the record saved (natively serialized, a path the package's tables hold), which the read gives the entity
		if (!Pair.Value.ClassPath.IsNull())
		{
			TestEqual(*FString::Printf(TEXT("'%s': the entity class follows the remap"), *Pair.Key), Copy->ClassPath.ToString(), RemapMount(Pair.Value.ClassPath.ToString(), Mounts));
			++NumEntityClasses;
		}
		TestEqual(*FString::Printf(TEXT("'%s': the same names"), *Pair.Key), FString::JoinBy(Copy->NameTable, TEXT(","), [](FName Name) { return Name.ToString(); }), FString::JoinBy(Pair.Value.NameTable, TEXT(","), [](FName Name) { return Name.ToString(); }));
		if (TestEqual(*FString::Printf(TEXT("'%s': as many asset paths"), *Pair.Key), Copy->AssetPathTable.Num(), Pair.Value.AssetPathTable.Num()))
		{
			for (int32 Index = 0; Index < Copy->AssetPathTable.Num(); ++Index)
			{
				TestEqual(*FString::Printf(TEXT("'%s': asset path %d follows the remap"), *Pair.Key, Index), Copy->AssetPathTable[Index].ToString(), RemapMount(Pair.Value.AssetPathTable[Index].ToString(), Mounts));
				++NumPaths;
			}
		}
		const TSet<FString> Listed = GetListedObjects(*Copy, InheritedOf(Pair.Key));
		TestEqual(*FString::Printf(TEXT("'%s': the same objects listed"), *Pair.Key), Listed.Num(), GetListedObjects(Pair.Value, InheritedOf(Pair.Key)).Num());
		for (const FString& Object : Listed)
		{
			const FSoftClassPath* SourceClass = Pair.Value.Decoded.ExportClasses->ClassesByExportKey.Find(Object);
			const FSoftClassPath* CopyClass = Copy->Decoded.ExportClasses->ClassesByExportKey.Find(Object);
			if (TestNotNull(*FString::Printf(TEXT("'%s': '%s' has its export in the source"), *Pair.Key, *Object), SourceClass) && TestNotNull(*FString::Printf(TEXT("'%s': '%s' has its export in the copy"), *Pair.Key, *Object), CopyClass))
			{
				TestEqual(*FString::Printf(TEXT("'%s': the class of '%s' follows the remap"), *Pair.Key, *Object), CopyClass->ToString(), RemapMount(SourceClass->ToString(), Mounts));
				++NumClasses;
			}
		}
		// Nothing names an old mount: not the classes, not the asset paths, not the bytes
		for (const TPair<FString, FString>& Mount : Mounts)
		{
			const FString OldPrefix = TEXT("/") + Mount.Key + TEXT("/");
			for (const FString& Object : Listed)
			{
				const FSoftClassPath* CopyClass = Copy->Decoded.ExportClasses->ClassesByExportKey.Find(Object);
				TestFalse(*FString::Printf(TEXT("'%s': the class of '%s' names no old mount"), *Pair.Key, *Object), CopyClass != nullptr && CopyClass->ToString().StartsWith(OldPrefix));
			}
			for (const FSoftObjectPath& Path : Copy->AssetPathTable)
			{
				TestFalse(*FString::Printf(TEXT("'%s': '%s' names no old mount"), *Pair.Key, *Path.ToString()), Path.ToString().StartsWith(OldPrefix));
			}
			TestFalse(*FString::Printf(TEXT("'%s': its entity class names no old mount"), *Pair.Key), Copy->ClassPath.ToString().StartsWith(OldPrefix));
			for (const TArray<uint8>& Block : GetBlocks(*Copy, InheritedOf(Pair.Key)))
			{
				TestFalse(*FString::Printf(TEXT("'%s': its bytes name no old mount %s"), *Pair.Key, *OldPrefix), HoldsText(Block, OldPrefix));
			}
		}
	}
	int32 NumNames = 0;
	for (const TPair<FString, FEntityMetaDataSavedRecord>& Pair : Original.Records)
	{
		NumNames += Pair.Value.NameTable.Num();
	}
	AddInfo(FString::Printf(TEXT("%d records, %d classes, %d entity classes, %d asset paths, %d decoded blocks and %d names held by the records compared."), Original.Records.Num(), NumClasses, NumEntityClasses, NumPaths, NumBlocks, NumNames));
	TestTrue(TEXT("Classes compared"), NumClasses > 0);
	TestTrue(TEXT("Entity classes compared"), NumEntityClasses > 0);
	TestTrue(TEXT("Asset paths compared"), NumPaths > 0);
	TestTrue(TEXT("Blocks compared"), NumBlocks > 0);
	TestTrue(TEXT("Names read by index compared"), NumNames > 0);
	return true;
}

namespace UE::EntityMetaData::Tests::EngineIssues
{

static verse::entity* RootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

static verse::component* FindComponentOf(const verse::entity& InEntity, TFunctionRef<bool(const verse::component&)> InPredicate)
{
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (InPredicate(*Component))
		{
			return Component.Get();
		}
	}
	return nullptr;
}

/**
 * The root entity of InWorld's level whose base name (UE::EntityMetaData::Tests::GymLookup::BaseNameOf: the name without its unique suffix) is
 * InBase, or null.
 */
static verse::entity* FindInLevelByBaseName(UWorld* InWorld, FName InBase)
{
	if (InWorld == nullptr)
	{
		return nullptr;
	}
	ALevelEntity* LevelActor = ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel);
	if (LevelActor == nullptr)
	{
		return nullptr;
	}
	for (TNonNullPtr<verse::entity> Child : LevelActor->GetLevelEntity()->GetEntities())
	{
		if (UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName()) == InBase)
		{
			return Child.Get();
		}
	}
	return nullptr;
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

} // namespace UE::EntityMetaData::Tests::EngineIssues

/**
 * Engine issue repro, no metadata involved: a component renamed out of the way on load keeps the class default object's subobjects.
 * A prefab P derives the truck prefab the test makes (MakeTruckPrefab) and removes rotate_self and the mesh; ERC_Instance, an instance of P
 * in a map, adds a mesh under rotate_self's name (forced: the editor names a component after its class); P then adds rotate_self back
 * under that name; the map is reloaded. Loading instances P's rotate_self under the name and renames the instance's mesh out of the way
 * (FObjectInstancingGraph::GetInstancedSubobject); the renamed mesh's subobject properties (material slots) then reference the mesh class
 * default object's subobjects instead of instances of their own. The test asserts the buggy behavior, so the test fails once the engine is
 * fixed. The metadata is not affected: those subobjects hold the class defaults' values, which is what the metadata resolves for a
 * subobject the level never replaced (the combination matrix's ComponentAddNameTakenLater cases compare the metadata with loading).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEngineIssueRenamedComponentSubobjectsTest, UE_ENTITY_METADATA_MANUAL_TESTS ".EngineIssues.RenamedComponentSharesClassDefaultSubobjects", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataEngineIssueRenamedComponentSubobjectsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::EngineIssues;

	// Leaves no map open: the world's metadata would otherwise compose again on every later invalidation of the generated structs
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("EngineIssueRename"));
	const FString Folder = TestContent.GetPackagePath();
	// Part of prefab names, which must be Verse identifiers: the short form's "-" is not allowed
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_"));
	const UEntityPrefab* Truck = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, Folder);
	if (Truck == nullptr)
	{
		return true;
	}
	auto IsRotateSelf = [](const verse::component& Component) { return Component.GetClass()->GetName().Contains(TEXT("rotate_self")); };
	auto IsMesh = [](const verse::component& Component) { return Component.IsA<verse::mesh_component>(); };
	const verse::component* RotateSelf = FindComponentOf(*RootOf(Truck), IsRotateSelf);
	const verse::component* Mesh = FindComponentOf(*RootOf(Truck), IsMesh);
	UTEST_NOT_NULL("The truck prefab has a rotate_self", RotateSelf);
	UTEST_NOT_NULL("The truck prefab has a mesh", Mesh);
	const FName RotateSelfName = RotateSelf->GetFName();
	UClass* RotateSelfClass = RotateSelf->GetClass();
	UClass* MeshClass = Mesh->GetClass();

	// P removes rotate_self and the mesh
	const FString PName = FString::Printf(TEXT("ERC_P_%s"), *RunId);
	UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Truck->GeneratedClass), *PName, Folder / PName);
	UTEST_NOT_NULL("P created", P);
	UE::SceneGraphAPI::RemoveComponent(RootOf(P), FindComponentOf(*RootOf(P), IsRotateSelf));
	UE::SceneGraphAPI::RemoveComponent(RootOf(P), FindComponentOf(*RootOf(P), IsMesh));
	UTEST_TRUE("P saved", SavePrefab(*P));

	// An instance of P adds a mesh under rotate_self's name
	const FString MapPath = Folder / FString::Printf(TEXT("ERC_Map_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(P->GeneratedClass)).SetEntityName(TEXT("ERC_Instance")));
	UTEST_NOT_NULL("Instance placed", Instance);
	verse::component* Named = NewObject<verse::component>(Instance, MeshClass, RotateSelfName, RF_Transactional | Instance->GetMaskedFlags(RF_Public));
	UTEST_TRUE("Mesh added under rotate_self's name", UE::SceneGraphAPI::AddComponent(Instance, Named));
	UTEST_TRUE("Map saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));

	// P adds rotate_self back: it gets the name
	UTEST_NOT_NULL("P adds rotate_self back", UE::SceneGraphAPI::CreateComponent(RootOf(P), TSubclassOf<verse::component>(RotateSelfClass)));
	UTEST_TRUE("P re-saved", SavePrefab(*P));

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	const verse::entity* Loaded = FindInLevelByBaseName(World, FName(TEXT("ERC_Instance")));
	UTEST_NOT_NULL("Instance reloaded", Loaded);
	const verse::component* ByName = FindComponentOf(*Loaded, [RotateSelfName](const verse::component& Component) { return Component.GetFName() == RotateSelfName; });
	TestTrue(TEXT("P's rotate_self keeps the name"), ByName != nullptr && ByName->GetClass() == RotateSelfClass);
	const verse::component* Renamed = FindComponentOf(*Loaded, IsMesh);
	UTEST_NOT_NULL("The instance's mesh is kept, renamed out of the way", Renamed);
	TestNotEqual(TEXT("The mesh no longer has the colliding name"), Renamed->GetFName(), RotateSelfName);
	const UObject* ClassDefaults = Renamed->GetClass()->GetDefaultObject();
	int32 SubObjects = 0;
	int32 OnClassDefaults = 0;
	for (TFieldIterator<FObjectProperty> It(Renamed->GetClass()); It; ++It)
	{
		const UObject* Value = It->GetObjectPropertyValue_InContainer(Renamed);
		if (Value != nullptr && (Value->GetOuter() == Renamed || Value->GetOuter() == ClassDefaults))
		{
			++SubObjects;
			OnClassDefaults += Value->GetOuter() == ClassDefaults ? 1 : 0;
		}
	}
	UE_LOGF(LogTemp, Display, "[EngineIssues] renamed %ls: %d subobject properties, %d on the class default object", *Renamed->GetName(), SubObjects, OnClassDefaults);
	TestTrue(TEXT("The mesh has subobject properties"), SubObjects > 0);
	// Correct would be every subobject property of the renamed mesh referencing a subobject outered to the mesh;
	// today they reference the class defaults'
	TestEqual(TEXT("Engine issue: the renamed mesh's subobject properties reference the class default object's subobjects"), OnClassDefaults, SubObjects);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
