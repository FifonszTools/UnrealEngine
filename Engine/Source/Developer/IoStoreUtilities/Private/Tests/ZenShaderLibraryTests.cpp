// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Misc/CoreDelegates.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA && !USE_MMAPPED_SHADERARCHIVE

#include "Compression/CompressedBuffer.h"
#include "Hash/ShaderHash.h"
#include "Memory/CompositeBuffer.h"
#include "Misc/AutomationTest.h"
#include "Serialization/CompactBinaryPackage.h"
#include "Serialization/CompactBinaryWriter.h"
#include "ShaderCodeArchive.h"
#include "ShaderCore.h"
#include "ShaderLibrary/ShaderLibraryInput.h"
#include "ShaderLibrary/ZenShaderLibraryFormat.h"
#include "Templates/Function.h"
#include "ZenShaderLibrary.h"
#include "ZenShaderLibraryInputInternal.h"
#include "ZenStoreHttpClient.h"
#include "../ShaderLibraryArchiveBuffer.h"
#include "ShaderLibrary/EditorShaderCodeArchive.h"

namespace
{
	FCompositeBuffer MakeOriginalResource(uint8 Marker, uint64 ShaderHashValue, const ANSICHAR* OptionalName = nullptr)
	{
		FShaderCode Code;
		uint8 Body[4] = {Marker, uint8(Marker + 1), uint8(Marker + 2), uint8(Marker + 3)};
		Code.GetWriteAccess().Append(Body, UE_ARRAY_COUNT(Body));
		if (OptionalName)
		{
			Code.AddOptionalData(EShaderOptionalDataKey::Name, OptionalName);
		}
		Code.FinalizeShaderCode();
		FShaderHash ShaderHash;
		ShaderHash.Hash = ShaderHashValue;
		return Code.GetFinalizedResource(SF_Vertex, ShaderHash).GetCacheBuffer();
	}
	void AddSelectedShader(FShaderLibraryMetadataState& State, uint64 ShaderHashValue,
		const FIoHash& RawHash, uint32 StoredSize, bool bAddMap, FShaderHash& OutMapHash)
	{
		FShaderHash ShaderHash;
		ShaderHash.Hash = ShaderHashValue;
		int32 ShaderIndex = INDEX_NONE;
		verify(State.Metadata.FindOrAddShader(ShaderHash, ShaderIndex));
		FShaderCodeEntry& Entry = State.Metadata.ShaderEntries[ShaderIndex];
		Entry.Size = StoredSize;
		Entry.SetUncompressedSize(StoredSize);
		Entry.SetFrequency(SF_Vertex);
		FShaderLibraryResourceDescriptor& Descriptor = State.SelectedResources.AddDefaulted_GetRef();
		Descriptor.ShaderHash = ShaderHash;
		Descriptor.RawHash = RawHash;
		Descriptor.UncompressedSize = StoredSize;
		Descriptor.CompressedSize = StoredSize;
		Descriptor.Frequency = SF_Vertex;
		if (bAddMap)
		{
			OutMapHash.Hash = ShaderHashValue + 100;
			State.Metadata.ShaderMapHashes.Add(OutMapHash);
			State.Metadata.ShaderMapHashTable.Add(GetTypeHash(OutMapHash), 0);
			FShaderMapEntry& Map = State.Metadata.ShaderMapEntries.AddDefaulted_GetRef();
			Map.ShaderIndicesOffset = 0;
			Map.NumShaders = 1;
			State.Metadata.ShaderIndices.Add(ShaderIndex);
			State.Metadata.Finalize();
		}
	}
}

static FZenShaderLibraryOutput MakePublicationFixture(const FCompositeBuffer& RuntimeResource,
	const FCompositeBuffer& StageResource, uint64 StageShaderHash)
{
	FZenShaderLibraryOutput Output;
	Output.LibraryName = TEXT("ZenPublicationFixture");
	Output.FormatName = FName(TEXT("PCD3D_SM6-PCD3D_SM6"));
	Output.ChunkDirectory = TEXT("Fixture/Content");
	Output.ResourceHeaderSize = static_cast<uint32>(RuntimeResource.GetSegments()[0].GetSize());
	FShaderHash MapHash;
	AddSelectedShader(Output.Reusable, 11, FIoHash::HashBuffer(RuntimeResource),
		static_cast<uint32>(RuntimeResource.GetSegments()[1].GetSize()), true, MapHash);
	Output.RequiredRuntimeMaps.Add(MapHash);
	FShaderLibraryStageMetadata& Stage = Output.StageViews.AddDefaulted_GetRef();
	Stage.Name = TEXT("StageFixture");
	Stage.FormatName = Output.FormatName;
	Stage.Destination = TEXT("/Game/StageFixture");
	Stage.ChunkId = 3;
	FShaderHash UnusedMapHash;
	AddSelectedShader(Stage.State, StageShaderHash, FIoHash::HashBuffer(StageResource),
		static_cast<uint32>(StageResource.GetSegments()[1].GetSize()), false, UnusedMapHash);
	Output.ReadyResources.Add(FIoHash::HashBuffer(RuntimeResource), RuntimeResource);
	Output.ReadyResources.Add(FIoHash::HashBuffer(StageResource), StageResource);
	return Output;
}

static void CheckOriginalAttachment(FAutomationTestBase& Test, const FCbPackage& Operation,
	const FCompositeBuffer& Resource)
{
	const FCbAttachment* Attachment = Operation.FindAttachment(FIoHash::HashBuffer(Resource));
	Test.TestTrue(TEXT("Exact original resource attachment exists"), Attachment != nullptr);
	if (Attachment)
	{
		const FSharedBuffer Restored = Attachment->AsCompressedBinary().Decompress();
		const FSharedBuffer Expected = Resource.ToShared();
		Test.TestTrue(TEXT("Original resource bytes, including optional data, survive exactly"),
			Restored.GetSize() == Expected.GetSize() &&
			FMemory::Memcmp(Restored.GetData(), Expected.GetData(), Expected.GetSize()) == 0);
	}
}

static bool TestZenInputInventory(FAutomationTestBase& Test)
{
	// The real preparation path must accept a successful empty inventory without I/O.
	UE::FZenStoreHttpClient Client(TEXT("127.0.0.1"), uint16(1));
	TMap<FString, TUniquePtr<IShaderLibraryInput>> Inputs;
	FString Error;
	FCbWriter EmptyWriter;
	EmptyWriter.BeginObject();
	EmptyWriter.EndObject();
	Test.TestTrue(TEXT("Empty successful oplog has no shader inputs"),
		PrepareZenShaderLibraryInputs(EmptyWriter.Save().AsObject(), Client, Inputs, Error));
	Test.TestTrue(TEXT("Empty successful oplog produces no inputs"), Inputs.IsEmpty());
	Test.TestTrue(TEXT("Empty successful oplog has no error"), Error.IsEmpty());

	FCbWriter MalformedWriter;
	MalformedWriter.BeginObject();
	MalformedWriter.AddString("entries", "not-an-array");
	MalformedWriter.EndObject();
	Test.TestFalse(TEXT("Present non-array entries field is rejected"),
		PrepareZenShaderLibraryInputs(MalformedWriter.Save().AsObject(), Client, Inputs, Error));
	Test.TestTrue(TEXT("Malformed oplog produces no inputs"), Inputs.IsEmpty());
	Test.TestFalse(TEXT("Malformed oplog reports an error"), Error.IsEmpty());
	return true;
}

