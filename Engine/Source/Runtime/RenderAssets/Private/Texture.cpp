// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/Texture.h"
#include "Rendering/StreamableTextureResource.h"

#include "CoreGlobals.h"
#include "Cooker/CookCommandLine.h"
#include "RenderAssetsLogs.h"
#include "Modules/ModuleManager.h"
#include "Math/ColorList.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigAccessTracking.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FeedbackContext.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/UObjectIterator.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "Engine/TextureMipDataProviderFactory.h"
#include "TextureHostPrivate.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "Engine/TextureLODSettings.h"
#include "Engine/TextureLODSettingsForTexture.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderingAvailable.h"
#include "RenderResource.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "StripDataFlags.h"
#include "Texture2DMipMap.h"
#include "Textures/TextureResource.h"
#include "Interfaces/ITextureFormat.h"
#include "Interfaces/ITextureFormatModule.h"
#include "UObject/UE5MainStreamObjectVersion.h"
#include "Compression/OodleDataCompression.h"
#include "ColorManagement/ColorSpace.h"
#include "ImageCoreBP.h"
#include "ImageCoreUtils.h"
#include "ImageCoreDelta.h"
#include "Algo/Unique.h"
#include "Async/ParallelFor.h"
#include "VirtualTextureEnum.h"
#include "VT/VirtualTextureBuildSettings.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(Texture)

static TAutoConsoleVariable<int32> CVarVirtualTextures(
	TEXT("r.VirtualTextures"),
	1,
	TEXT("Enable virtual texture support"),
	ECVF_RenderThreadSafe | ECVF_ReadOnly);

static TAutoConsoleVariable<int32> CVarMobileVirtualTextures(
	FCVarDeprecationArgs{ TEXT("5.8"), EShadowCVarBehavior::Ensure, TEXT("r.Mobile.VirtualTextures is deprecated, use r.VirtualTextures in platform specific engine .ini files instead")},
	TEXT("r.Mobile.VirtualTextures"),
	0,
	TEXT("[DEPRECATED] Enable virtual texture suppport on mobile platforms."),
	ECVF_RenderThreadSafe | ECVF_ReadOnly
);

