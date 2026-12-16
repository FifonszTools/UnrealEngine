// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/TextureSynthesis/CharacterEditTextureSynthesisTool.h"

#include "Async/Async.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Ticker.h"
#include "CharacterEditToolsLog.h"
#include "CoreGlobals.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Hash/Blake3.h"
#include "ImageCore.h"
#include "ImageCoreUtils.h"
#include "Engine/TextureDefines.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/App.h"
#include "Misc/NotNull.h"
#include "Misc/ScopeExit.h"
#include "PixelFormat.h"
#include "RenderingThread.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/UnrealTemplate.h"
#include "TextureResource.h"
#include "TextureSynthesisConfig.h"
#include "TextureSynthesisGPUImage.h"
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/CharacterMaterialEditTool.h"
#include "Tools/MaterialEditing/CharacterTextureSynthesisModelSettings.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditTextureSynthesisMappings.h"
#include "Templates/Invoke.h"
#include "UObject/Class.h"
#include "UObject/ObjectKey.h"

#if WITH_EDITOR
#include "HeadMeshFromSkeletalMesh.h"
#include "Misc/ITransaction.h"
#else
#include "HeadMeshFromRenderData.h"
#endif

namespace UE::CharacterEditTextureSynthesisTool::Private
{
	TAutoConsoleVariable<bool> CVarGPUResults(
		TEXT("CharacterEditTools.TextureSynthesis.GPUResults"),
		true,
		TEXT("Texture synthesis results that the model makes on the GPU stay there: the tool copies them into its textures on the GPU and reads them back only\n")
		TEXT("to store them. False reads every result back and uploads it, as before."),
		ECVF_Default);

	/** Futures may be set on any thread; the tool and its UObjects are game-thread only. */
	void RunOnGameThread(TUniqueFunction<void()> InFunction)
	{
		if (IsInGameThread())
		{
			InFunction();
		}
		else
		{
			AsyncTask(ENamedThreads::GameThread, MoveTemp(InFunction));
		}
	}

	const TCHAR* LexGammaToString(EGammaSpace InGamma)
	{
		switch (InGamma)
		{
		case EGammaSpace::Linear:
			return TEXT("linear");
		case EGammaSpace::Pow22:
			return TEXT("pow22");
		case EGammaSpace::sRGB:
			return TEXT("sRGB");
		default:
			return TEXT("unknown gamma");
		}
	}

	/** "2048x1024 BGRA8 sRGB": the size, pixel format and gamma of an image, for the log. */
	FString DescribeImage(int32 InSizeX, int32 InSizeY, uint8 InFormat, uint8 InGamma)
	{
		const ERawImageFormat::Type Format = static_cast<ERawImageFormat::Type>(InFormat);
		return FString::Printf(TEXT("%dx%d %s %s"), InSizeX, InSizeY, Format < ERawImageFormat::MAX ? ERawImageFormat::GetName(Format) : TEXT("unknown format"),
			LexGammaToString(static_cast<EGammaSpace>(InGamma)));
	}

	FString DescribeImage(const FImageView& InImage)
	{
		return DescribeImage(InImage.SizeX, InImage.SizeY, static_cast<uint8>(InImage.Format), static_cast<uint8>(InImage.GammaSpace));
	}

	FString DescribeEntry(const FCharacterTextureEntry& InEntry)
	{
		return FString::Printf(TEXT("%s %s, %s, PNG %d bytes, model %s %s"), *InEntry.Output.ToString(),
			*DescribeImage(InEntry.Info.SizeX, InEntry.Info.SizeY, InEntry.Info.Format, InEntry.Info.GammaSpace), *UEnum::GetDisplayValueAsText(InEntry.Origin).ToString(),
			InEntry.PngData.Num(), *InEntry.Model.GetAssetName(), InEntry.ModelVersion.IsEmpty() ? TEXT("unknown") : *InEntry.ModelVersion);
	}

	/** The start of a source key, enough to tell keys apart in the log. */
	FString ShortKey(const FString& InKey)
	{
		return InKey.IsEmpty() ? FString(TEXT("none")) : InKey.Left(12);
	}

	/** A copy of InInputs that outlives the state it was read from. */
	FInstancedStruct CopyInputs(FConstStructView InInputs)
	{
		FInstancedStruct Copy;
		if (InInputs.IsValid())
		{
			Copy.InitializeAs(InInputs.GetScriptStruct(), InInputs.GetMemory());
		}
		return Copy;
	}

	/** "Albedo 2048x1024 BGRA8 sRGB, ...": the images of a result, for the log. */
	FString DescribeImages(const TMap<FName, FImage>& InImages)
	{
		FString Text;
		for (const TPair<FName, FImage>& Image : InImages)
		{
			Text += FString::Printf(TEXT("%s%s %s"), Text.IsEmpty() ? TEXT("") : TEXT(", "), *Image.Key.ToString(), *DescribeImage(Image.Value));
		}
		return Text.IsEmpty() ? FString(TEXT("no image")) : Text;
	}

	/** The compression of a texture of an output used as InUsage, which also sets the sampler a material reads it with. */
	TextureCompressionSettings GetCompressionSettings(ETextureSynthesisOutputUsage InUsage)
	{
		switch (InUsage)
		{
		case ETextureSynthesisOutputUsage::Normal:
			return TC_Normalmap;
		case ETextureSynthesisOutputUsage::Mask:
			return TC_Masks;
		default:
			return TC_Default;
		}
	}

	/**
	 * A transient texture of InImage, sRGB unless linear, with the compression and sampler of InUsage. Pixels are not
	 * converted. Like FImageUtils::CreateTexture2DFromImage, but with its settings set before the one resource update.
	 */
	UTexture2D* CreateOutputTexture(const FImage& InImage, ETextureSynthesisOutputUsage InUsage)
	{
		ERawImageFormat::Type MipFormat = InImage.Format;
		const EPixelFormat PixelFormat = FImageCoreUtils::GetPixelFormatForRawImageFormat(InImage.Format, &MipFormat);
		UTexture2D* Texture = UTexture2D::CreateTransient(InImage.SizeX, InImage.SizeY, PixelFormat);
		if (!Texture || !Texture->GetPlatformData() || Texture->GetPlatformData()->Mips.IsEmpty())
		{
			return nullptr;
		}

		Texture->bNotOfflineProcessed = true;
		Texture->SRGB = InImage.GammaSpace != EGammaSpace::Linear;
		Texture->CompressionSettings = GetCompressionSettings(InUsage);
		FByteBulkData& BulkData = Texture->GetPlatformData()->Mips[0].BulkData;
		uint8* MipData = static_cast<uint8*>(BulkData.Lock(LOCK_READ_WRITE));
		const FImageView MipImage(MipData, InImage.SizeX, InImage.SizeY, 1, MipFormat, InImage.GammaSpace);
		check(MipImage.GetImageSizeBytes() <= BulkData.GetBulkDataSize());
		FImageCore::CopyImage(InImage, MipImage);
		BulkData.Unlock();
		Texture->UpdateResource();
		return Texture;
	}

	/**
	 * Whether InTexture, made by CreateOutputTexture, can take an image of InSize, InFormat and InGamma used as InUsage in
	 * place: the same size, pixel format and settings, one mip, and, when rendering, a GPU resource to write.
	 */
	bool CanWriteInPlace(TNotNull<UTexture2D*> InTexture, FIntPoint InSize, ERawImageFormat::Type InFormat, EGammaSpace InGamma, ETextureSynthesisOutputUsage InUsage)
	{
		ERawImageFormat::Type MipFormat = InFormat;
		const EPixelFormat PixelFormat = FImageCoreUtils::GetPixelFormatForRawImageFormat(InFormat, &MipFormat);
		const FTexturePlatformData* PlatformData = InTexture->GetPlatformData();
		if (!PlatformData || PlatformData->Mips.Num() != 1 || PlatformData->PixelFormat != PixelFormat || PlatformData->SizeX != InSize.X || PlatformData->SizeY != InSize.Y
			|| InTexture->SRGB != (InGamma != EGammaSpace::Linear) || InTexture->CompressionSettings != GetCompressionSettings(InUsage))
		{
			return false;
		}

		// Without rendering (-nullrhi) UpdateResource makes no resource, and the CPU mip is all the texture holds.
		const FTextureResource* Resource = InTexture->GetResource();
		if (FApp::CanEverRender() && (!Resource || !Resource->GetTexture2DResource()
			// UpdateTextureRegions skips these without calling the cleanup.
			|| InTexture->IsCurrentlyVirtualTextured() || InTexture->IsStreamable()))
		{
			return false;
		}
		return FImageView(nullptr, InSize.X, InSize.Y, 1, MipFormat, InGamma).GetImageSizeBytes() <= PlatformData->Mips[0].BulkData.GetBulkDataSize();
	}

	/**
	 * Writes InImage into the CPU mip of InTexture, which CanWriteInPlace accepted for it, and returns a copy for an upload
	 * when bInCopyForUpload (free it with FMemory::Free), else null. The GPU texture is not written.
	 */
	uint8* WriteCPUMip(TNotNull<UTexture2D*> InTexture, const FImage& InImage, bool bInCopyForUpload)
	{
		ERawImageFormat::Type MipFormat = InImage.Format;
		FImageCoreUtils::GetPixelFormatForRawImageFormat(InImage.Format, &MipFormat);
		FByteBulkData& BulkData = InTexture->GetPlatformData()->Mips[0].BulkData;
		const FImageView MipImage(static_cast<uint8*>(BulkData.Lock(LOCK_READ_WRITE)), InImage.SizeX, InImage.SizeY, 1, MipFormat, InImage.GammaSpace);
		FImageCore::CopyImage(InImage, MipImage);
		uint8* Upload = nullptr;
		if (bInCopyForUpload)
		{
			// The render thread uploads its own copy: the CPU mip may be written again before the upload runs.
			Upload = static_cast<uint8*>(FMemory::Malloc(MipImage.GetImageSizeBytes()));
			FMemory::Memcpy(Upload, MipImage.RawData, MipImage.GetImageSizeBytes());
		}
		BulkData.Unlock();
		return Upload;
	}