static bool TestZenLibraryOpSelection(FAutomationTestBase& Test)
{
	const FIoHash Metadata = FIoHash::HashBuffer("metadata", 8);
	const FIoHash Inputs = FIoHash::HashBuffer("inputs", 6);
	const FUtf8StringView FormatA = UTF8TEXTVIEW("FormatA-PlatformA");
	const FUtf8StringView FormatB = UTF8TEXTVIEW("FormatB-PlatformB");
	const FUtf8StringView IndexA = UTF8TEXTVIEW("ShaderLibraryIndex-formata-platforma");
	const FUtf8StringView KeyGlobal = UTF8TEXTVIEW("ShaderLibrary-global");
	const FUtf8StringView KeyListed = UTF8TEXTVIEW("ShaderLibrary-listed");
	const FUtf8StringView KeyLeftOver = UTF8TEXTVIEW("ShaderLibrary-leftover");
	const FUtf8StringView KeyOfDlc = UTF8TEXTVIEW("ShaderLibrary-ofdlc");
	auto AddLibrary = [&Metadata](FCbWriter& Writer, FUtf8StringView Key, FUtf8StringView Library, FUtf8StringView Format, uint32 Version = 1)
	{
		Writer.BeginObject();
		Writer << "key" << Key << "type" << UTF8TEXTVIEW("ShaderLibrary") << "version" << Version << "library" << Library << "format" << Format;
		Writer.AddBinaryAttachment("metadata", Metadata);
		Writer.EndObject();
	};
	auto AddIndex = [](FCbWriter& Writer, FUtf8StringView Key, FUtf8StringView Format, TConstArrayView<FUtf8StringView> Keys,
		const FIoHash& InputHash, uint32 Version = ZenShaderLibraryIndexOpVersion)
	{
		Writer.BeginObject();
		Writer << "key" << Key << "type" << ZenShaderLibraryIndexOpType << "version" << Version << "format" << Format;
		Writer.BeginArray("keys");
		for (FUtf8StringView ListedKey : Keys) { Writer << ListedKey; }
		Writer.EndArray();
		Writer.BeginObject("build");
		Writer << "inputs" << InputHash;
		Writer.EndObject();
		Writer.EndObject();
	};
	auto AddRetired = [](FCbWriter& Writer, FUtf8StringView Key)
	{
		Writer.BeginObject();
		Writer << "key" << Key;
		Writer.EndObject();
	};
	auto MakeOplog = [](TFunctionRef<void(FCbWriter&)> Fill)
	{
		FCbWriter Writer;
		Writer.BeginObject();
		Writer.BeginArray("entries");
		Fill(Writer);
		Writer.EndArray();
		Writer.EndObject();
		return Writer.Save().AsObject();
	};
	TArray<FZenShaderLibraryOpSelection> Ops;
	FString Error;
	auto Select = [&](TFunctionRef<void(FCbWriter&)> Fill)
	{
		const FCbObject Oplog = MakeOplog(Fill);
		return SelectZenShaderLibraryOps(Oplog["entries"], Ops, Error);
	};

	Test.TestTrue(TEXT("Global and the listed library are selected"), Select([&](FCbWriter& Writer)
		{
			AddIndex(Writer, IndexA, FormatA, MakeArrayView(&KeyListed, 1), Inputs);
			AddLibrary(Writer, KeyGlobal, UTF8TEXTVIEW("Global"), FormatA);
			AddLibrary(Writer, KeyListed, UTF8TEXTVIEW("Base/Plugin"), FormatA);
			// Left over from an earlier publication: not judged, though its envelope is of another version.
			AddLibrary(Writer, KeyLeftOver, UTF8TEXTVIEW("Base/Gone"), FormatA, 99);
		}));
	Test.TestTrue(TEXT("The op that the index does not list is skipped"), Ops.Num() == 2
		&& Ops[0].Key == FString(KeyGlobal) && Ops[0].bGlobal && Ops[0].MetadataHash == Metadata
		&& Ops[1].Key == FString(KeyListed) && !Ops[1].bGlobal);

	Test.TestTrue(TEXT("The libraries of every index of a format are selected"), Select([&](FCbWriter& Writer)
		{
			// A project and a DLC each publish an index.
			AddIndex(Writer, IndexA, FormatA, MakeArrayView(&KeyListed, 1), Inputs);
			AddIndex(Writer, UTF8TEXTVIEW("ShaderLibraryIndex-dlc-formata-platforma"), FormatA, MakeArrayView(&KeyOfDlc, 1), Inputs);
			AddLibrary(Writer, KeyListed, UTF8TEXTVIEW("Base/Plugin"), FormatA);
			AddLibrary(Writer, KeyOfDlc, UTF8TEXTVIEW("Dlc/"), FormatA);
		}) && Ops.Num() == 2 && Ops[0].Key == FString(KeyListed) && Ops[1].Key == FString(KeyOfDlc));

	Test.TestTrue(TEXT("Global alone needs no index"), Select([&](FCbWriter& Writer)
		{
			AddRetired(Writer, IndexA);
			AddLibrary(Writer, KeyGlobal, UTF8TEXTVIEW("Global"), FormatA);
		}) && Ops.Num() == 1);

	Test.TestFalse(TEXT("An index of a publication that did not finish is refused"), Select([&](FCbWriter& Writer)
		{
			AddIndex(Writer, IndexA, FormatA, MakeArrayView(&KeyListed, 1), FIoHash::Zero);
			AddLibrary(Writer, KeyListed, UTF8TEXTVIEW("Base/Plugin"), FormatA);
		}));
	Test.TestFalse(TEXT("A listed library that the oplog does not have is refused"), Select([&](FCbWriter& Writer)
		{
			AddIndex(Writer, IndexA, FormatA, MakeArrayView(&KeyListed, 1), Inputs);
		}));
	Test.TestFalse(TEXT("A listed library that is retired is refused"), Select([&](FCbWriter& Writer)
		{
			AddIndex(Writer, IndexA, FormatA, MakeArrayView(&KeyListed, 1), Inputs);
			AddRetired(Writer, KeyListed);
		}));
	Test.TestTrue(TEXT("A failed selection selects nothing"), Ops.IsEmpty() && !Error.IsEmpty());
	Test.TestFalse(TEXT("An op without metadata after a good one is refused"), Select([&](FCbWriter& Writer)
		{
			AddLibrary(Writer, KeyGlobal, UTF8TEXTVIEW("Global"), FormatA);
			Writer.BeginObject();
			Writer << "key" << UTF8TEXTVIEW("ShaderLibrary-global2") << "type" << UTF8TEXTVIEW("ShaderLibrary") << "version" << uint32(1)
				<< "library" << UTF8TEXTVIEW("Global") << "format" << FormatB;
			Writer.EndObject();
		}));
	Test.TestTrue(TEXT("A selection that fails after it selected an op selects nothing"), Ops.IsEmpty());
	Test.TestFalse(TEXT("A package library of a format without an index is refused"), Select([&](FCbWriter& Writer)
		{
			AddIndex(Writer, IndexA, FormatA, MakeArrayView(&KeyListed, 1), Inputs);
			AddLibrary(Writer, KeyListed, UTF8TEXTVIEW("Base/Plugin"), FormatA);
			AddLibrary(Writer, KeyLeftOver, UTF8TEXTVIEW("Base/Plugin"), FormatB);
		}));
	Test.TestFalse(TEXT("A package library whose index is retired is refused"), Select([&](FCbWriter& Writer)
		{
			AddRetired(Writer, IndexA);
			AddLibrary(Writer, KeyListed, UTF8TEXTVIEW("Base/Plugin"), FormatA);
		}));
	Test.TestFalse(TEXT("An index of another version is refused"), Select([&](FCbWriter& Writer)
		{
			AddIndex(Writer, IndexA, FormatA, MakeArrayView(&KeyListed, 1), Inputs, ZenShaderLibraryIndexOpVersion + 1);
			AddLibrary(Writer, KeyListed, UTF8TEXTVIEW("Base/Plugin"), FormatA);
		}));
	Test.TestFalse(TEXT("A listed library with an envelope of another version is refused"), Select([&](FCbWriter& Writer)
		{
			AddIndex(Writer, IndexA, FormatA, MakeArrayView(&KeyListed, 1), Inputs);
			AddLibrary(Writer, KeyListed, UTF8TEXTVIEW("Base/Plugin"), FormatA, 99);
		}));

	Test.TestTrue(TEXT("A live index alone selects Zen shader output"), SelectsZenShaderLibraryInputs(MakeOplog([&](FCbWriter& Writer)
		{
			AddIndex(Writer, IndexA, FormatA, TConstArrayView<FUtf8StringView>(), FIoHash::Zero);
		})));
	Test.TestFalse(TEXT("Retired ops alone do not select Zen shader output"), SelectsZenShaderLibraryInputs(MakeOplog([&](FCbWriter& Writer)
		{
			AddRetired(Writer, IndexA);
			AddRetired(Writer, KeyListed);
		})));
	return true;
}

