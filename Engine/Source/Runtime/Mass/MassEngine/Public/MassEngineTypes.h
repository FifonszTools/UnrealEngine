// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Logging/LogCategory.h"
#include "UObject/NameTypes.h"

MASSENGINE_API DECLARE_LOG_CATEGORY_EXTERN(LogMassEngine, Warning, All);

namespace UE::Mass::Signals
{
	inline const FName TransformChanged = FName(TEXT("TransformChanged"));

	/**
	 * A render pose on the entity changed while its simulated pose did not: the entity's render offset, or a mesh's render transform override.
	 * Consumers of a render pose read it again.
	 * A consumer of the simulated pose alone has no use for it.
	 * The render state pass takes it for every kind.
	 * A light or a decal follows the render offset, so it applies an unchanged transform again when only a mesh's override changed.
	 */
	inline const FName RenderTransformChanged = FName(TEXT("RenderTransformChanged"));
} // UE::Mass::Signals

namespace UE::Mass::ProcessorGroupNames
{
	inline const FName SetupRenderState = FName(TEXT("SetupRenderState"));

	inline const FName UpdateRenderState = FName(TEXT("UpdateRenderState"));

	inline const FName CreateRenderState = FName(TEXT("CreateRenderState"));
} // UE::Mass::ProcessorGroupNames