static TAutoConsoleVariable<int32> CVarVirtualTexturesAutoImport(
	TEXT("r.VT.EnableAutoImport"),
	0,
	TEXT("Import new textures as streaming virtual textures"),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarVirtualTexturesMenuRestricted(
	TEXT("r.VT.MenuRestricted"),
	0,
	TEXT("Restrict virtual texture menu options"),
	ECVF_Default);

// GSkipInvalidDXTDimensions prevents crash with non-4x4 aligned DXT
// if the Texture code is working correctly, this should not be necessary
// turn this bool off when possible ; FORT-515901
int32 GSkipInvalidDXTDimensions = 1;
static FAutoConsoleVariableRef CVarSkipInvalidDXTDimensions(
	TEXT("r.SkipInvalidDXTDimensions"),
	GSkipInvalidDXTDimensions,
	TEXT("If set will skip over creating DXT textures that are smaller than 4x4 or other invalid dimensions.")
);

DEFINE_LOG_CATEGORY(LogMaterial);
DEFINE_LOG_CATEGORY(LogTexture);
DEFINE_LOG_CATEGORY(LogTextureUpload);

#if STATS
DECLARE_STATS_GROUP(TEXT("Texture Group"), STATGROUP_TextureGroup, STATCAT_Advanced);

// Declare the stats for each Texture Group.
#define DECLARETEXTUREGROUPSTAT(Group) DECLARE_MEMORY_STAT(TEXT(#Group),STAT_##Group,STATGROUP_TextureGroup);
FOREACH_ENUM_TEXTUREGROUP(DECLARETEXTUREGROUPSTAT)
#undef DECLARETEXTUREGROUPSTAT


// Initialize TextureGroupStatFNames array with the FNames for each stats.
FName GTextureGroupStatFNames[TEXTUREGROUP_MAX] =
	{
		#define ASSIGNTEXTUREGROUPSTATNAME(Group) GET_STATFNAME(STAT_##Group),
		FOREACH_ENUM_TEXTUREGROUP(ASSIGNTEXTUREGROUPSTATNAME)
		#undef ASSIGNTEXTUREGROUPSTATNAME
	};
#endif

UTexture::FOnTextureSaved UTexture::PreSaveEvent;

UTexture::UTexture(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, PrivateResource(nullptr)
	, PrivateResourceRenderThread(nullptr)
	, TextureReference(*new FTextureReference())
{
	Availability = ETextureAvailability::GPU;
	SRGB = true;
	Filter = TF_Default;
	MipLoadOptions = ETextureMipLoadOptions::Default;
	VirtualTextureStreamingPriority = EVTProducerPriority::Normal;
#if WITH_EDITORONLY_DATA
	VirtualTextureStreaming = 0;
	CompressionYCoCg = 0;
	Downscale = 0.f;
	DownscaleOptions = ETextureDownscaleOptions::Default;
	CookPlatformTilingSettings = TextureCookPlatformTilingSettings::TCPTS_FromTextureGroup;
#endif // #if WITH_EDITORONLY_DATA

	if (FApp::CanEverRender() && !IsTemplate())
	{
		TextureReference.BeginInit_GameThread();
	}
}

#if WITH_EDITOR
void UTexture::SetModernSettingsForNewOrChangedTexture()
{
	GTextureBuildHost->SetModernSettingsForNewOrChangedTexture(*this);
}
#endif

const FTextureResource* UTexture::GetResource() const
{
	if (IsInAnyRenderingThread())
	{
		return PrivateResourceRenderThread;
	}

	return PrivateResource;
}

FTextureResource* UTexture::GetResource()
{
	if (IsInParallelGameThread() || IsInGameThread() || IsInSlateThread() || IsInAsyncLoadingThread())
	{
		return PrivateResource;
	}
	else if (IsInParallelRenderingThread() || IsInRHIThread())
	{
		return PrivateResourceRenderThread;
	}

	ensureMsgf(false, TEXT("Attempted to access a texture resource from an unknown thread."));
	return nullptr;
}

UTexture::UTexture(FVTableHelper& Helper)
	: Super(Helper)
	, TextureReference(*new FTextureReference())
{
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
UTexture::~UTexture()
{
	delete& TextureReference;
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

void UTexture::SetResource(FTextureResource* InResource)
{
	check (!IsInActualRenderingThread() && !IsInRHIThread());

	// Each PrivateResource value must be updated in it's own thread because any
	// rendering code trying to access the Resource from this UTexture will
	// crash if it suddenly sees nullptr or a new resource that has not had it's InitRHI called.

	PrivateResource = InResource;
	ENQUEUE_RENDER_COMMAND(SetResourceRenderThread)([this, InResource](FRHICommandListImmediate& RHICmdList)
	{
		PrivateResourceRenderThread = InResource;
	});
}

void UTexture::ReleaseResource()
{
	if (PrivateResource)
	{
		check(!IsInActualRenderingThread() && !IsInRHIThread());

		UnlinkStreaming();

		// When using PlatformData, the resource shouldn't be released before it is initialized to prevent threading issues
		// where the platform data could be updated at the same time InitRHI is reading it on the renderthread.
		if (GetRunningPlatformData() && *GetRunningPlatformData())
		{
			WaitForPendingInitOrStreaming();
		}

		CachedSRRState.Clear();

		// Free the resource.
		FTextureResource* ToDelete = PrivateResource;
		PrivateResource = nullptr;

		ENQUEUE_RENDER_COMMAND(DeleteResource)([this, ToDelete](FRHICommandListImmediate& RHICmdList)
		{
			PrivateResourceRenderThread = nullptr;
			ToDelete->ReleaseResource();
			delete ToDelete;
		});
	}
}

#if WITH_EDITOR
// Textures loaded while the process could not render initialized neither their texture reference nor a resource.
// Every reference goes first: creating one texture's resource can finish another's build, which creates its resource then.
static UE::RenderCore::FOnRenderingAvailableRegistration GTexturesRenderingAvailable(ERenderingAvailablePhase::Resources, []()
{
	TSet<const UTexture*> TexturesWithUnboundResources;
	UE::RenderCore::RedoForAllObjects<UTexture>([&TexturesWithUnboundResources](UTexture& Texture)
	{
		if (!Texture.TextureReference.IsInitialized_GameThread())
		{
			Texture.TextureReference.BeginInit_GameThread();
		}
		else if (!Texture.TextureReference.IsInitialized())
		{
			// Marked initialized before the RHI existed, so its queued initialization may never have run.
			// Queueing it again does nothing for one that did.
			BeginInitResource(&Texture.TextureReference);
		}
		else
		{
			return;
		}
		if (Texture.GetResource())
		{
			// Created before the reference was initialized, so it resolved the reference to nothing.
			TexturesWithUnboundResources.Add(&Texture);
		}
	});

	UE::RenderCore::RedoForAllObjects<UTexture>([&TexturesWithUnboundResources](UTexture& Texture)
	{
		if (!Texture.GetResource() || TexturesWithUnboundResources.Contains(&Texture))
		{
			Texture.UpdateResource();
		}
	});
});
#endif // WITH_EDITOR

void UTexture::UpdateResourceWithParams(EUpdateResourceFlags InFlags)
{
	// Release the existing texture resource.
	ReleaseResource();

	//Dedicated servers have no texture internals
	if( FApp::CanEverRender() && !IsTemplate() )
	{
		// Create a new texture resource.
		FTextureResource* NewResource = CreateResource();

		if (GSkipInvalidDXTDimensions != 0)
		{
			if (FStreamableTextureResource* StreamableResource = NewResource ? NewResource->GetStreamableTextureResource() : nullptr)
			{
				uint32 SizeX = NewResource->GetSizeX();
				uint32 SizeY = NewResource->GetSizeY();
				uint32 SizeZ = NewResource->GetSizeZ();
				const EPixelFormat ResourceFormat = StreamableResource->GetPixelFormat();

				bool bIsBCN = false;
				switch (ResourceFormat)
				{
				case PF_DXT1:
				case PF_DXT3:
				case PF_DXT5:
				case PF_BC4:
				case PF_BC5:
				case PF_BC6H:
				case PF_BC7:
				{
					bIsBCN = true;
					break;
				}
				default:
					break;
				}

				if (bIsBCN && (SizeX < 4 || (SizeX % 4) != 0 || SizeY < 4 || (SizeY % 4) != 0))
				{
					FTexturePlatformData** PtrPlatformData = GetRunningPlatformData();
					const FTexturePlatformData* PlatformData = PtrPlatformData ? *PtrPlatformData : nullptr;
			
					int32 MipsNum=0;
					int32 NumNonStreamingMips=0;
					int32 NumNonOptionalMips=0;
					int32 PDSizeX=0;
					int32 PDSizeY=0;
					if ( PlatformData )
					{
						MipsNum = PlatformData->Mips.Num();
						bool bIsStreamingPossible = IsPossibleToStream();
						NumNonStreamingMips = PlatformData->GetNumNonStreamingMips(bIsStreamingPossible);
						NumNonOptionalMips = PlatformData->GetNumNonOptionalMips();
						PDSizeX = PlatformData->SizeX;
						PDSizeY = PlatformData->SizeY;
					}

					ensureMsgf( (SizeX%4)==0 && (SizeY%4) == 0, TEXT("Skipping init of %s texture %s with non 4x4-aligned size. Resource Size=%ix%ix%i. "
						"Texture PD Size=%dx%d, mips=%d, nonstreaming=%d, nonopt=%d, LODBias=%d,cinematic=%d."), 
						GPixelFormats[ResourceFormat].Name, *GetName(), SizeX, SizeY, SizeZ,
						PDSizeX,PDSizeY,MipsNum,NumNonStreamingMips,NumNonOptionalMips,
						LODBias,NumCinematicMipLevels);

					delete NewResource;
					return;
				}
			}
		}

		check(!IsInActualRenderingThread() && !IsInRHIThread());

		if (NewResource)
		{
			LLM_SCOPE(ELLMTag::Textures);
			if (FStreamableTextureResource* StreamableResource = NewResource->GetStreamableTextureResource())
			{
				// State the gamethread coherent resource state.
				CachedSRRState = StreamableResource->GetPostInitState();
				if (CachedSRRState.IsValid())
				{
					// Cache the pending InitRHI flag.
					CachedSRRState.bHasPendingInitHint = true;
				}
			}

			if (FVirtualTexture2DResource* VirtualTextureResource = NewResource->GetVirtualTexture2DResource())
			{
				uint32 TileSize = 1;
				uint32 ResourceNumMips = 0;
				GTextureHost->GetVirtualTextureInfo(*VirtualTextureResource, TileSize, ResourceNumMips);
				const uint8 NonStreamingMips = FMath::FloorLog2(TileSize);
				const uint8 NumMips = FMath::Min(ResourceNumMips, FStreamableRenderResourceState::MAX_LOD_COUNT);
				const uint8 MaxStreamingMip = FMath::Min(VirtualTexturePrefetchMips, NumMips);
				
				if (MaxStreamingMip > NonStreamingMips)
				{
					CachedSRRState.Data = 0;
					CachedSRRState.bSupportsStreaming = 1;
					CachedSRRState.bSupportsVirtualStreaming = 1;
					CachedSRRState.NumNonStreamingLODs = NonStreamingMips;
					CachedSRRState.NumResidentLODs = NonStreamingMips;
					CachedSRRState.NumRequestedLODs = NonStreamingMips;
					CachedSRRState.NumNonOptionalLODs = MaxStreamingMip;
					CachedSRRState.MaxNumLODs = MaxStreamingMip;
					CachedSRRState.bHasPendingInitHint = true;
				}
			}

			PrivateResource = NewResource;

#if RHI_ENABLE_RESOURCE_INFO
			NewResource->SetOwnerName(FName(GetPathName()));
#endif

			// Init the texture reference, which needs to be set from a render command, since TextureReference.TextureReferenceRHI is gamethread coherent.
			ENQUEUE_RENDER_COMMAND(SetTextureReference)([this, NewResource](FRHICommandListImmediate& RHICmdList)
			{
				PrivateResourceRenderThread = NewResource;
				NewResource->SetTextureReference(TextureReference.TextureReferenceRHI);
				if (!TextureReference.TextureReferenceRHI.IsValid())
				{
					NewResource->SetPendingTextureReference(&TextureReference);
				}
				NewResource->InitResource(RHICmdList);
			});

			// Now that the resource is ready for streaming, bind it to the streamer.
			LinkStreaming();
		}
		else
		{
			SetResource(NewResource);
		}
	}
}

void UTexture::ExportCustomProperties(FOutputDevice& Out, uint32 Indent)
{
#if WITH_EDITOR
	GTextureBuildHost->ExportCustomProperties(*this, Out, Indent);
#endif // WITH_EDITOR
}

void UTexture::ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn)
{
#if WITH_EDITOR
	GTextureBuildHost->ImportCustomProperties(*this, SourceText, Warn);
#endif // WITH_EDITOR
}

void UTexture::PostEditImport()
{
#if WITH_EDITOR
	GTextureBuildHost->PostEditImport(*this);
#endif // WITH_EDITOR
}

bool UTexture::IsPostLoadThreadSafe() const
{
	return false;
}

/*static*/ bool UTexture::IsVirtualTexturingEnabled( const ITargetPlatformSettings * TargetPlatform /*= nullptr*/ )
{
	return UseVirtualTexturing(TargetPlatform);
}

#if WITH_EDITOR

bool UTexture::IsDefaultTexture() const
{
	// "IsDefaultTexture" actually means that a temporary default stand-in is being used
	//	 because the texture is being async built
	return false;
}

void UTexture::BlockOnAnyAsyncBuild()
{
	if (!IsAsyncCacheComplete())
	{
		FinishCachePlatformData();
	}
	
	if (IsDefaultTexture())
	{
		GTextureHost->FinishCompilation({ this });
	}
}

static TArray<UTexture*> GetTexturesAffectedByTexture(UTexture& Texture)
{
	return GTextureHost->GetTexturesAffectedByTexture(Texture);
}

// Block on this texture's async build, and on any other textures using it as a composite.
static void BlockOnAnyAsyncBuildIncludingCompositeTextures(UTexture* InTexture)
{
	// Make sure no compilation is still ongoing for this texture.
	InTexture->BlockOnAnyAsyncBuild();

#if WITH_EDITORONLY_DATA
	{
		// if other textures are using it as a Composite, also block on THEM
		//	 their build action may be reading from it on other threads, must block them before it is modified/serialized
		for (UTexture* AffectedTexture : GetTexturesAffectedByTexture(*InTexture))
		{
			AffectedTexture->BlockOnAnyAsyncBuild();
		}
	}
#endif
}

bool UTexture::Modify(bool bAlwaysMarkDirty)
{
	if (!IsAsyncCacheComplete())
	{
		// try to throw away the data since we're going to invalidate it anyway
		GTextureHost->MarkCompilationAsCanceled(*this);
	}

	// Before applying any modification to the texture make sure no compilation is still
	// ongoing (for this texture or any texture using it as a composite).
	BlockOnAnyAsyncBuildIncludingCompositeTextures(this);

	return Super::Modify(bAlwaysMarkDirty);
}

bool UTexture::CanEditChange(const FProperty* InProperty) const
{
	if (InProperty)
	{
		const FName PropertyName = InProperty->GetFName();
				
		if (!GTextureBuildHost->CanEditChange(*this, InProperty))
		{
			return false;
		}

		// Virtual Texturing is only supported for Texture2D 
		static const FName VirtualTextureStreamingName = GET_MEMBER_NAME_CHECKED(UTexture, VirtualTextureStreaming);
		if (PropertyName == VirtualTextureStreamingName)
		{
			return GetTextureClass() == ETextureClass::TwoD;
		}
	}

	return true;
}

void UTexture::UpdateOodleTextureSdkVersionToLatest(bool bDoPrePostEditChangeIfChanging)
{
	GTextureBuildHost->UpdateOodleTextureSdkVersionToLatest(*this, bDoPrePostEditChangeIfChanging);
}

// we're in WITH_EDITOR but not sure that's right, maybe move out?
// Beware: while ValidateSettingsAfterImportOrEdit should have been called on all Textures,
//	 it is not called on load at runtime
//   and it is not always called from dynamically generated textures
//	so you must not rely on the rules it sets up being true!
void UTexture::ValidateSettingsAfterImportOrEdit(bool * pRequiresNotifyMaterials)
{
	GTextureBuildHost->ValidateSettingsAfterImportOrEdit(*this, pRequiresNotifyMaterials);
}

void UTexture::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	GTextureBuildHost->PostEditChangeProperty(*this, PropertyChangedEvent);
}

void UTexture::SetVirtualTextureStreaming(bool bVirtualTextureStreaming)
{
	if (VirtualTextureStreaming != bVirtualTextureStreaming)
	{
		VirtualTextureStreaming = bVirtualTextureStreaming;

		FPropertyChangedEvent PropertyChangedEvent(UTexture::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UTexture, VirtualTextureStreaming)));
		PostEditChangeProperty(PropertyChangedEvent);
	}
}

