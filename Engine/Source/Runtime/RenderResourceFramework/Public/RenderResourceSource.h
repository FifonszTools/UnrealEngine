// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "UObject/Interface.h"
#include "UObject/ObjectMacros.h"

#if WITH_EDITOR
#include "RenderResourceCreation.h"
#endif

#include "RenderResourceSource.generated.h"

class ITargetPlatform;

UINTERFACE(MinimalAPI, NotBlueprintable, meta = (CannotImplementInterfaceInBlueprint))
class URenderResourceSource : public UInterface
{
	GENERATED_BODY()
};

/**
 * The editor-only source of a URenderResourceAsset kind, implemented by a UPARTIAL of the kind's asset class defined beside its build code, typically in an uncooked-only module loaded in the same phase as the asset's module.
 * The partial's properties are editor-only data of the asset itself, so duplicates, undo and saves copy them as any other property and cooks leave them out.
 * Assets whose partial is not loaded do not implement the interface and have nothing to build from.
 */
class IRenderResourceSource
{
	GENERATED_BODY()

public:
#if WITH_EDITOR
	/**
	 * Game thread. The build input of the current source, holding everything the build needs so it never reads the asset, made with the kind's MakeBuildInput and Context.
	 * A kind whose builds depend on the platform takes the recipe's platform values from the kind's GetPlatformSettings(Context).
	 */
	virtual UE::RenderResource::FBuildInput MakeBuildInput(const UE::RenderResource::FBuildInputContext& Context) const = 0;

	/**
	 * Game thread. Brings what the asset keeps of the source outside its payload up to date, such as bounds that are known before the build.
	 * The asset calls it before it makes the build input of the editor's definition, so that data is current before any notice of that build.
	 */
	virtual void UpdateOwner()
	{
	}
#endif
};

#if WITH_EDITOR
namespace UE::RenderResource
{
	/** Game thread. The build input of Source for TargetPlatform, null for the editor. */
	RENDERRESOURCEFRAMEWORK_API FBuildInput MakeBuildInput(const IRenderResourceSource& Source, const ITargetPlatform* TargetPlatform);
}
#endif