	/**
	 * Writes InImage into InTexture, made by CreateOutputTexture, if it has InImage's size and pixel format and InUsage's
	 * settings: the CPU mip, which stays what the texture shows, and the GPU texture by one region update, so materials
	 * that sample it need no update. Returns false, writing nothing, when InTexture must be made again.
	 */
	bool UpdateOutputTexture(TNotNull<UTexture2D*> InTexture, const FImage& InImage, ETextureSynthesisOutputUsage InUsage)
	{
		if (!CanWriteInPlace(InTexture, FIntPoint(InImage.SizeX, InImage.SizeY), InImage.Format, InImage.GammaSpace, InUsage))
		{
			return false;
		}

		uint8* Upload = WriteCPUMip(InTexture, InImage, /*bInCopyForUpload*/ FApp::CanEverRender());
		if (!Upload)
		{
			return true;
		}
		const int32 BytesPerPixel = GPixelFormats[InTexture->GetPlatformData()->PixelFormat].BlockBytes;
		const FUpdateTextureRegion2D* Region = new FUpdateTextureRegion2D(0, 0, 0, 0, InImage.SizeX, InImage.SizeY);
		InTexture->UpdateTextureRegions(0, 1, Region, InImage.SizeX * BytesPerPixel, BytesPerPixel, Upload,
			[](uint8* InData, const FUpdateTextureRegion2D* InRegions)
			{
				FMemory::Free(InData);
				delete InRegions;
			});
		return true;
	}

	/** "Albedo 2048x1024 BGRA8 sRGB, ...": the images of a result, CPU or GPU, for the log; DescribeMemory says which. */
	FString DescribeResult(const UE::TextureSynthesis::FTextureSynthesisResult& InResult)
	{
		FString Text = InResult.Images.IsEmpty() ? FString() : DescribeImages(InResult.Images);
		for (const TPair<FName, TSharedRef<const UE::TextureSynthesis::FTextureSynthesisGPUImage>>& Image : InResult.GPUImages)
		{
			Text += FString::Printf(TEXT("%s%s %s"), Text.IsEmpty() ? TEXT("") : TEXT(", "), *Image.Key.ToString(),
				*DescribeImage(Image.Value->GetSize().X, Image.Value->GetSize().Y, static_cast<uint8>(Image.Value->GetFormat()), static_cast<uint8>(Image.Value->GetGammaSpace())));
		}
		return Text.IsEmpty() ? FString(TEXT("no image")) : Text;
	}

	/** ", copied on the GPU" for a result with GPU images, for the end of a log line; empty otherwise. */
	const TCHAR* DescribeMemory(const UE::TextureSynthesis::FTextureSynthesisResult& InResult)
	{
		return InResult.GPUImages.IsEmpty() ? TEXT("") : TEXT(", copied on the GPU");
	}

	/** The usage of each output of InSettings' model with their options; Color for an output it does not describe. */
	TMap<FName, ETextureSynthesisOutputUsage> GetOutputUsages(const FCharacterTextureSynthesisModelSettings& InSettings)
	{
		TMap<FName, ETextureSynthesisOutputUsage> Usages;
		if (const UTextureSynthesisConfig* Config = InSettings.FindModel())
		{
			for (const FTextureSynthesisOutputInfo& Info : Config->GetOutputs(FConstStructView(InSettings.Options)))
			{
				Usages.Add(Info.Name, Info.Usage);
			}
		}
		return Usages;
	}

	/** Hashes what a request asks for, apart from the pixels: the inputs property and the bound outputs. */
	uint32 HashWiring(const FCharacterMaterialEditTextureSynthesisMapping& InMapping)
	{
		uint32 Hash = GetTypeHash(InMapping.InputsProperty);
		for (const FName Output : InMapping.GetBoundOutputs())
		{
			Hash = HashCombineFast(Hash, GetTypeHash(Output));
		}
		return Hash;
	}

	/** The bytes the source key of InInputs hashes before the model settings hash. */
	TArray<uint8> SerializeSourceKeyPrefix(FConstStructView InInputs, const FString& InHeadKey, const FString& InModelVersion)
	{
		// Binary property serialization, not raw memory (which hashes padding and pointers). Object references go as paths and names as
		// strings, so the keys of inputs without object references stay as stored.
		TArray<uint8> Bytes;
		FMemoryWriter MemoryWriter(Bytes);
		FObjectAndNameAsStringProxyArchive Writer(MemoryWriter, /*bInLoadIfFindFails*/ false);
		FString InputsStructPath = InInputs.GetScriptStruct()->GetPathName();
		Writer << InputsStructPath;
		InInputs.GetScriptStruct()->SerializeBin(Writer, const_cast<uint8*>(InInputs.GetMemory()));

		FString HeadKey = InHeadKey;
		FString ModelVersion = InModelVersion;
		Writer << HeadKey;
		Writer << ModelVersion;
		return Bytes;
	}

	/** The source key of the inputs whose SerializeSourceKeyPrefix is InPrefix, with the settings hash, as the tool stores it. */
	FString HashSourceKey(TConstArrayView<uint8> InPrefix, const FBlake3Hash& InSettingsHash)
	{
		FBlake3 Hasher;
		Hasher.Update(InPrefix.GetData(), InPrefix.Num());
		Hasher.Update(InSettingsHash.GetBytes(), sizeof(FBlake3Hash::ByteArray));
		return LexToString(Hasher.Finalize());
	}

	/**
	 * Runs the game-thread work a session waits for (the end of a load, its ticker) until InIsDone holds or InTimeoutSeconds
	 * pass, for a host that needs its result before it goes on. Returns whether InIsDone holds.
	 */
	bool PumpGameThreadUntil(TFunctionRef<bool()> InIsDone, double InTimeoutSeconds)
	{
		const double EndTime = FPlatformTime::Seconds() + InTimeoutSeconds;
		double LastTime = FPlatformTime::Seconds();
		while (!InIsDone())
		{
			const double Now = FPlatformTime::Seconds();
			if (Now >= EndTime)
			{
				return false;
			}
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			FTSTicker::GetCoreTicker().Tick(static_cast<float>(Now - LastTime));
			LastTime = Now;
			FPlatformProcess::SleepNoStats(0.001f);
		}
		return true;
	}

	/** Whether InState stores a texture of InModel for every output of InOutputs whose source key is one of InKeys. */
	bool AreStateTexturesCurrent(const FCharacterTextureSynthesisState& InState, const FSoftObjectPath& InModel, TConstArrayView<FName> InOutputs,
		TConstArrayView<FString> InKeys)
	{
		return !InOutputs.IsEmpty() && !InOutputs.ContainsByPredicate([&InState, &InModel, InKeys](FName InOutput)
		{
			const FCharacterTextureEntry* Entry = InState.FindBest(InModel, InOutput);
			return !Entry || Entry->SourceKey.IsEmpty() || !InKeys.Contains(Entry->SourceKey);
		});
	}
}

void UCharacterEditTextureSynthesisTool::Initialize(const FInitParams& InParams)
{
	CommittedState = InParams.InitialState;
	bSynthesize = InParams.bSynthesize;
	ToolName = InParams.ToolName;
	LogName = InParams.LogName;
	MaterialEditTool = InParams.MaterialEditTool;

	UCharacterMaterialEditTool* Tool = MaterialEditTool.Get();
	const UCharacterMaterialEditConfigSet* ConfigSet = Tool ? Tool->GetConfigSet() : nullptr;
	if (!IsValid(ConfigSet))
	{
		return;
	}

	// The config with the texture synthesis mapping holds the inputs. A second one would need a second texture per character.
	FName ConfigName;
	UCharacterMaterialEditTextureSynthesisMappings::Find(ConfigSet, ConfigName);
	if (ConfigName.IsNone())
	{
		UE_LOGF(LogCharacterEditTools, Verbose, "Texture synthesis tool '%ls': no material edit config holds a texture synthesis mapping; the tool stays inactive", GetLogName());
		return;
	}
	if (!Tool->HasParameterState(ConfigName))
	{
		UE_LOGF(LogCharacterEditTools, Verbose, "Texture synthesis tool '%ls': material edit config '%ls' holds the texture synthesis mapping but has no parameter state; the tool stays inactive",
			GetLogName(), *ConfigName.ToString());
		return;
	}
	InputsConfigName = ConfigName;

	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': initialized: inputs of config '%ls', %d stored texture(s), %lld PNG bytes, session %ls",
		GetLogName(), *InputsConfigName.ToString(), CommittedState.Textures.Num(), CommittedState.GetPayloadSize(),
		!bSynthesize ? TEXT("none, no synthesis (stored textures only)") : TEXT("texture synthesis of the appearance's model"));
	for (const FText& Error : ConfigSet->ValidateTextureSynthesis())
	{
		UE_LOGF(LogCharacterEditTools, Warning, "Texture synthesis tool '%ls': %ls: %ls", GetLogName(), *ConfigSet->GetPathName(), *Error.ToString());
	}

	Tool->OnChanged.AddUObject(this, &UCharacterEditTextureSynthesisTool::HandleMaterialEditChanged);
	Tool->OnCommitted.AddUObject(this, &UCharacterEditTextureSynthesisTool::HandleMaterialEditCommitted);
	Tool->OnParametersApplied.AddUObject(this, &UCharacterEditTextureSynthesisTool::HandleParametersApplied);

	UpdateActivation();
}

void UCharacterEditTextureSynthesisTool::Shutdown()
{
	FinishPendingStore();
	if (UCharacterMaterialEditTool* Tool = MaterialEditTool.Get())
	{
		Tool->OnChanged.RemoveAll(this);
		Tool->OnCommitted.RemoveAll(this);
		Tool->OnParametersApplied.RemoveAll(this);

		// The slots get the mappings' values or their own back.
		Tool->ClearExternalWrites(GetFName());
	}
	MaterialEditTool.Reset();
	bOwnsParameterBindings = false;
	ReleaseSession(/*bInShutdown*/ true);
	HeadMesh.Reset();
	ReleaseOutputTextures();
	Super::Shutdown();
}

void UCharacterEditTextureSynthesisTool::SetHeadMesh(USkeletalMesh* InHeadMesh, const FString& InHeadMeshKey)
{
	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': head mesh set to '%ls', head key %ls%ls", GetLogName(), *GetNameSafe(InHeadMesh),
		*UE::CharacterEditTextureSynthesisTool::Private::ShortKey(InHeadMeshKey), IsModelReady() ? (NeedsHeadMesh() ? TEXT("") : TEXT("; the model needs no head"))
			: TEXT("; passed to the session once its model is ready"));
	HeadMesh = InHeadMesh;
	HeadMeshKey = InHeadMeshKey;
	if (IsModelReady() && NeedsHeadMesh())
	{
		PassHeadMeshToSession(/*bInUpdate*/ false);
	}
	UpdateParameterBindingsOwnership();
	TGuardValue<ERefreshReason> ReasonGuard(RefreshReason, ERefreshReason::HeadSet);
	Refresh();
}

void UCharacterEditTextureSynthesisTool::UpdateHeadMesh(const FString& InHeadMeshKey)
{
	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': head mesh '%ls' changed shape, head key %ls -> %ls", GetLogName(), *GetNameSafe(HeadMesh.Get()),
		*UE::CharacterEditTextureSynthesisTool::Private::ShortKey(HeadMeshKey), *UE::CharacterEditTextureSynthesisTool::Private::ShortKey(InHeadMeshKey));
	HeadMeshKey = InHeadMeshKey;
	if (IsModelReady() && NeedsHeadMesh())
	{
		PassHeadMeshToSession(/*bInUpdate*/ true);
	}
	TGuardValue<ERefreshReason> ReasonGuard(RefreshReason, ERefreshReason::HeadChange);
	Refresh();
}