#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
static bool IsEnableLegacyAlphaCoverageThresholdScaling()
{
	static bool bConfigBool = GConfig->GetBoolOrDefault(TEXT("Texture"), TEXT("EnableLegacyAlphaCoverageThresholdScaling"), false, GEditorIni);
	return bConfigBool;
}
#endif

void UTexture::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(FUE5MainStreamObjectVersion::GUID);

#if WITH_EDITORONLY_DATA
	GTextureBuildHost->NotifyIfCompositeTextureChanged(*this);
#endif

	Super::Serialize(Ar);
	
	FStripDataFlags StripFlags(Ar);

	/** Legacy serialization. */
#if WITH_EDITORONLY_DATA
	GTextureBuildHost->Serialize(*this, Ar, StripFlags);

	if (Ar.IsCooking() && VirtualTextureStreaming)
	{
		if (IsVirtualTexturingEnabled(Ar.CookingTarget()) == false)
		{
			UE_LOGF(LogTexture, Display, "%ls is marked for virtual streaming but virtual texture streaming is not available.", *GetPathName());
		}
	}

	if (Ar.IsLoading() && (uint32)LODGroup >= (uint32)TEXTUREGROUP_MAX)
	{
		UE_LOGF(LogTexture, Warning, "LODGroup was invalid in uasset [%d vs num=%d], changled to 0.  Fix content and re-save : %ls", 
			(int)LODGroup,(int)TEXTUREGROUP_MAX,*GetPathName());
		
		LODGroup = (TextureGroup)0;
	}
#endif // #if WITH_EDITORONLY_DATA
}

#if WITH_EDITORONLY_DATA
void UTexture::AppendToClassSchema(FAppendToClassSchemaContext& Context)
{
	Super::AppendToClassSchema(Context);

	// IsEnableLegacyAlphaCoverageThresholdScaling affects upgrades executed in Serialize, so include it in the ClassSchema
	uint8 LegacyScalingBool = IsEnableLegacyAlphaCoverageThresholdScaling();
	Context.Update(&LegacyScalingBool, sizeof(LegacyScalingBool));

#if WITH_EDITOR
	// Commandline arguments that change cooked texture data, so changing them must invalidate incremental cook results
	// of textures. Projects add their own with +TextureCommandLineArguments=<Name> in [CookSettings] of the Editor ini.
	static constexpr FStringView TextureCommandLineArguments[] =
	{
		// Encode speed and format of cooked texture data
		TEXTVIEW("ForceTextureEncodeSpeed"),
		TEXTVIEW("ForceSharedLinearTextureEncoding"),
		TEXTVIEW("OodleDebugColor"),
		TEXTVIEW("astcqualitybysize"),
		TEXTVIEW("astcqualitybysizehq"),
		TEXTVIEW("astcqualitybyspeed"),
		// Optional mip layout of cooked texture data
		TEXTVIEW("DisableOptionalMips"),
	};

	// The class schema is not calculated for an active package, so automatic config access tracking would record
	// nothing; the value is hashed explicitly instead.
	TArray<FString> ProjectArgumentNames;
	{
		UE::ConfigAccessTracking::FIgnoreScope IgnoreConfigAccess;
		GConfig->GetArray(TEXT("CookSettings"), TEXT("TextureCommandLineArguments"), ProjectArgumentNames, GEditorIni);
	}
	const FString ProjectArgumentNamesString = FString::Join(ProjectArgumentNames, TEXT(","));
	Context.Update(*ProjectArgumentNamesString, ProjectArgumentNamesString.NumBytesWithoutNull());

	TArray<FStringView> ArgumentNames(TextureCommandLineArguments, UE_ARRAY_COUNT(TextureCommandLineArguments));
	for (const FString& ProjectArgumentName : ProjectArgumentNames)
	{
		ArgumentNames.Add(ProjectArgumentName);
	}
	const FString StrippedCommandLine = UE::Cook::GetStrippedCommandLine(FCommandLine::Get(), ArgumentNames);
	Context.Update(*StrippedCommandLine, StrippedCommandLine.NumBytesWithoutNull());
#endif
}

#endif // #if WITH_EDITORONLY_DATA

void UTexture::PostInitProperties()
{
#if WITH_EDITOR
	GTextureBuildHost->PostInitProperties(*this);
#endif
	Super::PostInitProperties();
}

void UTexture::PostLoad()
{
	Super::PostLoad();

	if (!IsTemplate() && HasAnyFlags(RF_WasLoaded))
	{
		GTextureHost->OnLoaded(*this);
	}

	if (IsPlatformTilingDisabled(GTextureHost->GetActiveLODSettings()))
	{
		// The texture was not processed/tiled during cook, so it has to be tiled when uploaded to the GPU if necessary
		bNotOfflineProcessed = true;
	}

	if( !IsTemplate() )
	{
		// The texture will be cached by the cubemap it is contained within on consoles.
		UTexture* CubeMap = Cast<UTexture>(GetOuter());
		if (CubeMap == NULL || CubeMap->GetTextureClass() != ETextureClass::Cube)
		{
			// Recreate the texture's resource.
			UpdateResource();
		}
	}
}

void UTexture::BeginFinalReleaseResource()
{
	check(!bAsyncResourceReleaseHasBeenStarted);
	// Send the rendering thread a release message for the texture's resource.
	if (GetResource())
	{
		ReleaseResource();
	}
	if (TextureReference.IsInitialized_GameThread())
	{
		TextureReference.BeginRelease_GameThread();
	}
	ReleaseFence.BeginFence();
	// Keep track that we already kicked off the async release.
	bAsyncResourceReleaseHasBeenStarted = true;
}


void UTexture::BeginDestroy()
{
	Super::BeginDestroy();

	// Mirror of the PostLoad registration: only textures that were loaded AND post-loaded, so objects destroyed mid-load are never unregistered.
	if (!IsTemplate() && HasAnyFlags(RF_WasLoaded) && !HasAnyFlags(RF_NeedPostLoad))
	{
		GTextureHost->OnDestroyed(*this);
	}

	if (!HasPendingInitOrStreaming())
	{
		BeginFinalReleaseResource();
	}

#if WITH_EDITOR
	// The object cache needs to be notified when we're getting destroyed
	GTextureHost->NotifyCompositeTextureChanged(*this);
#endif
}

bool UTexture::IsReadyForFinishDestroy()
{
#if WITH_EDITOR
	// We're being garbage collected and might still have async tasks pending
	if (!TryCancelCachePlatformData())
	{
		return false;
	}
#endif

	if (!Super::IsReadyForFinishDestroy())
	{
		return false;
	}
	if (!bAsyncResourceReleaseHasBeenStarted)
	{
		BeginFinalReleaseResource();
	}
	return ReleaseFence.IsFenceComplete();
}