static bool TestZenLibraryOperation(FAutomationTestBase& Test)
{
	const FCompositeBuffer RuntimeResource = MakeOriginalResource(0x31, 11);
	const FCompositeBuffer StageResource = MakeOriginalResource(0x71, 22);
	const FSharedBuffer RuntimeBytes = RuntimeResource.ToShared();
	const FIoHash RuntimeHash = FIoHash::HashBuffer(RuntimeResource);
	const FIoHash StageHash = FIoHash::HashBuffer(StageResource);
	Test.TestTrue(TEXT("Producer composite and flattened original resource have the same RawHash"),
		RuntimeHash == FIoHash::HashBuffer(RuntimeBytes.GetView()));
	Test.TestTrue(TEXT("Distinct production resources have distinct RawHashes"), RuntimeHash != StageHash);
	FZenShaderLibraryOutput Output = MakePublicationFixture(RuntimeResource, StageResource, 22);
	const FShaderHash MapHash = Output.Reusable.Metadata.ShaderMapHashes[0];
	Test.TestEqual(TEXT("Production original-resource header uses the runtime layout"), Output.ResourceHeaderSize, uint32(12));
	Test.TestEqual(TEXT("Runtime and Stage original-resource header sizes match"),
		RuntimeResource.GetSegments()[0].GetSize(), StageResource.GetSegments()[0].GetSize());
	Output.ConsumedPackageRecords.Add(FName(TEXT("/Game/Example")), RuntimeHash);
	Output.Reusable.Metadata.ShaderTypes[0].Data.Add(123);
	Output.StageViews[0].State.Metadata.AddShaderPipelineUsage(0, EShaderPipelineUsageFlags::SupportsNullPixelShader);
	Output.Reusable.Metadata.GetShaderMapAssetAssociations().FindOrAddAsset(FName(TEXT("/Game/Example")), MapHash);

	{
		// A stored form that only a member's description names is kept and attached though no state selects it.
		FZenShaderLibraryOutput WithOtherForm = Output;
		const FCompositeBuffer OtherForm = MakeOriginalResource(0x72, 22);
		const FIoHash OtherFormHash = FIoHash::HashBuffer(OtherForm);
		WithOtherForm.RetainedResources.Add(OtherFormHash);
		WithOtherForm.ReadyResources.Add(OtherFormHash, OtherForm);
		FCbPackage OtherFormOp;
		bool bOtherFormUnchanged = true;
		FString OtherFormError;
		Test.TestTrue(TEXT("An op with a further stored form builds"),
			BuildZenShaderLibraryOp(WithOtherForm, nullptr, OtherFormOp, bOtherFormUnchanged, OtherFormError));
		bool bListed = false;
		for (FCbFieldView Field : OtherFormOp.GetObject()["resources"].AsArrayView())
		{
			bListed |= Field.AsBinaryAttachment() == OtherFormHash;
		}
		Test.TestTrue(TEXT("The further stored form is retained by the op"), bListed);
		Test.TestNotNull(TEXT("The further stored form is attached"), OtherFormOp.FindAttachment(OtherFormHash));

		// A library without package records has no records attachment.
		FZenShaderLibraryOutput WithoutRecords = Output;
		WithoutRecords.ConsumedPackageRecords.Reset();
		FCbPackage WithoutRecordsOp;
		Test.TestTrue(TEXT("An op without package records builds"),
			BuildZenShaderLibraryOp(WithoutRecords, nullptr, WithoutRecordsOp, bOtherFormUnchanged, OtherFormError));
		Test.TestFalse(TEXT("It has no records field"), WithoutRecordsOp.GetObject()["records"].HasValue());

		// A package library is named by its plugin, the library of no plugin by the base library.
		FZenShaderLibraryOutput PackageLibrary = Output;
		PackageLibrary.LibraryName = TEXT("Fixture/Plugin");
		FCbPackage PackageLibraryOp;
		Test.TestTrue(TEXT("An op of a package library builds"),
			BuildZenShaderLibraryOp(PackageLibrary, nullptr, PackageLibraryOp, bOtherFormUnchanged, OtherFormError));
		auto FirstChunkName = [&PackageLibraryOp]()
		{
			return FString(PackageLibraryOp.GetObject()["bulkdata"].AsArrayView().CreateViewIterator().AsObjectView()["filename"].AsString());
		};
		Test.TestEqual(TEXT("Its header is named by the plugin"), FirstChunkName(),
			FString(TEXT("Fixture/Content/ShaderArchive-Plugin-PCD3D_SM6-PCD3D_SM6.ushaderheader")));
		PackageLibrary.LibraryName = TEXT("Fixture/");
		Test.TestTrue(TEXT("An op of the library of no plugin builds"),
			BuildZenShaderLibraryOp(PackageLibrary, nullptr, PackageLibraryOp, bOtherFormUnchanged, OtherFormError));
		Test.TestEqual(TEXT("Its header is named by the base library"), FirstChunkName(),
			FString(TEXT("Fixture/Content/ShaderArchive-Fixture-PCD3D_SM6-PCD3D_SM6.ushaderheader")));

		FZenShaderLibraryOutput WithoutDirectory = Output;
		WithoutDirectory.ChunkDirectory.Reset();
		FCbPackage WithoutDirectoryOp;
		Test.TestFalse(TEXT("An op without a directory for its chunks does not build"),
			BuildZenShaderLibraryOp(WithoutDirectory, nullptr, WithoutDirectoryOp, bOtherFormUnchanged, OtherFormError));

		TMap<FName, FIoHash> Loaded;
		auto MakeRecords = [](uint32 Version, FUtf8StringView Package, const FIoHash& Hash)
		{
			FCbWriter Writer;
			Writer.BeginObject();
			Writer << "version" << Version;
			Writer.BeginArray("packages");
			Writer.BeginObject();
			Writer << "package" << Package;
			Writer << "hash" << Hash;
			Writer.EndObject();
			Writer.EndArray();
			Writer.EndObject();
			return Writer.Save().AsObject().GetBuffer().ToShared();
		};
		Test.TestTrue(TEXT("Well formed package records load"),
			LoadZenShaderLibraryRecords(MakeRecords(1, UTF8TEXTVIEW("/Game/Example"), RuntimeHash).GetView(), Loaded, OtherFormError) && Loaded.Num() == 1);
		Test.TestFalse(TEXT("Package records of another version are rejected"),
			LoadZenShaderLibraryRecords(MakeRecords(2, UTF8TEXTVIEW("/Game/Example"), RuntimeHash).GetView(), Loaded, OtherFormError));
		Test.TestFalse(TEXT("A package record without a name is rejected"),
			LoadZenShaderLibraryRecords(MakeRecords(1, UTF8TEXTVIEW(""), RuntimeHash).GetView(), Loaded, OtherFormError));
		Test.TestFalse(TEXT("A package record without a hash is rejected"),
			LoadZenShaderLibraryRecords(MakeRecords(1, UTF8TEXTVIEW("/Game/Example"), FIoHash()).GetView(), Loaded, OtherFormError));
		Test.TestTrue(TEXT("A rejected load leaves no records"), Loaded.IsEmpty());
	}

	FCbPackage Operation;
	bool bUnchanged = true;
	FString Error;
	if (!Test.TestTrue(TEXT("Production builder creates a complete operation"),
		BuildZenShaderLibraryOp(Output, nullptr, Operation, bUnchanged, Error)))
	{
		Test.AddError(Error);
		return false;
	}
	Test.TestFalse(TEXT("First operation is new"), bUnchanged);
	const FCbObject& Op = Operation.GetObject();
	Test.TestEqual(TEXT("Operation uses canonical logical key"), FString(Op["key"].AsString()),
		MakeZenShaderLibraryOpKey(Output.LibraryName, Output.FormatName));
	Test.TestEqual(TEXT("Header plus only direct runtime resource receive chunk IDs"), Op["bulkdata"].AsArrayView().Num(), uint64(2));
	{
		// The header is named as the library's archive is, a resource by its chunk in a directory of that name.
		const FString ChunkName(TEXT("Fixture/Content/ShaderArchive-ZenPublicationFixture-PCD3D_SM6-PCD3D_SM6"));
		FCbFieldViewIterator Chunk = Op["bulkdata"].AsArrayView().CreateViewIterator();
		Test.TestEqual(TEXT("The header chunk is named"), FString(Chunk.AsObjectView()["filename"].AsString()), ChunkName + TEXT(".ushaderheader"));
		++Chunk;
		FIoChunkId ResourceChunkId;
		ResourceChunkId.Set(Chunk.AsObjectView()["id"].AsObjectId().GetView());
		Test.TestEqual(TEXT("The resource chunk is named"), FString(Chunk.AsObjectView()["filename"].AsString()),
			ChunkName / LexToString(ResourceChunkId) + TEXT(".ushaderresource"));
	}
	Test.TestEqual(TEXT("Stage-only original resource is retained without a runtime chunk"), Op["resources"].AsArrayView().Num(), uint64(1));
	for (FCbFieldView Field : Op["resources"].AsArrayView())
	{
		Test.TestTrue(TEXT("Stage-only retention names exact RawHash"), Field.AsBinaryAttachment() == StageHash);
	}
	CheckOriginalAttachment(Test, Operation, RuntimeResource);
	CheckOriginalAttachment(Test, Operation, StageResource);
	const FCbAttachment* HeaderAttachment = Operation.FindAttachment(Op["header"].AsBinaryAttachment());
	const FCbAttachment* MetadataAttachment = Operation.FindAttachment(Op["metadata"].AsBinaryAttachment());
	Test.TestTrue(TEXT("Derived header and metadata attachments are present"), HeaderAttachment && MetadataAttachment);
	if (const FCbAttachment* RecordsAttachment = Operation.FindAttachment(Op["records"].AsBinaryAttachment());
		Test.TestNotNull(TEXT("Package records attachment is present"), RecordsAttachment))
	{
		FUniqueBuffer Records = FUniqueBuffer::Clone(RecordsAttachment->AsCompressedBinary().Decompress().GetView());
		TMap<FName, FIoHash> Loaded;
		FString RecordsError;
		Test.TestFalse(TEXT("Empty package records are rejected"), LoadZenShaderLibraryRecords(FMemoryView(), Loaded, RecordsError));
		Test.TestFalse(TEXT("Truncated package records are rejected"), LoadZenShaderLibraryRecords(Records.GetView().Left(1), Loaded, RecordsError));
		const bool bRecordsLoaded = LoadZenShaderLibraryRecords(Records.GetView(), Loaded, RecordsError);
		FMemory::Memset(Records.GetData(), 0, Records.GetSize());
		Records.Reset();
		Test.TestTrue(TEXT("Package records load"), bRecordsLoaded);
		Test.TestEqual(TEXT("One package record"), Loaded.Num(), 1);
		Test.TestTrue(TEXT("Package records survive release of input"), Loaded.FindRef(FName(TEXT("/Game/Example"))) == RuntimeHash);
	}
	if (HeaderAttachment && MetadataAttachment)
	{
		const FSharedBuffer Header = HeaderAttachment->AsCompressedBinary().Decompress();
		Test.TestTrue(TEXT("Derived runtime header begins with ZLH5"), Header.GetSize() >= 4
			&& static_cast<const uint8*>(Header.GetData())[0] == 0x35 && static_cast<const uint8*>(Header.GetData())[1] == 0x48
			&& static_cast<const uint8*>(Header.GetData())[2] == 0x4c && static_cast<const uint8*>(Header.GetData())[3] == 0x5a);
		FZenShaderLibraryOutput Loaded;
		FZenShaderLibraryOutput StageOnly;
		FUniqueBuffer Metadata = FUniqueBuffer::Clone(MetadataAttachment->AsCompressedBinary().Decompress().GetView());
		FZenShaderLibraryOutput InvalidMetadata;
		Test.TestFalse(TEXT("Empty metadata is rejected before creating a CB view"),
			LoadZenShaderLibraryStageMetadata(FMemoryView(), InvalidMetadata, Error));
		Test.TestFalse(TEXT("Truncated metadata is rejected before creating a CB view"),
			LoadZenShaderLibraryMetadata(Metadata.GetView().Left(1), InvalidMetadata, Error));
		FCbWriter Scalar;
		Scalar.AddInteger(uint32(1));
		Test.TestFalse(TEXT("Valid scalar CB is rejected as library metadata"),
			LoadZenShaderLibraryStageMetadata(Scalar.Save().GetBuffer().ToShared().GetView(), InvalidMetadata, Error));
		const bool bLoaded = LoadZenShaderLibraryMetadata(Metadata.GetView(), Loaded, Error);
		const bool bStageLoaded = LoadZenShaderLibraryStageMetadata(Metadata.GetView(), StageOnly, Error);
		FMemory::Memset(Metadata.GetData(), 0, Metadata.GetSize());
		Metadata.Reset(); // Neither decoded form may borrow the input storage.
		Test.TestTrue(TEXT("Production metadata loader accepts builder output"), bLoaded);
		Test.TestTrue(TEXT("Stage-only metadata loader accepts builder output"), bStageLoaded);
		if (bLoaded)
		{
			Test.TestEqual(TEXT("Decoded identity owns its storage"), Loaded.LibraryName, Output.LibraryName);
			Test.TestEqual(TEXT("Reusable state survives metadata roundtrip"), Loaded.Reusable.SelectedResources.Num(), 1);
			Test.TestTrue(TEXT("Reusable archive owns its shader hashes"), Loaded.Reusable.Metadata.ShaderHashes[0] == Output.Reusable.Metadata.ShaderHashes[0]);
			Test.TestTrue(TEXT("Reusable shader types survive release of input"), Loaded.Reusable.Metadata.ShaderTypes[0].Data.Contains(uint64(123)));
			Test.TestTrue(TEXT("Reusable associations survive release of input"),
				Loaded.Reusable.Metadata.GetShaderMapAssetAssociations().ViewAssets().Contains(FName(TEXT("/Game/Example"))));
			Test.TestEqual(TEXT("Stage view survives metadata roundtrip"), Loaded.StageViews.Num(), 1);
			if (Loaded.StageViews.Num() == 1 && Loaded.StageViews[0].State.SelectedResources.Num() == 1)
			{
				Test.TestEqual(TEXT("Stage-only shader stays distinct from runtime selection"),
					Loaded.StageViews[0].State.SelectedResources[0].ShaderHash.Hash, uint64(22));
				Test.TestTrue(TEXT("Stage-only RawHash survives metadata roundtrip"),
					Loaded.StageViews[0].State.SelectedResources[0].RawHash == StageHash);
				Test.TestTrue(TEXT("Stage pipeline usage survives metadata roundtrip"),
					Loaded.StageViews[0].State.Metadata.GetShaderPipelineUsage(0) == EShaderPipelineUsageFlags::SupportsNullPixelShader);
			}
		}
		if (bStageLoaded)
		{
			Test.TestEqual(TEXT("Stage-only decoder retains library identity"), StageOnly.LibraryName, Output.LibraryName);
			Test.TestEqual(TEXT("Stage-only decoder retains resource-header size"), StageOnly.ResourceHeaderSize, Output.ResourceHeaderSize);
			Test.TestTrue(TEXT("Stage-only decoder leaves cooker state unconstructed"),
				StageOnly.Reusable.Metadata.GetNumShaders() == 0 && StageOnly.Reusable.SelectedResources.IsEmpty()
				&& StageOnly.ConsumedPackageRecords.IsEmpty());
			if (Test.TestEqual(TEXT("Stage-only decoder retains all Stage views"), StageOnly.StageViews.Num(), 1))
			{
				const FShaderLibraryStageMetadata& Stage = StageOnly.StageViews[0];
				Test.TestEqual(TEXT("Stage identity owns its storage"), Stage.Name, Output.StageViews[0].Name);
				Test.TestEqual(TEXT("Stage destination owns its storage"), Stage.Destination, Output.StageViews[0].Destination);
				Test.TestTrue(TEXT("Stage archive owns its shader hashes"), Stage.State.Metadata.ShaderHashes[0] == Output.StageViews[0].State.Metadata.ShaderHashes[0]);
				Test.TestTrue(TEXT("Stage resource selection is unchanged"), Stage.State.SelectedResources[0].RawHash == StageHash);
				Test.TestTrue(TEXT("Stage-only decoder preserves pipeline usage"),
					Stage.State.Metadata.GetShaderPipelineUsage(0) == EShaderPipelineUsageFlags::SupportsNullPixelShader);
			}
		}
	}
	// Ready-resource arrival order must not alter the canonical package or selected payloads.
	Output.ReadyResources.KeySort([](const FIoHash& A, const FIoHash& B) { return B < A; });
	FCbPackage Reordered;
	if (Test.TestTrue(TEXT("Reverse-hash ready resources build successfully"),
		BuildZenShaderLibraryOp(Output, nullptr, Reordered, bUnchanged, Error)))
	{
		Test.TestTrue(TEXT("Ready-resource order preserves the complete package"), Reordered.Equals(Operation));
	}
	// Repeated package contributions must not change the canonical publication.
	Output.RequiredRuntimeMaps.Add(MapHash);
	Output.RequiredRuntimeMaps.Add(MapHash);
	FCbPackage Unchanged;
	bUnchanged = false;
	Test.TestTrue(TEXT("Identical published operation with repeated map contributions is reused"),
		BuildZenShaderLibraryOp(Output, &Op, Unchanged, bUnchanged, Error));
	Test.TestTrue(TEXT("Identical operation is marked unchanged"), bUnchanged);
	Test.TestTrue(TEXT("Unchanged operation needs no new attachments"), Unchanged.IsNull());
	// Input-only changes must converge without touching any output attachment.
	Output.InputHash = FIoHash::HashBuffer("new-input", 9);
	FCbPackage Refreshed;
	Test.TestTrue(TEXT("Input-only change refreshes the build record"),
		BuildZenShaderLibraryOp(Output, &Op, Refreshed, bUnchanged, Error));
	Test.TestFalse(TEXT("Input-only change must append its updated record"), bUnchanged);
	Test.TestTrue(TEXT("Input refresh carries no attachment bodies"), Refreshed.GetAttachments().IsEmpty());
	Test.TestTrue(TEXT("Input refresh preserves output identity"),
		Refreshed.GetObject()["build"]["output"].AsHash() == Op["build"]["output"].AsHash());
	Test.TestTrue(TEXT("Input refresh preserves header and metadata references"),
		Refreshed.GetObject()["header"].AsBinaryAttachment() == Op["header"].AsBinaryAttachment() &&
		Refreshed.GetObject()["metadata"].AsBinaryAttachment() == Op["metadata"].AsBinaryAttachment());
	Test.TestTrue(TEXT("Updated input record converges on the next save"),
		BuildZenShaderLibraryOp(Output, &Refreshed.GetObject(), Unchanged, bUnchanged, Error));
	Test.TestTrue(TEXT("Repeated updated record is unchanged"), bUnchanged && Unchanged.IsNull());

	// A shared shader's usage can change without changing the selected original resource.
	Output.Reusable.Metadata.AddShaderPipelineUsage(0, EShaderPipelineUsageFlags::SupportsNullPixelShader);
	FCbPackage ChangedUsage;
	if (Test.TestTrue(TEXT("Pipeline-usage-only change publishes successfully"),
		BuildZenShaderLibraryOp(Output, &Refreshed.GetObject(), ChangedUsage, bUnchanged, Error)))
	{
		Test.TestFalse(TEXT("Pipeline usage must not reuse the previous publication"), bUnchanged);
		Test.TestTrue(TEXT("Pipeline usage changes header and metadata identities"),
			ChangedUsage.GetObject()["header"].AsBinaryAttachment() != Op["header"].AsBinaryAttachment() &&
			ChangedUsage.GetObject()["metadata"].AsBinaryAttachment() != Op["metadata"].AsBinaryAttachment());
		const FCbAttachment* ChangedHeader = ChangedUsage.FindAttachment(ChangedUsage.GetObject()["header"].AsBinaryAttachment());
		Test.TestTrue(TEXT("Changed runtime header is attached"), ChangedHeader != nullptr);
		if (ChangedHeader)
		{
			const FSharedBuffer Bytes = ChangedHeader->AsCompressedBinary().Decompress();
			// Single shader: its usage byte precedes the membership count and one membership index.
			Test.TestTrue(TEXT("Runtime usage comes from merged metadata, not the unchanged raw resource"),
				Bytes.GetSize() >= 9 && static_cast<const uint8*>(Bytes.GetData())[Bytes.GetSize() - 9]
					== static_cast<uint8>(EShaderPipelineUsageFlags::SupportsNullPixelShader));
		}
		CheckOriginalAttachment(Test, ChangedUsage, RuntimeResource);
	}

	return true;
}