const FCharacterTextureSynthesisState& UCharacterEditTextureSynthesisTool::GetCommittedState() const
{
	return CommittedState;
}

void UCharacterEditTextureSynthesisTool::SetCommittedState(const FCharacterTextureSynthesisState& InState)
{
	CommittedState = InState;
	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': stored textures re-seeded by the host: %d texture(s), %lld PNG bytes", GetLogName(), CommittedState.Textures.Num(),
		CommittedState.GetPayloadSize());
	if (IsActive())
	{
		ShowStoredTexture(TEXT("re-seed"));
		TGuardValue<ERefreshReason> ReasonGuard(RefreshReason, ERefreshReason::ReSeed);
		Refresh();
	}
	NotifyChanged();
}

bool UCharacterEditTextureSynthesisTool::IsActive() const
{
	return bActive;
}

bool UCharacterEditTextureSynthesisTool::IsModelReady() const
{
	return Session.IsValid() && bModelLoaded && Session->IsReady();
}

bool UCharacterEditTextureSynthesisTool::OwnsParameterBindings() const
{
	return bOwnsParameterBindings;
}

bool UCharacterEditTextureSynthesisTool::IsRequestInFlight() const
{
	return !InFlightKey.IsEmpty();
}

const FText& UCharacterEditTextureSynthesisTool::GetModelError() const
{
	return ModelError;
}

TSharedPtr<UE::TextureSynthesis::FTextureSynthesisSession> UCharacterEditTextureSynthesisTool::GetSession() const
{
	return Session;
}

FName UCharacterEditTextureSynthesisTool::GetInputsProperty() const
{
	return bActive ? ActiveMapping.InputsProperty : NAME_None;
}

TArray<FName> UCharacterEditTextureSynthesisTool::GetOutputs() const
{
	return bActive ? ActiveMapping.GetBoundOutputs() : TArray<FName>();
}

UTexture2D* UCharacterEditTextureSynthesisTool::GetTexture(FName InOutput) const
{
	if (InOutput.IsNone())
	{
		const TArray<FName> Outputs = GetOutputs();
		if (Outputs.IsEmpty())
		{
			return nullptr;
		}
		InOutput = Outputs[0];
	}
	return DisplayTextures.FindRef(InOutput);
}

uint32 UCharacterEditTextureSynthesisTool::GetDisplayRevision() const
{
	return DisplayRevision;
}

bool UCharacterEditTextureSynthesisTool::IsStoredTextureStale(FName InOutput) const
{
	// The appearance's settings are edited in place and reach the session only with the next material edit change, but
	// the stored texture is stale as soon as they change.
	const FCharacterTextureSynthesisSetup Setup = FindActiveSetup();
	FInstancedStruct StateStorage;
	const UE::CharacterEditTextureSynthesisTool::FSourceKeys Keys = MakeSourceKeys(ReadInputs(/*bInCommitted*/ true, StateStorage),
		Setup.ModelSettings ? *Setup.ModelSettings : ActiveModelSettings);
	if (Keys.IsEmpty())
	{
		return false;
	}

	// A missing texture is as stale as an outdated one: both have to be made.
	const TArray<FName> Outputs = InOutput.IsNone() ? GetOutputs() : TArray<FName>({ InOutput });
	return Outputs.ContainsByPredicate([this, &Keys](FName InEachOutput)
	{
		const FCharacterTextureEntry* Entry = CommittedState.FindBest(ActiveModel, InEachOutput);
		return !Entry || !Keys.Matches(Entry->SourceKey);
	});
}

FString UCharacterEditTextureSynthesisTool::MakeSourceKey(FConstStructView InInputs) const
{
	return MakeSourceKeys(InInputs).Current;
}

UE::CharacterEditTextureSynthesisTool::FSourceKeys UCharacterEditTextureSynthesisTool::MakeSourceKeys(FConstStructView InInputs) const
{
	return MakeSourceKeys(InInputs, ActiveModelSettings);
}

UE::CharacterEditTextureSynthesisTool::FSourceKeys UCharacterEditTextureSynthesisTool::MakeSourceKeys(FConstStructView InInputs,
	const FCharacterTextureSynthesisModelSettings& InModelSettings) const
{
	UE::CharacterEditTextureSynthesisTool::FSourceKeys Keys;
	if (!bActive || !InInputs.IsValid() || !IsModelReady())
	{
		return Keys;
	}

	// A model that needs no head makes the same textures for every head.
	const FString HeadKey = NeedsHeadMesh() ? HeadMeshKey : FString();
	const FString ModelVersion = Session->GetModelVersion();
	const TArray<uint8> Prefix = UE::CharacterEditTextureSynthesisTool::Private::SerializeSourceKeyPrefix(InInputs, HeadKey, ModelVersion);
	Keys.Current = UE::CharacterEditTextureSynthesisTool::Private::HashSourceKey(Prefix, InModelSettings.HashSynthesisInputs());
	return Keys;
}

bool UCharacterEditTextureSynthesisTool::AreStoredTexturesCurrent(const UE::CharacterEditTextureSynthesisTool::FSourceKeys& InKeys, TOptional<ECharacterTextureOrigin> InOrigin) const
{
	const TArray<FName> Outputs = GetOutputs();
	return !InKeys.IsEmpty() && !Outputs.IsEmpty() && !Outputs.ContainsByPredicate([this, &InKeys, InOrigin](FName InOutput)
	{
		const FCharacterTextureEntry* Entry = InOrigin ? CommittedState.Find(ActiveModel, InOutput, *InOrigin) : CommittedState.FindBest(ActiveModel, InOutput);
		return !Entry || !InKeys.Matches(Entry->SourceKey);
	});
}

bool UCharacterEditTextureSynthesisTool::NeedsHeadMesh() const
{
	return !Session || Session->RequiresHeadMesh();
}

bool UCharacterEditTextureSynthesisTool::HasHeadForRequests() const
{
	return HeadMesh.IsValid() || !NeedsHeadMesh();
}

void UCharacterEditTextureSynthesisTool::ReconcileAfterUndo()
{
	// The material edit tool may have shown the restored stored texture already; the key decides, so this is cheap.
	UpdateActivation();
	if (IsActive())
	{
		DisplayKey.Reset();
		TGuardValue<ERefreshReason> ReasonGuard(RefreshReason, ERefreshReason::UndoRedo);
		Refresh();
	}
}

const TCHAR* UCharacterEditTextureSynthesisTool::RefreshReasonToString(ERefreshReason InReason)
{
	switch (InReason)
	{
	case ERefreshReason::Edit:
		return TEXT("edit");
	case ERefreshReason::HeadSet:
		return TEXT("head set");
	case ERefreshReason::HeadChange:
		return TEXT("head change");
	case ERefreshReason::ReSeed:
		return TEXT("re-seed");
	case ERefreshReason::UndoRedo:
		return TEXT("undo/redo");
	case ERefreshReason::ModelReady:
		return TEXT("model ready");
	case ERefreshReason::Commit:
		return TEXT("commit");
	case ERefreshReason::BindingsChange:
		return TEXT("bindings change");
	default:
		return TEXT("unknown");
	}
}

const TCHAR* UCharacterEditTextureSynthesisTool::GetLogName() const
{
	return LogName.IsEmpty() ? TEXT("unnamed") : *LogName;
}

void UCharacterEditTextureSynthesisTool::HandleMaterialEditChanged(FConstStructView InPayload)
{
	if (const FCharacterMaterialEditChange* Change = InPayload.GetPtr<const FCharacterMaterialEditChange>())
	{
		if (Change->ConfigName != InputsConfigName && Change->AppearanceName.IsNone())
		{
			return;
		}
	}

	UpdateActivation();
	{
		TGuardValue<ERefreshReason> ReasonGuard(RefreshReason, ERefreshReason::Edit);
		Refresh();
	}

	// With no texture shown there is nothing to wait for, so the bindings follow the edit.
	if (!DisplayInputs.IsValid() && bOwnsParameterBindings)
	{
		PublishWrites();
	}
}

void UCharacterEditTextureSynthesisTool::HandleMaterialEditCommitted(FConstStructView InPayload)
{
#if WITH_EDITOR
	// Undo and redo restore the stored texture with the inputs (ReconcileAfterUndo).
	if (GIsTransacting)
	{
		return;
	}
#endif
	if (!IsActive() || !IsModelReady() || !HasHeadForRequests())
	{
		return;
	}

	const FCharacterMaterialEditChange* Change = InPayload.GetPtr<const FCharacterMaterialEditChange>();
	if (Change && Change->ConfigName != InputsConfigName && Change->AppearanceName.IsNone())
	{
		return;
	}

	// A result arriving while this commit notifies is baked by the commit itself.
	TGuardValue<bool> CommitGuard(bInMaterialEditParameterCommit, Change && Change->ConfigName == InputsConfigName);

	FInstancedStruct StateStorage;
	const UE::CharacterEditTextureSynthesisTool::FSourceKeys Keys = MakeSourceKeys(ReadInputs(/*bInCommitted*/ true, StateStorage));
	if (Keys.IsEmpty() || AreStoredTexturesCurrent(Keys, ECharacterTextureOrigin::Synthesized))
	{
		return;
	}

	// Recorded in the commit's transaction even while the texture is pending, so storing it later lands in the same undo step.
#if WITH_EDITOR
	Modify();
	CommitTransactionId = GUndo ? GUndo->GetContext().TransactionId : FGuid();
#endif
	if (Keys.Current == LatestImageKey)
	{
		StoreResult(LatestResult, Keys.Current, FConstStructView(LatestInputs));
	}
	else
	{
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': commit of inputs %ls; the texture is stored when its result arrives", GetLogName(),
			*UE::CharacterEditTextureSynthesisTool::Private::ShortKey(Keys.Current));
		TGuardValue<ERefreshReason> ReasonGuard(RefreshReason, ERefreshReason::Commit);
		Refresh();
	}
}

void UCharacterEditTextureSynthesisTool::HandleParametersApplied(TConstArrayView<FCharacterMaterialEditTarget> InTargets)
{
	// An appearance switch may have changed the bindings. Becoming active shows the stored texture, which hands its writes
	// over already; otherwise they are handed over again, for the targets the rebuild may have changed.
	const uint32 PreviousRevision = DisplayRevision;
	UpdateActivation();
	if (DisplayRevision == PreviousRevision)
	{
		const FString Written = PublishWrites();
		UE_LOGF(LogCharacterEditTools, Verbose, "Texture synthesis tool '%ls': the rebuilt slot materials get the shown texture again: %ls", GetLogName(), *Written);
	}
}