void UTexture::FinishDestroy()
{
#if WITH_EDITOR
	// Before Super: the cooked platform data lives in a partial, and UObject::FinishDestroy destructs the partials.
	if (!GExitPurge)
	{
		ClearAllCachedCookedPlatformData();
	}
#endif

	Super::FinishDestroy();

	check(!bAsyncResourceReleaseHasBeenStarted || ReleaseFence.IsFenceComplete());
	check(TextureReference.IsInitialized_GameThread() == false);

	check(PrivateResource == nullptr);
	check(PrivateResourceRenderThread == nullptr);

	CleanupCachedRunningPlatformData();
}

void UTexture::PreSave(FObjectPreSaveContext ObjectSaveContext)
{
	PreSaveEvent.Broadcast(this);

	Super::PreSave(ObjectSaveContext);

#if WITH_EDITOR

	// Ensure that compilation has finished before saving the package
	// otherwise async compilation might try to read the bulkdata
	// while it's being serialized to the package.
	// This also needs to happen before the source is modified below
	// because it invalidates the texture build due to source hash change
	// and could cause another build to be triggered during PostCompilation
	// causing reentrancy problems.
	// We also block on other textures that use us as a composite.
	BlockOnAnyAsyncBuildIncludingCompositeTextures(this);

	GTextureBuildHost->PreSave(*this, ObjectSaveContext);
#endif // #if WITH_EDITOR
}

#if WITH_EDITORONLY_DATA
void UTexture::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	GTextureHost->GetAssetRegistryTags(*this, Context);
	GTextureBuildHost->GetAssetRegistryTags(*this, Context);

	Super::GetAssetRegistryTags(Context);
}
#endif

#if WITH_EDITOR
void UTexture::GetAssetRegistryTagMetadata(TMap<FName, FAssetRegistryTagMetadata>& OutMetadata) const
{
	Super::GetAssetRegistryTagMetadata(OutMetadata);

	OutMetadata.Add("SourceCompression",
		FAssetRegistryTagMetadata()
			.SetDisplayName(NSLOCTEXT("UTexture", "SourceCompression_Label", "Source Compression"))
		);

	OutMetadata.Add("SourceFormat",
		FAssetRegistryTagMetadata()
			.SetDisplayName(NSLOCTEXT("UTexture", "SourceFormat_Label", "Source Format"))
		);

	OutMetadata.Add("IsSourceValid",
		FAssetRegistryTagMetadata()
			.SetDisplayName(NSLOCTEXT("UTexture", "IsSourceValid_Label", "Is Source Valid"))
		);

	OutMetadata.Add("PowerOfTwoMode",
		FAssetRegistryTagMetadata()
			.SetDisplayName(NSLOCTEXT("UTexture", "PowerOfTwoMode_Label", "Power Of Two Mode"))
		);

	OutMetadata.Add("MipGenSettings",
		FAssetRegistryTagMetadata()
			.SetDisplayName(NSLOCTEXT("UTexture", "MipGenSettings_Label", "Mip Gen Settings"))
		);

	OutMetadata.Add("MaxTextureSize",
		FAssetRegistryTagMetadata()
			.SetDisplayName(NSLOCTEXT("UTexture", "MaxTextureSize_Label", "Max Texture Size"))
		);
}
#endif

FIoFilenameHash UTexture::GetMipIoFilenameHash(const int32 MipIndex) const
{
	FTexturePlatformData** PlatformData = const_cast<UTexture*>(this)->GetRunningPlatformData();
	if (PlatformData && *PlatformData)
	{
		const TIndirectArray<struct FTexture2DMipMap>& PlatformMips = (*PlatformData)->Mips;
		if (PlatformMips.IsValidIndex(MipIndex))
		{
			return PlatformMips[MipIndex].BulkData.GetIoFilenameHash();
		}
	}
	return INVALID_IO_FILENAME_HASH;
}

bool UTexture::DoesMipDataExist(const int32 MipIndex) const
{
	FTexturePlatformData** PlatformData = const_cast<UTexture*>(this)->GetRunningPlatformData();
	if (PlatformData && *PlatformData)
	{
		const TIndirectArray<struct FTexture2DMipMap>& PlatformMips = (*PlatformData)->Mips;
		if (PlatformMips.IsValidIndex(MipIndex))
		{
			return PlatformMips[MipIndex].BulkData.DoesExist();
		}
	}
	return false;
}

bool UTexture::HasPendingRenderResourceInitialization() const
{
	return GetResource() && !GetResource()->IsInitialized();
}

float UTexture::GetLastRenderTimeForStreaming() const
{
	float LastRenderTime = -FLT_MAX;
	if (GetResource())
	{
		// The last render time is the last time the resource was directly bound or the last
		// time the texture reference was cached in a resource table, whichever was later.
		LastRenderTime = FMath::Max<double>(GetResource()->LastRenderTime,TextureReference.GetLastRenderTime());
	}
	return LastRenderTime;
}

void UTexture::InvalidateLastRenderTimeForStreaming()
{
	if (GetResource())
	{
		GetResource()->LastRenderTime = -FLT_MAX;
	}
	TextureReference.InvalidateLastRenderTime();
}


bool UTexture::ShouldMipLevelsBeForcedResident() const
{
	if (LODGroup == TEXTUREGROUP_Skybox || Super::ShouldMipLevelsBeForcedResident())
	{
		return true;
	}
	return false;
}

void UTexture::CancelPendingTextureStreaming()
{
	for( TObjectIterator<UTexture> It; It; ++It )
	{
		UTexture* CurrentTexture = *It;
		CurrentTexture->CancelPendingStreamingRequest();
	}

	// No need to call FlushResourceStreaming(), since calling CancelPendingMipChangeRequest has an immediate effect.
}

float UTexture::GetAverageBrightness(bool bIgnoreTrueBlack, bool bUseGrayscale)
{
	// Indicate the action was not performed...
	return -1.0f;
}

/** Helper functions for text output of texture properties... */
#ifndef CASE_ENUM_TO_TEXT
#define CASE_ENUM_TO_TEXT(txt) case txt: return TEXT(#txt);
#endif

#ifndef TEXT_TO_ENUM
#define TEXT_TO_ENUM(eVal, txt)		if (FCString::Stricmp(TEXT(#eVal), txt) == 0)	return eVal;
#endif

const TCHAR* UTexture::GetTextureGroupString(TextureGroup InGroup)
{
	switch (InGroup)
	{
		FOREACH_ENUM_TEXTUREGROUP(CASE_ENUM_TO_TEXT)
	}

	return TEXT("TEXTUREGROUP_World");
}

const TCHAR* UTexture::GetMipGenSettingsString(TextureMipGenSettings InEnum)
{
	switch(InEnum)
	{
		default:
		FOREACH_ENUM_TEXTUREMIPGENSETTINGS(CASE_ENUM_TO_TEXT)
	}
}

TextureMipGenSettings UTexture::GetMipGenSettingsFromString(const TCHAR* InStr, bool bTextureGroup)
{
#define TEXT_TO_MIPGENSETTINGS(m) TEXT_TO_ENUM(m, InStr);
	FOREACH_ENUM_TEXTUREMIPGENSETTINGS(TEXT_TO_MIPGENSETTINGS)
#undef TEXT_TO_MIPGENSETTINGS

	// default for TextureGroup and Texture is different
	return bTextureGroup ? TMGS_SimpleAverage : TMGS_FromTextureGroup;
}

bool UTexture::IsPlatformTilingDisabled(const UTextureLODSettings* TextureLODSettings) const
{
	if (const UTextureMipDataProviderFactory* MipProvider = const_cast<UTexture*>(this)->GetAssetUserData<UTextureMipDataProviderFactory>())
	{
		if (!MipProvider->ShouldAllowPlatformTiling(this))
		{
			return true;
		}
	}

	if (CookPlatformTilingSettings.GetValue() == TextureCookPlatformTilingSettings::TCPTS_FromTextureGroup)
	{
		if (!TextureLODSettings)
		{
			return false;
		}

		checkf(LODGroup < TextureLODSettings->TextureLODGroups.Num(),
			TEXT("A texture had passed a bad LODGroup to UTexture::IsPlatformTilingDisabled (%d, out of %d groups). The texture name is '%s'."),
			EnumToUnderlyingType(LODGroup), TextureLODSettings->TextureLODGroups.Num(), *GetPathName());

		return TextureLODSettings->TextureLODGroups[LODGroup].CookPlatformTilingDisabled;
	}

	return CookPlatformTilingSettings.GetValue() == TextureCookPlatformTilingSettings::TCPTS_DoNotTile;
}