static bool TestZenSameLogicalRaw(FAutomationTestBase& Test)
{
	// Optional bytes are intentionally excluded from the logical shader hash.
	const FCompositeBuffer RuntimeResource = MakeOriginalResource(0x31, 11, "runtime");
	const FCompositeBuffer StageResource = MakeOriginalResource(0x31, 11, "stage");
	const FIoHash RuntimeHash = FIoHash::HashBuffer(RuntimeResource);
	const FIoHash StageHash = FIoHash::HashBuffer(StageResource);
	Test.TestTrue(TEXT("One logical shader may have two exact original resources"), RuntimeHash != StageHash);
	FZenShaderLibraryOutput Output = MakePublicationFixture(RuntimeResource, StageResource, 11);
	FShaderLibraryStageMetadata& Stage = Output.StageViews[0];
	FCbPackage Operation;
	bool bUnchanged = false;
	FString Error;
	if (!Test.TestTrue(TEXT("Same logical shader with distinct raw bodies publishes"),
		BuildZenShaderLibraryOp(Output, nullptr, Operation, bUnchanged, Error)))
	{
		Test.AddError(Error);
		return false;
	}
	Test.TestFalse(TEXT("Initial publication is new"), bUnchanged);
	Test.TestEqual(TEXT("Only runtime raw body gets a chunk ID"), Operation.GetObject()["bulkdata"].AsArrayView().Num(), uint64(2));
	Test.TestEqual(TEXT("Stage raw body remains independently retained"), Operation.GetObject()["resources"].AsArrayView().Num(), uint64(1));
	CheckOriginalAttachment(Test, Operation, RuntimeResource);
	CheckOriginalAttachment(Test, Operation, StageResource);
	FCbPackage Reused;
	Test.TestTrue(TEXT("Identical selected raw resources reuse publication"),
		BuildZenShaderLibraryOp(Output, &Operation.GetObject(), Reused, bUnchanged, Error));
	Test.TestTrue(TEXT("Identical operation is unchanged"), bUnchanged);
	const FCompositeBuffer NewStageResource = MakeOriginalResource(0x31, 11, "other");
	const FIoHash NewStageHash = FIoHash::HashBuffer(NewStageResource);
	Test.TestEqual(TEXT("Optional mutation preserves stored Stage resource size"),
		StageResource.GetSegments()[1].GetSize(), NewStageResource.GetSegments()[1].GetSize());
	Stage.State.SelectedResources[0].RawHash = NewStageHash;
	Output.ReadyResources.Add(NewStageHash, NewStageResource);
	FCbPackage Changed;
	Test.TestTrue(TEXT("Changed optional raw bytes build a replacement op"),
		BuildZenShaderLibraryOp(Output, &Operation.GetObject(), Changed, bUnchanged, Error));
	Test.TestFalse(TEXT("Changed selected raw bytes invalidate op reuse"), bUnchanged);
	Test.TestTrue(TEXT("Replacement retains revised raw bytes"), Changed.FindAttachment(NewStageHash) != nullptr);
	Test.TestTrue(TEXT("Replacement preserves runtime raw body"), Changed.FindAttachment(RuntimeHash) != nullptr);
	Test.TestEqual(TEXT("Replacement has exactly one Stage-only raw resource"),
		Changed.GetObject()["resources"].AsArrayView().Num(), uint64(1));
	Test.TestTrue(TEXT("Replacement drops obsolete Stage raw body"), Changed.FindAttachment(StageHash) == nullptr);
	for (FCbFieldView Field : Changed.GetObject()["resources"].AsArrayView())
	{
		Test.TestTrue(TEXT("Replacement selects revised Stage RawHash"), Field.AsBinaryAttachment() == NewStageHash);
	}
	return true;
}

