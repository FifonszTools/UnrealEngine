// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UMaterialInterface;

#include "PostProcessMaterialEndpoint.generated.h"

/** Pixel format class of the PostProcess.Material output. */
UENUM(meta = (PythonType))
enum class EPostProcessMaterialEndpointPrecision : uint8
{
	/** PF_FloatRGBA, regardless of the post process chain's format (e.g. PF_FloatR11G11B10, which has no alpha). */
	Default,

	/** A32B32G32R32F. */
	Float32,
};

/** Parameters of the PostProcess.Material endpoint. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FPostProcessMaterialEndpointParameters
{
	GENERATED_BODY()

	/** The post process material to render, at its blendable location. */
	UPROPERTY(meta = (PythonReadWrite))
	TWeakObjectPtr<UMaterialInterface> Material;

	UPROPERTY(meta = (PythonReadWrite))
	EPostProcessMaterialEndpointPrecision Precision = EPostProcessMaterialEndpointPrecision::Default;
};

/** The transfer function of the PostProcess.Material output, to decode it into linear values. */
UENUM(meta = (PythonType))
enum class EPostProcessMaterialTransfer : uint8
{
	/** Linear: before tonemapping, or after it for a linear output device (HDR scene captures, scRGB, linear EXR). */
	Linear,

	/** sRGB, extended above 1.0 when SDR-referred. */
	SRGB,

	// Value 2 was Rec709. Preserve the remaining values exposed to Python.

	/** A power of Gamma: the display gamma (gamma-only tonemapper, explicit gamma mapping), or BT.1886 (2.4). */
	Gamma = 3,

	/** SMPTE ST 2084 (PQ). */
	PQ,

	/** A curve the others don't describe: sRGB with the Filmic tonemapper's display gamma adjustment (a display gamma other than 2.2). */
	Other,
};

/** How after-tonemapping color is encoded when it's SDR-referred: on HDR output that converts it to HDR after the after-tonemapping materials. */
UENUM(meta = (PythonType))
enum class ESDRReferredEncoding : uint8
{
	/** Not SDR-referred: encoded like PostProcess.SceneColor. */
	None,

	/** Extended sRGB with paper white at 1.0, keeping values above it (r.HDR.SDRReferredAfterTonemapMaterials). */
	ExtendedSRGB,

	/** BT.1886 (gamma 2.4) with paper white at 1.0, clipped to [0, 1] (r.HDR.Display.SDRScene). */
	BT1886,
};

/** FResponse::Data of the PostProcess.Material and BufferMaterials.* endpoints. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FPostProcessMaterialResponseData
{
	GENERATED_BODY()

	/** The material runs before tonemapping: Color holds linear values, rather than display-referred color encoded like PostProcess.SceneColor. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bBeforeTonemapping = false;

	/** The material runs after tonemapping on SDR-referred color that's converted to HDR after it: how Color is encoded instead of like PostProcess.SceneColor. */
	UPROPERTY(meta = (PythonReadOnly))
	ESDRReferredEncoding SDRReferredEncoding = ESDRReferredEncoding::None;

	/** How Color's values are encoded, for clients that decode them rather than composite them like PostProcess.SceneColor. */
	UPROPERTY(meta = (PythonReadOnly))
	EPostProcessMaterialTransfer Transfer = EPostProcessMaterialTransfer::Linear;

	/** The exponent of Transfer Gamma. */
	UPROPERTY(meta = (PythonReadOnly))
	float Gamma = 2.2f;
};

namespace UE::Renderer::PostProcess::Endpoints
{
	/** Renders a post process material for the view, see FPostProcessMaterialEndpointParameters. */
	inline const FLazyName PostProcessMaterialEndpoint(TEXT("PostProcess.Material"));
	inline const FLazyName PostProcessMaterialOutput(TEXT("Color"));
}
