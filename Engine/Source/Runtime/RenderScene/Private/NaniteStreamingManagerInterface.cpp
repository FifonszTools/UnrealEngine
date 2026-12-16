// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NaniteStreamingManagerInterface.h"

#include "Misc/Crc.h"
#include "Rendering/NaniteResourceData.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "RHIShaderPlatform.h"
#include "UObject/Object.h"

namespace Nanite
{

IResourceStreamingManager* GResourceStreamingManager = nullptr;

/** Checks that the resources can be registered with the streaming manager and sets their persistent hash. */
static bool PrepareInitResources(FResources& Resources, const UObject* Owner)
{
	if (Resources.PageStreamingStates.Num() == 0)
	{
		// Skip resources that have their render data stripped
		return false;
	}

	// TODO: Should remove bulk data from built data if platform cannot run Nanite in any capacity
	if (!DoesPlatformSupportNanite(GMaxRHIShaderPlatform))
	{
		return false;
	}

	// Root pages should be available here. If they aren't, this resource has probably already been initialized and added to the streamer. Investigate!
	check(Resources.RootData.Num() > 0);
	// The hash only needs to be nonzero; resources registered without an owner share the fallback value
	Resources.PersistentHash = Owner ? FMath::Max(FCrc::StrCrc32<TCHAR>(*Owner->GetName()), 1u) : 1u;
	return true;
}

void InitResources(FResources& Resources, const UObject* Owner)
{
#if WITH_EDITOR
	InitResources(Resources, Owner, UE::DerivedData::FCacheKeyProxy(), FIoHash::Zero);
#else
	if (PrepareInitResources(Resources, Owner))
	{
		ENQUEUE_RENDER_COMMAND(InitNaniteResources)(
			[ResourcesPtr = &Resources](FRHICommandListImmediate& RHICmdList)
			{
				GResourceStreamingManager->Add(ResourcesPtr);
			}
		);
	}
#endif
}

#if WITH_EDITOR
void InitResources(FResources& Resources, const UObject* Owner, const UE::DerivedData::FCacheKeyProxy& DDCKey, const FIoHash& DDCRawHash)
{
	if (PrepareInitResources(Resources, Owner))
	{
		ENQUEUE_RENDER_COMMAND(InitNaniteResources)(
			[ResourcesPtr = &Resources, EditorInfo = FResourceEditorInfo{ Owner ? Owner->GetPathName() : FString(), DDCKey, DDCRawHash }](FRHICommandListImmediate& RHICmdList) mutable
			{
				GResourceStreamingManager->Add(ResourcesPtr, MoveTemp(EditorInfo));
			}
		);
	}
}
#endif

bool ReleaseResources(FResources& Resources)
{
	if (Resources.PageStreamingStates.Num() == 0)
	{
		return false;
	}

	// TODO: Should remove bulk data from built data if platform cannot run Nanite in any capacity
	if (!DoesPlatformSupportNanite(GMaxRHIShaderPlatform))
	{
		return false;
	}

	ENQUEUE_RENDER_COMMAND(ReleaseNaniteResources)(
		[ResourcesPtr = &Resources](FRHICommandListImmediate& RHICmdList)
		{
			GResourceStreamingManager->Remove(ResourcesPtr);
		}
	);
	return true;
}

} // namespace Nanite