static bool PlatformHashEquals(const FShaderLibraryPlatformHash& A, const FShaderLibraryPlatformHash& B)
{
	return A.Size == B.Size && FMemory::Memcmp(A.Bytes, B.Bytes, sizeof(A.Bytes)) == 0;
}

static void AppendPlatformHashRow(TArray<uint8>& Bytes, uint8 Size, const FShaderLibraryPlatformHash& Hash)
{
	Bytes.Add(Size);
	Bytes.Append(Hash.Bytes, sizeof(Hash.Bytes));
}

// Replaces only the reusable state's optional "platformhashes" field, keeping every other field byte-for-byte.
static bool LoadWithReusablePlatformHashField(const FSharedBuffer& Metadata, TFunctionRef<void(FCbWriter&)> WriteField,
	FZenShaderLibraryOutput& OutLoaded)
{
	FCbWriter Writer;
	Writer.BeginObject();
	for (FCbFieldView Field : FCbFieldView(Metadata.GetData()).AsObjectView())
	{
		if (!Field.GetName().Equals(UTF8TEXT("reusable")))
		{
			Writer.AddField(Field.GetName(), Field);
			continue;
		}
		Writer.BeginObject(Field.GetName());
		for (FCbFieldView Inner : Field.AsObjectView())
		{
			if (!Inner.GetName().Equals(UTF8TEXT("platformhashes")))
			{
				Writer.AddField(Inner.GetName(), Inner);
			}
		}
		WriteField(Writer);
		Writer.EndObject();
	}
	Writer.EndObject();
	const FCbObject Rewritten = Writer.Save().AsObject();
	const FSharedBuffer Bytes = Rewritten.GetBuffer().ToShared();
	FString Error;
	return LoadZenShaderLibraryMetadata(Bytes.GetView(), OutLoaded, Error);
}