#if WITH_EDITORONLY_DATA
static FGuid MakeLightingGuidFromFullName(const UTexture& Texture)
{
	// Compute a 128-bit hash based on the texture name and use that as a GUID.
	FTCHARToUTF8 Converted(*Texture.GetFullName());
	FMD5 MD5Gen;
	MD5Gen.Update((const uint8*)Converted.Get(), Converted.Length());
	uint32 Digest[4];
	MD5Gen.Final((uint8*)Digest);

	// FGuid::NewGuid() creates a version 4 UUID (at least on Windows), which will have the top 4 bits of the
	// second field set to 0100. We'll set the top bit to 1 in the GUID we create, to ensure that we can never
	// have a collision with textures which use implicitly generated GUIDs.
	Digest[1] |= 0x80000000;
	return FGuid(Digest[0], Digest[1], Digest[2], Digest[3]);
}
#endif // WITH_EDITORONLY_DATA

void UTexture::SetDeterministicLightingGuid()
{
#if WITH_EDITORONLY_DATA
	LightingGuid = MakeLightingGuidFromFullName(*this);
#else
	LightingGuid = FGuid(0, 0, 0, 0);
#endif // WITH_EDITORONLY_DATA
}

#if WITH_EDITORONLY_DATA
FGuid UTexture::BuildLightingGuid()
{
	// A cooked texture's guid only links it to the build data produced by the same cook, and cooked bytes must not
	// vary between runs, so while cooking derive it from the full name. The editor keeps minting a fresh guid on
	// every edit because dependent streaming and lighting data relies on the change to invalidate.
	if (IsRunningCookCommandlet())
	{
		return MakeLightingGuidFromFullName(*this);
	}

	return FGuid::NewGuid();
}
#endif

UEnum* UTexture::GetPixelFormatEnum()
{
	// Lookup the pixel format enum so that the pixel format can be serialized by name.
	static UEnum* PixelFormatEnum = nullptr;
	if (PixelFormatEnum == nullptr)
	{
		FTopLevelAssetPath PixelFormatEnumPath(TEXT("/Script/CoreUObject"), TEXT("EPixelFormat"));
		check(IsInGameThread());
		PixelFormatEnum = FindObject<UEnum>(PixelFormatEnumPath);
		check(PixelFormatEnum);
	}
	return PixelFormatEnum;
}

void UTexture::PostCDOContruct()
{
	GetPixelFormatEnum();
}

bool UTexture::ForceUpdateTextureStreaming()
{
	GTextureHost->ForceUpdateStreaming();

	return true;
}

void UTexture::AddAssetUserData(UAssetUserData* InUserData)
{
	if (InUserData != NULL)
	{
		UAssetUserData* ExistingData = GetAssetUserDataOfClass(InUserData->GetClass());
		if (ExistingData != NULL)
		{
			AssetUserData.Remove(ExistingData);
		}
		AssetUserData.Add(InUserData);
	}
}

UAssetUserData* UTexture::GetAssetUserDataOfClass(TSubclassOf<UAssetUserData> InUserDataClass)
{
	for (int32 DataIdx = 0; DataIdx < AssetUserData.Num(); DataIdx++)
	{
		UAssetUserData* Datum = AssetUserData[DataIdx];
		if (Datum != NULL && Datum->IsA(InUserDataClass))
		{
			return Datum;
		}
	}
	return NULL;
}

void UTexture::RemoveUserDataOfClass(TSubclassOf<UAssetUserData> InUserDataClass)
{
	for (int32 DataIdx = 0; DataIdx < AssetUserData.Num(); DataIdx++)
	{
		UAssetUserData* Datum = AssetUserData[DataIdx];
		if (Datum != NULL && Datum->IsA(InUserDataClass))
		{
			AssetUserData.RemoveAt(DataIdx);
			return;
		}
	}
}

const TArray<UAssetUserData*>* UTexture::GetAssetUserDataArray() const
{
	return &ToRawPtrTArrayUnsafe(AssetUserData);
}


bool UTexture::IsPossibleToStream() const
{
	// user flags requesting non-streaming :
	if ( NeverStream || LODGroup == TEXTUREGROUP_UI )
	{
		return false;
	}

	// we can only stream pow2 textures at the moment, check for that :

	if ( FApp::CanEverRender() ) // don't do this branch during Cook
	{
		// previously NeverStream was always set in the Editor for nonpow2 textures
		// now it is only set if user wants it
		// but nonpow2 textures must still not stream, so detect it here on the cooked data :
		FTexturePlatformData** PtrPlatformData = const_cast<UTexture *>(this)->GetRunningPlatformData();
		if ( PtrPlatformData && *PtrPlatformData )
		{
			FTexturePlatformData * PlatformData = *PtrPlatformData;

			bool bIsAsyncWorkComplete = true;
			#if WITH_EDITOR
			bIsAsyncWorkComplete = GTextureBuildHost->IsAsyncWorkComplete(*PlatformData) && ! IsDefaultTexture();
			#endif

			// PlatformData->Mips.Num() == 0 during Cook
			if( bIsAsyncWorkComplete && PlatformData->Mips.Num() > 0 )
			{
				if ( PlatformData->Mips.Num() == 1 )
				{
					return false;
				}

				uint32 SizeX = PlatformData->SizeX;
				uint32 SizeY = PlatformData->SizeY;
				uint32 SizeZ = PlatformData->GetNumSlices(); // == 6 for cubes
				if ( !FMath::IsPowerOfTwo(SizeX) || !FMath::IsPowerOfTwo(SizeY) )
				{
					return false;
				}
				if ( GetTextureClass() == ETextureClass::Volume && !FMath::IsPowerOfTwo(SizeZ) )
				{
					// Arrays can stream with no constraint on SizeZ
					return false;
				}
			}
		}
	}

	#if WITH_EDITORONLY_DATA
	if (!GTextureBuildHost->IsPossibleToStream(*this))
	{
		return false;
	}
	#endif

	return true;
}

#if WITH_EDITOR
bool UTexture::IsPossibleToStreamWhileSaving(const UPackage* SavingPackage) const
{
	return GTextureBuildHost->IsPossibleToStreamWhileSaving(*this, SavingPackage);
}

// Based on target platform, returns whether texture is candidate to be streamed.
bool UTexture::IsCandidateForTextureStreamingOnPlatformDuringCook(const ITargetPlatform* InTargetPlatform, const UPackage* SavingPackage) const
{
	const bool bIsVirtualTextureStreaming = IsVirtualTexturingEnabled(InTargetPlatform) ? VirtualTextureStreaming : false;
	const bool bIsVirtualTextureStreamingWithNoPrefetching = bIsVirtualTextureStreaming && VirtualTexturePrefetchMips == 0;
	const bool bIsCandidateForTextureStreaming = InTargetPlatform->SupportsFeature(ETargetPlatformFeatures::TextureStreaming) && !bIsVirtualTextureStreamingWithNoPrefetching;

	if (bIsCandidateForTextureStreaming &&
		(SavingPackage ? IsPossibleToStreamWhileSaving(SavingPackage) : IsPossibleToStream()))
	{
		return true;
	}
	return false;
}
#endif


ETextureStreamingMethod UTexture::GetTextureStreamingMethod() const
{
	// returns the streaming method currently in use on this platform
	//	is not a general property of the texture
	//	can vary during texture lifetime (eg. PostInit streaming setup)

	if ( IsCurrentlyVirtualTextured() )
	{
		return TSM_VirtualStreamed;
	}
	else if ( IsStreamable() )
	{
		// StreamableRenderAsset.h
		// this will only be true after GetResourcePostInitState sets up lods
		//	see also IsPossibleToStream
		return TSM_Streamed;
	}
	else
	{
		return TSM_NotStreamed;
	}
}

