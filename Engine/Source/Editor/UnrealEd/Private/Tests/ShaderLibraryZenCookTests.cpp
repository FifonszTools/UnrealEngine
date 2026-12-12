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
#include "Misc/AutomationTest.h"
#include "Misc/CoreMisc.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "PackageStoreWriter.h"
#include "Misc/ScopeExit.h"
#include "RenderCooker/ShaderLibraryCookData.h"
#include "RenderCooker/ShaderLibraryCooker.h"
#include "RHIStrings.h"
#include "ShaderCodeLibrary.h"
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
		Stage.ChunkId = 7;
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
	const FString StageName = FString::Printf(TEXT("ShaderArchive-%s_Chunk7-%s.ushaderbytecode"),
		*LibraryName, *FormatName.ToString());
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
			FinishPopulateShaderLibraryFromMetadata(Windows, LibraryName, TEXT(""), false, MoveTemp(StaleGlobal)));
		// Also accept an existing publication that already contains an unowned map.
		TArray<FShaderLibraryPublishedInput> Unowned;
		Unowned.Add(PublishedInput(FormatName, 104, 204, AssetA, StageName, TEXT("")));
		Unowned[0].Reusable.Metadata.GetShaderMapAssetAssociations().RemoveAsset(AssetA);
		Unowned[0].StageViews.Reset();
		bOk &= TestTrue(TEXT("Unowned published map is skipped without an ownership error"),
			FinishPopulateShaderLibraryFromMetadata(Windows, LibraryName, TEXT(""), false, MoveTemp(Unowned)));
		bOk &= TestTrue(TEXT("First target populates"),
			FinishPopulateShaderLibraryFromMetadata(Windows, LibraryName, TEXT(""), false, MakeInputA()));
		TArray<FShaderLibraryPublishedInput> WrongHeader = MakeInputB();
		WrongHeader[0].ResourceHeaderSize = 13;
		bOk &= TestFalse(TEXT("A later target with an incompatible header is rejected"),
			FinishPopulateShaderLibraryFromMetadata(WindowsClient, LibraryName, TEXT(""), false, MoveTemp(WrongHeader)));
		bOk &= TestTrue(TEXT("Second target populates the same format"),
			FinishPopulateShaderLibraryFromMetadata(WindowsClient, LibraryName, TEXT(""), true, MakeInputB()));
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
			const FIoHash FirstInput = Sources[0].MetadataInputHash;
			TestFalse(TEXT("Source preparation does not construct an owning publication"),
				TakePreparedShaderLibraryOutput(LibraryName, FormatName, Output));
			if (!PrepareShaderLibraryPublicationSources(Target, LibraryName, OutputDir, MetadataDir,
				UE::Cook::EPackagingSystem::IoStore, CsvPaths, Sources, Error)) { return false; }
			TestTrue(TEXT("Unchanged effective metadata has an unchanged input identity"), FirstInput == Sources[0].MetadataInputHash);
			if (!PrepareShaderLibraryPublication(Target, LibraryName, FormatName, Output, Error)) { return false; }
			auto Build = [&](const FShaderLibraryPreparedOutput& Prepared, FCbPackage& Op)
			{
				FZenShaderLibraryOutput Zen;
				Zen.LibraryName = Prepared.LibraryName;
				Zen.FormatName = Prepared.FormatName;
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
				TestEqual(TEXT("One retained Stage per target"), Output->StageViews.Num(), 1);
			}
			if (OutputA.StageViews.Num() == 1 && OutputB.StageViews.Num() == 1)
			{
				TestEqual(TEXT("Stage names deliberately collide"), OutputA.StageViews[0].Name, OutputB.StageViews[0].Name);
				TestNotEqual(TEXT("Target-specific Stage destinations remain distinct"),
					OutputA.StageViews[0].Destination, OutputB.StageViews[0].Destination);
				TestTrue(TEXT("First Stage keeps its own map"),
					OutputA.StageViews[0].State.Metadata.GetShaderMapAssetAssociations().FindShaderMap(Hash(201)) != nullptr);
				TestTrue(TEXT("Second Stage keeps its own map"),
					OutputB.StageViews[0].State.Metadata.GetShaderMapAssetAssociations().FindShaderMap(Hash(202)) != nullptr);
			}
			FShaderLibraryCooker::DeleteShaderLibraryChunks(Windows, OutputDir, MetadataDir);
			FShaderLibraryPreparedOutput AfterDeleteA;
			FShaderLibraryPreparedOutput AfterDeleteB;
			if (TestTrue(TEXT("First target prepares after deletion"), SaveAndTake(Windows, AfterDeleteA))
				&& TestTrue(TEXT("Second target prepares after peer deletion"), SaveAndTake(WindowsClient, AfterDeleteB)))
			{
				TestTrue(TEXT("Deleting first target removes only its chunked Stage"), AfterDeleteA.StageViews.IsEmpty());
				TestEqual(TEXT("Second target Stage survives peer deletion"), AfterDeleteB.StageViews.Num(), 1);
			}
			TestTrue(TEXT("Repeated no-change population succeeds"),
				FinishPopulateShaderLibraryFromMetadata(WindowsClient, LibraryName, TEXT(""), true, MakeInputB()));
			FShaderLibraryPreparedOutput RepeatedB;
			if (TestTrue(TEXT("Repeated target prepares"), SaveAndTake(WindowsClient, RepeatedB)))
			{
				TestEqual(TEXT("No-change repetition does not duplicate reusable maps"),
					RepeatedB.Reusable.Metadata.GetNumShaderMaps(), 2);
				TestEqual(TEXT("No-change repetition retains its Stage"), RepeatedB.StageViews.Num(), 1);
			}
		}
		// Retained stage identity must cover bytes copied without re-finalization.
		auto StageInputHash = [&](TArray<FShaderLibraryPublishedInput>&& Inputs, FIoHash& Result)
		{
			if (!FinishPopulateShaderLibraryFromMetadata(WindowsClient, LibraryName, TEXT(""), true, MoveTemp(Inputs))) { return false; }
			TArray<FShaderLibraryPublicationSource> Sources;
			TArray<FString> CsvPaths;
			FString Error;
			if (!PrepareShaderLibraryPublicationSources(WindowsClient, LibraryName, OutputDir, MetadataDir,
				UE::Cook::EPackagingSystem::IoStore, CsvPaths, Sources, Error) || Sources.Num() != 1) { return false; }
			Result = Sources[0].MetadataInputHash;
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

		// A previous full-library view must not outlive the current staging selection.
		TArray<FShaderLibraryPublishedInput> Unchunked = MakeInputA();
		Unchunked[0].StageViews[0].ChunkId = INDEX_NONE;
		Unchunked[0].StageViews[0].Name = FString::Printf(TEXT("ShaderArchive-%s-%s.ushaderbytecode"),
			*LibraryName, *FormatName.ToString());
		bOk &= TestTrue(TEXT("Retained unchunked view populates"),
			FinishPopulateShaderLibraryFromMetadata(Windows, LibraryName, TEXT(""), true, MoveTemp(Unchunked)));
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
		FShaderLibraryPreparedOutput WithoutStaging;
		if (TestTrue(TEXT("Empty staging selection prepares"), SaveAndTake(Windows, WithoutStaging)))
		{
			TestTrue(TEXT("Old unchunked view is retired"), WithoutStaging.StageViews.IsEmpty());
			TestEqual(TEXT("Retiring a staging view does not discard reusable shader data"),
				WithoutStaging.Reusable.Metadata.GetNumShaderMaps(), 2);
			for (const FString& Filename : Sidecars)
			{
				TestFalse(TEXT("Obsolete staging sidecar is removed"), IFileManager::Get().FileExists(*Filename));
			}
		}
		FShaderLibraryPreparedOutput PeerAfterRetirement;
		if (TestTrue(TEXT("Peer prepares after full-view retirement"), SaveAndTake(WindowsClient, PeerAfterRetirement)))
		{
			TestEqual(TEXT("Peer numbered view survives full-view retirement"), PeerAfterRetirement.StageViews.Num(), 1);
		}
		FShaderLibraryPreparedOutput RepeatedRetirement;
		if (TestTrue(TEXT("Repeated retirement succeeds with absent sidecars"), SaveAndTake(Windows, RepeatedRetirement)))
		{
			TestTrue(TEXT("Retired view stays absent"), RepeatedRetirement.StageViews.IsEmpty());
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

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