static bool TestZenPlatformHash(FAutomationTestBase& Test)
{
	const FCompositeBuffer RuntimeResource = MakeOriginalResource(0x31, 11);
	const FCompositeBuffer StageResource = MakeOriginalResource(0x71, 22);
	FZenShaderLibraryOutput Output = MakePublicationFixture(RuntimeResource, StageResource, 22);
	FShaderHash UnusedMapHash;
	AddSelectedShader(Output.Reusable, 12, FIoHash::HashBuffer("reusable-b", 10), 4, false, UnusedMapHash);
	AddSelectedShader(Output.Reusable, 13, FIoHash::HashBuffer("reusable-c", 10), 4, false, UnusedMapHash);

	FShaderLibraryPlatformHash Full16;
	Full16.Size = FShaderLibraryPlatformHash::MaxSize;
	for (int32 Index = 0; Index < FShaderLibraryPlatformHash::MaxSize; ++Index)
	{
		Full16.Bytes[Index] = static_cast<uint8>(0xA0 + Index);
	}
	FShaderLibraryPlatformHash Short4;
	Short4.Size = 4;
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Short4.Bytes[Index] = static_cast<uint8>(0xC0 + Index);
	}
	FShaderLibraryPlatformHash ZeroKnown;
	ZeroKnown.Size = FShaderLibraryPlatformHash::MaxSize;
	const FShaderLibraryPlatformHash Unknown;

	FString Error;
	bool bUnchanged = false;
	FCbPackage Baseline;
	if (!Test.TestTrue(TEXT("Baseline without platform hashes builds"),
		BuildZenShaderLibraryOp(Output, nullptr, Baseline, bUnchanged, Error)))
	{
		Test.AddError(Error);
		return false;
	}
	const FCbObject& BaselineOp = Baseline.GetObject();

	// An explicit all-unknown array is the same logical state as an empty one.
	Output.Reusable.PlatformHashes = {Unknown, Unknown, Unknown};
	Output.StageViews[0].State.PlatformHashes = {Unknown};
	FCbPackage ExplicitUnknown;
	Test.TestTrue(TEXT("All-unknown arrays build"), BuildZenShaderLibraryOp(Output, nullptr, ExplicitUnknown, bUnchanged, Error));
	Test.TestTrue(TEXT("All-unknown arrays publish the same metadata as empty arrays"),
		ExplicitUnknown.GetObject()["metadata"].AsBinaryAttachment() == BaselineOp["metadata"].AsBinaryAttachment());

	Output.Reusable.PlatformHashes = {Full16, Unknown, Short4};
	Output.StageViews[0].State.PlatformHashes = {ZeroKnown};
	FCbPackage WithHashes;
	if (!Test.TestTrue(TEXT("Mixed platform hashes build"), BuildZenShaderLibraryOp(Output, nullptr, WithHashes, bUnchanged, Error)))
	{
		Test.AddError(Error);
		return false;
	}
	const FCbObject& HashOp = WithHashes.GetObject();
	Test.TestTrue(TEXT("Platform-hash-only change leaves the runtime header unchanged"),
		HashOp["header"].AsBinaryAttachment() == BaselineOp["header"].AsBinaryAttachment());
	Test.TestTrue(TEXT("Platform-hash-only change leaves chunk IDs and resource bodies unchanged"),
		HashOp["bulkdata"].GetHash() == BaselineOp["bulkdata"].GetHash() &&
		HashOp["resources"].GetHash() == BaselineOp["resources"].GetHash());
	Test.TestTrue(TEXT("Platform-hash-only change alters the metadata"),
		HashOp["metadata"].AsBinaryAttachment() != BaselineOp["metadata"].AsBinaryAttachment());
	CheckOriginalAttachment(Test, WithHashes, RuntimeResource);
	CheckOriginalAttachment(Test, WithHashes, StageResource);

	FCbPackage Repeated;
	Test.TestTrue(TEXT("Identical platform hashes reuse the published operation"),
		BuildZenShaderLibraryOp(Output, &HashOp, Repeated, bUnchanged, Error) && bUnchanged);
	Output.Reusable.PlatformHashes[1] = Full16;
	FCbPackage Enriched;
	Test.TestTrue(TEXT("Unknown to known change builds"), BuildZenShaderLibraryOp(Output, &HashOp, Enriched, bUnchanged, Error));
	Test.TestFalse(TEXT("Unknown to known change cannot take the unchanged path"), bUnchanged);
	Test.TestTrue(TEXT("Unknown to known change alters the metadata"),
		Enriched.GetObject()["metadata"].AsBinaryAttachment() != HashOp["metadata"].AsBinaryAttachment());
	Output.Reusable.PlatformHashes[1] = Unknown;

	const FCbAttachment* BaselineMetadata = Baseline.FindAttachment(BaselineOp["metadata"].AsBinaryAttachment());
	const FCbAttachment* HashMetadata = WithHashes.FindAttachment(HashOp["metadata"].AsBinaryAttachment());
	if (!BaselineMetadata || !HashMetadata)
	{
		Test.AddError(TEXT("Metadata attachments are missing"));
		return false;
	}
	const FSharedBuffer BaselineBytes = BaselineMetadata->AsCompressedBinary().Decompress();
	const FSharedBuffer HashBytes = HashMetadata->AsCompressedBinary().Decompress();

	FZenShaderLibraryOutput Loaded;
	FZenShaderLibraryOutput Full;
	FZenShaderLibraryOutput StageOnly;
	const bool bBaselineLoaded = Test.TestTrue(TEXT("Library without the optional field loads"), LoadZenShaderLibraryMetadata(BaselineBytes.GetView(), Loaded, Error));
	const bool bFullLoaded = Test.TestTrue(TEXT("Full load accepts platform hashes"), LoadZenShaderLibraryMetadata(HashBytes.GetView(), Full, Error));
	const bool bStageOnlyLoaded = Test.TestTrue(TEXT("Stage-only load accepts platform hashes"), LoadZenShaderLibraryStageMetadata(HashBytes.GetView(), StageOnly, Error));
	if (!bBaselineLoaded || !bFullLoaded || !bStageOnlyLoaded ||
		!Test.TestTrue(TEXT("Every load keeps the Stage view"), Loaded.StageViews.Num() == 1 && Full.StageViews.Num() == 1 && StageOnly.StageViews.Num() == 1))
	{
		return false;
	}
	Test.TestTrue(TEXT("Absent field loads as empty arrays"),
		Loaded.Reusable.PlatformHashes.IsEmpty() && Loaded.StageViews[0].State.PlatformHashes.IsEmpty());

	if (Test.TestEqual(TEXT("Reusable platform hashes are row aligned"), Full.Reusable.PlatformHashes.Num(), 3))
	{
		Test.TestTrue(TEXT("Full-size row keeps its hash"), PlatformHashEquals(Full.Reusable.PlatformHashes[0], Full16));
		Test.TestTrue(TEXT("Unknown row stays unknown with zero bytes"), PlatformHashEquals(Full.Reusable.PlatformHashes[1], Unknown));
		Test.TestTrue(TEXT("Short row keeps its size and hash"), PlatformHashEquals(Full.Reusable.PlatformHashes[2], Short4));
	}
	if (Test.TestEqual(TEXT("Stage platform hashes are row aligned"), Full.StageViews[0].State.PlatformHashes.Num(), 1))
	{
		Test.TestTrue(TEXT("All-zero hash with a size stays known"), PlatformHashEquals(Full.StageViews[0].State.PlatformHashes[0], ZeroKnown));
	}
	if (Test.TestEqual(TEXT("Stage-only load retains Stage platform hashes"), StageOnly.StageViews[0].State.PlatformHashes.Num(), 1))
	{
		Test.TestTrue(TEXT("Stage row survives Stage-only load"), PlatformHashEquals(StageOnly.StageViews[0].State.PlatformHashes[0], ZeroKnown));
	}
	Test.TestTrue(TEXT("Platform hashes do not change selected resources"),
		Full.Reusable.SelectedResources.Num() == 3 && Full.Reusable.SelectedResources[0].RawHash == Output.Reusable.SelectedResources[0].RawHash);

	// Only the first Size bytes of a row are the hash; padding is not loaded.
	TArray<uint8> Rows;
	AppendPlatformHashRow(Rows, 4, Full16);
	AppendPlatformHashRow(Rows, 0, Full16);
	AppendPlatformHashRow(Rows, FShaderLibraryPlatformHash::MaxSize, ZeroKnown);
	FZenShaderLibraryOutput Padded;
	Test.TestTrue(TEXT("Nonzero padding does not fail the load"),
		LoadWithReusablePlatformHashField(HashBytes, [&Rows](FCbWriter& Writer) { Writer.AddBinary("platformhashes", FMemoryView(Rows.GetData(), Rows.Num())); }, Padded));
	if (Test.TestEqual(TEXT("Padded rows keep the array"), Padded.Reusable.PlatformHashes.Num(), 3))
	{
		FShaderLibraryPlatformHash Truncated;
		Truncated.Size = 4;
		FMemory::Memcpy(Truncated.Bytes, Full16.Bytes, 4);
		Test.TestTrue(TEXT("Short row loads only its hash bytes"), PlatformHashEquals(Padded.Reusable.PlatformHashes[0], Truncated));
		Test.TestTrue(TEXT("Size zero loads unknown whatever its padding"), PlatformHashEquals(Padded.Reusable.PlatformHashes[1], Unknown));
		Test.TestTrue(TEXT("Other rows stay intact"), PlatformHashEquals(Padded.Reusable.PlatformHashes[2], ZeroKnown));
	}

	// Wrong type, total length or row size discards the state's index, never the library.
	TArray<uint8> ShortRows(Rows.GetData(), 2 * 17);
	TArray<uint8> LongRows = Rows;
	AppendPlatformHashRow(LongRows, FShaderLibraryPlatformHash::MaxSize, Full16);
	TArray<uint8> OversizedRow = Rows;
	OversizedRow[17] = FShaderLibraryPlatformHash::MaxSize + 1;
	TArray<uint8> Malformed[] = {TArray<uint8>(), TArray<uint8>(Rows.GetData(), 16), ShortRows, LongRows, OversizedRow};
	Test.AddExpectedMessagePlain(TEXT("Ignoring malformed shader platform hash index"), ELogVerbosity::Warning,
		EAutomationExpectedMessageFlags::Contains, static_cast<int32>(UE_ARRAY_COUNT(Malformed)) + 1);
	for (const TArray<uint8>& Bytes : Malformed)
	{
		FZenShaderLibraryOutput Discarded;
		Test.TestTrue(TEXT("Malformed platform hash field does not fail the library load"),
			LoadWithReusablePlatformHashField(HashBytes, [&Bytes](FCbWriter& Writer) { Writer.AddBinary("platformhashes", FMemoryView(Bytes.GetData(), Bytes.Num())); }, Discarded));
		Test.TestTrue(TEXT("Malformed platform hash field discards the index"),
			Discarded.Reusable.PlatformHashes.IsEmpty() && Discarded.Reusable.SelectedResources.Num() == 3);
	}
	FZenShaderLibraryOutput WrongType;
	Test.TestTrue(TEXT("Wrong-type platform hash field does not fail the library load"),
		LoadWithReusablePlatformHashField(HashBytes, [](FCbWriter& Writer) { Writer.AddString("platformhashes", "not-binary"); }, WrongType));
	Test.TestTrue(TEXT("Wrong-type platform hash field discards the index"),
		WrongType.Reusable.PlatformHashes.IsEmpty() && WrongType.Reusable.SelectedResources.Num() == 3);
	return true;
}

