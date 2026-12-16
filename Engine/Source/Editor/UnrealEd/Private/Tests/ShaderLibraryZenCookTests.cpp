// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "ZenShaderLibrary.h"
#include "Serialization/CompactBinaryPackage.h"
#include "Cooker/AsyncIODelete.h"
#include "Cooker/CookArtifact.h"
#include "Cooker/CookPackageArtifacts.h"
#include "Cooker/CookSandbox.h"
#include "Cooker/DiffPackageWriter.h"
#include "Cooker/EditorCookHost.h"
#include "Cooker/IncrementalValidatePackageWriter.h"
#include "Cooker/LooseCookedPackageWriter.h"
#include "Cooker/CookDirector.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "LooseFilesCookArtifactView.h"
#include "Serialization/CompactBinaryWriter.h"
#include "Hash/ShaderHash.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"
#include "Misc/CoreMisc.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "PackageStoreWriter.h"
#include "Misc/ScopeExit.h"
#include "RenderCooker/ShaderLibraryCookData.h"
#include "RenderCooker/ShaderLibraryCooker.h"
#include "RHIStrings.h"
#include "Serialization/MemoryWriter.h"
#include "ShaderCodeLibrary.h"
#include "ShaderLibrary/ShaderLibraryMetadata.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	// Reuse the ordinary writer base; only metadata requests are exercised, with no disk writes.
	// Keep this outside RunTest so its virtual methods retain the base's AutoRTFM mode.
	class FShaderLibraryTestAttachmentWriter : public FLooseCookedPackageWriter
	{
	public:
		using FLooseCookedPackageWriter::FLooseCookedPackageWriter;
		TArray<FUtf8StringView> SessionKeys;
		TArray<FUtf8StringView> BaseKeys;
		TUniqueFunction<void(FName, FUtf8StringView, FCbObject&&)> Reply;
		int32 SessionBatches = 0;
		int32 BaseBatches = 0;
		virtual ECommitStatus GetCommitStatus(FName) override { return ECommitStatus::Success; }
		virtual void GetOplogAttachments(TArrayView<FName>, TArrayView<FUtf8StringView> Keys,
			TUniqueFunction<void(FName, FUtf8StringView, FCbObject&&)>&& Callback) override
		{
			++SessionBatches;
			SessionKeys.Append(Keys);
			Reply = MoveTemp(Callback);
		}
		virtual void GetBaseGameOplogAttachments(TArrayView<FName> Packages, TArrayView<FUtf8StringView> Keys,
			TUniqueFunction<void(FName, FUtf8StringView, FCbObject&&)>&& Callback) override
		{
			++BaseBatches;
			BaseKeys.Append(Keys);
			for (FName Package : Packages)
			{
				for (FUtf8StringView Key : Keys) { Callback(Package, Key, FCbObject()); }
			}
		}
	};

	FShaderHash Hash(uint64 Value)
	{
		FShaderHash Result;
		Result.Hash = Value;
		return Result;
	}

	class FShaderLibraryAdapterTestWriter : public FLooseCookedPackageWriter
	{
	public:
		using FLooseCookedPackageWriter::FLooseCookedPackageWriter;
		TArray<FPackageStoreEntryResource> Entries;
		TArray<UE::PackageStoreWriter::FOplogCookInfo> CookInfos;
		TSet<FName> Pending;
		TArray<FShaderHash> RecordedHashes;
		FCbPackage Published;
		int32 InvalidPackageWrites = 0;
		int32 DependencyWrites = 0;
		int32 PublicationCalls = 0;
		bool bFailPublication = false;

		virtual FCookCapabilities GetCookCapabilities() const override
		{
			FCookCapabilities Result = FLooseCookedPackageWriter::GetCookCapabilities();
			Result.bShaderMapDependencies = true;
			return Result;
		}
		virtual bool GetCookStoreInfo(FCookStoreInfo& OutInfo) const override
		{
			OutInfo = { TEXT("fixture-project"), TEXT("fixture-oplog"), TEXT("fixture-host"), 1234 };
			return true;
		}
		virtual void GetEntries(TFunction<void(TArrayView<const FPackageStoreEntryResource>,
			TArrayView<const UE::PackageStoreWriter::FOplogCookInfo>)>&& Reader) override
		{
			Reader(Entries, CookInfos);
		}
		virtual void BeginPackage(const FBeginPackageInfo& Info) override { Pending.Add(Info.PackageName); }
		virtual void CommitPackage(FCommitPackageInfo&& Info) override { Pending.Remove(Info.PackageName); }
		virtual bool SetPackageShaderMapHashes(FName PackageName, TArray<FShaderHash>&& Hashes) override
		{
			if (!Pending.Contains(PackageName)) { ++InvalidPackageWrites; return false; }
			++DependencyWrites;
			RecordedHashes = MoveTemp(Hashes);
			return true;
		}
		virtual TIoStatusOr<uint64> AppendCookArtifact(FCbPackage&& OpEntry) override
		{
			++PublicationCalls;
			if (bFailPublication) { return FIoStatus(EIoErrorCode::WriteError, TEXT("fixture-write-error")); }
			Published = MoveTemp(OpEntry);
			return uint64(42);
		}
	};

	class FShaderLibraryValidateTestWriter : public FIncrementalValidatePackageWriter
	{
	public:
		using FIncrementalValidatePackageWriter::FIncrementalValidatePackageWriter;
		void SetReadOnly(bool bValue) { bReadOnly = bValue; }
		void MarkUnmodified(FName PackageName) { SetPackageStatus(PackageName, EPackageStatus::DeclaredUnmodified_NotYetProcessed); }
		void MarkConfirmed(FName PackageName) { SetPackageStatus(PackageName, EPackageStatus::DeclaredUnmodified_ConfirmedUnmodified); }
	};
	FShaderLibraryResourceDescriptor Descriptor(uint64 ShaderHash, uint8 Byte)
	{
		FShaderLibraryResourceDescriptor Result;
		Result.ShaderHash = Hash(ShaderHash);
		uint8 Bytes[16];
		FMemory::Memset(Bytes, Byte, sizeof(Bytes));
		Result.RawHash = FIoHash::HashBuffer(Bytes, sizeof(Bytes));
		Result.UncompressedSize = 4;
		Result.CompressedSize = 4;
		Result.Frequency = SF_Vertex;
		return Result;
	}
	const int32 PublishedChunkId = 7;
	FShaderLibraryPublishedInput PublishedInput(FName FormatName, uint64 ShaderValue,
		uint64 MapValue, FName AssetName, const FString& StageName, const FString& Destination)
	{
		FShaderLibraryPublishedInput Input;
		Input.FormatName = FormatName;
		Input.ResourceHeaderSize = 12;
		FSerializedShaderArchive& Archive = Input.Reusable.Metadata;
		int32 ShaderIndex = INDEX_NONE;
		Archive.FindOrAddShader(Hash(ShaderValue), ShaderIndex);
		Archive.ShaderEntries[ShaderIndex].Size = 4;
		Archive.ShaderEntries[ShaderIndex].SetUncompressedSize(4);
		Archive.ShaderEntries[ShaderIndex].SetFrequency(SF_Vertex);
		FShaderMapAssetPaths Assets;
		Assets.Add(AssetName);
		int32 MapIndex = INDEX_NONE;
		Archive.FindOrAddShaderMapEditor(Hash(MapValue), MapIndex, &Assets,
			ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook);
		Archive.ShaderMapEntries[MapIndex].ShaderIndicesOffset = 0;
		Archive.ShaderMapEntries[MapIndex].NumShaders = 1;
		Archive.ShaderIndices.Add(ShaderIndex);
		Archive.Finalize();
		Input.Reusable.SelectedResources.Add(Descriptor(ShaderValue, static_cast<uint8>(ShaderValue)));
		FShaderLibraryStageMetadata& Stage = Input.StageViews.AddDefaulted_GetRef();
		Stage.Name = StageName;
		Stage.FormatName = FormatName;
		Stage.Destination = Destination;
		Stage.ChunkId = PublishedChunkId;
		Stage.State = Input.Reusable;
		return Input;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FShaderLibraryZenTwoTargetPopulationTest,
	"System.Editor.UnrealEd.Shaders.ZenTwoTargetPopulation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FShaderLibraryZenTwoTargetPopulationTest::RunTest(const FString& Parameters)
{
	// This fixture owns the process-global cooker only in a standalone automation process.
	if (FShaderLibraryCooker::IsShaderLibraryEnabled())
	{
		AddError(TEXT("Two-target population requires an inactive shader library cooker; run in an isolated editor process."));
		return false;
	}
	ITargetPlatform* Windows = GetTargetPlatformManagerRef().FindTargetPlatform(TEXT("Windows"));
	ITargetPlatform* WindowsClient = GetTargetPlatformManagerRef().FindTargetPlatform(TEXT("WindowsClient"));
	if (!Windows || !WindowsClient)
	{
		AddInfo(TEXT("Skipping two-target population: Windows and WindowsClient targets are unavailable."));
		return true;
	}
	TArray<FName> WindowsFormats;
	TArray<FName> ClientFormats;
	Windows->GetAllTargetedShaderFormats(WindowsFormats);
	WindowsClient->GetAllTargetedShaderFormats(ClientFormats);
	const FName* CommonFormat = WindowsFormats.FindByPredicate(
		[&ClientFormats](FName Format) { return ClientFormats.Contains(Format); });
	if (!CommonFormat)
	{
		AddInfo(TEXT("Skipping two-target population: Windows targets have no common shader format."));
		return true;
	}
	const FName ShaderFormat = *CommonFormat;
	const EShaderPlatform ShaderPlatform = ShaderFormatToLegacyShaderPlatform(ShaderFormat);
	const FName FormatName(LegacyShaderPlatformToShaderFormat(ShaderPlatform).ToString() + TEXT("-")
		+ FDataDrivenShaderPlatformInfo::GetName(ShaderPlatform).ToString());
	const FString LibraryName(TEXT("ZenTwoTargetFixture"));
	const FString StageName = FString::Printf(TEXT("ShaderArchive-%s_Chunk%d-%s.ushaderbytecode"),
		*LibraryName, PublishedChunkId, *FormatName.ToString());
	const FName AssetA(TEXT("/Game/ZenTargetA"));
	const FName AssetB(TEXT("/Game/ZenTargetB"));
	auto MakeInputA = [&]()
	{
		TArray<FShaderLibraryPublishedInput> Inputs;
		Inputs.Add(PublishedInput(FormatName, 101, 201, AssetA, StageName, TEXT("../../../A/Content/stage")));
		return Inputs;
	};
	auto MakeInputB = [&]()
	{
		TArray<FShaderLibraryPublishedInput> Inputs;
		Inputs.Add(PublishedInput(FormatName, 102, 202, AssetB, StageName, TEXT("../../../B/Content/stage")));
		return Inputs;
	};
	InitShaderLibraryCookingWithoutCodeFiles(nullptr);
	FShaderLibraryCooker::CookShaderFormats({{ShaderFormat, false, false}});
	// The return value describes runtime library discovery, not cook-side initialization.
	FShaderLibraryCooker::BeginCookingLibrary(LibraryName);
	bool bOk = true;
	{
		// Global maps from a previous cook must be re-added, not retained without an owner.
		TArray<FShaderLibraryPublishedInput> StaleGlobal;
		StaleGlobal.Add(PublishedInput(FormatName, 103, 203, NAME_None, StageName, TEXT("")));
		StaleGlobal[0].StageViews.Reset();
		bOk &= TestTrue(TEXT("Previous Global map population succeeds"),
			FinishPopulateShaderLibraryFromMetadata(Windows, LibraryName, TEXT(""), MoveTemp(StaleGlobal)));
		// Also accept an existing publication that already contains an unowned map.
		TArray<FShaderLibraryPublishedInput> Unowned;
		Unowned.Add(PublishedInput(FormatName, 104, 204, AssetA, StageName, TEXT("")));
		Unowned[0].Reusable.Metadata.GetShaderMapAssetAssociations().RemoveAsset(AssetA);
		Unowned[0].StageViews.Reset();
		bOk &= TestTrue(TEXT("Unowned published map is skipped without an ownership error"),
			FinishPopulateShaderLibraryFromMetadata(Windows, LibraryName, TEXT(""), MoveTemp(Unowned)));
		bOk &= TestTrue(TEXT("First target populates"),
			FinishPopulateShaderLibraryFromMetadata(Windows, LibraryName, TEXT(""), MakeInputA()));
		TArray<FShaderLibraryPublishedInput> WrongHeader = MakeInputB();
		WrongHeader[0].ResourceHeaderSize = 13;
		bOk &= TestFalse(TEXT("A later target with an incompatible header is rejected"),
			FinishPopulateShaderLibraryFromMetadata(WindowsClient, LibraryName, TEXT(""), MoveTemp(WrongHeader)));
		bOk &= TestTrue(TEXT("Second target populates the same format"),
			FinishPopulateShaderLibraryFromMetadata(WindowsClient, LibraryName, TEXT(""), MakeInputB()));
		const FString FixtureDir = FPaths::ConvertRelativePathToFull(FPaths::EngineSavedDir()
			/ TEXT("Automation/ZenTwoTargetPopulation") / FGuid::NewGuid().ToString());
		ON_SCOPE_EXIT
		{
			IFileManager::Get().DeleteDirectory(*FixtureDir, false, true);
		};
		const FString OutputDir = FixtureDir / TEXT("Cooked/WindowsClient/Project/Content");
		const FString MetadataDir = FixtureDir / TEXT("Metadata");
		auto SaveAndTake = [&](ITargetPlatform* Target, FShaderLibraryPreparedOutput& Output)
		{
			TArray<FString> CsvPaths;
			FString Error;
			bool bHasData = false;
			FShaderLibraryPreparedOutput Baseline;
			if (!FShaderLibraryCooker::SaveShaderLibraryWithoutChunking(Target, LibraryName,
				OutputDir, MetadataDir, CsvPaths, UE::Cook::EPackagingSystem::IoStore, Error, bHasData)
				|| !TakePreparedShaderLibraryOutput(LibraryName, FormatName, Baseline)) { return false; }
			TArray<FShaderLibraryPublicationSource> Sources;
			if (!PrepareShaderLibraryPublicationSources(Target, LibraryName, OutputDir, MetadataDir,
				UE::Cook::EPackagingSystem::IoStore, CsvPaths, Sources, Error) || Sources.Num() != 1) { return false; }
			const FIoHash FirstInput = HashShaderLibraryPublicationMetadata(Sources[0]);
			TestFalse(TEXT("Source preparation does not construct an owning publication"),
				TakePreparedShaderLibraryOutput(LibraryName, FormatName, Output));
			if (!PrepareShaderLibraryPublicationSources(Target, LibraryName, OutputDir, MetadataDir,
				UE::Cook::EPackagingSystem::IoStore, CsvPaths, Sources, Error)) { return false; }
			TestTrue(TEXT("Unchanged effective metadata has an unchanged input identity"), FirstInput == HashShaderLibraryPublicationMetadata(Sources[0]));
			if (!PrepareShaderLibraryPublication(Target, LibraryName, FormatName, Output, Error)) { return false; }
			auto Build = [&](const FShaderLibraryPreparedOutput& Prepared, FCbPackage& Op)
			{
				FZenShaderLibraryOutput Zen;
				Zen.LibraryName = Prepared.LibraryName;
				Zen.FormatName = Prepared.FormatName;
				Zen.ChunkDirectory = TEXT("Fixture/Content");
				Zen.ResourceHeaderSize = Prepared.ResourceHeaderSize;
				Zen.Reusable = Prepared.Reusable;
				Zen.StageViews = Prepared.StageViews;
				Zen.RequiredRuntimeMaps.Append(Prepared.Reusable.Metadata.ShaderMapHashes);
				bool bUnchanged;
				return BuildZenShaderLibraryOp(Zen, nullptr, Op, bUnchanged, Error);
			};
			FCbPackage Before, After;
			if (!Build(Baseline, Before) || !Build(Output, After)) { return false; }
			return TestTrue(TEXT("Split preparation preserves complete publication bytes and references"), Before.Equals(After));
		};
		auto FindStage = [](TConstArrayView<FShaderLibraryStageMetadata> Stages, int32 ChunkId)
		{
			return Stages.FindByPredicate([ChunkId](const FShaderLibraryStageMetadata& Stage) { return Stage.ChunkId == ChunkId; });
		};
		FShaderLibraryPreparedOutput OutputA;
		FShaderLibraryPreparedOutput OutputB;
		if (bOk && TestTrue(TEXT("First target prepares output"), SaveAndTake(Windows, OutputA))
			&& TestTrue(TEXT("Second target prepares output"), SaveAndTake(WindowsClient, OutputB)))
		{
			for (const FShaderLibraryPreparedOutput* Output : {&OutputA, &OutputB})
			{
				TestEqual(TEXT("Both published maps survive caller-order population"),
					Output->Reusable.Metadata.GetNumShaderMaps(), 2);
				TestEqual(TEXT("Both selected resources survive"), Output->Reusable.SelectedResources.Num(), 2);
				TestTrue(TEXT("First target map is present"),
					Output->Reusable.Metadata.GetShaderMapAssetAssociations().FindShaderMap(Hash(201)) != nullptr);
				TestTrue(TEXT("Second target map is present"),
					Output->Reusable.Metadata.GetShaderMapAssetAssociations().FindShaderMap(Hash(202)) != nullptr);
				TestEqual(TEXT("Each target has its published Stage and the Stage of this cook"), Output->StageViews.Num(), 2);
				TestNotNull(TEXT("The state of the published metadata makes the Stage of a cook without chunks"), FindStage(Output->StageViews, INDEX_NONE));
			}
			const FShaderLibraryStageMetadata* StageA = FindStage(OutputA.StageViews, PublishedChunkId);
			const FShaderLibraryStageMetadata* StageB = FindStage(OutputB.StageViews, PublishedChunkId);
			if (TestNotNull(TEXT("First target retains its published Stage"), StageA)
				&& TestNotNull(TEXT("Second target retains its published Stage"), StageB))
			{
				TestEqual(TEXT("Stage names deliberately collide"), StageA->Name, StageB->Name);
				TestNotEqual(TEXT("Target-specific Stage destinations remain distinct"), StageA->Destination, StageB->Destination);
				TestTrue(TEXT("First Stage keeps its own map"),
					StageA->State.Metadata.GetShaderMapAssetAssociations().FindShaderMap(Hash(201)) != nullptr);
				TestTrue(TEXT("Second Stage keeps its own map"),
					StageB->State.Metadata.GetShaderMapAssetAssociations().FindShaderMap(Hash(202)) != nullptr);
			}
			FShaderLibraryCooker::DeleteShaderLibraryChunks(Windows, OutputDir, MetadataDir);
			FShaderLibraryPreparedOutput AfterDeleteA;
			FShaderLibraryPreparedOutput AfterDeleteB;
			if (TestTrue(TEXT("First target prepares after deletion"), SaveAndTake(Windows, AfterDeleteA))
				&& TestTrue(TEXT("Second target prepares after peer deletion"), SaveAndTake(WindowsClient, AfterDeleteB)))
			{
				TestNull(TEXT("Deleting first target removes its chunked Stage"), FindStage(AfterDeleteA.StageViews, PublishedChunkId));
				TestNotNull(TEXT("Second target Stage survives peer deletion"), FindStage(AfterDeleteB.StageViews, PublishedChunkId));
			}
			TestTrue(TEXT("Repeated no-change population succeeds"),
				FinishPopulateShaderLibraryFromMetadata(WindowsClient, LibraryName, TEXT(""), MakeInputB()));
			FShaderLibraryPreparedOutput RepeatedB;
			if (TestTrue(TEXT("Repeated target prepares"), SaveAndTake(WindowsClient, RepeatedB)))
			{
				TestEqual(TEXT("No-change repetition does not duplicate reusable maps"),
					RepeatedB.Reusable.Metadata.GetNumShaderMaps(), 2);
				TestNotNull(TEXT("No-change repetition retains its Stage"), FindStage(RepeatedB.StageViews, PublishedChunkId));
			}
		}
		// Retained stage identity must cover bytes copied without re-finalization.
		auto StageInputHash = [&](TArray<FShaderLibraryPublishedInput>&& Inputs, FIoHash& Result)
		{
			if (!FinishPopulateShaderLibraryFromMetadata(WindowsClient, LibraryName, TEXT(""), MoveTemp(Inputs))) { return false; }
			TArray<FShaderLibraryPublicationSource> Sources;
			TArray<FString> CsvPaths;
			FString Error;
			if (!PrepareShaderLibraryPublicationSources(WindowsClient, LibraryName, OutputDir, MetadataDir,
				UE::Cook::EPackagingSystem::IoStore, CsvPaths, Sources, Error) || Sources.Num() != 1) { return false; }
			Result = HashShaderLibraryPublicationMetadata(Sources[0]);
			return true;
		};
		FIoHash StageBaseline;
		if (TestTrue(TEXT("Stage identity baseline is available"), StageInputHash(MakeInputB(), StageBaseline)))
		{
			for (int32 Mutation = 0; Mutation < 7; ++Mutation)
			{
				auto Inputs = MakeInputB();
				auto& Stage = Inputs[0].StageViews[0];
				switch (Mutation)
				{
				case 0: Stage.State.SelectedResources[0].RawHash = FIoHash::HashBuffer("changed", 7); break;
				case 1: Stage.State.Metadata.ShaderTypes[0].Data.Add(456); break;
				case 2: ++Stage.State.Metadata.ShaderEntries[0].Offset; break;
				case 3: ++Stage.State.Metadata.ShaderMapEntries[0].NumPreloadEntries; break;
				case 4: ++Stage.State.Metadata.PreloadEntries[0].Size; break;
				case 5: Stage.State.Metadata.GetShaderMapAssetAssociations().FindOrAddAsset(AssetA, Hash(202)); break;
				case 6: Stage.Name += TEXT("-changed"); break;
				}
				FIoHash Changed;
				if (TestTrue(TEXT("Changed stage identity is available"), StageInputHash(MoveTemp(Inputs), Changed)))
				{
					TestTrue(FString::Printf(TEXT("Stage mutation %d changes publication inputs"), Mutation), Changed != StageBaseline);
				}
			}
			FIoHash Restored;
			TestTrue(TEXT("Restoring stage content restores its identity"), StageInputHash(MakeInputB(), Restored) && Restored == StageBaseline);
		}

		auto Describe = [&](FName PackageName, uint64 ShaderValue, uint64 MapValue)
		{
			FShaderLibraryCaptureOutput Description;
			Description.PackageName = PackageName;
			FShaderLibraryCapturedMap& Map = Description.Maps.AddDefaulted_GetRef();
			Map.LibraryName = LibraryName;
			Map.FormatName = FormatName;
			Map.ResourceHash = Hash(MapValue);
			Map.Shaders.Add(Descriptor(ShaderValue, static_cast<uint8>(ShaderValue)));
			Map.Uses.AddDefaulted();
			return Description;
		};
		FString Error;
		auto GetSource = [&](ITargetPlatform* Target, FShaderLibraryPublicationSource& OutSource)
		{
			TArray<FShaderLibraryPublicationSource> Sources;
			TArray<FString> CsvPaths;
			if (!PrepareShaderLibraryPublicationSources(Target, LibraryName, OutputDir, MetadataDir,
				UE::Cook::EPackagingSystem::IoStore, CsvPaths, Sources, Error) || Sources.Num() != 1)
			{
				return false;
			}
			OutSource = MoveTemp(Sources[0]);
			return true;
		};
		// A previous full-library view must not outlive the current staging selection.
		{
			const FShaderLibraryCaptureOutput Unstaged = Describe(AssetA, 121, 221);
			const TArray<FShaderLibraryDescribedPackage> UnstagedPackages{ { &Unstaged, UE::Cook::EPackageReferenceType::Cook } };
			FShaderLibraryStageMetadata Unchunked;
			Unchunked.Name = FString::Printf(TEXT("ShaderArchive-%s-%s.ushaderbytecode"), *LibraryName, *FormatName.ToString());
			Unchunked.FormatName = FormatName;
			Unchunked.ChunkId = INDEX_NONE;
			bOk &= TestTrue(TEXT("Retained unchunked view populates"), PopulateShaderLibraryFromDescriptions(Windows, LibraryName,
				FormatName, TEXT(""), 12, UnstagedPackages, TArray<FShaderLibraryStageMetadata>{ Unchunked }, Error));
			TArray<FString> Sidecars;
			bOk &= TestTrue(TEXT("Create disposable metadata directory"), IFileManager::Get().MakeDirectory(*MetadataDir, true));
			for (const FString& Directory : { OutputDir, FixtureDir / TEXT("ShaderLibrarySource") })
			{
				bOk &= TestTrue(TEXT("Create disposable sidecar directory"), IFileManager::Get().MakeDirectory(*Directory, true));
				Sidecars.Add(Directory / FString::Printf(TEXT("ShaderTypeInfo-%s-%s.stinfo"), *LibraryName, *FormatName.ToString()));
				Sidecars.Add(Directory / FString::Printf(TEXT("ShaderAssetInfo-%s-%s.assetinfo.json"), *LibraryName, *FormatName.ToString()));
			}
			for (const FString& Filename : Sidecars)
			{
				bOk &= TestTrue(TEXT("Seed retained staging sidecar"), FFileHelper::SaveStringToFile(TEXT("retained"), *Filename));
			}
			FShaderLibraryPublicationSource WithoutStaging;
			if (TestTrue(TEXT("Empty staging selection prepares"), GetSource(Windows, WithoutStaging)))
			{
				TestTrue(TEXT("Old unchunked view is retired"), WithoutStaging.StageViews.IsEmpty());
				TestTrue(TEXT("Retiring a staging view does not discard reusable shader data"),
					WithoutStaging.Reusable->Metadata.FindShaderMap(Hash(221)) != INDEX_NONE);
				for (const FString& Filename : Sidecars)
				{
					TestFalse(TEXT("Obsolete staging sidecar is removed"), IFileManager::Get().FileExists(*Filename));
				}
			}
			FShaderLibraryPublicationSource PeerAfterRetirement;
			if (TestTrue(TEXT("Peer prepares after full-view retirement"), GetSource(WindowsClient, PeerAfterRetirement)))
			{
				TestNotNull(TEXT("Peer numbered view survives full-view retirement"), FindStage(PeerAfterRetirement.StageViews, PublishedChunkId));
			}
			FShaderLibraryPublicationSource RepeatedRetirement;
			if (TestTrue(TEXT("Repeated retirement succeeds with absent sidecars"), GetSource(Windows, RepeatedRetirement)))
			{
				TestTrue(TEXT("Retired view stays absent"), RepeatedRetirement.StageViews.IsEmpty());
			}
		}
		// The sidecars of a Stage are found by library, chunk and format, so those of a library under another name can be removed.
		{
			const FString OtherLibrary(TEXT("ZenRenamedFixture"));
			const int32 OtherChunkId = 4;
			TArray<FString> OtherSidecars;
			for (const FString& Directory : { OutputDir, FixtureDir / TEXT("ShaderLibrarySource") })
			{
				OtherSidecars.Add(Directory / FString::Printf(TEXT("ShaderTypeInfo-%s_Chunk%d-%s.stinfo"), *OtherLibrary, OtherChunkId, *FormatName.ToString()));
				OtherSidecars.Add(Directory / FString::Printf(TEXT("ShaderAssetInfo-%s_Chunk%d-%s.assetinfo.json"), *OtherLibrary, OtherChunkId, *FormatName.ToString()));
			}
			for (const FString& Filename : OtherSidecars)
			{
				bOk &= TestTrue(TEXT("Seed sidecar of another library name"), FFileHelper::SaveStringToFile(TEXT("renamed"), *Filename));
			}
			TestTrue(TEXT("Another chunk has no sidecars to delete"),
				TryDeleteShaderLibraryStageSidecars(OtherLibrary, OtherChunkId + 1, FormatName, OutputDir, MetadataDir));
			TestTrue(TEXT("The Stage of a cook without chunks has no sidecars to delete"),
				TryDeleteShaderLibraryStageSidecars(OtherLibrary, INDEX_NONE, FormatName, OutputDir, MetadataDir));
			TestTrue(TEXT("Another format has no sidecars to delete"),
				TryDeleteShaderLibraryStageSidecars(OtherLibrary, OtherChunkId, FName(TEXT("ZenNoSuchFormat")), OutputDir, MetadataDir));
			for (const FString& Filename : OtherSidecars)
			{
				TestTrue(TEXT("Sidecars of another Stage stay"), IFileManager::Get().FileExists(*Filename));
			}
			TestTrue(TEXT("The sidecars of the Stage are deleted"),
				TryDeleteShaderLibraryStageSidecars(OtherLibrary, OtherChunkId, FormatName, OutputDir, MetadataDir));
			for (const FString& Filename : OtherSidecars)
			{
				TestFalse(TEXT("Sidecar of another library name is removed"), IFileManager::Get().FileExists(*Filename));
			}
		}
		// The state built from shader descriptions selects the Stages by how the cook references each package.
		{
			const FShaderLibraryCaptureOutput Staged = Describe(AssetA, 111, 211);
			const FShaderLibraryCaptureOutput CookOnly = Describe(AssetB, 112, 212);
			const FShaderLibraryCaptureOutput Carried = Describe(FName(TEXT("/Game/ZenCarried")), 113, 213);
			const TArray<FShaderLibraryDescribedPackage> Packages{
				{ &Staged, UE::Cook::EPackageReferenceType::Stage }, { &CookOnly, UE::Cook::EPackageReferenceType::Cook },
				{ &Carried, UE::Cook::EPackageReferenceType::Unreferenced } };
			FShaderLibraryStageMetadata PreviousStage;
			PreviousStage.Name = StageName;
			PreviousStage.FormatName = FormatName;
			PreviousStage.ChunkId = PublishedChunkId;
			TestFalse(TEXT("A library that is not open is rejected"), PopulateShaderLibraryFromDescriptions(Windows, TEXT("ZenNoSuchLibrary"),
				FormatName, TEXT(""), 12, Packages, TArray<FShaderLibraryStageMetadata>(), Error));
			bOk &= TestTrue(TEXT("Descriptions populate"), PopulateShaderLibraryFromDescriptions(Windows, LibraryName,
				FormatName, TEXT(""), 12, Packages, TArray<FShaderLibraryStageMetadata>{ PreviousStage }, Error));
			FShaderLibraryPublicationSource WithoutChunks;
			if (TestTrue(TEXT("Described state prepares without chunks"), GetSource(Windows, WithoutChunks)))
			{
				TestEqual(TEXT("Every described shader map is in the state"), WithoutChunks.Reusable->Metadata.GetNumShaderMaps(), 3);
				TestEqual(TEXT("Resource header size is the published one"), WithoutChunks.ResourceHeaderSize, uint32(12));
				TestNotNull(TEXT("The previous Stage is retained until its chunk files are deleted"), FindStage(WithoutChunks.StageViews, PublishedChunkId));
				const FShaderLibraryStageMetadata* Stage = FindStage(WithoutChunks.StageViews, INDEX_NONE);
				if (TestNotNull(TEXT("The Stage of a cook without chunks is made"), Stage))
				{
					TestEqual(TEXT("It holds the shader maps of the staged packages only"), Stage->State.Metadata.GetNumShaderMaps(), 1);
					TestTrue(TEXT("The staged package's shader map is in it"), Stage->State.Metadata.FindShaderMap(Hash(211)) != INDEX_NONE);
				}
			}
			FShaderLibraryCooker::DeleteShaderLibraryChunks(Windows, OutputDir, MetadataDir);
			TArray<FString> ChunkFilenames;
			bool bHasData = false;
			// The save reports the target's other formats, which the fixture does not cook, as a failure after it made this format's Stage.
			FShaderLibraryCooker::SaveShaderLibraryChunk(3, TSet<FName>{ AssetA, AssetB },
				Windows, OutputDir, MetadataDir, UE::Cook::EPackagingSystem::IoStore, ChunkFilenames, bHasData);
			FShaderLibraryPublicationSource WithChunk;
			if (TestTrue(TEXT("Described state prepares with a chunk"), GetSource(Windows, WithChunk)))
			{
				TestEqual(TEXT("Only the chunk's Stage remains"), WithChunk.StageViews.Num(), 1);
				const FShaderLibraryStageMetadata* Stage = FindStage(WithChunk.StageViews, 3);
				if (TestNotNull(TEXT("The chunk's Stage is made"), Stage))
				{
					TestEqual(TEXT("It holds the shader maps of the chunk's packages"), Stage->State.Metadata.GetNumShaderMaps(), 2);
					TestTrue(TEXT("It records the chunk's packages"), Stage->Packages.Contains(AssetA) && Stage->Packages.Contains(AssetB));
				}
			}
		}
		FShaderLibraryCooker::EndCookingLibrary(LibraryName);
	}
	FShaderLibraryCooker::Shutdown();
	return bOk;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FIncrementalCookAdditionalAttachmentsTest,
	"System.Editor.UnrealEd.Cooker.AdditionalAttachments",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FIncrementalCookAdditionalAttachmentsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cook;
	const ITargetPlatform* Platform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
	if (!TestNotNull(TEXT("Running target platform"), Platform)) { return false; }
	const FString Path = FPaths::EngineSavedDir() / TEXT("Automation/AdditionalAttachments") / FGuid::NewGuid().ToString();
	FAsyncIODelete AsyncDelete;
	TArray<TSharedRef<IPlugin>> Plugins;
	FCookSandbox Sandbox(Path, Plugins);
	FShaderLibraryTestAttachmentWriter Writer(Path, Path, Platform, AsyncDelete, Sandbox, MakeShared<FLooseFilesCookArtifactView>());
	const FName PresentPackage(TEXT("/Game/AdditionalAttachmentsPresent"));
	const FName MissingPackage(TEXT("/Game/AdditionalAttachmentsMissing"));
	const FName BasePackage(TEXT("/Game/AdditionalAttachmentsBase"));
	const FUtf8StringView PresentKey = UTF8TEXTVIEW("meta.fixture.present");
	const FUtf8StringView EmptyKey = UTF8TEXTVIEW("meta.fixture.empty");
	const FUtf8StringView MissingKey = UTF8TEXTVIEW("meta.fixture.missing");
	const FUtf8StringView Keys[] = { PresentKey, EmptyKey, MissingKey, PresentKey };
	FPackageIncrementalCookId Packages[] = {
		{ PresentPackage, EWhereCooked::ThisSession }, { MissingPackage, EWhereCooked::ThisSession },
		{ BasePackage, EWhereCooked::BaseGame } };
	FCbWriter PayloadWriter;
	PayloadWriter.BeginObject(); PayloadWriter << "value" << uint32(42); PayloadWriter.EndObject();
	const FCbObject Payload = PayloadWriter.Save().AsObject();
	FCbWriter EmptyWriter;
	EmptyWriter.BeginObject(); EmptyWriter.EndObject();
	const FCbObject Empty = EmptyWriter.Save().AsObject();
	TMap<FName, FIncrementalCookAttachments> Results;
	int32 Completed = 0;
	FIncrementalCookAttachments::Fetch(Packages, Platform, &Writer, Keys,
		[&](FName Package, FIncrementalCookAttachments&& Attachments)
		{
			++Completed;
			TestFalse(TEXT("Each package completes only once"), Results.Contains(Package));
			Results.Add(Package, MoveTemp(Attachments));
		});
	TestEqual(TEXT("One batch for current packages"), Writer.SessionBatches, 1);
	TestEqual(TEXT("One existing base-game batch"), Writer.BaseBatches, 1);
	TestEqual(TEXT("Additional duplicate key is requested only once"), Writer.SessionKeys.Num(), 7);
	TestEqual(TEXT("Base-game dependency requests are unchanged"), Writer.BaseKeys.Num(), 2);
	TestEqual(TEXT("Current packages await their deferred replies"), Completed, 1);
	for (FName Package : { PresentPackage, MissingPackage })
	{
		const int32 Before = Completed;
		for (int32 Index = Writer.SessionKeys.Num() - 1; Index >= 0; --Index)
		{
			const FUtf8StringView Key = Writer.SessionKeys[Index];
			FCbObject Value;
			if (Package == PresentPackage && Key == PresentKey) { Value = Payload; }
			if (Package == PresentPackage && Key == EmptyKey) { Value = Empty; }
			Writer.Reply(Package, Key, MoveTemp(Value));
			TestEqual(TEXT("Reordered/missing replies complete only after the final key"), Completed, Before + (Index == 0 ? 1 : 0));
		}
	}
	if (!TestEqual(TEXT("All packages complete"), Results.Num(), 3)) { return false; }
	const auto& Extra = Results.FindChecked(PresentPackage).AdditionalAttachments;
	TestEqual(TEXT("Missing and fieldless objects omitted; populated object retained"), Extra.Num(), 1);
	for (const IPackageWriter::FCommitAttachmentInfo& Entry : Extra)
	{
		TestTrue(TEXT("Returned key retains its identity"), Entry.Key == FName(PresentKey));
		TestTrue(TEXT("Named payload identity is retained"), Entry.Value.GetHash() == Payload.GetHash());
		TestTrue(TEXT("Payload storage is shared, not copied"), Entry.Value.GetOuterBuffer().GetData() == Payload.GetOuterBuffer().GetData());
		TestTrue(TEXT("Fetched values retain attachment storage"), Entry.FieldStorage == Artifact::Attachment);
	}
	TestTrue(TEXT("All-missing package has no additional attachments"), Results.FindChecked(MissingPackage).AdditionalAttachments.IsEmpty());
	TestTrue(TEXT("Base-game result has no additional attachments"), Results.FindChecked(BasePackage).AdditionalAttachments.IsEmpty());
	FIncrementalCookAttachments Moved = MoveTemp(Results.FindChecked(PresentPackage));
	Artifact::FAppendPackageMetaDataContext CommitContext;
	CommitContext.TargetPlatform = Platform;
	Moved.AppendCommitAttachments(CommitContext);
	TestTrue(TEXT("Named attachments survive moving into the commit path"), CommitContext.HasEntries());
	Moved.Empty();
	TestTrue(TEXT("Reset clears additional attachments"), Moved.AdditionalAttachments.IsEmpty());
	Writer.SessionKeys.Reset();
	Completed = 0;
	FIncrementalCookAttachments::Fetch(MakeArrayView(Packages, 1), Platform, &Writer, {},
		[&](FName, FIncrementalCookAttachments&& Attachments)
		{
			++Completed;
			TestTrue(TEXT("No extra keys produces no additional results"), Attachments.AdditionalAttachments.IsEmpty());
		});
	TestEqual(TEXT("No extra keys retains the four core metadata requests"), Writer.SessionKeys.Num(), 4);
	for (FUtf8StringView Key : Writer.SessionKeys) { Writer.Reply(PresentPackage, Key, FCbObject()); }
	TestEqual(TEXT("Core-only fetch completes once"), Completed, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FShaderLibraryWriterAdaptersTest,
	"System.Editor.UnrealEd.Cooker.ShaderLibrary.WriterAdapters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FShaderLibraryWriterAdaptersTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cook;
	using EPhase = FIncrementalValidatePackageWriter::EPhase;
	const ITargetPlatform* Platform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
	if (!TestNotNull(TEXT("Running target platform"), Platform)) { return false; }
	const FString Path = FPaths::EngineSavedDir() / TEXT("Automation/ShaderWriterAdapters");
	FAsyncIODelete AsyncDelete;
	TArray<TSharedRef<IPlugin>> Plugins;
	FCookSandbox Sandbox(Path, Plugins);
	FDeterminismManager DeterminismManager;
	UE::Cook::FEditorCookHost Host;
	TUniquePtr<UE::Cook::FCookDirector> Cooker = MakeUnique<UE::Cook::FCookDirector>(Host);
	const FName PackageName(TEXT("/Temp/ShaderWriterAdapters"));
	auto MakeInner = [&]()
	{
		return MakeUnique<FShaderLibraryAdapterTestWriter>(Path, Path, Platform, AsyncDelete, Sandbox,
			MakeShared<FLooseFilesCookArtifactView>());
	};
	auto Commit = [PackageName](ICookedPackageWriter& Writer)
	{
		IPackageWriter::FCommitPackageInfo Info;
		Info.PackageName = PackageName;
		Info.Status = IPackageWriter::ECommitStatus::Success;
		Info.WriteOptions = IPackageWriter::EWriteOptions::Write;
		Writer.CommitPackage(MoveTemp(Info));
	};
	const FCbAttachment Attachment(FSharedBuffer::Clone(MakeMemoryView("shader", 6)));
	FCbWriter Body;
	Body.BeginObject();
	Body << "key" << "ShaderLibrary-fixture";
	Body.AddBinaryAttachment("resource", Attachment.GetHash());
	Body.EndObject();
	const FCbObject Object = Body.Save().AsObject();
	auto MakeOp = [&]()
	{
		FCbPackage Op;
		Op.SetObject(Object);
		Op.AddAttachment(Attachment);
		return Op;
	};

	{
		auto Inner = MakeInner();
		FShaderLibraryAdapterTestWriter& Recorded = *Inner;
		Recorded.Entries.AddDefaulted_GetRef().PackageName = PackageName;
		Recorded.CookInfos.AddDefaulted_GetRef().PackageName = PackageName;
		FDiffPackageWriter Diff(*Cooker, MoveTemp(Inner), &DeterminismManager,
			FDiffPackageWriter::EReportingMode::NoReports, Platform);
		ICookedPackageWriter& Writer = Diff;
		TestTrue(TEXT("Producer capture remains available through diff writer"), Writer.GetCookCapabilities().bShaderMapDependencies);
		ICookedPackageWriter::FCookStoreInfo Store;
		TestTrue(TEXT("Diff writer exposes selected store"), Writer.GetCookStoreInfo(Store));
		TestEqual(TEXT("Selected oplog retained"), Store.OplogId, FString(TEXT("fixture-oplog")));
		TestEqual(TEXT("Selected host retained"), Store.HostName, FString(TEXT("fixture-host")));
		bool bVisited = false;
		Writer.GetEntries([&](TArrayView<const FPackageStoreEntryResource> Entries,
			TArrayView<const UE::PackageStoreWriter::FOplogCookInfo> CookInfos)
		{
			bVisited = true;
			TestTrue(TEXT("Inventory views forwarded without a copy"), Entries.GetData() == Recorded.Entries.GetData()
				&& CookInfos.GetData() == Recorded.CookInfos.GetData());
		});
		TestTrue(TEXT("Inventory callback invoked"), bVisited);
		Writer.BeginPackage({ PackageName });
		TestFalse(TEXT("Diff save cannot replace committed shader expectations"), Writer.SetPackageShaderMapHashes(PackageName, { Hash(123) }));
		Commit(Writer);
		TestEqual(TEXT("Diff save does not record output dependencies"), Recorded.DependencyWrites, 0);
		TestFalse(TEXT("Read-only artifact publication rejected"), Writer.AppendCookArtifact(MakeOp()).IsOk());
		TestEqual(TEXT("Read-only publication never reaches inner"), Recorded.PublicationCalls, 0);
		TestTrue(TEXT("Diff begin/commit balanced"), Recorded.Pending.IsEmpty());
	}

	for (EPhase Phase : { EPhase::AllInOnePhase, EPhase::Phase1, EPhase::Phase2 })
	{
		auto Inner = MakeInner();
		FShaderLibraryAdapterTestWriter& Recorded = *Inner;
		FShaderLibraryValidateTestWriter Validation(*Cooker, MoveTemp(Inner), Phase, Path, &DeterminismManager, Platform,
			FDiffPackageWriter::EReportingMode::NoReports);
		Validation.SetReadOnly(Phase == EPhase::AllInOnePhase);
		ICookedPackageWriter& Writer = Validation;
		if (Phase == EPhase::AllInOnePhase)
		{
			Writer.BeginPackage({ PackageName }); // Modified: ignored in read-only mode.
			TestFalse(TEXT("Ignored save records no shader dependencies"), Writer.SetPackageShaderMapHashes(PackageName, { Hash(123) }));
			Commit(Writer);
			Validation.MarkUnmodified(PackageName);
			Writer.BeginPackage({ PackageName });
			FSavePackageResultStruct Result(ESavePackageResult::Success);
			FSavePackageArgs Args;
			TestFalse(TEXT("Unchanged read-only diff finishes without a write pass"), Writer.IsAnotherSaveNeeded(Result, Args));
			TestTrue(TEXT("Diff completion already closed the inner package"), Recorded.Pending.IsEmpty());
			TestFalse(TEXT("Late dependency recording does not access the closed package"), Writer.SetPackageShaderMapHashes(PackageName, {}));
			Commit(Writer);
			TestFalse(TEXT("Read-only validation rejects publication"), Writer.AppendCookArtifact(MakeOp()).IsOk());
			TestEqual(TEXT("Read-only validation never publishes"), Recorded.PublicationCalls, 0);
		}
		else
		{
			if (Phase == EPhase::Phase2) { Validation.MarkConfirmed(PackageName); }
			Writer.BeginPackage({ PackageName }); // Phase1: diff; Phase2: already validated, ignored.
			TestFalse(TEXT("Non-writing validation pass preserves committed expectations"), Writer.SetPackageShaderMapHashes(PackageName, { Hash(123) }));
			Commit(Writer);
			const TIoStatusOr<uint64> Published = Writer.AppendCookArtifact(MakeOp());
			TestTrue(TEXT("Writable validation forwards publication"), Published.IsOk());
			TestTrue(TEXT("Artifact root remains unwrapped"), Recorded.Published.GetObject().GetHash() == Object.GetHash());
			if (TestEqual(TEXT("Artifact attachment preserved"), Recorded.Published.GetAttachments().Num(), 1))
			{
				TestTrue(TEXT("Attachment hash preserved"), Recorded.Published.GetAttachments()[0].GetHash() == Attachment.GetHash());
			}
			Recorded.bFailPublication = true;
			TestTrue(TEXT("Publication error preserved"), Writer.AppendCookArtifact(MakeOp()).Status().GetErrorCode() == EIoErrorCode::WriteError);
		}
		TestEqual(TEXT("Discarded passes never access nonexistent pending state"), Recorded.InvalidPackageWrites, 0);
		TestEqual(TEXT("Discarded passes do not record dependencies"), Recorded.DependencyWrites, 0);
		TestTrue(TEXT("Validation begin/commit balanced"), Recorded.Pending.IsEmpty());
	}

	{
		auto Inner = MakeInner();
		FShaderLibraryAdapterTestWriter& Recorded = *Inner;
		FShaderLibraryValidateTestWriter Validation(*Cooker, MoveTemp(Inner), EPhase::AllInOnePhase,
			Path, &DeterminismManager, Platform, FDiffPackageWriter::EReportingMode::NoReports);
		Validation.SetReadOnly(false);
		Validation.BeginPackage({ PackageName });
		TestTrue(TEXT("Writable modified save records dependencies"), Validation.SetPackageShaderMapHashes(PackageName, { Hash(123) }));
		if (TestEqual(TEXT("One dependency recorded"), Recorded.RecordedHashes.Num(), 1))
		{
			TestTrue(TEXT("Dependency identity preserved"), Recorded.RecordedHashes[0] == Hash(123));
		}
		TestTrue(TEXT("Changed-to-empty save clears dependencies"), Validation.SetPackageShaderMapHashes(PackageName, {}));
		TestTrue(TEXT("Empty dependencies forwarded"), Recorded.RecordedHashes.IsEmpty());
		Commit(Validation);
		TestTrue(TEXT("Writable save begin/commit balanced"), Recorded.Pending.IsEmpty());
		TestEqual(TEXT("Writable save uses existing pending state"), Recorded.InvalidPackageWrites, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FShaderLibraryStagePieceMergeTest,
	"System.Editor.UnrealEd.Shaders.ZenStagePieceMerge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FShaderLibraryStagePieceMergeTest::RunTest(const FString& Parameters)
{
	const auto Hash = [](uint64 Value) { FShaderHash Result; Result.Hash = Value; return Result; };
	const auto CurrentCook = ShaderCodeArchive::ECookShaderLibrarySource::CurrentCook;
	constexpr int32 NumShaders = 300;
	constexpr int32 NumMaps = 120;
	constexpr int32 NumAssets = 90;
	constexpr int32 NumLibraries = 7;
	FRandomStream Random(20261212);

	TArray<FShaderLibraryResourceDescriptor> Descriptors;
	TMap<FShaderHash, int32> DescriptorByHash;
	for (int32 Index = 0; Index < NumShaders; ++Index)
	{
		FShaderLibraryResourceDescriptor& Descriptor = Descriptors.AddDefaulted_GetRef();
		Descriptor.ShaderHash = Hash(0x9E3779B97F4A7C15ull * (Index + 1));
		Descriptor.RawHash = FIoHash::HashBuffer(&Index, sizeof(Index));
		Descriptor.CompressedSize = 16 + Random.RandHelper(4000);
		Descriptor.UncompressedSize = Descriptor.CompressedSize * 2;
		Descriptor.Frequency = Random.RandHelper(2) ? SF_Vertex : SF_Pixel;
		DescriptorByHash.Add(Descriptor.ShaderHash, Index);
	}
	struct FTestMap
	{
		FShaderHash MapHash;
		TArray<int32> Shaders;
	};
	TArray<FTestMap> Maps;
	for (int32 Index = 0; Index < NumMaps; ++Index)
	{
		FTestMap& Map = Maps.AddDefaulted_GetRef();
		Map.MapHash = Hash(0xC2B2AE3D27D4EB4Full * (Index + 1));
		const int32 Count = 1 + Random.RandHelper(6);
		while (Map.Shaders.Num() < Count)
		{
			Map.Shaders.AddUnique(Random.RandHelper(NumShaders));
		}
	}
	// One row is one package's use of one shader map: what a package description records.
	struct FTestRow
	{
		int32 Asset = 0;
		int32 Map = 0;
		TArray<uint64> Types;
		TArray<EShaderPipelineUsageFlags> Usages;
	};
	TArray<FName> AssetNames;
	TSet<FName> StagedAssets;
	TArray<FTestRow> Rows;
	for (int32 Asset = 0; Asset < NumAssets; ++Asset)
	{
		AssetNames.Add(FName(*FString::Printf(TEXT("/Plugin%d/Asset%d"), Asset % NumLibraries, Asset)));
		if (Random.RandHelper(5) != 0)
		{
			StagedAssets.Add(AssetNames.Last());
		}
		TArray<int32> AssetMaps;
		const int32 Count = 1 + Random.RandHelper(3);
		while (AssetMaps.Num() < Count)
		{
			AssetMaps.AddUnique(Random.RandHelper(NumMaps));
		}
		for (int32 Map : AssetMaps)
		{
			FTestRow& Row = Rows.AddDefaulted_GetRef();
			Row.Asset = Asset;
			Row.Map = Map;
			for (int32 Slot = 0; Slot < Maps[Map].Shaders.Num(); ++Slot)
			{
				Row.Types.Add(1000 + Random.RandHelper(6));
				Row.Usages.Add(Random.RandHelper(3) == 0 ? EShaderPipelineUsageFlags::SupportsNullPixelShader : EShaderPipelineUsageFlags::None);
			}
		}
	}
	const auto Shuffle = [&Random](TArray<int32>& Order)
	{
		for (int32 Index = Order.Num() - 1; Index > 0; --Index)
		{
			Order.Swap(Index, Random.RandHelper(Index + 1));
		}
	};
	// Adds a row the way a save adds a shader map to the cook's archive: types and usage accumulate per shader.
	const auto AddRow = [&](FSerializedShaderArchive& Archive, const FTestRow& Row)
	{
		const FTestMap& Map = Maps[Row.Map];
		FShaderMapAssetPaths Assets;
		Assets.Add(AssetNames[Row.Asset]);
		int32 MapIndex = INDEX_NONE;
		if (Archive.FindOrAddShaderMapEditor(Map.MapHash, MapIndex, &Assets, CurrentCook))
		{
			FShaderMapEntry& MapEntry = Archive.ShaderMapEntries[MapIndex];
			MapEntry.NumShaders = Map.Shaders.Num();
			MapEntry.ShaderIndicesOffset = Archive.ShaderIndices.AddZeroed(Map.Shaders.Num());
			for (int32 Slot = 0; Slot < Map.Shaders.Num(); ++Slot)
			{
				const FShaderLibraryResourceDescriptor& Descriptor = Descriptors[Map.Shaders[Slot]];
				int32 ShaderIndex = INDEX_NONE;
				if (Archive.FindOrAddShader(Descriptor.ShaderHash, ShaderIndex))
				{
					FShaderCodeEntry& Entry = Archive.ShaderEntries[ShaderIndex];
					Entry.Size = Descriptor.CompressedSize;
					Entry.SetUncompressedSize(Descriptor.UncompressedSize);
					Entry.SetFrequency(static_cast<EShaderFrequency>(Descriptor.Frequency));
				}
				Archive.ShaderIndices[MapEntry.ShaderIndicesOffset + Slot] = ShaderIndex;
			}
		}
		for (int32 Slot = 0; Slot < Map.Shaders.Num(); ++Slot)
		{
			const int32 ShaderIndex = Archive.FindShader(Descriptors[Map.Shaders[Slot]].ShaderHash);
			Archive.AddShaderPipelineUsage(ShaderIndex, Row.Usages[Slot]);
			TArray<uint64>& Types = Archive.ShaderTypes[ShaderIndex].Data;
			const int32 TypeIndex = Algo::LowerBound(Types, Row.Types[Slot]);
			if (TypeIndex >= Types.Num() || Types[TypeIndex] != Row.Types[Slot])
			{
				Types.Insert(Row.Types[Slot], TypeIndex);
			}
		}
	};
	const auto Bytes = [](FSerializedShaderArchive& Archive)
	{
		TArray64<uint8> Result;
		FMemoryWriter64 Ar(Result);
		Archive.Serialize(Ar);
		return Result;
	};

	// The reference: one library holds every row, and a Stage is that library filtered to the staged assets.
	FSerializedShaderArchive Whole;
	TArray<int32> Order;
	for (int32 Index = 0; Index < Rows.Num(); ++Index) { Order.Add(Index); }
	Shuffle(Order);
	for (int32 Index : Order) { AddRow(Whole, Rows[Index]); }
	FSerializedShaderArchive SingleLibraryStage;
	TArray<int32> Unused;
	SingleLibraryStage.CreateFromFilteredAssets(Whole, Unused,
		[&StagedAssets](FName Asset, const FShaderMapAssetAssociations::FAssociatedAssetData&) { return StagedAssets.Contains(Asset); },
		nullptr);
	Unused.Reset();
	SortShaderArchiveMetadata(SingleLibraryStage, Unused);
	SingleLibraryStage.Finalize();

	// Split: each library holds the rows of its own assets, added in an order of its own, and publishes a finalized piece.
	TArray<FShaderLibraryMetadataState> Pieces;
	Pieces.SetNum(NumLibraries);
	for (int32 Library = 0; Library < NumLibraries; ++Library)
	{
		Shuffle(Order);
		FShaderLibraryMetadataState& Piece = Pieces[Library];
		for (int32 Index : Order)
		{
			if (Rows[Index].Asset % NumLibraries == Library && StagedAssets.Contains(AssetNames[Rows[Index].Asset]))
			{
				AddRow(Piece.Metadata, Rows[Index]);
			}
		}
		TArray<int32> NewToOld;
		SortShaderArchiveMetadata(Piece.Metadata, NewToOld);
		Piece.Metadata.Finalize();
		for (const FShaderHash& ShaderHash : Piece.Metadata.ShaderHashes)
		{
			Piece.SelectedResources.Add(Descriptors[DescriptorByHash.FindChecked(ShaderHash)]);
		}
	}
	// The combined record of a shader covers every row, staged or not, of every library.
	TMap<FShaderHash, FShaderLibraryCombinedShader> Combined;
	for (const FTestRow& Row : Rows)
	{
		for (int32 Slot = 0; Slot < Maps[Row.Map].Shaders.Num(); ++Slot)
		{
			const FShaderLibraryResourceDescriptor& Descriptor = Descriptors[Maps[Row.Map].Shaders[Slot]];
			FShaderLibraryCombinedShader& Shader = Combined.FindOrAdd(Descriptor.ShaderHash);
			Shader.Selected = Descriptor;
			Shader.PipelineUsage |= Row.Usages[Slot];
			const int32 TypeIndex = Algo::LowerBound(Shader.Types, Row.Types[Slot]);
			if (TypeIndex >= Shader.Types.Num() || Shader.Types[TypeIndex] != Row.Types[Slot])
			{
				Shader.Types.Insert(Row.Types[Slot], TypeIndex);
			}
		}
	}

	TArray<const FShaderLibraryMetadataState*> PieceOrder;
	for (const FShaderLibraryMetadataState& Piece : Pieces) { PieceOrder.Add(&Piece); }
	FShaderLibraryMetadataState Merged;
	FString Error;
	if (!TestTrue(TEXT("Pieces merge"), MergeShaderLibraryStagePieces(PieceOrder, Combined, Merged, Error)))
	{
		AddError(Error);
		return false;
	}
	Algo::Reverse(PieceOrder);
	FShaderLibraryMetadataState MergedReversed;
	TestTrue(TEXT("Pieces merge in another order"), MergeShaderLibraryStagePieces(PieceOrder, Combined, MergedReversed, Error));

	const TArray64<uint8> SingleLibraryBytes = Bytes(SingleLibraryStage);
	TestTrue(TEXT("Stage has shaders"), SingleLibraryStage.GetNumShaders() > 0 && SingleLibraryStage.GetNumShaderMaps() > 0);
	TestTrue(TEXT("Merged pieces serialize to the bytes of the single library's Stage"), Bytes(Merged.Metadata) == SingleLibraryBytes);
	TestTrue(TEXT("Piece order does not change the bytes"), Bytes(MergedReversed.Metadata) == SingleLibraryBytes);
	bool bSameTypes = Merged.Metadata.ShaderTypes.Num() == SingleLibraryStage.ShaderTypes.Num();
	for (int32 Index = 0; bSameTypes && Index < SingleLibraryStage.ShaderTypes.Num(); ++Index)
	{
		bSameTypes = Merged.Metadata.ShaderTypes[Index].Data == SingleLibraryStage.ShaderTypes[Index].Data;
	}
	TestTrue(TEXT("Merged pieces carry the shader types of the single library's Stage"), bSameTypes);
	bool bSameResources = Merged.SelectedResources.Num() == Merged.Metadata.GetNumShaders();
	for (int32 Index = 0; bSameResources && Index < Merged.SelectedResources.Num(); ++Index)
	{
		bSameResources = Merged.SelectedResources[Index].ShaderHash == Merged.Metadata.ShaderHashes[Index];
	}
	TestTrue(TEXT("Selected resources follow the sorted shaders"), bSameResources);
	// A shader map kept by the single library lists every asset that uses it; a merged Stage lists the staged ones.
	bool bSameStagedAssets = true;
	for (const FShaderHash& MapHash : SingleLibraryStage.ShaderMapHashes)
	{
		const FShaderMapAssetPaths* SingleLibraryAssets = SingleLibraryStage.GetShaderMapAssetAssociations().FindShaderMap(MapHash);
		const FShaderMapAssetPaths* MergedAssets = Merged.Metadata.GetShaderMapAssetAssociations().FindShaderMap(MapHash);
		bSameStagedAssets &= SingleLibraryAssets && MergedAssets && MergedAssets->Num() == SingleLibraryAssets->Intersect(StagedAssets).Num()
			&& MergedAssets->Includes(SingleLibraryAssets->Intersect(StagedAssets));
	}
	TestTrue(TEXT("Merged pieces associate each shader map with its staged assets"), bSameStagedAssets);

	// The same Stage from package descriptions: one member per asset, each library builds its piece from its staged
	// members, and the combined records come from the descriptions of every member.
	const FName Format(TEXT("TEST_FORMAT"));
	TArray<FShaderLibraryCaptureOutput> Members;
	Members.SetNum(NumAssets);
	for (int32 Asset = 0; Asset < NumAssets; ++Asset)
	{
		Members[Asset].PackageName = AssetNames[Asset];
	}
	Shuffle(Order);
	for (int32 Index : Order)
	{
		const FTestRow& Row = Rows[Index];
		FShaderLibraryCapturedMap& Captured = Members[Row.Asset].Maps.AddDefaulted_GetRef();
		Captured.FormatName = Format;
		Captured.ResourceHash = Maps[Row.Map].MapHash;
		for (int32 Slot = 0; Slot < Maps[Row.Map].Shaders.Num(); ++Slot)
		{
			Captured.Shaders.Add(Descriptors[Maps[Row.Map].Shaders[Slot]]);
			FShaderLibraryShaderUse& Use = Captured.Uses.AddDefaulted_GetRef();
			Use.PipelineUsage = Row.Usages[Slot];
			Use.Types.Add(Row.Types[Slot]);
			Use.PlatformHash.Size = sizeof(int32);
			FMemory::Memcpy(Use.PlatformHash.Bytes, &Maps[Row.Map].Shaders[Slot], sizeof(int32));
		}
		// A shader map of another format is not part of the library.
		FShaderLibraryCapturedMap& Other = Members[Row.Asset].Maps.AddDefaulted_GetRef();
		Other.FormatName = FName(TEXT("OTHER_FORMAT"));
		Other.ResourceHash = Hash(Index + 1);
	}
	TArray<const FShaderLibraryCaptureOutput*> AllMembers;
	for (const FShaderLibraryCaptureOutput& Member : Members) { AllMembers.Add(&Member); }
	TMap<FShaderHash, FShaderLibraryCombinedShader> CombinedFromDescriptions;
	CombineShaderLibraryDescriptions(AllMembers, Format, CombinedFromDescriptions);
	bool bSameCombined = CombinedFromDescriptions.Num() == Combined.Num();
	for (const TPair<FShaderHash, FShaderLibraryCombinedShader>& Pair : Combined)
	{
		const FShaderLibraryCombinedShader* Other = CombinedFromDescriptions.Find(Pair.Key);
		bSameCombined = bSameCombined && Other && Other->Selected.RawHash == Pair.Value.Selected.RawHash
			&& Other->Types == Pair.Value.Types && Other->PipelineUsage == Pair.Value.PipelineUsage;
	}
	TestTrue(TEXT("Descriptions combine to the per-shader records"), bSameCombined);
	TArray<FShaderLibraryMetadataState> BuiltPieces;
	BuiltPieces.SetNum(NumLibraries);
	TArray<const FShaderLibraryMetadataState*> BuiltOrder;
	for (int32 Library = 0; Library < NumLibraries; ++Library)
	{
		TArray<const FShaderLibraryCaptureOutput*> LibraryMembers;
		for (int32 Asset = Library; Asset < NumAssets; Asset += NumLibraries)
		{
			if (StagedAssets.Contains(AssetNames[Asset])) { LibraryMembers.Add(&Members[Asset]); }
		}
		if (!TestTrue(TEXT("A piece builds from descriptions"),
			BuildShaderLibraryPiece(LibraryMembers, Format, CombinedFromDescriptions, BuiltPieces[Library], Error)))
		{
			AddError(Error);
			return false;
		}
		FShaderLibraryMetadataState Again;
		Algo::Reverse(LibraryMembers);
		TestTrue(TEXT("Member order does not change a piece"),
			BuildShaderLibraryPiece(LibraryMembers, Format, CombinedFromDescriptions, Again, Error)
			&& Bytes(Again.Metadata) == Bytes(BuiltPieces[Library].Metadata));
		BuiltOrder.Add(&BuiltPieces[Library]);
	}
	FShaderLibraryMetadataState MergedBuilt;
	TestTrue(TEXT("Pieces built from descriptions merge to the bytes of the single library's Stage"),
		MergeShaderLibraryStagePieces(BuiltOrder, CombinedFromDescriptions, MergedBuilt, Error)
		&& Bytes(MergedBuilt.Metadata) == SingleLibraryBytes);
	bool bSamePlatformHashes = MergedBuilt.PlatformHashes.Num() == MergedBuilt.Metadata.GetNumShaders();
	for (int32 Index = 0; bSamePlatformHashes && Index < MergedBuilt.PlatformHashes.Num(); ++Index)
	{
		const int32 Descriptor = DescriptorByHash.FindChecked(MergedBuilt.Metadata.ShaderHashes[Index]);
		bSamePlatformHashes = MergedBuilt.PlatformHashes[Index].Size == sizeof(int32)
			&& FMemory::Memcmp(MergedBuilt.PlatformHashes[Index].Bytes, &Descriptor, sizeof(int32)) == 0
			&& MergedBuilt.SelectedResources[Index].RawHash == Descriptors[Descriptor].RawHash;
	}
	TestTrue(TEXT("Platform hashes and selected resources follow the sorted shaders"), bSamePlatformHashes);

	// What each library publishes about its own packages, combined, gives the records of the whole format, and the
	// Stage pieces merge with them to the Stage.
	{
		TArray<FShaderLibraryMetadataState> Reusables;
		Reusables.SetNum(NumLibraries);
		TArray<const FShaderLibraryMetadataState*> ReusableOrder;
		for (int32 Library = 0; Library < NumLibraries; ++Library)
		{
			TArray<const FShaderLibraryCaptureOutput*> LibraryMembers;
			for (int32 Asset = Library; Asset < NumAssets; Asset += NumLibraries) { LibraryMembers.Add(&Members[Asset]); }
			TMap<FShaderHash, FShaderLibraryCombinedShader> OfLibrary;
			CombineShaderLibraryDescriptions(LibraryMembers, Format, OfLibrary);
			TestTrue(TEXT("A library builds from its own members"), BuildShaderLibraryPiece(LibraryMembers, Format, OfLibrary, Reusables[Library], Error));
			ReusableOrder.Add(&Reusables[Library]);
		}
		TMap<FShaderHash, FShaderLibraryCombinedShader> CombinedFromPieces;
		CombineShaderLibraryPieces(ReusableOrder, CombinedFromPieces);
		bool bSameRecords = CombinedFromPieces.Num() == CombinedFromDescriptions.Num();
		for (const TPair<FShaderHash, FShaderLibraryCombinedShader>& Pair : CombinedFromDescriptions)
		{
			const FShaderLibraryCombinedShader* Other = CombinedFromPieces.Find(Pair.Key);
			bSameRecords = bSameRecords && Other && Other->Selected.RawHash == Pair.Value.Selected.RawHash && Other->Types == Pair.Value.Types
				&& Other->PipelineUsage == Pair.Value.PipelineUsage && Other->PlatformHash.Size == Pair.Value.PlatformHash.Size;
		}
		TestTrue(TEXT("Libraries combine to the records of the whole format"), bSameRecords);
		FShaderLibraryMetadataState Rejoined;
		TestTrue(TEXT("Stage pieces merge with the libraries' records to the bytes of the Stage"),
			MergeShaderLibraryStagePieces(BuiltOrder, CombinedFromPieces, Rejoined, Error) && Bytes(Rejoined.Metadata) == SingleLibraryBytes);

		// The pieces of a Stage merge under its name; pieces that disagree on where the Stage goes are refused.
		TArray<FShaderLibraryStageMetadata> StagePieces;
		StagePieces.SetNum(2);
		for (int32 Piece = 0; Piece < 2; ++Piece)
		{
			StagePieces[Piece].Name = TEXT("ShaderArchive-Test.ushaderbytecode");
			StagePieces[Piece].FormatName = Format;
			StagePieces[Piece].Destination = TEXT("../../../Test/Content");
			StagePieces[Piece].ChunkId = 3;
			StagePieces[Piece].State = BuiltPieces[Piece];
		}
		const FShaderLibraryStageMetadata* StagePiecePointers[] = { &StagePieces[0], &StagePieces[1] };
		FShaderLibraryStageMetadata MergedStage;
		TestTrue(TEXT("The pieces of a Stage merge with its name, destination and chunk"),
			MergeShaderLibraryStage(StagePiecePointers, CombinedFromPieces, MergedStage, Error)
			&& MergedStage.Name == StagePieces[0].Name && MergedStage.Destination == StagePieces[0].Destination && MergedStage.ChunkId == 3
			&& MergedStage.State.Metadata.GetNumShaderMaps() > 0);
		StagePieces[1].Destination = TEXT("../../../Other/Content");
		Error.Reset();
		TestTrue(TEXT("Pieces that disagree on the destination are refused"),
			!MergeShaderLibraryStage(StagePiecePointers, CombinedFromPieces, MergedStage, Error) && Error.Contains(TEXT("disagree")));
	}

	// A piece is refused when two members give one shader map different shaders, or when a shader has no combined record.
	{
		FShaderLibraryCaptureOutput OtherShaders;
		OtherShaders.PackageName = FName(TEXT("/Plugin0/OtherShaders"));
		OtherShaders.Maps.Add(Members[0].Maps[0]);
		OtherShaders.Maps[0].Shaders[0] = Descriptors[(DescriptorByHash.FindChecked(OtherShaders.Maps[0].Shaders[0].ShaderHash) + 1) % NumShaders];
		const FShaderLibraryCaptureOutput* Disagreeing[] = { &Members[0], &OtherShaders };
		FShaderLibraryMetadataState Refused;
		Error.Reset();
		TestTrue(TEXT("Members that disagree on a shader map are refused"),
			!BuildShaderLibraryPiece(Disagreeing, Format, CombinedFromDescriptions, Refused, Error) && Error.Contains(TEXT("two different lists")));
		const FShaderLibraryCaptureOutput* One[] = { &Members[0] };
		Error.Reset();
		TestTrue(TEXT("A shader without a combined record is refused"),
			!BuildShaderLibraryPiece(One, Format, TMap<FShaderHash, FShaderLibraryCombinedShader>(), Refused, Error) && Error.Contains(TEXT("no combined record")));
	}

	// Of two stored forms of a shader the smaller raw hash is selected, with its own sizes, whatever the order.
	{
		FShaderLibraryCaptureOutput First, Second;
		for (FShaderLibraryCaptureOutput* Member : { &First, &Second })
		{
			FShaderLibraryCapturedMap& Captured = Member->Maps.AddDefaulted_GetRef();
			Captured.FormatName = Format;
			Captured.ResourceHash = Hash(Member == &First ? 71 : 72);
			Captured.Shaders.Add(Descriptors[0]);
			Captured.Uses.AddDefaulted();
		}
		FShaderLibraryResourceDescriptor& Variant = Second.Maps[0].Shaders[0];
		Variant.RawHash = FIoHash::HashBuffer(&NumShaders, sizeof(NumShaders));
		Variant.CompressedSize += 5;
		const FShaderLibraryResourceDescriptor& Smaller = Variant.RawHash < Descriptors[0].RawHash ? Variant : Descriptors[0];
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			const FShaderLibraryCaptureOutput* Both[] = { Pass ? &Second : &First, Pass ? &First : &Second };
			TMap<FShaderHash, FShaderLibraryCombinedShader> Selected;
			CombineShaderLibraryDescriptions(Both, Format, Selected);
			const FShaderLibraryCombinedShader* Shader = Selected.Find(Descriptors[0].ShaderHash);
			TestTrue(TEXT("The smaller raw hash is selected"), Selected.Num() == 1 && Shader
				&& Shader->Selected.RawHash == Smaller.RawHash && Shader->Selected.CompressedSize == Smaller.CompressedSize);
		}
	}

	// A description that knows the platform hash of a stored form wins over one that does not, whatever the order.
	{
		FShaderLibraryCaptureOutput Unknown, Known;
		for (FShaderLibraryCaptureOutput* Member : { &Unknown, &Known })
		{
			FShaderLibraryCapturedMap& Captured = Member->Maps.AddDefaulted_GetRef();
			Captured.FormatName = Format;
			Captured.ResourceHash = Hash(Member == &Unknown ? 81 : 82);
			Captured.Shaders.Add(Descriptors[0]);
			Captured.Uses.AddDefaulted();
		}
		Known.Maps[0].Uses[0].PlatformHash.Size = 4;
		Known.Maps[0].Uses[0].PlatformHash.Bytes[0] = 7;
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			const FShaderLibraryCaptureOutput* Both[] = { Pass ? &Known : &Unknown, Pass ? &Unknown : &Known };
			TMap<FShaderHash, FShaderLibraryCombinedShader> Selected;
			CombineShaderLibraryDescriptions(Both, Format, Selected);
			const FShaderLibraryCombinedShader* Shader = Selected.Find(Descriptors[0].ShaderHash);
			TestTrue(TEXT("The known platform hash is kept"), Shader && Shader->PlatformHash.Size == 4 && Shader->PlatformHash.Bytes[0] == 7);
		}
	}

	// A shader map that two libraries describe differently is refused.
	FShaderLibraryMetadataState Conflicting;
	{
		FShaderMapAssetPaths Assets;
		Assets.Add(AssetNames[0]);
		int32 MapIndex = INDEX_NONE;
		Conflicting.Metadata.FindOrAddShaderMapEditor(Merged.Metadata.ShaderMapHashes[0], MapIndex, &Assets, CurrentCook);
		FShaderMapEntry& MapEntry = Conflicting.Metadata.ShaderMapEntries[MapIndex];
		MapEntry.NumShaders = 1;
		MapEntry.ShaderIndicesOffset = Conflicting.Metadata.ShaderIndices.AddZeroed(1);
		int32 ShaderIndex = INDEX_NONE;
		// A shader that sorts after every shader of the map cannot be its only member.
		Conflicting.Metadata.FindOrAddShader(Hash(MAX_uint64), ShaderIndex);
		Conflicting.Metadata.ShaderIndices[MapEntry.ShaderIndicesOffset] = ShaderIndex;
	}
	PieceOrder.Add(&Conflicting);
	FShaderLibraryMetadataState Refused;
	Error.Reset();
	TestTrue(TEXT("A shader map with two member lists is refused"),
		!MergeShaderLibraryStagePieces(PieceOrder, Combined, Refused, Error) && Error.Contains(TEXT("two different lists")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
