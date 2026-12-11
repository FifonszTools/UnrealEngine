// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Implementations/ThumbnailBaseProcessor.h"

#include "SemanticSearchIndexing.h"
#include "SemanticSearchModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetThumbnail.h"
#include "CaptureVisuals/CaptureVisuals.h"
#include "CaptureVisuals/CaptureVisualsShared.h"
#include "Containers/Queue.h"
#include "Containers/Ticker.h"
#include "DerivedDataRequestOwner.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "ImageCore.h"
#include "Misc/Guid.h"
#include "Misc/ObjectThumbnail.inl"
#include "Misc/PackageName.h"
#include "ObjectTools.h"
#include "RenderingThread.h"
#include "Tasks/Task.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include <atomic>

namespace UE::SemanticSearch
{

bool PrepareThumbnail(FObjectThumbnail& Thumbnail, FAssetMedia& OutMedia, FString& OutError)
{
	// Convert the format from BGRA8 to RGBA8 inplace
	Thumbnail.DecompressImageData();
	if (!ensure(Thumbnail.GetImage().Format == ERawImageFormat::BGRA8))
	{
		OutError = TEXT("Thumbnail was using an unexpected data format.");
		return false;
	}
	TArrayView<uint8> UncompressedImage = Thumbnail.AccessImageData();
	for (int32 PixelIndex = 0; PixelIndex < UncompressedImage.Num(); PixelIndex += 4)
	{
		constexpr int32 RedOffsetInBGRA8 = 2;
		Swap(UncompressedImage[PixelIndex], UncompressedImage[PixelIndex + RedOffsetInBGRA8]);
	}
	Thumbnail.CompressImageData();
	Thumbnail.AccessImageData().Empty();

	FThumbnailCompressionInterface* Compressor = Thumbnail.GetCompressor();
	if (!Compressor)
	{
		OutError = TEXT("Thumbnail compressor is null");
		return false;
	}

	OutMedia.MimeType = Compressor->GetMimeType();
	OutMedia.Data     = MoveTemp(Thumbnail.AccessCompressedImageData());
	return true;
}

bool LoadPackageThumbnail(const FAssetData& AssetData, FAssetMedia& OutMedia, FString& OutError)
{
	FString PackagePath;
	if (!FPackageName::DoesPackageExist(AssetData.PackageName.ToString(), &PackagePath))
	{
		OutError = FString::Printf(TEXT("Package %s does not exist"), *AssetData.PackageName.ToString());
		return false;
	}
 
	FName ObjectFullName = *AssetData.GetFullName();
	TSet<FName> ObjectsFullName;
	ObjectsFullName.Add(ObjectFullName);
 
	FThumbnailMap ThumbnailMap;
	// Don't use the cache to avoid pollution. Consider revisiting this?
	if (!ThumbnailTools::LoadThumbnailsFromPackageDirectly(PackagePath, ObjectsFullName, ThumbnailMap, PackagePath))
	{
		OutError = FString::Printf(TEXT("Couldn't read thumbnails from package %s"), *PackagePath);
		return false;
	}
 
	FObjectThumbnail* Thumbnail = ThumbnailMap.Find(ObjectFullName);
	if (!Thumbnail)
	{
		OutError = FString::Printf(TEXT("Package %s has no saved thumbnail for %s"), *AssetData.PackageName.ToString(), *AssetData.AssetName.ToString());
		return false;
	}
	return PrepareThumbnail(*Thumbnail, OutMedia, OutError);
}

/** Bump to recaption only the assets captioned from a custom thumbnail. */
static constexpr int32 CustomThumbnailCaptionRevision = 1;

FAssetData FindCustomThumbnailTexture(const FAssetData& AssetData)
{
	FString TagValue;
	if (!AssetData.GetTagValue(FAssetThumbnailPool::CustomThumbnailTagName, TagValue) || TagValue.IsEmpty())
	{
		return FAssetData();
	}
	const FSoftObjectPath ThumbnailPath(FPackageName::ExportTextPathToObjectPath(TagValue));
	// On-disk data only: in-memory lookups aren't safe off the game thread.
	return IAssetRegistry::GetChecked().GetAssetByObjectPath(ThumbnailPath, /*bIncludeOnlyOnDiskAssets=*/true);
}

namespace
{
	/**
	 * Runs cooked thumbnail loads on the game thread, which owns FThumbnailExternalCache, within a per-frame budget so a
	 * large batch of referenced content does not stall a frame. Loads can be queued from any thread.
	 */
	class FCookedThumbnailLoads
	{
	public:
		static void Enqueue(TUniqueFunction<void()>&& Load)
		{
			static FCookedThumbnailLoads Instance;
			Instance.Loads.Enqueue(MoveTemp(Load));
			if (!Instance.bTicking.exchange(true, std::memory_order_acq_rel))
			{
				FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(&Instance, &FCookedThumbnailLoads::Tick));
			}
		}