static bool TestZenAssignmentParity(FAutomationTestBase& Test)
{
	// Deliberately store shaders in hash order while the first map visits them 30,10.
	// CreateNamedChunk then derives the real map-first assignment used by both paths.
	FSerializedShaderArchive SourceMetadata;
	TArray<FSharedBuffer> SourceCode;
	const uint8 Code[3][4] = {{0x10, 0x11, 0x12, 0x13}, {0x20, 0x21, 0x22, 0x23}, {0x30, 0x31, 0x32, 0x33}};
	for (int32 Index = 0; Index < 3; ++Index)
	{
		FShaderHash Hash;
		Hash.Hash = 10 * (Index + 1);
		int32 AddedIndex = INDEX_NONE;
		if (!Test.TestTrue(TEXT("Source shader is unique"), SourceMetadata.FindOrAddShader(Hash, AddedIndex))) { return false; }
		FShaderCodeEntry& Entry = SourceMetadata.ShaderEntries[AddedIndex];
		Entry.Size = sizeof(Code[Index]);
		Entry.SetUncompressedSize(sizeof(Code[Index]));
		Entry.SetFrequency(SF_Vertex);
		SourceCode.Add(FSharedBuffer::Clone(Code[Index], sizeof(Code[Index])));
	}
	const FName AssetA(TEXT("/Game/AssignmentA"));
	const FName AssetB(TEXT("/Game/AssignmentB"));
	for (int32 MapIndex = 0; MapIndex < 2; ++MapIndex)
	{
		FShaderHash MapHash;
		MapHash.Hash = 100 + MapIndex;
		SourceMetadata.ShaderMapHashes.Add(MapHash);
		SourceMetadata.ShaderMapHashTable.Add(GetTypeHash(MapHash), MapIndex);
		FShaderMapEntry& Map = SourceMetadata.ShaderMapEntries.AddDefaulted_GetRef();
		Map.ShaderIndicesOffset = MapIndex * 2;
		Map.NumShaders = 2;
		SourceMetadata.GetShaderMapAssetAssociations().FindOrAddAsset(MapIndex == 0 ? AssetA : AssetB, MapHash);
	}
	SourceMetadata.ShaderIndices = {2, 0, 0, 1};
	SourceMetadata.Finalize();
	const FName FormatName(TEXT("PCD3D_SM6-PCD3D_SM6"));
	FEditorShaderCodeArchive Parent(FormatName);
	Parent.OpenLibrary(TEXT("ZenAssignmentSource"));
	if (!Test.TestTrue(TEXT("Production ready-buffer append builds the parent"),
		Parent.AppendFromArchive(SourceMetadata, SourceCode, ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook)))
	{
		return false;
	}
	TSet<FName> Packages;
	Packages.Add(AssetA);
	Packages.Add(AssetB);
	TUniquePtr<FEditorShaderCodeArchive> LegacyChunk = Parent.CreateNamedChunk(TEXT("ZenAssignmentChunk"), Packages);
	TUniquePtr<FEditorShaderCodeArchive> ReadyChunk = Parent.CreateNamedChunk(TEXT("ZenAssignmentChunk"), Packages);
	if (!Test.TestTrue(TEXT("Two independent filtered chunks are produced"), LegacyChunk != nullptr && ReadyChunk != nullptr))
	{
		return false;
	}
	Test.TestEqual(TEXT("Filtered chunk starts with map-first shader, not source-array order"),
		ReadyChunk->GetMetadata().GetShaderHashes()[0].Hash, uint64(30));
	UE::IoStore::Private::FSerializedShaderArchiveBuffer Legacy;
	UE::IoStore::Private::FSerializedShaderArchiveBuffer Ready;
	if (!Test.TestTrue(TEXT("HEAD flat assignment succeeds"), Legacy.LoadFromEditorArchive(*LegacyChunk))
		|| !Test.TestTrue(TEXT("Ready-buffer assignment succeeds"), Ready.LoadFromEditorArchiveReady(*ReadyChunk)))
	{
		return false;
	}
	LegacyChunk.Reset();
	ReadyChunk.Reset(); // Both outputs must outlive the filtered input archives.
	Test.TestTrue(TEXT("Ready assignment retains individual code owners"), Ready.HasPreparedShaderCode());
	Test.TestFalse(TEXT("HEAD assignment remains flat"), Legacy.HasPreparedShaderCode());
	Test.TestEqual(TEXT("Map counts match"), Ready.GetNumShaderMaps(), Legacy.GetNumShaderMaps());
	Test.TestEqual(TEXT("Shared shaders remain deduplicated"), Ready.GetNumShaders(), 3);
	Test.TestEqual(TEXT("Shader counts match"), Ready.GetNumShaders(), Legacy.GetNumShaders());
	if (Ready.GetNumShaderMaps() != Legacy.GetNumShaderMaps() || Ready.GetNumShaders() != Legacy.GetNumShaders())
	{
		return false;
	}
	for (int32 MapIndex = 0; MapIndex < Ready.GetNumShaderMaps(); ++MapIndex)
	{
		Test.TestTrue(TEXT("Map hash matches HEAD"), Ready.GetShaderMapHashes()[MapIndex] == Legacy.GetShaderMapHashes()[MapIndex]);
		const FShaderMapEntry& A = Ready.GetShaderMapEntries()[MapIndex];
		const FShaderMapEntry& B = Legacy.GetShaderMapEntries()[MapIndex];
		Test.TestEqual(TEXT("Map membership offset matches HEAD"), A.ShaderIndicesOffset, B.ShaderIndicesOffset);
		Test.TestEqual(TEXT("Map shader count matches HEAD"), A.NumShaders, B.NumShaders);
		Test.TestEqual(TEXT("Map preload count matches HEAD"), A.NumPreloadEntries, B.NumPreloadEntries);
	}
	Test.TestEqual(TEXT("Membership array size matches HEAD"), Ready.GetShaderIndices().Num(), Legacy.GetShaderIndices().Num());
	if (Ready.GetShaderIndices().Num() == Legacy.GetShaderIndices().Num())
	{
		for (int32 Index = 0; Index < Ready.GetShaderIndices().Num(); ++Index)
		{
			Test.TestEqual(TEXT("Semantic map shader index matches HEAD"), Ready.GetShaderIndices()[Index], Legacy.GetShaderIndices()[Index]);
		}
	}
	const TConstArrayView<FSharedBuffer> Prepared = Ready.GetPreparedShaderCode();
	if (!Test.TestEqual(TEXT("Ready code count matches HEAD"), Prepared.Num(), Legacy.GetNumShaders())) { return false; }
	uint64 RunningOffset = 0;
	for (int32 Index = 0; Index < Ready.GetNumShaders(); ++Index)
	{
		const FShaderCodeEntry& A = Ready.GetShaderEntries()[Index];
		const FShaderCodeEntry& B = Legacy.GetShaderEntries()[Index];
		Test.TestTrue(TEXT("Shader hash matches HEAD map-first order"), Ready.GetShaderHashes()[Index] == Legacy.GetShaderHashes()[Index]);
		Test.TestEqual(TEXT("Ready flat offset equals running code size"), A.Offset, RunningOffset);
		Test.TestEqual(TEXT("Ready offset matches HEAD"), A.Offset, B.Offset);
		Test.TestEqual(TEXT("Stored code size matches HEAD"), A.Size, B.Size);
		Test.TestEqual(TEXT("Uncompressed size matches HEAD"), A.GetUncompressedSize(), B.GetUncompressedSize());
		Test.TestEqual(TEXT("Frequency matches HEAD"), A.GetFrequency(), B.GetFrequency());
		if (Prepared[Index].GetSize() != A.Size)
		{
			Test.AddError(TEXT("Ready code buffer has incorrect size"));
			return false;
		}
		Test.TestTrue(TEXT("Ready body bytes equal HEAD flat body bytes"),
			FMemory::Memcmp(Prepared[Index].GetData(), Legacy.GetShaderCodeDataStart() + B.Offset, A.Size) == 0);
		RunningOffset += A.Size;
	}

	// Exercise the actual worker transfer/receive entry points with a one-code-body
	// packet bound. The first packet sends code before its map, and later packets
	// continue maps using code already installed by an earlier packet.
	FEditorShaderCodeArchive Worker(FormatName);
	Worker.OpenLibrary(TEXT("ZenAssignmentWorker"));
	if (!Test.TestTrue(TEXT("Worker archive accepts the source fixture"),
		Worker.AppendFromArchive(SourceMetadata, SourceCode, ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook)))
	{
		return false;
	}
	FEditorShaderCodeArchive Director(FormatName);
	Director.OpenLibrary(TEXT("ZenAssignmentWorker"));
	int32 PacketCount = 0;
	int32 CodeLessContinuationCount = 0;
	while (Worker.HasDataToCopy() && PacketCount < 5)
	{
		FSerializedShaderArchive Transfer;
		TArray64<uint8> TransferCode;
		bool bRanOutOfRoom = false;
		Worker.CopyToArchiveAndClear(Transfer, TransferCode, bRanOutOfRoom,
			4 /* one stored code body */, -1, ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook);
		if (!Test.TestEqual(TEXT("Each bounded packet contains one new code body"), TransferCode.Num(), int64(4)))
		{
			return false;
		}
		for (const FShaderCodeEntry& Entry : Transfer.ShaderEntries)
		{
			CodeLessContinuationCount += Entry.Offset == INDEX_NONE ? 1 : 0;
		}
		FCbWriter PacketWriter;
		PacketWriter.BeginObject();
		PacketWriter.SetName("archive");
		Worker.CopyToCompactBinary(PacketWriter, Transfer, TransferCode);
		PacketWriter.EndObject();
		const FCbObject Packet = PacketWriter.Save().AsObject();
		if (!Test.TestTrue(TEXT("Director accepts actual worker packet"),
			Director.AppendFromCompactBinary(Packet["archive"],
				ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook)))
		{
			return false;
		}
		if (PacketCount == 0)
		{
			Test.TestEqual(TEXT("First bounded packet is shader-only"), Transfer.GetNumShaderMaps(), 0);
			Test.TestTrue(TEXT("First packet reports more work"), bRanOutOfRoom);
			if (!Test.TestTrue(TEXT("Duplicate first packet is accepted without a duplicate slot"),
				Director.AppendFromCompactBinary(Packet["archive"],
					ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook)))
			{
				return false;
			}
			Test.TestEqual(TEXT("Duplicate packet retains one installed shader"),
				Director.GetMetadata().GetNumShaders(), 1);
		}
		++PacketCount;
	}
	Test.TestFalse(TEXT("Worker packet sequence finishes within its bound"), Worker.HasDataToCopy());
	Test.TestEqual(TEXT("Two shared maps require three one-body packets"), PacketCount, 3);
	Test.TestTrue(TEXT("Later packets contain code-less references to earlier code"), CodeLessContinuationCount > 0);
	Test.TestEqual(TEXT("Director receives both maps"), Director.GetMetadata().GetNumShaderMaps(), 2);
	Test.TestEqual(TEXT("Director receives each shared shader once"), Director.GetMetadata().GetNumShaders(), 3);
	for (int32 SourceIndex = 0; SourceIndex < SourceMetadata.GetNumShaders(); ++SourceIndex)
	{
		const int32 InstalledIndex = Director.GetMetadata().FindShader(SourceMetadata.GetShaderHashes()[SourceIndex]);
		if (!Test.TestTrue(TEXT("Transferred shader remains installed"), InstalledIndex != INDEX_NONE))
		{
			return false;
		}
		const FSharedBuffer InstalledCode = Director.GetShaderCode(InstalledIndex);
		Test.TestTrue(TEXT("Worker transfer preserves exact installed code bytes"),
			InstalledCode.GetSize() == SourceCode[SourceIndex].GetSize() &&
			FMemory::Memcmp(InstalledCode.GetData(), SourceCode[SourceIndex].GetData(), SourceCode[SourceIndex].GetSize()) == 0);
	}
	FSerializedShaderArchive TypeOnly = SourceMetadata;
	TypeOnly.ShaderTypes[0].Data.Add(999);
	TArray<FSharedBuffer> NoNewBodies;
	NoNewBodies.SetNum(SourceMetadata.GetNumShaders());
	if (!Test.TestTrue(TEXT("Type-only continuation accepts a repeated map without code bodies"),
		Director.AppendFromArchive(TypeOnly, NoNewBodies, ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook)))
	{
		return false;
	}
	Test.TestEqual(TEXT("Type-only continuation does not duplicate maps"), Director.GetMetadata().GetNumShaderMaps(), 2);
	Test.TestEqual(TEXT("Type-only continuation does not duplicate shaders"), Director.GetMetadata().GetNumShaders(), 3);
	const int32 TypeOnlyShaderIndex = Director.GetMetadata().FindShader(SourceMetadata.GetShaderHashes()[0]);
	if (Test.TestTrue(TEXT("Type-only shader retains its installed slot"), TypeOnlyShaderIndex != INDEX_NONE))
	{
		Test.TestTrue(TEXT("New shader-type association is merged"),
			Director.GetMetadata().ShaderTypes[TypeOnlyShaderIndex].Data.Contains(uint64(999)));
		const FSharedBuffer InstalledCode = Director.GetShaderCode(TypeOnlyShaderIndex);
		Test.TestTrue(TEXT("Type-only metadata change leaves installed code unchanged"),
			InstalledCode.GetSize() == SourceCode[0].GetSize() &&
			FMemory::Memcmp(InstalledCode.GetData(), SourceCode[0].GetData(), SourceCode[0].GetSize()) == 0);
	}

	// Asset A owns the first map and first visits shader 10; asset B's map also
	// uses shader 10. Removing A from this Stage must retain B's actual selected
	// code, rather than treating A's absence as a missing shader body.
	TSet<FName> KeptOwners;
	KeptOwners.Add(AssetB);
	TUniquePtr<FEditorShaderCodeArchive> KeptChunk = Parent.CreateNamedChunk(TEXT("ZenOnlyB"), KeptOwners);
	if (!Test.TestTrue(TEXT("Owner-filtered Stage is produced"), KeptChunk != nullptr))
	{
		return false;
	}
	Test.TestEqual(TEXT("Removed owner A drops only its map"), KeptChunk->GetMetadata().GetNumShaderMaps(), 1);
	Test.TestEqual(TEXT("Kept owner B retains both required shaders"), KeptChunk->GetMetadata().GetNumShaders(), 2);
	if (KeptChunk->GetMetadata().GetNumShaderMaps() == 1 && KeptChunk->GetMetadata().GetNumShaders() == 2)
	{
		Test.TestTrue(TEXT("B's map identity survives owner removal"),
			KeptChunk->GetMetadata().GetShaderMapHashes()[0] == SourceMetadata.GetShaderMapHashes()[1]);
		const FShaderMapEntry& KeptMap = KeptChunk->GetMetadata().GetShaderMapEntries()[0];
		Test.TestEqual(TEXT("B's map still has two semantic slots"), KeptMap.NumShaders, uint32(2));
		for (int32 Slot = 0; Slot < 2; ++Slot)
		{
			const uint32 KeptShaderIndex = KeptChunk->GetMetadata().GetShaderIndices()[KeptMap.ShaderIndicesOffset + Slot];
			const int32 OriginalShaderIndex = Slot;
			Test.TestTrue(TEXT("Kept map uses the original shared shader identity"),
				KeptChunk->GetMetadata().GetShaderHashes()[KeptShaderIndex] ==
					SourceMetadata.GetShaderHashes()[OriginalShaderIndex]);
			const FSharedBuffer KeptCode = KeptChunk->GetShaderCode(KeptShaderIndex);
			Test.TestTrue(TEXT("Kept Stage retains exact selected code after owner removal"),
				KeptCode.GetSize() == SourceCode[OriginalShaderIndex].GetSize() &&
				FMemory::Memcmp(KeptCode.GetData(), SourceCode[OriginalShaderIndex].GetData(), KeptCode.GetSize()) == 0);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FZenShaderPublicationPreparationTest,
	"System.IoStoreUtilities.Shaders.ZenLibraryPublicationAndPreparation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FZenShaderPublicationPreparationTest::RunTest(const FString& Parameters)
{
	bool bOk = true;
	PushContext(TEXT("ZenInputInventory"));
	bOk &= TestZenInputInventory(*this);
	PopContext();
	PushContext(TEXT("ZenLibraryOpSelection"));
	bOk &= TestZenLibraryOpSelection(*this);
	PopContext();
	PushContext(TEXT("ZenLibraryOperation"));
	bOk &= TestZenLibraryOperation(*this);
	PopContext();
	PushContext(TEXT("ZenSameLogicalRaw"));
	bOk &= TestZenSameLogicalRaw(*this);
	PopContext();
	PushContext(TEXT("ZenPlatformHash"));
	bOk &= TestZenPlatformHash(*this);
	PopContext();
	PushContext(TEXT("ZenAssignmentParity"));
	bOk &= TestZenAssignmentParity(*this);
	PopContext();
	return bOk;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA && !USE_MMAPPED_SHADERARCHIVE