FStreamableRenderResourceState UTexture::GetResourcePostInitState(const FTexturePlatformData* PlatformData, bool bAllowStreaming, int32 MinRequestMipCount, int32 MaxMipCount, bool bSkipCanBeLoaded) const
{
	// Async caching of PlatformData must be done before calling this
	//	if you call while async CachePlatformData is in progress, you get garbage out

	// "FullLODBias" is == NumCincematicMipLevels + also maybe drop mip LODBias
	//  the LODBias to drop mips is not added in cooked runs, because those mips have been already dropped
	//  it is added in non-cooked runs because they are still present but we are trying to pretend they are not there
	// "CinematicLODBias" is typically zero in cooked runs, = drop mip count in non-cooked runs

	int32 FullLODBias = CalculateLODBias(true);
	int32 CinematicLODBias = CalculateLODBias(false);
	check( FullLODBias >= CinematicLODBias );

	bool bTextureIsStreamable = IsPossibleToStream();

	int32 FullMipCount = PlatformData->Mips.Num();
	int32 NumOfNonOptionalMips = PlatformData->GetNumNonOptionalMips();
	int32 NumOfNonStreamingMips = PlatformData->GetNumNonStreamingMips(bTextureIsStreamable);
	int32 NumMipsInTail = PlatformData->GetNumMipsInTail();

	// Optional mips must be streaming mips :
	check( NumOfNonOptionalMips >= NumOfNonStreamingMips );
	// Mips in tail must be nonstreaming :
	check( NumOfNonStreamingMips >= NumMipsInTail );

	// Create the resource with a mip count limit taking in consideration the asset LODBias.
	// This ensures that the mip count stays constant when toggling asset streaming at runtime.
	
	const int32 ExpectedAssetLODBias = FMath::Clamp<int32>(CinematicLODBias, 0, FullMipCount - 1);
	// "ExpectedAssetLODBias" is the number of mips that would be dropped in cook
	//		in a cooked run, it is zero

	// in Editor the mips that will be dropped in cook are still present
	//	dropping them is simulated by treating them as streamable (even for textures that are NeverStream)
	if ( ExpectedAssetLODBias > 0 && ! bTextureIsStreamable )
	{
		// ExpectedAssetLODBias should be zero except in Editor builds
		//  but not sure that's actually true on non-Windows client platforms
		//check( ! FPlatformProperties::RequiresCookedData() ); 
		NumOfNonStreamingMips = FullMipCount - ExpectedAssetLODBias;
	}

	// GMaxTextureMipCount is for the current running RHI
	//  it may be lower than the number of mips we cooked (eg. on mobile)
	//	we must limit the number of mips to this count.
	const int32 MaxRuntimeMipCount = FMath::Min<int32>(GMaxTextureMipCount, FStreamableRenderResourceState::MAX_LOD_COUNT);

	int32 NumMips = FMath::Min<int32>( FullMipCount - ExpectedAssetLODBias, MaxRuntimeMipCount );
	// "NumMips" is the number of mips after drop LOD Bias
	//	 it should be the same in Editor and Runtime

	if (MaxMipCount > 0 && NumMips > MaxMipCount)
	{
		// MaxMipCount is almost always either 0 or == MaxRuntimeMipCount
		// one exception is :
		//	MobileReduceLoadedMips(NumMips);
		// which can cause an additional reduction of NumMips
		NumMips = MaxMipCount;
	}
	
	// don't allow less than NumOfNonStreamingMips :
	if ( NumMips < NumOfNonStreamingMips )
	{
		// if NumMips went under NumOfNonStreamingMips due to ExpectedAssetLODBias
		//  then force it back up
		// but if it went under due to MaxRuntimeMipCount
		// then that's a problem

		if ( NumOfNonStreamingMips > MaxRuntimeMipCount )
		{
			// this should never happen on a PC platform, only on mobile
			// in that case streaming in the "nonstreaming" may actually be okay
			// in the old code, this was expected behavior, let the MaxRuntimeMipCount trump the NonStreaming constraint
			// in new code (with RequiredBlock4Alignment) we do not expect to see this any more, so warn :
			UE_LOGF(LogTexture, Warning, "NumOfNonStreamingMips > MaxRuntimeMipCount. (%ls)", *GetName());
			NumOfNonStreamingMips = MaxRuntimeMipCount;
		}

		NumMips = NumOfNonStreamingMips;
	}

	check( NumMips >= NumMipsInTail );
	
	if ( NumOfNonStreamingMips == NumMips )
	{
		bTextureIsStreamable = false;
	}

	const int32 AssetMipIdxForResourceFirstMip = FullMipCount - NumMips;

	bool bMakeStreamable = false;
	int32 NumRequestedMips = 0;
	
#if PLATFORM_SUPPORTS_TEXTURE_STREAMING
	if ( bTextureIsStreamable )
	{
		bool bWillProvideMipDataWithoutDisk = false;

		// Check if any of the CustomMipData providers associated with this texture can provide mip data even without DDC or disk,
		// if so, enable streaming for this texture
		for (UAssetUserData* UserData : AssetUserData)
		{
			UTextureMipDataProviderFactory* CustomMipDataProviderFactory = Cast<UTextureMipDataProviderFactory>(UserData);
			if (CustomMipDataProviderFactory)
			{
				bWillProvideMipDataWithoutDisk = CustomMipDataProviderFactory->WillProvideMipDataWithoutDisk();
				if (bWillProvideMipDataWithoutDisk)
				{
					break;
				}
			}
		}

		if (bAllowStreaming &&
			(bSkipCanBeLoaded || PlatformData->CanBeLoaded() || bWillProvideMipDataWithoutDisk))
		{
			bMakeStreamable  = true;
		}
	}
#endif

	if ( ! bTextureIsStreamable )
	{
		// in Editor , NumOfNonStreamingMips may not be all mips
		// but once we cook it will be
		// so check this early to make behavior consistent
		NumRequestedMips = NumMips;
	}
	else if (bMakeStreamable && GTextureHost->IsStreamingEnabled())
	{
		NumRequestedMips = NumOfNonStreamingMips;
	}
	else
	{
		// we are not streaming (bMakeStreamable is false)
		// but this may select a mip below the top mip
		// (due to cinematic lod bias)
		// but only if the texture itself is streamable

		// Adjust CachedLODBias so that it takes into account FStreamableRenderResourceState::AssetLODBias.
		const int32 ResourceLODBias = FMath::Max<int32>(0, FullLODBias - AssetMipIdxForResourceFirstMip);
		//  ResourceLODBias almost always == NumCinematicMipLevels, unless you hit the MaxRuntimeMipCount clamp in NumMips

		// Bias is not allowed to shrink the mip count below NumOfNonStreamingMips.
		NumRequestedMips = FMath::Max<int32>(NumMips - ResourceLODBias, NumOfNonStreamingMips);

		// If trying to load optional mips, check if the first resource mip is available.
		if (NumRequestedMips > NumOfNonOptionalMips && !DoesMipDataExist(AssetMipIdxForResourceFirstMip))
		{
			NumRequestedMips = NumOfNonOptionalMips;
		}
	}

	// @todo Oodle : this looks like a bug; did it mean to be MinRequestMipCount <= NumMips ?
	// typically MinRequestMipCount == 0
	// the only place it's not zero is from UTexture2D::CreateResource from existing resource mem, where MinRequestMipCount is == NumMips
	// but in that case it is ignored here because this branches on < instead of <=
	if ( NumRequestedMips < MinRequestMipCount && MinRequestMipCount < NumMips )
	{
		// as written with < instead of <= this branch is not used

		NumRequestedMips = MinRequestMipCount;
	}

	check( NumOfNonStreamingMips <= NumMips );
	check( NumRequestedMips <= NumMips );
	check( NumRequestedMips >= NumOfNonStreamingMips );

	FStreamableRenderResourceState PostInitState;
	PostInitState.bSupportsStreaming = bMakeStreamable;
	PostInitState.NumNonStreamingLODs = (uint8)NumOfNonStreamingMips;
	PostInitState.NumNonOptionalLODs = (uint8) FMath::Min<int32>(NumOfNonOptionalMips,NumMips);
	PostInitState.MaxNumLODs = (uint8)NumMips;
	PostInitState.AssetLODBias = (uint8)AssetMipIdxForResourceFirstMip;
	PostInitState.NumResidentLODs = (uint8)NumRequestedMips;
	PostInitState.NumRequestedLODs = (uint8)NumRequestedMips;

	return PostInitState;
}

#if WITH_EDITOR

// GetMaximumDimension is for current texture type (cube/2d/vol)
// and on the current RHI
uint32 UTexture::GetMaximumDimension() const
{
	// the various virtual implementations of this wind up returning GRHIGlobals.MaxCubeTextureDimensions etc.
	//
	// BEWARE : this can be higher than GetMaximumDimensionOfNonVT() , but you don't actually want that!
	//	probably this should be doing Min(GetMaximumDimensionOfNonVT,*) here so that values over GetMaximumDimensionOfNonVT
	//	are never returned out of here
	// because it does not, you should always do that Min on the usage side

	// just assume anyone who doesn't implement this virtual is 2d
	return GetMax2DTextureDimension();
}

void UTexture::GetDefaultFormatSettings(FTextureFormatSettings& OutSettings) const
{
	GTextureBuildHost->GetDefaultFormatSettings(*this, OutSettings);
}

void UTexture::GetLayerFormatSettings(int32 LayerIndex, FTextureFormatSettings& OutSettings) const
{
	GTextureBuildHost->GetLayerFormatSettings(*this, LayerIndex, OutSettings);
}