FCharacterTextureSynthesisSetup UCharacterEditTextureSynthesisTool::FindActiveSetup() const
{
	const UCharacterMaterialEditTool* Tool = MaterialEditTool.Get();
	if (!Tool || InputsConfigName.IsNone())
	{
		return FCharacterTextureSynthesisSetup();
	}

	return UCharacterMaterialEditTextureSynthesisMappings::FindSetup(Tool->GetConfigSet(), Tool->GetActiveAppearance());
}

void UCharacterEditTextureSynthesisTool::UpdateActivation()
{
	ON_SCOPE_EXIT
	{
		UpdateParameterBindingsOwnership();
	};

	// The model and its options decide the pixels: while they hash the same the session stays, even across appearances.
	// The mapping entry only changes what is requested and where it is written, so it may ask for new outputs.
	const FCharacterTextureSynthesisSetup Setup = FindActiveSetup();
	const FBlake3Hash ModelSettingsHash = Setup.IsValid() ? Setup.ModelSettings->HashSynthesisInputs() : FBlake3Hash();
	const uint32 WiringHash = Setup.IsValid() ? UE::CharacterEditTextureSynthesisTool::Private::HashWiring(*Setup.Mapping) : 0;
	if (Setup.IsValid() == bActive && (!bActive || ModelSettingsHash == ActiveModelSettingsHash))
	{
		if (bActive)
		{
			UpdateActiveMapping(*Setup.Mapping);
		}
		if (bActive && WiringHash != ActiveWiringHash)
		{
			ActiveWiringHash = WiringHash;
			UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': the bindings or the inputs property changed (inputs '%ls', outputs %ls): stored textures shown again, "
				"missing ones requested", GetLogName(), *ActiveMapping.InputsProperty.ToString(), *FString::JoinBy(ActiveMapping.GetBoundOutputs(), TEXT(", "), UE_PROJECTION_MEMBER(FName, ToString)));
			// Source keys don't name the outputs, so a kept or running result of the old outputs is dropped and the new ones requested.
			ShownRequestId = LatestRequestId;
			InFlightKey.Reset();
			LatestResult = UE::TextureSynthesis::FTextureSynthesisResult();
			LatestImageKey.Reset();
			LatestInputs.Reset();
			ShowStoredTexture(TEXT("bindings changed"));
			TGuardValue<ERefreshReason> ReasonGuard(RefreshReason, ERefreshReason::BindingsChange);
			Refresh();
		}
		return;
	}

	const bool bWasActive = IsActive();
	const UCharacterMaterialEditTool* Tool = MaterialEditTool.Get();
	const FName AppearanceName = Tool ? Tool->GetActiveAppearance() : NAME_None;
	if (!Setup.IsValid())
	{
		// Leaving texture synthesis: nothing it loaded is kept, and the next appearance's materials are left alone.
		UE_CLOGF(bWasActive, LogCharacterEditTools, Log, "Texture synthesis tool '%ls': appearance '%ls' has no texture synthesis: inactive, session %ls, texture no longer shown",
			GetLogName(), *AppearanceName.ToString(), Session ? TEXT("released") : TEXT("none"));
		ReleaseSession();
		ReleaseOutputTextures();
		PublishWrites();
		return;
	}

	// The session serves one model: another model gets a session of its own, and the textures of the new one are shown.
	const FSoftObjectPath Model = Setup.ModelSettings->Model.ToSoftObjectPath();
	const bool bModelChanged = bWasActive && Model != ActiveModel;
	if (bModelChanged)
	{
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': appearance '%ls' uses the model %ls instead of %ls: session %ls", GetLogName(), *AppearanceName.ToString(),
			*Model.ToString(), *ActiveModel.ToString(), Session ? TEXT("released, a new one is created") : TEXT("none"));
		ReleaseSession();
		ResetDisplay();
	}

	ActiveModelSettings = *Setup.ModelSettings;
	UpdateActiveMapping(*Setup.Mapping);
	bActive = true;
	ActiveModelSettingsHash = ModelSettingsHash;
	ActiveModel = Model;
	ActiveWiringHash = WiringHash;
	const bool bHadSession = Session.IsValid();
	if (!Session && bSynthesize)
	{
		Session = UE::TextureSynthesis::FTextureSynthesisSession::Create(LogName);
	}
	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': appearance '%ls' %ls texture synthesis (model %ls, inputs '%ls', outputs %ls): active, session %ls",
		GetLogName(), *AppearanceName.ToString(), bWasActive && !bModelChanged ? TEXT("changed its") : TEXT("uses"), *Model.ToString(),
		*ActiveMapping.InputsProperty.ToString(), *FString::JoinBy(ActiveMapping.GetBoundOutputs(), TEXT(", "), UE_PROJECTION_MEMBER(FName, ToString)),
		Session ? (bHadSession ? TEXT("kept and loaded again") : TEXT("created")) : TEXT("none, no synthesis"));

	// Shows the stored texture at once, before the load starts. Whether it is current is known only once the model is ready.
	if (!bWasActive || bModelChanged)
	{
		ShowStoredTexture(bModelChanged ? TEXT("model change") : TEXT("activation"));
	}

	if (Session)
	{
		// Results of the old settings would carry their keys, so they are dropped rather than shown.
		const uint32 ThisInitializationId = ++InitializationId;
		ShownRequestId = ++LatestRequestId;
		InFlightKey.Reset();
		bModelLoaded = false;
		ModelError = FText::GetEmpty();

		// The model asset must be loaded to hash the settings, so the session loads the model after it, which then counts as an edit.
		if (ActiveModelSettings.IsModelLoadPending())
		{
			bWaitingForModel = true;
			UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': the session loads the model once its asset %ls has loaded", GetLogName(), *Model.ToString());
			TWeakObjectPtr<UCharacterEditTextureSynthesisTool> WeakThis(this);
			ActiveModelSettings.LoadModelAsync([WeakThis, ThisInitializationId](const UTextureSynthesisConfig* InModel)
			{
				UCharacterEditTextureSynthesisTool* This = WeakThis.Get();
				if (!This || !This->bWaitingForModel || This->InitializationId != ThisInitializationId)
				{
					return;
				}
				UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': the model %ls %ls", This->GetLogName(), *This->ActiveModel.ToString(),
					InModel ? TEXT("has loaded: the session loads its model") : TEXT("did not load"));
				This->bWaitingForModel = false;
				This->ActiveModelSettingsHash = FBlake3Hash();
				This->ShowStoredTexture(TEXT("model loaded"));
				This->UpdateActivation();
			});
			return;
		}
		bWaitingForModel = false;
		StartModelLoad(ThisInitializationId);
	}
}

void UCharacterEditTextureSynthesisTool::StartModelLoad(uint32 InInitializationId)
{
	// No fallback: settings whose asset is not set or did not load fail the session, which keeps no model of earlier settings.
	FString Error;
	const UTextureSynthesisConfig* Config = ActiveModelSettings.FindModel(Error);
	if (!Config)
	{
		Session->ReleaseModel(FText::FromString(Error));
		HandleModelLoaded(InInitializationId, FText::FromString(Error));
		return;
	}

	TWeakObjectPtr<UCharacterEditTextureSynthesisTool> WeakThis(this);
	Session->StartLoadAsync(Config, FConstStructView(ActiveModelSettings.Options)).Next([WeakThis, InInitializationId](FText InError)
	{
		UE::CharacterEditTextureSynthesisTool::Private::RunOnGameThread([WeakThis, InInitializationId, Error = MoveTemp(InError)]() mutable
		{
			if (UCharacterEditTextureSynthesisTool* This = WeakThis.Get())
			{
				This->HandleModelLoaded(InInitializationId, MoveTemp(Error));
			}
		});
	});
}

void UCharacterEditTextureSynthesisTool::PassHeadMeshToSession(bool bInUpdate)
{
	USkeletalMesh* Mesh = HeadMesh.Get();
	if (!Session)
	{
		return;
	}
	if (!Mesh)
	{
		Session->ResetHeadMesh(TEXT("no head mesh is set"));
		return;
	}

	// Copied now: the sculpt tool rewrites the imported model in place on later ticks.
	UE::TextureSynthesis::FHeadMesh Head;
	FString Error;
#if WITH_EDITOR
	const bool bHeadMeshRead = UE::TextureSynthesis::MakeHeadMeshFromSkeletalMesh(Mesh, NAME_None, Head, Error);
#else
	// Builds without the editor have no imported model, so the head comes from the render data.
	const bool bHeadMeshRead = UE::TextureSynthesis::MakeHeadMeshFromRenderData(Mesh, NAME_None, Head, Error);
#endif
	if (!bHeadMeshRead)
	{
		UE_LOGF(LogCharacterEditTools, Warning, "Texture synthesis tool '%ls': cannot read the head of '%ls': %ls", GetLogName(), *Mesh->GetName(), *Error);
		Session->ResetHeadMesh(Error);
		return;
	}
	if (bInUpdate)
	{
		Session->UpdateHeadMesh(MoveTemp(Head), Mesh->GetName());
	}
	else
	{
		Session->SetHeadMesh(MoveTemp(Head), Mesh->GetName());
	}
}

void UCharacterEditTextureSynthesisTool::UpdateActiveMapping(const FCharacterMaterialEditTextureSynthesisMapping& InMapping)
{
	if (ActiveMapping == InMapping)
	{
		return;
	}

	// A binding may have moved to other slots or parameters; what the old one wrote goes back to the mappings' values.
	ActiveMapping = InMapping;
	const FString Written = PublishWrites();
	UE_CLOGF(bActive, LogCharacterEditTools, Log, "Texture synthesis tool '%ls': the mapping entry changed: writes %ls", GetLogName(), *Written);
}

void UCharacterEditTextureSynthesisTool::ShutdownSession()
{
	bSynthesize = false;
	ReleaseSession(/*bInShutdown*/ true);
	UpdateParameterBindingsOwnership();
}

void UCharacterEditTextureSynthesisTool::ReleaseSession(bool bInShutdown)
{
	// A commit's store waits for its readback, which the new initialization would drop.
	FinishPendingStore();
	++InitializationId;
	ShownRequestId = ++LatestRequestId;
	InFlightKey.Reset();
	bModelLoaded = false;
	ModelError = FText::GetEmpty();
	ActiveModelSettings = FCharacterTextureSynthesisModelSettings();
	ActiveMapping = FCharacterMaterialEditTextureSynthesisMapping();
	bActive = false;
	ActiveModelSettingsHash = FBlake3Hash();
	ActiveModel.Reset();
	ActiveWiringHash = 0;
	bWaitingForModel = false;
	LatestResult = UE::TextureSynthesis::FTextureSynthesisResult();
	LatestImageKey.Reset();
	LatestInputs.Reset();

	if (Session)
	{
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': session released%ls; results in flight are dropped", GetLogName(),
			bInShutdown ? TEXT(" after its work ended") : TEXT(""));
		Session->ResetHeadMesh(TEXT("no head mesh is set"));
		if (bInShutdown)
		{
			Session->Shutdown();
		}
		Session.Reset();
	}
}