	private:
		bool Tick(float /*DeltaTime*/)
		{
			constexpr double BudgetSeconds = 0.008;
			const double EndSeconds = FPlatformTime::Seconds() + BudgetSeconds;
			TUniqueFunction<void()> Load;
			while (FPlatformTime::Seconds() < EndSeconds && Loads.Dequeue(Load))
			{
				Load();
			}
			if (!Loads.IsEmpty())
			{
				return true;
			}
			bTicking.store(false, std::memory_order_release);
			// A load queued after the check above found the ticker still running, so keep it unless that load registered another.
			return !Loads.IsEmpty() && !bTicking.exchange(true, std::memory_order_acq_rel);
		}

		TQueue<TUniqueFunction<void()>, EQueueMode::Mpsc> Loads;
		std::atomic<bool> bTicking{false};
	};
}

bool FThumbnailBaseAssetProcessor::GenerateAssetHash(const FAssetData& Asset, FMemoryHasherBlake3& InHasher) const
{
	if (!IAssetProcessor::GenerateAssetHash(Asset, InHasher))
	{
		return false;
	}

	// Assets with a custom thumbnail are captioned from it, so their captions follow it. Assets without one keep
	// their existing keys.
	const FAssetData CustomThumbnail = FindCustomThumbnailTexture(Asset);
	FAssetPackageData ThumbnailPackageData;
	if (CustomThumbnail.IsValid()
		&& (CustomThumbnail.HasAnyPackageFlags(PKG_Cooked)
			|| IAssetRegistry::GetChecked().TryGetAssetPackageData(CustomThumbnail.PackageName, ThumbnailPackageData) == UE::AssetRegistry::EExists::Exists))
	{
		int32 Revision = CustomThumbnailCaptionRevision;
		InHasher << Revision;
		// A cooked thumbnail has no saved hash; its referenced content root's version stands in for it.
		FIoHash ThumbnailHash = Private::GetPackageSavedHash(CustomThumbnail.PackageName);
		InHasher << ThumbnailHash;
	}
	return true;
}