void UTexture::SetLayerFormatSettings(int32 LayerIndex, const FTextureFormatSettings& InSettings)
{
	GTextureBuildHost->SetLayerFormatSettings(*this, LayerIndex, InSettings);
}
#endif // #if WITH_EDITOR

// GetMaximumDimensionOfNonVT is static
// not for current texture type, not for current RHI
int32 UTexture::GetMaximumDimensionOfNonVT()
{
	// 16384 limit ; larger must be VT
	check( MAX_TEXTURE_MIP_COUNT == 15 );
	// GMaxTextureMipCount is for the current RHI and GMaxTextureMipCount <= MAX_TEXTURE_MIP_COUNT
	return 16384;
}

FName GetLatestOodleTextureSdkVersion()
{

#if WITH_EDITOR
	// don't use AlternateTextureCompression pref
	//	just explicitly ask for new Oodle
	// in theory we could look for a "TextureCompressionFormatWithVersion" setting
	//	but to do that we need a target platform, since it could defer by target and not be set for current at all
	// and here we need something global, not per-target
	const TCHAR * TextureCompressionFormat = TEXT("TextureFormatOodle");

	ITextureFormatModule * TextureFormatModule = FModuleManager::LoadModulePtr<ITextureFormatModule>(TextureCompressionFormat);

	// TextureFormatModule can be null if TextureFormatOodle is disabled in this project
	//  then we will return None, which is correct

	if ( TextureFormatModule )
	{
		ITextureFormat* TextureFormat = TextureFormatModule->GetTextureFormat();
					
		if ( TextureFormat )
		{	
		FName LatestSdkVersion = TextureFormat->GetLatestSdkVersion();
			
		return LatestSdkVersion;
	}
	}
#endif

	return NAME_None;
}

void UTexture::GetBuiltTextureSize(const ITargetPlatformSettings* TargetPlatformSettings, const ITargetPlatformControls* TargetPlatformControls, int32 & OutSizeX, int32 & OutSizeY, int32& OutSizeZ ) const
{
	// @todo Oodle : verify against TextureCompressorModule
	// @todo Oodle : with cinematic mips or not? maybe add a bool arg
	
	int32 SizeX=0,SizeY=0,SizeZ=0;

#if WITH_EDITOR
	GTextureBuildHost->GetBuiltTextureSize(*this, TargetPlatformSettings, SizeX, SizeY, SizeZ);
#endif // WITH_EDITOR

	if ( SizeX == 0 ) //-V547
	{
		// no Editor data
		//	can't support a query about arbitrary target platform
		//	must be a query of current running platform

		// note that using PlatformData size is not right in Editor
		//	because of the different way that LODBias acts in Editor vs cook (as a mip selection, not a size change)

		FTexturePlatformData ** PPlatformData = const_cast<UTexture *>(this)->GetRunningPlatformData();
		if ( PPlatformData && *PPlatformData )
		{
			SizeX = (*PPlatformData)->SizeX;
			SizeY = (*PPlatformData)->SizeY;
			SizeZ = (*PPlatformData)->GetNumSlices();
		}
	}

	OutSizeX = SizeX;
	OutSizeY = SizeY;
	OutSizeZ = SizeZ;
}

void UTexture::GetBuiltTextureSize(const ITargetPlatform* TargetPlatform, int32& OutSizeX, int32& OutSizeY, int32& OutSizeZ) const
{
	const ITargetPlatformSettings* TargetPlatformSettings = nullptr;
	const ITargetPlatformControls* TargetPlatformControls = nullptr;
	
	if ( TargetPlatform )
	{
		TargetPlatformSettings = TargetPlatform->GetTargetPlatformSettings();
		TargetPlatformControls = TargetPlatform->GetTargetPlatformControls();
	}

	GetBuiltTextureSize(TargetPlatformSettings,TargetPlatformControls, OutSizeX, OutSizeY, OutSizeZ);
}


FVector3f UTexture::Blueprint_GetBuiltTextureSize()
{
	const ITargetPlatformSettings* TargetPlatformSettings = nullptr;
	const ITargetPlatformControls* TargetPlatformControls = nullptr;

	#if WITH_EDITOR
	{
		const ITargetPlatform* TargetPlatform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
		if ( TargetPlatform )
		{
			TargetPlatformSettings = TargetPlatform->GetTargetPlatformSettings();
			TargetPlatformControls = TargetPlatform->GetTargetPlatformControls();
		}
	}
	#endif

	// when called in non-Editor context, GetBuiltTextureSize will return the cooked data size in PlatformData

	int32 OutSizeX=0, OutSizeY=0, OutSizeZ=0;
	GetBuiltTextureSize(TargetPlatformSettings,TargetPlatformControls,OutSizeX,OutSizeY,OutSizeZ);

	return FVector3f(OutSizeX,OutSizeY,OutSizeZ);
}

#if WITH_EDITOR
// this is the entry point API to get the texture format name
void UTexture::GetPlatformTextureFormatNamesWithPrefix(const class ITargetPlatform* TargetPlatform,TArray< TArray<FName> >& OutFormats) const
{
	GTextureBuildHost->GetPlatformTextureFormatNamesWithPrefix(*this, TargetPlatform, OutFormats);
}

void GetDefaultTextureFormatNamePerLayer(TArray<FName>& OutFormatNames, const class ITargetPlatformSettings* TargetPlatformSettings, const class ITargetPlatformControls* TargetPlatformControls, const class UTexture* Texture,
	bool bSupportCompressedVolumeTexture, int32 Unused_BlockSize, bool bSupportFilteredFloat32Textures )
{
	GTextureBuildHost->GetDefaultTextureFormatNamePerLayer(*Texture, OutFormatNames, TargetPlatformSettings, TargetPlatformControls, bSupportCompressedVolumeTexture, bSupportFilteredFloat32Textures);
}
#endif // WITH_EDITOR

#if WITH_EDITOR

void UTexture::NotifyMaterials(const ENotifyMaterialsEffectOnShaders EffectOnShaders)
{
	GTextureHost->NotifyMaterials(*this, EffectOnShaders == ENotifyMaterialsEffectOnShaders::Default);
}

#endif //WITH_EDITOR

int64 UTexture::Blueprint_GetMemorySize() const
{
	return CalcTextureMemorySizeEnum(TMC_ResidentMips);
}

void UTexture::Blueprint_GetTextureSourceDiskAndMemorySize(int64 & OutDiskSize,int64 & OutMemorySize) const
{
#if WITH_EDITOR
	OutDiskSize = OutMemorySize = 0;
	GTextureBuildHost->GetSourceDiskAndMemorySize(*this, OutDiskSize, OutMemorySize);
#else
	OutDiskSize = OutMemorySize = 0;
	UE_LOGF(LogTexture, Error, "Blueprint_GetTextureSourceDiskAndMemorySize can only be called WITH_EDITORONLY_DATA. (%ls)", *GetName());
#endif
}

bool UTexture::Blueprint_GetTextureSourceIdString(FString& OutTextureSourceId)
{
	OutTextureSourceId.Reset();

#if WITH_EDITOR
	if (GTextureBuildHost->IsSourceValid(*this))
	{
		OutTextureSourceId = GTextureBuildHost->GetSourceIdString(*this);
		return true;
	}
	return false;
#else
	return false;
#endif
}

bool UTexture::ComputeTextureSourceChannelMinMax(FLinearColor & OutColorMin, FLinearColor & OutColorMax) const
{
	// make sure we fill the outputs if we return failure :
	OutColorMin = FLinearColor(ForceInit);
	OutColorMax = FLinearColor(ForceInit);

#if WITH_EDITOR
	return GTextureBuildHost->ComputeTextureSourceChannelMinMax(*this, OutColorMin, OutColorMax);
#else
	UE_LOGF(LogTexture, Error, "ComputeTextureSourceChannelMinMax can only be called WITH_EDITORONLY_DATA. (%ls)", *GetName());
	return false;
#endif
}

#if WITH_EDITORONLY_DATA
bool UTexture::RequiresVirtualTexturing() const
{
#if WITH_EDITOR
	return GTextureBuildHost->RequiresVirtualTexturing(*this);
#else

	// NOTE: optional: if NumBlocks() > 1 , for UDIM
	//	it does work as a non-VT and will just show the first block
	//	we can either say RequiresVirtualTexturing or not in that case
	/*
	if ( Source.GetNumBlocks() > 1 )
	{
		return true;
	}
	*/

	// also check class == ULightMapVirtualTexture2D ?

	return false;
#endif
}
#endif

