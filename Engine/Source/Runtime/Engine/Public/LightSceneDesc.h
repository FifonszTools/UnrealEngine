// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Color.h"

class FLightSceneProxy;

/**
 * One light's in-place colour and brightness update, built by the Mass light builder (FMassLocalLightProxyBuilder::TryBuildRadianceUpdate).
 * Carries what ULightComponent::UpdateColorAndBrightness reads from the component.
 */
struct FLightSceneColorDesc
{
	FLightSceneProxy* SceneProxy = nullptr;
	/** The component equivalent of ULightComponent::GetColoredLightBrightness. */
	FLinearColor ColoredBrightness = FLinearColor::White;
	float IndirectLightingScale = 1.0f;
	float VolumetricScatteringIntensity = 1.0f;
};