void UCharacterEditTextureSynthesisTool::HandleModelLoaded(uint32 InInitializationId, FText InError)
{
	if (InInitializationId != InitializationId || !Session)
	{
		UE_LOGF(LogCharacterEditTools, Verbose, "Texture synthesis tool '%ls': load %u of the session ended after a newer one or a release; dropped", GetLogName(),
			InInitializationId);
		return;
	}

	if (!InError.IsEmpty())
	{
		ModelError = InError;
		UE_LOGF(LogCharacterEditTools, Warning, "Texture synthesis tool '%ls': the texture synthesis model failed to load, so the stored textures stay as they are: %ls",
			GetLogName(), *InError.ToString());
		UpdateParameterBindingsOwnership();
		return;
	}

	bModelLoaded = true;
	const bool bNeedsHead = NeedsHeadMesh();
	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': model ready (model %ls), load %u%ls", GetLogName(), *Session->GetModelVersion(),
		InInitializationId, !bNeedsHead ? TEXT("; the model needs no head") : (HeadMesh.IsValid() ? TEXT("; head mesh passed on") : TEXT("; no head mesh yet")));
	if (bNeedsHead && HeadMesh.IsValid())
	{
		PassHeadMeshToSession(/*bInUpdate*/ false);
	}

	// Runs what was edited while loading, or regenerates a stored texture that turned out stale.
	TGuardValue<ERefreshReason> ReasonGuard(RefreshReason, ERefreshReason::ModelReady);
	Refresh();
}

void UCharacterEditTextureSynthesisTool::Refresh()
{
	if (!IsActive())
	{
		return;
	}

	FInstancedStruct StateStorage;
	const FConstStructView Inputs = ReadInputs(/*bInCommitted*/ false, StateStorage);
	if (!IsModelReady() || !Inputs.IsValid() || !HasHeadForRequests())
	{
		// Edits before the model or the head is ready keep the stored texture; the readiness handler and SetHeadMesh run the latest inputs.
		if (DisplayTextures.IsEmpty())
		{
			ShowStoredTexture(TEXT("nothing shown yet"));
		}
		return;
	}

	const UE::CharacterEditTextureSynthesisTool::FSourceKeys Keys = MakeSourceKeys(Inputs);
	if (Keys.Matches(DisplayKey))
	{
		// Back to what is shown: a request in flight for other inputs must not replace it.
		ShownRequestId = LatestRequestId;
		InFlightKey.Reset();
		return;
	}

	// What is shown matches the inputs, so a result in flight for other inputs must not replace it or count as in flight.
	if (AreStoredTexturesCurrent(Keys))
	{
		ShownRequestId = LatestRequestId;
		InFlightKey.Reset();
		ShowStoredTexture(RefreshReason == ERefreshReason::UndoRedo ? TEXT("undo/redo restored it, no synthesis") : TEXT("it matches the inputs, no synthesis"));
		if (DisplayTextures.Num() == GetOutputs().Num())
		{
			return;
		}
		// A stored texture that could not be decoded was dropped, so the texture is made again.
	}

	if (Keys.Current == LatestImageKey)
	{
		ShownRequestId = LatestRequestId;
		InFlightKey.Reset();
		const FString Written = ShowResult(LatestResult, Keys.Current, FConstStructView(LatestInputs));
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': kept result shown again (%ls): %ls, inputs %ls, written to %ls%ls", GetLogName(), RefreshReasonToString(RefreshReason),
			*UE::CharacterEditTextureSynthesisTool::Private::DescribeResult(LatestResult), *UE::CharacterEditTextureSynthesisTool::Private::ShortKey(Keys.Current), *Written,
			UE::CharacterEditTextureSynthesisTool::Private::DescribeMemory(LatestResult));
		return;
	}

	if (Keys.Current != InFlightKey)
	{
		RequestTexture(Inputs, Keys.Current, UE::TextureSynthesis::ETextureSynthesisOutputMemory::GPUWhenAvailable);
	}
}

void UCharacterEditTextureSynthesisTool::RequestTexture(FConstStructView InInputs, const FString& InSourceKey, UE::TextureSynthesis::ETextureSynthesisOutputMemory InMemory)
{
	using namespace UE::CharacterEditTextureSynthesisTool::Private;

	// Older requests keep running in the session; their results are shown when they arrive before a newer one.
	const uint64 RequestId = ++LatestRequestId;
	const TArray<FName> Outputs = GetOutputs();
	if (InFlightKey.IsEmpty())
	{
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': request %llu sent (%ls): %ls, inputs %ls, head key %ls", GetLogName(), RequestId, RefreshReasonToString(RefreshReason),
			*FString::JoinBy(Outputs, TEXT(", "), UE_PROJECTION_MEMBER(FName, ToString)), *ShortKey(InSourceKey), NeedsHeadMesh() ? *ShortKey(HeadMeshKey) : TEXT("none (the model needs no head)"));
	}
	else
	{
		// Every move of a drag sends one.
		UE_LOGF(LogCharacterEditTools, Verbose, "Texture synthesis tool '%ls': request %llu sent (%ls) while an older one runs: %ls, inputs %ls", GetLogName(), RequestId,
			RefreshReasonToString(RefreshReason), *FString::JoinBy(Outputs, TEXT(", "), UE_PROJECTION_MEMBER(FName, ToString)), *ShortKey(InSourceKey));
	}
	InFlightKey = InSourceKey;
#if WITH_DEV_AUTOMATION_TESTS
	RequestStartSecondsForTests.Add(RequestId, FPlatformTime::Seconds());
#endif

	TWeakObjectPtr<UCharacterEditTextureSynthesisTool> WeakThis(this);
	const UE::TextureSynthesis::ETextureSynthesisOutputMemory Memory = CVarGPUResults.GetValueOnGameThread() ? InMemory : UE::TextureSynthesis::ETextureSynthesisOutputMemory::CPU;
	// The result's textures are shown with the inputs of its request, not the latest ones, so the bindings match them.
	Session->StartTextureSynthesisRequestAsync(InInputs, Outputs, Memory).Next(
		[WeakThis, RequestId, SourceKey = InSourceKey, Inputs = CopyInputs(InInputs)](UE::TextureSynthesis::FTextureSynthesisResult InResult) mutable
		{
			RunOnGameThread(
				[WeakThis, RequestId, SourceKey = MoveTemp(SourceKey), Inputs = MoveTemp(Inputs), Result = MoveTemp(InResult)]() mutable
				{
					if (UCharacterEditTextureSynthesisTool* This = WeakThis.Get())
					{
						This->HandleResult(RequestId, MoveTemp(SourceKey), MoveTemp(Inputs), MoveTemp(Result));
					}
				});
		});
}

void UCharacterEditTextureSynthesisTool::HandleResult(uint64 InRequestId, FString InSourceKey, FInstancedStruct InInputs, UE::TextureSynthesis::FTextureSynthesisResult InResult)
{
	using namespace UE::CharacterEditTextureSynthesisTool::Private;

	const bool bLatest = InRequestId == LatestRequestId;
	if (bLatest)
	{
		InFlightKey.Reset();
	}

	// A result older than what is shown never replaces it; results of earlier initializations are older than it too.
	if (InRequestId <= ShownRequestId)
	{
		if (InResult.IsValid())
		{
			UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': result %llu dropped: something newer is shown (request %llu or a texture that matches the inputs)",
				GetLogName(), InRequestId, ShownRequestId);
		}
		else
		{
			UE_LOGF(LogCharacterEditTools, Verbose, "Texture synthesis tool '%ls': result %llu dropped: something newer is shown; it had failed: %ls", GetLogName(), InRequestId,
				*InResult.Error.ToString());
		}
		return;
	}

	if (!InResult.IsValid())
	{
		if (bLatest)
		{
			UE_LOGF(LogCharacterEditTools, Warning, "Texture synthesis tool '%ls': the texture synthesis session made no texture for request %llu: %ls", GetLogName(), InRequestId,
				*InResult.Error.ToString());

			// No texture comes for these inputs, so the bindings take them without one rather than keep the edit from showing.
			if (bOwnsParameterBindings)
			{
				DisplayInputs = MoveTemp(InInputs);
				PublishWrites();
			}
		}
		else
		{
			// An older request of a drag that the session replaced before it ran.
			UE_LOGF(LogCharacterEditTools, Verbose, "Texture synthesis tool '%ls': result %llu dropped, a newer request runs: %ls", GetLogName(), InRequestId, *InResult.Error.ToString());
		}
		return;
	}

	ShownRequestId = InRequestId;
	if (!bLatest)
	{
		// A drag: shown, as it is newer than what is shown, but neither kept nor stored; only the latest request's result is.
		// Its GPU images go with InResult once the copies are enqueued.
		const FString Written = ShowResultTimed(InRequestId, InResult, InSourceKey, FConstStructView(InInputs));
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': result %llu shown while request %llu runs: %ls, inputs %ls, written to %ls%ls", GetLogName(), InRequestId,
			LatestRequestId, *DescribeResult(InResult), *ShortKey(InSourceKey), *Written, DescribeMemory(InResult));

		// A result for the committed inputs is still the stored texture they lack: the newer request is for other inputs and will not store it.
		FInstancedStruct DragStateStorage;
		const UE::CharacterEditTextureSynthesisTool::FSourceKeys DragCommittedKeys = MakeSourceKeys(ReadInputs(/*bInCommitted*/ true, DragStateStorage));
		if (InSourceKey == DragCommittedKeys.Current && !AreStoredTexturesCurrent(DragCommittedKeys, ECharacterTextureOrigin::Synthesized))
		{
			StoreResult(InResult, InSourceKey, FConstStructView(InInputs));
		}
		return;
	}

	LatestResult = MoveTemp(InResult);
	LatestImageKey = InSourceKey;
	LatestInputs = MoveTemp(InInputs);
	const FString Written = ShowResultTimed(InRequestId, LatestResult, InSourceKey, FConstStructView(LatestInputs));
	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': result %llu applied: %ls, inputs %ls, written to %ls%ls", GetLogName(), InRequestId, *DescribeResult(LatestResult),
		*ShortKey(InSourceKey), *Written, DescribeMemory(LatestResult));

	// A result for the committed inputs is the stored texture they lack (after an earlier commit, or when the stored one was stale).
	FInstancedStruct StateStorage;
	const UE::CharacterEditTextureSynthesisTool::FSourceKeys CommittedKeys = MakeSourceKeys(ReadInputs(/*bInCommitted*/ true, StateStorage));
	if (InSourceKey != CommittedKeys.Current)
	{
		return;
	}

	if (!AreStoredTexturesCurrent(CommittedKeys, ECharacterTextureOrigin::Synthesized))
	{
		// Recorded only in the commit's own transaction while it is open; later results are stored outside the undo history.
#if WITH_EDITOR
		if (GUndo && !GIsTransacting && CommitTransactionId.IsValid() && GUndo->GetContext().TransactionId == CommitTransactionId)
		{
			Modify();
		}
#endif
		StoreResult(LatestResult, InSourceKey, FConstStructView(LatestInputs));
	}

	// A baked preview shows the materials as baked before the result arrived; a committed edit would have rebaked it.
	RebakeMaterialEditPreview();
}