int32 UTexture::CalculateLODBias(bool bWithCinematicMipBias) const
{
	// Async caching of PlatformData must be done before calling this
	//	if you call while async CachePlatformData is in progress, you get garbage out

	const UTextureLODSettings* LODSettings = GTextureHost->GetActiveLODSettings();
	return LODSettings ? UE::TextureLODSettings::CalculateLODBias(*LODSettings, this, bWithCinematicMipBias) : 0;
}

void UTexture::GetVirtualTextureBuildSettings(FVirtualTextureBuildSettings& OutSettings) const
{
	OutSettings.Init();
}

void UTexture::CleanupCachedRunningPlatformData()
{
	FTexturePlatformData **RunningPlatformDataPtr = GetRunningPlatformData();

	if ( RunningPlatformDataPtr )
	{
		FTexturePlatformData *&RunningPlatformData = *RunningPlatformDataPtr;

		if ( RunningPlatformData != NULL )
		{
			delete RunningPlatformData;
			RunningPlatformData = NULL;
		}
	}
}

void UTexture::SerializeCookedPlatformData(FArchive& Ar, const bool bSerializeMipData)
{
	if (IsTemplate() )
	{
		return;
	}

	DECLARE_SCOPE_CYCLE_COUNTER( TEXT("UTexture::SerializeCookedPlatformData"), STAT_Texture_SerializeCookedData, STATGROUP_LoadTime );

	UEnum* PixelFormatEnum = UTexture::GetPixelFormatEnum();

#if WITH_EDITOR
	if (Ar.IsCooking() && Ar.IsPersistent())
	{
		GTextureBuildHost->SerializeCookedPlatformData(*this, Ar, bSerializeMipData);
	}
	else
#endif // #if WITH_EDITOR
	{

		FTexturePlatformData** RunningPlatformDataPtr = GetRunningPlatformData();
		if (RunningPlatformDataPtr == nullptr)
		{
			return;
		}

		CleanupCachedRunningPlatformData();
		FTexturePlatformData*& RunningPlatformData = *RunningPlatformDataPtr;
		check(RunningPlatformData == nullptr);
		RunningPlatformData = new FTexturePlatformData();

		FName PixelFormatName = NAME_None;
		Ar << PixelFormatName;
		while (PixelFormatName != NAME_None)
		{
			const int64 PixelFormatValue = PixelFormatEnum->GetValueByName(PixelFormatName);
			const EPixelFormat PixelFormat = (PixelFormatValue != INDEX_NONE && PixelFormatValue < PF_MAX) ? (EPixelFormat)PixelFormatValue : PF_Unknown;

			const int64 SkipOffsetLoc = Ar.Tell();
			int64 SkipOffset = 0;
			Ar << SkipOffset;
			if (RunningPlatformData->PixelFormat == PF_Unknown && GPixelFormats[PixelFormat].Supported)
			{
				// Extra arg is unused here because we're loading
				const bool bStreamable = false;
				RunningPlatformData->SerializeCooked(Ar, this, bStreamable, bSerializeMipData);
			}
			else
			{
				Ar.Seek(SkipOffsetLoc + SkipOffset);
			}
			Ar << PixelFormatName;
		}
	}

	if (Ar.IsLoading())
	{
		LODBias = 0;
	}
}

int32 UTexture::GMinTextureResidentMipCount = NUM_INLINE_DERIVED_MIPS;

void UTexture::SetMinTextureResidentMipCount(int32 InMinTextureResidentMipCount)
{
	int32 MinAllowedMipCount = FPlatformProperties::RequiresCookedData() ? 1 : NUM_INLINE_DERIVED_MIPS;
	GMinTextureResidentMipCount = FMath::Max(InMinTextureResidentMipCount, MinAllowedMipCount);
}

#if WITH_EDITORONLY_DATA
FGuid UTexture::BuildLightingGuidFromHash()
{
#if WITH_EDITOR
	return GTextureBuildHost->BuildLightingGuidFromHash(*this);
#else
	return FGuid::NewGuid();
#endif
}
#endif

#if WITH_EDITOR

ETextureEncodeSpeed UTexture::GetDesiredEncodeSpeed() const
{
	return GTextureBuildHost->GetDesiredEncodeSpeed(*this);
}

int32 UTexture::GetMinTextureSize() const
{
	if (VirtualTextureStreaming)
	{
		FVirtualTextureBuildSettings VirtualTextureBuildSettings;
		GetVirtualTextureBuildSettings(VirtualTextureBuildSettings);
		return FVirtualTextureBuildSettings::ClampAndAlignTileSize(VirtualTextureBuildSettings.TileSize);
	}
	return 0;
}

bool UTexture::CanBuildPlatformData(const ITargetPlatformSettings * TargetPlatform) const
{
	if ( ! GTextureBuildHost->IsSourceValid(*this) )
	{
		return false;
	}

	if ( RequiresVirtualTexturing() )
	{
		if ( ! IsVirtualTexturingEnabled(TargetPlatform) )
		{
			return false;
		}
	}

	return true;
}

int32 UTexture::GetMaxTextureSize() const
{
	return GTextureBuildHost->GetMaxTextureSize(*this);
}

void UTexture::MarkPlatformDataTransient()
{
}

void UTexture::CachePlatformData(bool bAsyncCache, bool bAllowAsyncBuild, bool bAllowAsyncLoading, ITextureCompressorModule* Compressor, bool bForceRebuild)
{
	GTextureBuildHost->CachePlatformData(*this, bAsyncCache, bAllowAsyncBuild, bAllowAsyncLoading, Compressor, bForceRebuild);
}

void UTexture::BeginCachePlatformData()
{
	GTextureBuildHost->BeginCachePlatformData(*this);
}

void UTexture::BeginCacheForCookedPlatformData( const ITargetPlatform *TargetPlatform )
{
	GTextureBuildHost->BeginCacheForCookedPlatformData(*this, TargetPlatform);
}

void UTexture::ClearCachedCookedPlatformData( const ITargetPlatform* TargetPlatform )
{
	GTextureBuildHost->ClearCachedCookedPlatformData(*this, TargetPlatform);
}

void UTexture::ClearAllCachedCookedPlatformData()
{
	GTextureBuildHost->ClearAllCachedCookedPlatformData(*this);
}

bool UTexture::IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform)
{
	return GTextureBuildHost->IsCachedCookedPlatformDataLoaded(*this, TargetPlatform);
}

bool UTexture::IsAsyncCacheComplete() const
{
	return GTextureBuildHost->IsAsyncCacheComplete(*this);
}

bool UTexture::TryCancelCachePlatformData()
{
	return GTextureBuildHost->TryCancelCachePlatformData(*this);
}

void UTexture::FinishCachePlatformData()
{
	GTextureBuildHost->FinishCachePlatformData(*this);
}

void UTexture::ForceRebuildPlatformData()
{
	GTextureBuildHost->ForceRebuildPlatformData(*this);
}

bool UTexture::DownsizeImageUsingTextureSettings(const ITargetPlatform* TargetPlatform, FImage& InOutImage, int32 TargetSize, int32 LayerIndex, bool & OutMadeChanges) const
{
	return GTextureBuildHost->DownsizeImageUsingTextureSettings(*this, TargetPlatform, InOutImage, TargetSize, LayerIndex, OutMadeChanges);
}

void UTexture::GetTargetPlatformBuildSettings(const ITargetPlatform* TargetPlatform, TArray<TArray<FTextureBuildSettings>>& OutSettingPerSupportedFormatPerLayer) const
{
	GTextureBuildHost->GetTargetPlatformBuildSettings(*this, TargetPlatform, OutSettingPerSupportedFormatPerLayer);
}

#endif // #if WITH_EDITOR

bool UTexture::HasHDRSource(int32 LayerIndex) const
{
#if WITH_EDITOR
	return GTextureBuildHost->HasHDRSource(*this, LayerIndex);
#else
	return false;
#endif
}

#if WITH_EDITOR
bool UTexture::IsUDIM() const
{
	return GTextureBuildHost ? GTextureBuildHost->IsUDIM(*this) : false;
}
#endif

void UTexture::SetHost(ITextureHost* Host)
{
	GTextureHost = Host;
}

ITextureHost* UTexture::GetHost()
{
	return GTextureHost;
}

#if WITH_EDITORONLY_DATA
void UTexture::SetBuildHost(ITextureBuildHost* Host)
{
	GTextureBuildHost = Host;
}

ITextureBuildHost* UTexture::GetBuildHost()
{
	return GTextureBuildHost;
}

bool UTexture::UsesLegacyGamma() const
{
	return GTextureBuildHost->UsesLegacyGamma(*this);
}

TextureMipGenSettings UTexture::GetMipGenSettings() const
{
	return GTextureBuildHost->GetMipGenSettings(*this);
}
#endif
