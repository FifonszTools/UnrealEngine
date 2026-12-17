// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Streaming/IRenderAssetStreamingHost.h"
#include "ContentStreaming.h"
#include "Engine/StreamableRenderAsset.h"
#include "RenderAssetUpdate.h"
#include "Streaming/SimpleStreamableAssetManager.h"
#include "Streaming/StreamingManagerTexture.h"

extern bool TrackRenderAssetEvent(struct FStreamingRenderAsset* StreamingRenderAsset, UStreamableRenderAsset* RenderAsset, bool bForceMipLevelsToBeResident, const FRenderAssetStreamingManager* Manager);

/** Streams UStreamableRenderAssets with the engine's render asset streaming manager. */
static struct FEngineRenderAssetStreamingHost final : IRenderAssetStreamingHost
{
	FEngineRenderAssetStreamingHost()
	{
		UStreamableRenderAsset::SetStreamingHost(this);
	}

	virtual bool IsStreamingEnabled(EStreamableRenderAssetType Type) override
	{
		return IStreamingManager::Get().IsRenderAssetStreamingEnabled(Type);
	}

	virtual void Link(UStreamableRenderAsset* Asset) override
	{
		IStreamingManager::Get().GetRenderAssetStreamingManager().AddStreamingRenderAsset(Asset);
	}

	virtual void Unlink(UStreamableRenderAsset* Asset) override
	{
		IStreamingManager::Get().GetRenderAssetStreamingManager().RemoveStreamingRenderAsset(Asset);
	}

	virtual bool IsFullyStreamedIn(UStreamableRenderAsset* Asset) override
	{
		return IStreamingManager::Get().GetRenderAssetStreamingManager().IsFullyStreamedIn(Asset);
	}

	virtual void Update(UStreamableRenderAsset* Asset) override
	{
		IStreamingManager::Get().GetRenderAssetStreamingManager().UpdateIndividualRenderAsset(Asset);
	}

	virtual void OnUpdateAbandoned(UStreamableRenderAsset* Asset, TRefCountPtr<FRenderAssetUpdate>& Update) override
	{
		IStreamingManager::Get().GetRenderAssetStreamingManager().OnRenderAssetUpdateAbandoned(Asset, Update);
	}

	virtual void Untrack(UStreamableRenderAsset* Asset) override
	{
		TrackRenderAssetEvent(nullptr, Asset, false, nullptr);
	}

	virtual FSSAMAssetHandle AllocateHandle() override
	{
		return FSimpleStreamableAssetManager::IsEnabled() ? FSimpleStreamableAssetManager::AllocateAssetHandle() : FSSAMAssetHandle{};
	}

	virtual void ReleaseHandle(FSSAMAssetHandle Handle) override
	{
		if (FSimpleStreamableAssetManager::IsEnabled())
		{
			FSimpleStreamableAssetManager::QueueRegisteredAssetHandleRelease(Handle);
		}
	}

	virtual void MarkMountedStateDirty(FIoFilenameHash FilenameHash) override
	{
		IStreamingManager::Get().GetRenderAssetStreamingManager().MarkMountedStateDirty(FilenameHash);
	}

	virtual bool IsSimpleStreamableAssetManagerEnabled() override
	{
		return FSimpleStreamableAssetManager::IsEnabled();
	}

	virtual void FastForceFullyResident(UStreamableRenderAsset* Asset) override
	{
		IStreamingManager::Get().GetRenderAssetStreamingManager().FastForceFullyResident(Asset);
	}

	virtual void FlushAsyncWork() override
	{
		static_cast<FRenderAssetStreamingManager&>(IStreamingManager::Get().GetRenderAssetStreamingManager()).FlushAsyncStreamingWork();
	}
} GEngineRenderAssetStreamingHost;
