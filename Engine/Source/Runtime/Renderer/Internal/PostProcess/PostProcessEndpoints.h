// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/StringBuilder.h"
#include "Rendering/PostProcessMaterialEndpoint.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "PostProcessEndpoints.generated.h"

/** How display-referred color in a texture is encoded, so that linear color can be composited onto it. */
UENUM(meta = (PythonType))
enum class EDisplayColorEncoding : uint8
{
	/** Encoded for the view family's output device by the tonemapper (sRGB, Rec.709, PQ, scRGB, linear, ...). */
	OutputDevice,

	/**
	 * Display-referred with the display gamma only: gamma-only tonemapper, or scene color that bypassed the tonemapper
	 * (debug view modes, mobile LDR, ...).
	 */
	DisplayGamma,

	/**
	 * Linear when sampled: sRGB texture that bypassed the tonemapper (mobile LDR with sRGB scene color). Hardware decodes on
	 * read and encodes on write, so color is blended as is.
	 */
	Linear,
};

/** FResponse::Data of PostProcess.SceneColor. */
USTRUCT(meta = (PythonType))
struct FSceneColorResponseData
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	EDisplayColorEncoding Encoding = EDisplayColorEncoding::OutputDevice;
};

/** FResponse::Data of PostProcess.SceneColorBeforeTonemap. */
USTRUCT(meta = (PythonType))
struct FSceneColorBeforeTonemapResponseData
{
	GENERATED_BODY()

	/** The scale applied to the color: divide by it for luminance. */
	UPROPERTY(meta = (PythonReadOnly))
	float PreExposure = 1.0f;
};

namespace UE::Renderer::PostProcess::Endpoints
{
	/**
	 * Display-referred scene color right before the authoring overlay is composited, at the resolution of the post processing
	 * chain at that point. Output: Color. Data: FSceneColorResponseData.
	 */
	inline const FLazyName SceneColor(TEXT("PostProcess.SceneColor"));

	/** Output: Color. Data: FSceneColorBeforeTonemapResponseData. */
	inline const FLazyName SceneColorBeforeTonemap(TEXT("PostProcess.SceneColorBeforeTonemap"));

	/**
	 * Selection outlines, editor and debug primitives, before they're composited onto scene color: linear premultiplied color
	 * (Rec.709 primaries, 1.0 = SDR reference white), coverage in alpha. Only offered when an overlay is drawn. Output: Color.
	 */
	inline const FLazyName AuthoringOverlay(TEXT("PostProcess.AuthoringOverlay"));
}

namespace UE::Renderer::BufferMaterials::Endpoints
{
	/** Prefix of the BufferMaterials.* endpoints: one per material entry of the buffer visualization registry, e.g. BufferMaterials.BaseColor. */
	inline constexpr FStringView Prefix = TEXTVIEW("BufferMaterials.");

	/** The output of the BufferMaterials.* endpoints, the same as PostProcess.Material's. Data: FPostProcessMaterialResponseData. */
	inline const FLazyName& Output = UE::Renderer::PostProcess::Endpoints::PostProcessMaterialOutput;

	/**
	 * The endpoint of a buffer visualization material entry, a key of [Engine.BufferVisualizationMaterials], or None if the entry is None or the
	 * prefixed name doesn't fit in an FName.
	 */
	inline FName GetEndpointName(FName MaterialEntryName)
	{
		if (MaterialEntryName.IsNone())
		{
			return FName();
		}

		// The number suffix isn't part of the stored name, so only the plain name counts against NAME_SIZE.
		TStringBuilder<64> Endpoint;
		Endpoint << Prefix;
		MaterialEntryName.GetDisplayNameEntry()->AppendNameToString(Endpoint);
		return Endpoint.Len() < NAME_SIZE ? FName(Endpoint.ToView(), MaterialEntryName.GetNumber()) : FName();
	}

	/** The buffer visualization material entry of a BufferMaterials.* endpoint, or None for other endpoints. */
	inline FName GetMaterialEntryName(FName Endpoint)
	{
		TStringBuilder<64> Name;
		Endpoint.GetDisplayNameEntry()->AppendNameToString(Name);
		const FStringView NameView = Name.ToView();
		return NameView.StartsWith(Prefix, ESearchCase::IgnoreCase) && NameView.Len() > Prefix.Len() 
			? FName(NameView.RightChop(Prefix.Len()), Endpoint.GetNumber()) 
			: FName();
	}
}