void UCharacterEditTextureSynthesisTool::StoreResult(const UE::TextureSynthesis::FTextureSynthesisResult& InResult, const FString& InSourceKey, FConstStructView InInputs)
{
	using namespace UE::CharacterEditTextureSynthesisTool::Private;

	if (InResult.HasCPUImages())
	{
		StoreSynthesized(InResult.Images, InSourceKey, InInputs);
		NotifyCommitted();
		return;
	}

	// The PNG needs the pixels on the CPU: the GPU images are read back now, once, and stored as a late result is.
	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': the texture of inputs %ls is stored once it is read back from the GPU (%ls)", GetLogName(), *ShortKey(InSourceKey),
		*DescribeResult(InResult));
	PendingStoreResult = InResult;
	PendingStoreKey = InSourceKey;
	PendingStoreInputs = CopyInputs(InInputs);
	const double StartSeconds = FPlatformTime::Seconds();
	TWeakObjectPtr<UCharacterEditTextureSynthesisTool> WeakThis(this);
	const uint32 ReadBackInitializationId = InitializationId;
	InResult.ReadBackAsync().Next([WeakThis, ReadBackInitializationId, StartSeconds, SourceKey = InSourceKey](UE::TextureSynthesis::FTextureSynthesisResult InReadBack) mutable
	{
		RunOnGameThread([WeakThis, ReadBackInitializationId, StartSeconds, SourceKey = MoveTemp(SourceKey), ReadBack = MoveTemp(InReadBack)]() mutable
		{
			// FinishPendingStore takes the pending store before its readback completes this one.
			UCharacterEditTextureSynthesisTool* This = WeakThis.Get();
			if (This && This->InitializationId == ReadBackInitializationId && This->PendingStoreKey == SourceKey)
			{
				FInstancedStruct Inputs = MoveTemp(This->PendingStoreInputs);
				This->PendingStoreResult = UE::TextureSynthesis::FTextureSynthesisResult();
				This->PendingStoreKey.Reset();
				This->HandleReadBack(MoveTemp(SourceKey), MoveTemp(Inputs), MoveTemp(ReadBack), FPlatformTime::Seconds() - StartSeconds, /*bInReleasing*/ false);
			}
		});
	});
}

void UCharacterEditTextureSynthesisTool::FinishPendingStore()
{
	if (PendingStoreKey.IsEmpty())
	{
		return;
	}
	const UE::TextureSynthesis::FTextureSynthesisResult Pending = MoveTemp(PendingStoreResult);
	FString SourceKey = MoveTemp(PendingStoreKey);
	FInstancedStruct Inputs = MoveTemp(PendingStoreInputs);
	PendingStoreResult = UE::TextureSynthesis::FTextureSynthesisResult();
	PendingStoreKey.Reset();
	PendingStoreInputs.Reset();

	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': the session is released while the texture of inputs %ls is read back: read back now to store it",
		GetLogName(), *UE::CharacterEditTextureSynthesisTool::Private::ShortKey(SourceKey));
	const double StartSeconds = FPlatformTime::Seconds();
	UE::TextureSynthesis::FTextureSynthesisResult ReadBack = Pending.ReadBackNow();
	HandleReadBack(MoveTemp(SourceKey), MoveTemp(Inputs), MoveTemp(ReadBack), FPlatformTime::Seconds() - StartSeconds, /*bInReleasing*/ true);
}

void UCharacterEditTextureSynthesisTool::HandleReadBack(FString InSourceKey, FInstancedStruct InInputs, UE::TextureSynthesis::FTextureSynthesisResult InReadBack,
	double InReadBackSeconds, bool bInReleasing)
{
	using namespace UE::CharacterEditTextureSynthesisTool::Private;

	if (!InReadBack.IsValid() || !InReadBack.HasCPUImages())
	{
		UE_LOGF(LogCharacterEditTools, Warning, "Texture synthesis tool '%ls': the texture of inputs %ls was not stored: %ls", GetLogName(), *ShortKey(InSourceKey),
			*InReadBack.Error.ToString());
		if (InSourceKey == LatestImageKey)
		{
			// A result that can't be read back can't be stored either, so a commit of its inputs must not take it again.
			LatestResult = UE::TextureSynthesis::FTextureSynthesisResult();
			LatestImageKey.Reset();
			LatestInputs.Reset();
		}
		// Releasing: no request can follow, so the stored texture stays stale and is made again when the character opens.
		if (bInReleasing || !IsActive() || !IsModelReady() || !HasHeadForRequests())
		{
			return;
		}
		FInstancedStruct StateStorage;
		const FConstStructView CommittedInputs = ReadInputs(/*bInCommitted*/ true, StateStorage);
		const UE::CharacterEditTextureSynthesisTool::FSourceKeys CommittedKeys = MakeSourceKeys(CommittedInputs);
		if (InSourceKey == CommittedKeys.Current && !AreStoredTexturesCurrent(CommittedKeys, ECharacterTextureOrigin::Synthesized))
		{
			UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': the committed inputs %ls are requested again, with the result on the CPU", GetLogName(),
				*ShortKey(InSourceKey));
			TGuardValue<ERefreshReason> ReasonGuard(RefreshReason, ERefreshReason::Commit);
			RequestTexture(CommittedInputs, InSourceKey, UE::TextureSynthesis::ETextureSynthesisOutputMemory::CPU);
		}
		return;
	}

	// Kept on the CPU from now on: its GPU images are released, and a show of it again uploads it.
	if (InSourceKey == LatestImageKey)
	{
		LatestResult = InReadBack;
	}
	// What is shown holds these pixels on the GPU only; its CPU mips get them, so the textures' CPU data is current again.
	if (InSourceKey == DisplayKey)
	{
		const TMap<FName, ETextureSynthesisOutputUsage> Usages = GetOutputUsages(ActiveModelSettings);
		for (const TPair<FName, FImage>& Image : InReadBack.Images)
		{
			UTexture2D* Texture = OutputTextures.FindRef(Image.Key);
			if (Texture && StaleCPUMips.Contains(Image.Key)
				&& CanWriteInPlace(Texture, FIntPoint(Image.Value.SizeX, Image.Value.SizeY), Image.Value.Format, Image.Value.GammaSpace, Usages.FindRef(Image.Key, ETextureSynthesisOutputUsage::Color)))
			{
				WriteCPUMip(Texture, Image.Value, /*bInCopyForUpload*/ false);
				StaleCPUMips.Remove(Image.Key);
			}
		}
	}

	// Releasing: the commit decided to store it, and the committed inputs may already read another appearance's state.
	if (!bInReleasing)
	{
		FInstancedStruct StateStorage;
		const UE::CharacterEditTextureSynthesisTool::FSourceKeys CommittedKeys = MakeSourceKeys(ReadInputs(/*bInCommitted*/ true, StateStorage));
		if (InSourceKey != CommittedKeys.Current || AreStoredTexturesCurrent(CommittedKeys, ECharacterTextureOrigin::Synthesized))
		{
			UE_LOGF(LogCharacterEditTools, Verbose, "Texture synthesis tool '%ls': read back the texture of inputs %ls in %.2f ms; not stored, the committed inputs changed or have one",
				GetLogName(), *ShortKey(InSourceKey), InReadBackSeconds * 1000.0);
			return;
		}
	}
#if WITH_EDITOR
	if (GUndo && !GIsTransacting && CommitTransactionId.IsValid() && GUndo->GetContext().TransactionId == CommitTransactionId)
	{
		Modify();
	}
#endif
	const double StoreStart = FPlatformTime::Seconds();
	StoreSynthesized(InReadBack.Images, InSourceKey, FConstStructView(InInputs));
	const double StoreSeconds = FPlatformTime::Seconds() - StoreStart;
	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': read back the texture of inputs %ls in %.2f ms and stored it in %.2f ms", GetLogName(), *ShortKey(InSourceKey),
		InReadBackSeconds * 1000.0, StoreSeconds * 1000.0);
#if WITH_DEV_AUTOMATION_TESTS
	LastStoreTimingForTests.ReadBackSeconds = InReadBackSeconds;
	LastStoreTimingForTests.StoreSeconds = StoreSeconds;
	++LastStoreTimingForTests.NumStores;
#endif
	NotifyCommitted();
}

void UCharacterEditTextureSynthesisTool::StoreSynthesized(const TMap<FName, FImage>& InImages, const FString& InSourceKey, FConstStructView InInputs)
{
	// High-resolution textures were made for the old inputs, so a texture synthesized for new ones replaces them; one made for these inputs stays.
	const int32 NumRemoved = CommittedState.RemoveNonSynthesized(ActiveModel, InSourceKey);
	UE_CLOGF(NumRemoved > 0, LogCharacterEditTools, Log, "Texture synthesis tool '%ls': %d high-resolution texture(s) dropped: they were made for the old inputs", GetLogName(),
		NumRemoved);

	const FString ModelVersion = Session ? Session->GetModelVersion() : FString();
	for (const TPair<FName, FImage>& Image : InImages)
	{
		if (!CommittedState.Store(ActiveModel, Image.Key, ECharacterTextureOrigin::Synthesized, Image.Value, InSourceKey, ModelVersion, InInputs))
		{
			UE_LOGF(LogCharacterEditTools, Warning, "Texture synthesis tool '%ls': failed to store a %dx%d texture (%ls); it is made again the next time the character opens",
				GetLogName(), Image.Value.SizeX, Image.Value.SizeY, *Image.Key.ToString());
		}
		else if (const FCharacterTextureEntry* Stored = CommittedState.Find(ActiveModel, Image.Key, ECharacterTextureOrigin::Synthesized))
		{
			UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': stored for the committed inputs %ls: %ls", GetLogName(),
				*UE::CharacterEditTextureSynthesisTool::Private::ShortKey(InSourceKey), *UE::CharacterEditTextureSynthesisTool::Private::DescribeEntry(*Stored));
		}
	}
}