void FThumbnailBaseAssetProcessor::GenerateCaptionRequest(const TSharedRef<const FAssetData>& InAsset, bool bUseSlowPath, DerivedData::FRequestOwner& RequestOwner, FOnRequestComplete OnRequestComplete) const
{
	if (IsEngineExitRequested())
	{
		OnRequestComplete(false, FCaptionRequest(), FString(), EAssetIndexFailureReason::None);
		return;
	}

	if (!bUseSlowPath && InAsset->HasAnyPackageFlags(PKG_Cooked))
	{
		// Cooked packages keep no thumbnails. Referenced content ships the ones the Content Browser shows in an external
		// cache that only the game thread may read, so load them there and prepare the image on a worker.
		TSharedRef<FOnRequestComplete> SharedOnComplete = MakeShared<FOnRequestComplete>(MoveTemp(OnRequestComplete));
		FCookedThumbnailLoads::Enqueue([InAsset, &RequestOwner, this, SharedOnComplete, CustomThumbnail = FindCustomThumbnailTexture(*InAsset)]()
		{
			DerivedData::FRequestBarrier Barrier(RequestOwner);
			if (RequestOwner.IsCanceled())
			{
				(*SharedOnComplete)(false, FCaptionRequest(), FString(), EAssetIndexFailureReason::None);
				return;
			}
			FObjectThumbnail Thumbnail;
			const bool bLoaded = (CustomThumbnail.IsValid() && ThumbnailTools::LoadThumbnailFromPackage(CustomThumbnail, Thumbnail))
				|| (UsesPackageThumbnail() && ThumbnailTools::LoadThumbnailFromPackage(*InAsset, Thumbnail));
			UE::Tasks::Launch(UE_SOURCE_LOCATION,
				[InAsset, &RequestOwner, this, SharedOnComplete, bLoaded, Thumbnail = MoveTemp(Thumbnail)]() mutable
			{
				DerivedData::FRequestBarrier Barrier(RequestOwner);
				FAssetMedia Media;
				FString Error;
				if (!bLoaded || !PrepareThumbnail(Thumbnail, Media, Error))
				{
					(*SharedOnComplete)(false, FCaptionRequest(),
						Error.IsEmpty() ? FString(TEXT("Couldn't fetch a cached thumbnail for the cooked asset")) : MoveTemp(Error),
						EAssetIndexFailureReason::PreProcessor);
					return;
				}
				FCaptionRequest CaptionRequest;
				CaptionRequest.AssetMedia.Add(MoveTemp(Media));
				CaptionRequest.AssetPath = InAsset->GetObjectPathString();
				CaptionRequest.AssetType = InAsset->AssetClassPath.ToString();
				CaptionRequest.Metadata  = GetMetadata(InAsset);
				CaptionRequest.UserPrompt = GetUserPrompt(InAsset);
				(*SharedOnComplete)(true, MoveTemp(CaptionRequest), FString(), EAssetIndexFailureReason::None);
			});
		});
		return;
	}

	if (!bUseSlowPath)
	{
		// Caption what the Content Browser shows: the custom thumbnail if there is one, else the package thumbnail.
		FAssetMedia Media;
		FString Error;
		const FAssetData CustomThumbnail = FindCustomThumbnailTexture(*InAsset);
		bool bLoaded = CustomThumbnail.IsValid() && LoadPackageThumbnail(CustomThumbnail, Media, Error);
		if (!bLoaded && UsesPackageThumbnail())
		{
			bLoaded = LoadPackageThumbnail(*InAsset, Media, Error);
		}
		if (!bLoaded)
		{
			OnRequestComplete(false, FCaptionRequest(),
				Error.IsEmpty() ? FString(TEXT("Couldn't fetch an on-disk thumbnail for the asset")) : Error,
				EAssetIndexFailureReason::PreProcessor);
			return;
		}
		FCaptionRequest CaptionRequest;
		CaptionRequest.AssetMedia.Add(MoveTemp(Media));
		CaptionRequest.AssetPath = InAsset->GetObjectPathString();
		CaptionRequest.AssetType = InAsset->AssetClassPath.ToString();
		CaptionRequest.Metadata  = GetMetadata(InAsset);
		CaptionRequest.UserPrompt = GetUserPrompt(InAsset);
		OnRequestComplete(true, MoveTemp(CaptionRequest), FString(), EAssetIndexFailureReason::None);
		return;
	}

	// Slow path: use FTSTicker because FCaptureVisuals::Orbit calls UWorld::Tick internally
	TSharedRef<FOnRequestComplete> SharedOnComplete =
		MakeShared<FOnRequestComplete>(MoveTemp(OnRequestComplete));

	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
		[InAsset, &RequestOwner, this, SharedOnComplete](float /*DeltaTime*/) -> bool
	{
		DerivedData::FRequestBarrier Barrier(RequestOwner);

		const FString ObjectPath = InAsset->GetObjectPathString();
		const FString AssetClassPathStr = InAsset->AssetClassPath.ToString();
		UE_LOGF(LogSemanticSearch, Log, "SlowPath: entering for %ls (class=%ls)", *ObjectPath, *AssetClassPathStr);

		// Pre-load gate: lets subclasses reject assets that would fatally crash inside LoadObject
		// (e.g., Blueprints whose parent class can't be resolved).
		FString PreLoadError;
		if (!CanLoadAsset(*InAsset, PreLoadError))
		{
			UE_LOGF(LogSemanticSearch, Log, UTF8TEXT("SlowPath: skipping %ls — %ls"),
				*ObjectPath, *PreLoadError);
			(*SharedOnComplete)(false, FCaptionRequest(),
				PreLoadError.IsEmpty() ? FString::Printf(TEXT("Slow path: asset rejected by pre-load check (%s)"), *ObjectPath) : MoveTemp(PreLoadError),
				EAssetIndexFailureReason::PreProcessor);
			return false;
		}

		UObject* Asset = LoadObject<UObject>(nullptr, *ObjectPath);
		if (!Asset)
		{
			(*SharedOnComplete)(false, FCaptionRequest(),
				FString::Printf(TEXT("Slow path: failed to load asset %s"), *ObjectPath),
				EAssetIndexFailureReason::PreProcessor);
			return false;
		}

		// Asset-class-specific preparation (e.g. UBP compile). No-op by default.
		PrepareAssetForSlowPathRender(Asset);

		// Make sure all queued render commands have run before we hand the asset to SceneCapture2D.
		FlushRenderingCommands();

		// Pin the asset across the async capture so a mid-render GC can't reap it.
		TStrongObjectPtr<UObject> StrongAsset(Asset);

		auto OnCapture = [InAsset, StrongAsset, this, SharedOnComplete, &RequestOwner]
			(TArray<FCaptureResult>&& Results, const FString& Error)
		{
			DerivedData::FRequestBarrier Barrier(RequestOwner);

			if (!Error.IsEmpty() || Results.IsEmpty())
			{
				FString FailMsg = Error.IsEmpty()
					? FString(TEXT("CaptureVisuals returned no images"))
					: Error;
				UE_LOGF(LogSemanticSearch, Log, "SlowPath: capture failed for %ls: %ls",
					*InAsset->GetObjectPathString(), *FailMsg);
				(*SharedOnComplete)(false, FCaptionRequest(), MoveTemp(FailMsg),
					EAssetIndexFailureReason::PreProcessor);
				return;
			}

			FCaptionRequest Req;
			Req.AssetPath = InAsset->GetObjectPathString();
			Req.AssetType = InAsset->AssetClassPath.ToString();
			Req.Metadata  = GetMetadata(InAsset);
			Req.UserPrompt = GetUserPrompt(InAsset);
			for (FCaptureResult& R : Results)
			{
				Req.AssetMedia.Add(MoveTemp(R.Media));
			}
			UE_LOGF(LogSemanticSearch, Log, "SlowPath: capture OK for %ls (%d image(s))",
				*Req.AssetPath, Req.AssetMedia.Num());
			(*SharedOnComplete)(true, MoveTemp(Req), FString(),
				EAssetIndexFailureReason::None);
		};

		if (Cast<UStaticMesh>(Asset) || Cast<USkeletalMesh>(Asset))
		{
			FOrbitSettings Settings;
			Settings.NumShots = 2;
			FCaptureVisuals::Orbit({ Asset }, Settings, /*bDisableShadows=*/true, MoveTemp(OnCapture));
		}
		else
		{
			// const int32 Res = 512;
			// FCaptureVisuals::AssetThumbnail(Asset, Res, MoveTemp(OnCapture));
			(*SharedOnComplete)(false, FCaptionRequest(), 
				FString(TEXT("Unsupported asset type for slow path")), 
				EAssetIndexFailureReason::PreProcessor);
		}

		return false;
	}));
}

}