void UCharacterEditTextureSynthesisTool::ShowStoredTexture(const TCHAR* InWhy)
{
	using namespace UE::CharacterEditTextureSynthesisTool::Private;

	// Whether they are current needs the session, whose model version is part of the key.
	FInstancedStruct StateStorage;
	const UE::CharacterEditTextureSynthesisTool::FSourceKeys CommittedKeys = MakeSourceKeys(ReadInputs(/*bInCommitted*/ true, StateStorage));
	ResetDisplay();
	TOptional<FString> CommonKey;
	FString Shown;
	const UTextureSynthesisConfig* Model = ActiveModelSettings.FindModel();
	const UScriptStruct* InputsStruct = Model ? Model->GetInputsStruct() : nullptr;
	const TMap<FName, ETextureSynthesisOutputUsage> Usages = GetOutputUsages(ActiveModelSettings);
	for (const FName Output : GetOutputs())
	{
		const FCharacterTextureEntry* Entry = CommittedState.FindBest(ActiveModel, Output);
		const TOptional<FImage> Image = Entry ? Entry->DecodeImage() : TOptional<FImage>();
		UTexture2D* Texture = Image ? WriteOutputTexture(Output, *Image, Usages.FindRef(Output, ETextureSynthesisOutputUsage::Color)) : nullptr;
		if (!Texture || !Entry)
		{
			if (Entry)
			{
				UE_LOGF(LogCharacterEditTools, Warning, "Texture synthesis tool '%ls': the stored texture could not be decoded (%ls); it is made again once the model is ready",
					GetLogName(), *DescribeEntry(*Entry));
				if (!Image)
				{
					// Left stored, it would keep standing for current inputs and never be made again.
					CommittedState.Remove(ActiveModel, Output, Entry->Origin);
				}
			}
			else
			{
				UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': no stored texture of %ls to show (%ls)", GetLogName(), *Output.ToString(), InWhy);
			}
			// A missing output makes the set incomplete, so no key stands for what is shown.
			CommonKey = FString();
			continue;
		}

		DisplayTextures.Add(Output, Texture);
		CommonKey = !CommonKey.IsSet() || *CommonKey == Entry->SourceKey ? Entry->SourceKey : FString();
		if (!DisplayInputs.IsValid() && InputsStruct && Entry->SourceInputs.GetScriptStruct() == InputsStruct)
		{
			DisplayInputs = Entry->SourceInputs;
		}
		const TCHAR* Currency = CommittedKeys.IsEmpty() ? TEXT("currency unknown until the model is ready")
			: (CommittedKeys.Matches(Entry->SourceKey) ? TEXT("key matches the committed inputs") : TEXT("stale, made again"));
		Shown += FString::Printf(TEXT("%s%s, %s"), Shown.IsEmpty() ? TEXT("") : TEXT("; "), *DescribeEntry(*Entry), Currency);
	}
	DisplayKey = CommonKey.Get(FString());

	// A texture stored without its inputs was most likely made from the committed ones.
	if (!DisplayTextures.IsEmpty() && !DisplayInputs.IsValid())
	{
		FInstancedStruct CommittedStorage;
		DisplayInputs = UE::CharacterEditTextureSynthesisTool::Private::CopyInputs(ReadInputs(/*bInCommitted*/ true, CommittedStorage));
	}

	const FString Written = PublishWrites();
	UE_CLOGF(!Shown.IsEmpty(), LogCharacterEditTools, Log, "Texture synthesis tool '%ls': stored texture shown (%ls): %ls, writes %ls", GetLogName(), InWhy, *Shown, *Written);
}

FString UCharacterEditTextureSynthesisTool::ShowResult(const UE::TextureSynthesis::FTextureSynthesisResult& InResult, const FString& InSourceKey, FConstStructView InInputs)
{
	using namespace UE::CharacterEditTextureSynthesisTool::Private;

	ResetDisplay();
	DisplayInputs = CopyInputs(InInputs);
	bool bAllShown = InResult.IsValid();
	const TMap<FName, ETextureSynthesisOutputUsage> Usages = GetOutputUsages(ActiveModelSettings);
	for (const TPair<FName, FImage>& Image : InResult.Images)
	{
		if (UTexture2D* Texture = WriteOutputTexture(Image.Key, Image.Value, Usages.FindRef(Image.Key, ETextureSynthesisOutputUsage::Color)))
		{
			DisplayTextures.Add(Image.Key, Texture);
		}
		else
		{
			bAllShown = false;
		}
	}
	for (const TPair<FName, TSharedRef<const UE::TextureSynthesis::FTextureSynthesisGPUImage>>& Image : InResult.GPUImages)
	{
		if (UTexture2D* Texture = WriteOutputTextureFromGPU(Image.Key, *Image.Value, Usages.FindRef(Image.Key, ETextureSynthesisOutputUsage::Color)))
		{
			DisplayTextures.Add(Image.Key, Texture);
		}
		else
		{
			bAllShown = false;
		}
	}
	DisplayKey = bAllShown ? InSourceKey : FString();
	return PublishWrites();
}

FString UCharacterEditTextureSynthesisTool::ShowResultTimed(uint64 InRequestId, const UE::TextureSynthesis::FTextureSynthesisResult& InResult, const FString& InSourceKey,
	FConstStructView InInputs)
{
#if WITH_DEV_AUTOMATION_TESTS
	// The render commands of the show run between the two marks, so the marks time them on the render thread.
	const double ResultSeconds = FPlatformTime::Seconds();
	const TSharedRef<FResultTimingForTests, ESPMode::ThreadSafe> Timing = ResultTimingsForTests.Add_GetRef(MakeShared<FResultTimingForTests, ESPMode::ThreadSafe>());
	Timing->RequestId = InRequestId;
	Timing->bGPU = !InResult.GPUImages.IsEmpty();
	const double* RequestStart = RequestStartSecondsForTests.Find(InRequestId);
	const double StartSeconds = RequestStart ? *RequestStart : ResultSeconds;
	Timing->RequestToResultSeconds = ResultSeconds - StartSeconds;
	RequestStartSecondsForTests.Remove(InRequestId);
	ENQUEUE_RENDER_COMMAND(TextureSynthesisToolShowBegin)([Timing](FRHICommandListImmediate&)
	{
		Timing->RenderBeginSeconds = FPlatformTime::Seconds();
	});
	const FString Written = ShowResult(InResult, InSourceKey, InInputs);
	Timing->ShowGameThreadSeconds = FPlatformTime::Seconds() - ResultSeconds;
	ENQUEUE_RENDER_COMMAND(TextureSynthesisToolShowEnd)([Timing, StartSeconds](FRHICommandListImmediate&)
	{
		const double Now = FPlatformTime::Seconds();
		Timing->RenderSeconds = Now - Timing->RenderBeginSeconds;
		Timing->RequestToVisibleSeconds = Now - StartSeconds;
	});
	return Written;
#else
	return ShowResult(InResult, InSourceKey, InInputs);
#endif
}

void UCharacterEditTextureSynthesisTool::ResetDisplay()
{
	DisplayTextures.Reset();
	DisplayKey.Reset();
	DisplayInputs.Reset();
	++DisplayRevision;
}

UTexture2D* UCharacterEditTextureSynthesisTool::WriteOutputTexture(FName InOutput, const FImage& InImage, ETextureSynthesisOutputUsage InUsage)
{
	using namespace UE::CharacterEditTextureSynthesisTool::Private;

	StaleCPUMips.Remove(InOutput);
	if (UTexture2D* Existing = OutputTextures.FindRef(InOutput))
	{
		if (UpdateOutputTexture(Existing, InImage, InUsage))
		{
			return Existing;
		}
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': the texture of %ls is made again: %ls now, was %dx%d %ls", GetLogName(), *InOutput.ToString(),
			*DescribeImage(InImage), Existing->GetSizeX(), Existing->GetSizeY(), GetPixelFormatString(Existing->GetPixelFormat()));
	}

	UTexture2D* Texture = CreateOutputTexture(InImage, InUsage);
	if (Texture)
	{
		OutputTextures.Add(InOutput, Texture);
	}
	else
	{
		OutputTextures.Remove(InOutput);
	}
	return Texture;
}

UTexture2D* UCharacterEditTextureSynthesisTool::WriteOutputTextureFromGPU(FName InOutput, const UE::TextureSynthesis::FTextureSynthesisGPUImage& InImage,
	ETextureSynthesisOutputUsage InUsage)
{
	using namespace UE::CharacterEditTextureSynthesisTool::Private;

	UTexture2D* Texture = OutputTextures.FindRef(InOutput);
	if (!Texture || !CanWriteInPlace(Texture, InImage.GetSize(), InImage.GetFormat(), InImage.GetGammaSpace(), InUsage))
	{
		UE_CLOGF(Texture != nullptr, LogCharacterEditTools, Log, "Texture synthesis tool '%ls': the texture of %ls is made again: %dx%d on the GPU now, was %dx%d %ls", GetLogName(),
			*InOutput.ToString(), InImage.GetSize().X, InImage.GetSize().Y, Texture ? Texture->GetSizeX() : 0, Texture ? Texture->GetSizeY() : 0,
			Texture ? GetPixelFormatString(Texture->GetPixelFormat()) : TEXT(""));
		// Made once per output and size; its first upload is black, and the copy enqueued next writes the image over it.
		FImage Black(InImage.GetSize().X, InImage.GetSize().Y, InImage.GetFormat(), InImage.GetGammaSpace());
		FMemory::Memzero(Black.RawData.GetData(), Black.RawData.Num());
		Texture = CreateOutputTexture(Black, InUsage);
		if (!Texture)
		{
			OutputTextures.Remove(InOutput);
			StaleCPUMips.Remove(InOutput);
			return nullptr;
		}
		OutputTextures.Add(InOutput, Texture);
	}
	if (!InImage.EnqueueCopyTo(Texture))
	{
		return nullptr;
	}
	// The CPU mip keeps older pixels until a readback writes these (HandleReadBack).
	StaleCPUMips.Add(InOutput);
	return Texture;
}

void UCharacterEditTextureSynthesisTool::ReleaseOutputTextures()
{
	ResetDisplay();
	OutputTextures.Reset();
	StaleCPUMips.Reset();
}

#if WITH_DEV_AUTOMATION_TESTS
TArray<UCharacterEditTextureSynthesisTool::FResultTimingForTests> UCharacterEditTextureSynthesisTool::GetResultTimingsForTests() const
{
	FlushRenderingCommands();
	TArray<FResultTimingForTests> Timings;
	for (const TSharedRef<FResultTimingForTests, ESPMode::ThreadSafe>& Timing : ResultTimingsForTests)
	{
		Timings.Add(*Timing);
	}
	return Timings;
}

void UCharacterEditTextureSynthesisTool::ResetTimingsForTests()
{
	FlushRenderingCommands();
	ResultTimingsForTests.Reset();
	LastStoreTimingForTests = FStoreTimingForTests();
}

bool UCharacterEditTextureSynthesisTool::IsCPUMipStaleForTests(FName InOutput) const
{
	const TArray<FName> Outputs = GetOutputs();
	return StaleCPUMips.Contains(InOutput.IsNone() && !Outputs.IsEmpty() ? Outputs[0] : InOutput);
}
#endif

FString UCharacterEditTextureSynthesisTool::PublishWrites()
{
	UCharacterMaterialEditTool* Tool = MaterialEditTool.Get();
	if (!Tool)
	{
		return FString(TEXT("nothing (no material edit tool)"));
	}

	TArray<FCharacterMaterialEditWrite> Writes;
	if (bActive)
	{
		UCharacterMaterialEditTextureSynthesisMappings::GatherTextureBindingWrites(ActiveMapping,
			[this](FName InOutput) -> UTexture*
			{
				return DisplayTextures.FindRef(InOutput);
			},
			ECharacterMaterialEditWritePriority::Generated, Writes);
		if (bOwnsParameterBindings)
		{
			FInstancedStruct StateStorage;
			const FConstStructView Inputs = DisplayInputs.IsValid() ? FConstStructView(DisplayInputs) : ReadInputs(/*bInCommitted*/ false, StateStorage);
			UCharacterMaterialEditTextureSynthesisMappings::GatherParameterBindingWrites(ActiveMapping, Inputs, ECharacterMaterialEditWritePriority::Generated, Writes);
		}
	}

	FString Written = FString::JoinBy(Writes, TEXT(", "),
		[](const FCharacterMaterialEditWrite& InWrite)
		{
			return InWrite.ToString();
		});
	if (Written.IsEmpty())
	{
		Written = TEXT("nothing");
	}
	Tool->SetExternalWrites(GetFName(), MoveTemp(Writes));
	return Written;
}

void UCharacterEditTextureSynthesisTool::UpdateParameterBindingsOwnership()
{
	const UCharacterMaterialEditTool* Tool = MaterialEditTool.Get();

	// While loading a result is still to come; a failed load, no session or no head means none will.
	const bool bOwns = Tool && bActive && bSynthesize && Session.IsValid() && ModelError.IsEmpty() && HasHeadForRequests()
		&& !ActiveMapping.GetParameterBindingTargets().IsEmpty();
	if (bOwns == bOwnsParameterBindings)
	{
		return;
	}

	bOwnsParameterBindings = bOwns;
	if (bOwns)
	{
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': writes the parameter bindings with the textures", GetLogName());
	}
	else
	{
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': no texture can come (%ls): the mapping writes the parameter bindings on every edit again", GetLogName(),
			!bActive ? TEXT("inactive") : (!Session.IsValid() ? TEXT("no session") : (!ModelError.IsEmpty() ? TEXT("the model failed to load")
				: (!HasHeadForRequests() ? TEXT("no head") : TEXT("no parameter binding")))));
	}

	// The writes change now, not at the next edit: leaving them lets the mapping's working values through at once.
	PublishWrites();
}

void UCharacterEditTextureSynthesisTool::RebakeMaterialEditPreview()
{
	UCharacterMaterialEditTool* Tool = MaterialEditTool.Get();
	if (!Tool || bInMaterialEditParameterCommit || !Tool->IsPreviewBaked() || !Tool->IsAutoBake() || !Tool->GetPreviewAppearance().IsNone()
		|| !Tool->CanBakeAppearance(Tool->GetEffectiveAppearance()))
	{
		return;
	}

	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis tool '%ls': rebake of the material edit preview requested for the new texture", GetLogName());
	Tool->RebakePreview();
}

FConstStructView UCharacterEditTextureSynthesisTool::ReadInputs(bool bInCommitted, FInstancedStruct& OutStateStorage) const
{
	const UCharacterMaterialEditTool* Tool = MaterialEditTool.Get();
	const UTextureSynthesisConfig* Model = bActive ? ActiveModelSettings.FindModel() : nullptr;
	if (!Tool || InputsConfigName.IsNone() || !Model)
	{
		return FConstStructView();
	}

	OutStateStorage = bInCommitted ? Tool->GetCommittedState(InputsConfigName) : Tool->GetState(InputsConfigName);
	return UCharacterMaterialEditTextureSynthesisMappings::ReadInputs(ActiveMapping.InputsProperty, Model->GetInputsStruct(), FConstStructView(OutStateStorage));
}

bool UCharacterEditTextureSynthesisTool::MakeStoredTexturesCurrent(const FStoredTexturesRequest& InRequest, FCharacterTextureSynthesisState& InOutState, bool& bOutSynthesized,
	FText& OutError)
{
	using namespace UE::CharacterEditTextureSynthesisTool::Private;
	check(IsInGameThread());
	bOutSynthesized = false;
	OutError = FText::GetEmpty();

	const FCharacterTextureSynthesisSetup& Setup = InRequest.Setup;
	if (!Setup.IsValid() || !InRequest.Inputs.IsValid())
	{
		OutError = FText::FromString(TEXT("the appearance has no texture synthesis setup or inputs"));
		return false;
	}
	const FCharacterTextureSynthesisModelSettings& ModelSettings = *Setup.ModelSettings;
	const FSoftObjectPath Model = ModelSettings.Model.ToSoftObjectPath();
	const TArray<FName> Outputs = Setup.Mapping->GetBoundOutputs();
	const FString LogName = InRequest.LogName.IsEmpty() ? FString(TEXT("unnamed")) : InRequest.LogName;

	// The version read without a load settles a current texture without a session. Whether the model keys its textures with
	// the head is known only once it is loaded, so both keys are tried.
	FString VersionError;
	const FString InstalledVersion = ModelSettings.GetInstalledModelVersion(VersionError);
	const FBlake3Hash SettingsHash = ModelSettings.HashSynthesisInputs();
	if (!InstalledVersion.IsEmpty())
	{
		const TArray<FString> Keys
		{
			HashSourceKey(SerializeSourceKeyPrefix(InRequest.Inputs, InRequest.HeadMeshKey, InstalledVersion), SettingsHash),
			HashSourceKey(SerializeSourceKeyPrefix(InRequest.Inputs, FString(), InstalledVersion), SettingsHash)
		};
		if (AreStateTexturesCurrent(InOutState, Model, Outputs, Keys))
		{
			UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis for '%ls': the stored textures match the inputs (model %ls); nothing is synthesized", *LogName,
				*InstalledVersion);
			return true;
		}
	}

	FString ModelError;
	ModelSettings.LoadModel();
	const UTextureSynthesisConfig* Config = ModelSettings.FindModel(ModelError);
	if (!Config)
	{
		OutError = FText::FromString(ModelError);
		return false;
	}

	const TSharedRef<UE::TextureSynthesis::FTextureSynthesisSession> Session = UE::TextureSynthesis::FTextureSynthesisSession::Create(LogName);
	ON_SCOPE_EXIT
	{
		Session->Shutdown();
	};

	TFuture<FText> Load = Session->StartLoadAsync(Config, FConstStructView(ModelSettings.Options));
	if (!PumpGameThreadUntil([&Load] { return Load.IsReady(); }, InRequest.LoadTimeoutSeconds))
	{
		OutError = FText::FromString(FString::Printf(TEXT("the texture synthesis model did not load within %.0f s"), InRequest.LoadTimeoutSeconds));
		return false;
	}
	if (!Load.Get().IsEmpty())
	{
		OutError = Load.Get();
		return false;
	}

	const FString ModelVersion = Session->GetModelVersion();
	const bool bNeedsHead = Session->RequiresHeadMesh();
	const FString SourceKey = HashSourceKey(SerializeSourceKeyPrefix(InRequest.Inputs, bNeedsHead ? InRequest.HeadMeshKey : FString(), ModelVersion), SettingsHash);
	if (AreStateTexturesCurrent(InOutState, Model, Outputs, MakeArrayView(&SourceKey, 1)))
	{
		UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis for '%ls': the stored textures match the inputs (model %ls); nothing is synthesized", *LogName, *ModelVersion);
		return true;
	}

	if (bNeedsHead)
	{
		if (!InRequest.HeadMesh)
		{
			OutError = FText::FromString(TEXT("Texture synthesis has no head to make a texture for: no head mesh is set"));
			return false;
		}

		UE::TextureSynthesis::FHeadMesh Head;
		FString HeadError;
#if WITH_EDITOR
		const bool bHeadMeshRead = UE::TextureSynthesis::MakeHeadMeshFromSkeletalMesh(InRequest.HeadMesh, NAME_None, Head, HeadError);
#else
		const bool bHeadMeshRead = UE::TextureSynthesis::MakeHeadMeshFromRenderData(InRequest.HeadMesh, NAME_None, Head, HeadError);
#endif
		if (!bHeadMeshRead)
		{
			OutError = FText::FromString(FString::Printf(TEXT("cannot read the head of '%s': %s"), *InRequest.HeadMesh->GetName(), *HeadError));
			return false;
		}
		Session->SetHeadMesh(MoveTemp(Head), InRequest.HeadMesh->GetName());
	}

	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis for '%ls': the stored textures were made for other inputs; synthesizing %ls for the inputs (model %ls)", *LogName,
		*FString::JoinBy(Outputs, TEXT(", "), UE_PROJECTION_MEMBER(FName, ToString)), *ModelVersion);
	TFuture<UE::TextureSynthesis::FTextureSynthesisResult> Request = Session->StartTextureSynthesisRequestAsync(InRequest.Inputs, Outputs);
	if (!PumpGameThreadUntil([&Request] { return Request.IsReady(); }, InRequest.RequestTimeoutSeconds))
	{
		OutError = FText::FromString(FString::Printf(TEXT("the texture synthesis request did not complete within %.0f s"), InRequest.RequestTimeoutSeconds));
		return false;
	}
	bOutSynthesized = true;

	const UE::TextureSynthesis::FTextureSynthesisResult& Result = Request.Get();
	if (!Result.IsValid())
	{
		OutError = Result.Error.IsEmpty() ? FText::FromString(TEXT("the texture synthesis session made no texture")) : Result.Error;
		return false;
	}

	// Stored as the tool stores a result: high-resolution textures of the old inputs go.
	FCharacterTextureSynthesisState NewState = InOutState;
	NewState.RemoveNonSynthesized(Model, SourceKey);
	for (const FName Output : Outputs)
	{
		const FImage* Image = Result.Images.Find(Output);
		if (!Image || !NewState.Store(Model, Output, ECharacterTextureOrigin::Synthesized, *Image, SourceKey, ModelVersion, InRequest.Inputs))
		{
			OutError = FText::FromString(FString::Printf(TEXT("the texture of output '%s' %s"), *Output.ToString(), Image ? TEXT("could not be stored") : TEXT("was not made")));
			return false;
		}
	}
	InOutState = MoveTemp(NewState);
	UE_LOGF(LogCharacterEditTools, Log, "Texture synthesis for '%ls': stored %ls, inputs %ls", *LogName, *DescribeImages(Result.Images), *ShortKey(SourceKey));
	return true;
}
