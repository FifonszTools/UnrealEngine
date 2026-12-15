// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	ShowFlags.cpp: Show Flag Definitions.
=============================================================================*/

#include "ShowFlags.h"
#include "RenderUtils.h"
#include "HAL/IConsoleManager.h"
#include "ShowFlags/DebugShowFlags.h"
#include "ShowFlags/EditorShowFlags.h"
#include "ShowFlags/LightingShowFlags.h"
#include "ShowFlags/PostProcessShowFlags.h"
#include "ShowFlags/PrimitiveShowFlags.h"
#include "ShowFlags/ViewModeShowFlags.h"
#include "ShowFlags/VisualizeShowFlags.h"

UE_IMPLEMENT_MODULAR_SHOW_FLAGS(FPostProcessShowFlags, , SFG_PostProcess)
UE_IMPLEMENT_MODULAR_SHOW_FLAGS(FLightingShowFlags, , SFG_LightingFeatures)
UE_IMPLEMENT_MODULAR_SHOW_FLAGS(FPrimitiveShowFlags, , SFG_Advanced)
UE_IMPLEMENT_MODULAR_SHOW_FLAGS(FEditorShowFlags, , SFG_Advanced)
UE_IMPLEMENT_MODULAR_SHOW_FLAGS(FViewModeShowFlags, , SFG_Hidden)
UE_IMPLEMENT_MODULAR_SHOW_FLAGS(FVisualizeShowFlags, , SFG_Visualize)
UE_IMPLEMENT_MODULAR_SHOW_FLAGS(FDebugShowFlags, , SFG_Developer)

void ApplyViewMode(EViewModeIndex ViewModeIndex, bool bPerspective, FEngineShowFlags& EngineShowFlags)
{
	bool bPostProcessing = true;

	switch(ViewModeIndex)
	{
		case VMI_BrushWireframe:
			bPostProcessing = false;
			break;
		case VMI_Wireframe:
			bPostProcessing = false;
			break;
		case VMI_Unlit:
			bPostProcessing = false;
			break;
		default:
		case VMI_Lit: 
			bPostProcessing = true;
			break;
		case VMI_Lit_DetailLighting:
			bPostProcessing = true;
			break;
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		case VMI_Lit_Wireframe:
			bPostProcessing = true;
			break;
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
		case VMI_LightingOnly:
			bPostProcessing = true;
			break;
		case VMI_LightComplexity:
			bPostProcessing = false;
			break;
		case VMI_ShaderComplexity:
		case VMI_QuadOverdraw:
		case VMI_ShaderComplexityWithQuadOverdraw:
		case VMI_PrimitiveDistanceAccuracy:
		case VMI_MeshUVDensityAccuracy:
		case VMI_MaterialTextureScaleAccuracy:
		case VMI_RequiredTextureResolution:
		case VMI_SampledTextures:
		case VMI_LODColoration:
		case VMI_HLODColoration:
		case VMI_VisualizeActorColoration:
		case VMI_StreamingTextureDeficit:
		case VMI_StreamingTextureResidency:
		case VMI_StreamingMeshLODDeficit:
		case VMI_StreamingMeshLODResidency:
			bPostProcessing = false;
			break;
		case VMI_StationaryLightOverlap:
			bPostProcessing = false;
			break;
		case VMI_LightmapDensity:
			bPostProcessing = false;
			break;
		case VMI_LitLightmapDensity:
			bPostProcessing = false;
			break;
		case VMI_VisualizeBuffer:
			bPostProcessing = true;
			break;
		case VMI_VisualizeNanite:
			bPostProcessing = true;
			break;
		case VMI_VisualizeLumen:
			bPostProcessing = true;
			break;
		case VMI_VisualizeMegaLights:
			bPostProcessing = true;
			break;
		case VMI_VisualizeSubstrate:
			bPostProcessing = true;
			break;
		case VMI_VisualizeGroom:
			bPostProcessing = true;
			break;
		case VMI_VisualizeVirtualShadowMap:
			bPostProcessing = true;
			break;
		case VMI_VisualizeGPUSkinCache:
			bPostProcessing = false;
			break;
		case VMI_LWCComplexity:
			bPostProcessing = false;
			break;
		case VMI_ReflectionOverride:
			bPostProcessing = true;
			break;
		case VMI_CollisionPawn:
		case VMI_CollisionVisibility:
			bPostProcessing = false;
			break;
		case VMI_RayTracingDebug:
			bPostProcessing = true;
			break;
		case VMI_PathTracing:
			bPostProcessing = true;
			break;
		case VMI_Zebra:
		case VMI_Clay:
		case VMI_FrontBackFace:
		case VMI_RandomColor:
			bPostProcessing = true;
			break;
	}

	// set the EngineShowFlags:

	// Assigning the new state like this ensures we always set the same variables (they depend on the view mode)
	// This is affecting the state of show flags - if the state can be changed by the user as well it should better be done in EngineShowFlagOverride

	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetOverrideDiffuseAndSpecular(ViewModeIndex == VMI_Lit_DetailLighting);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetLightingOnlyOverride(ViewModeIndex == VMI_LightingOnly);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetReflectionOverride(ViewModeIndex == VMI_ReflectionOverride);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeBuffer(ViewModeIndex == VMI_VisualizeBuffer);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeNanite(ViewModeIndex == VMI_VisualizeNanite);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeLumen(ViewModeIndex == VMI_VisualizeLumen);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeMegaLights(ViewModeIndex == VMI_VisualizeMegaLights);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeSubstrate(ViewModeIndex == VMI_VisualizeSubstrate);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeGroom(ViewModeIndex == VMI_VisualizeGroom);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeVirtualShadowMap(ViewModeIndex == VMI_VisualizeVirtualShadowMap);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeVirtualTexture(ViewModeIndex == VMI_VisualizeVirtualTexture);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeLightCulling(ViewModeIndex == VMI_LightComplexity);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetShaderComplexity(ViewModeIndex == VMI_ShaderComplexity || ViewModeIndex == VMI_QuadOverdraw || ViewModeIndex == VMI_ShaderComplexityWithQuadOverdraw);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetQuadOverdraw(ViewModeIndex == VMI_QuadOverdraw);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetShaderComplexityWithQuadOverdraw(ViewModeIndex == VMI_ShaderComplexityWithQuadOverdraw);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetPrimitiveDistanceAccuracy(ViewModeIndex == VMI_PrimitiveDistanceAccuracy);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetMeshUVDensityAccuracy(ViewModeIndex == VMI_MeshUVDensityAccuracy);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetMaterialTextureScaleAccuracy(ViewModeIndex == VMI_MaterialTextureScaleAccuracy);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetRequiredTextureResolution(ViewModeIndex == VMI_RequiredTextureResolution);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetSampledTextures(ViewModeIndex == VMI_SampledTextures);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetStationaryLightOverlap(ViewModeIndex == VMI_StationaryLightOverlap);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetLightMapDensity(ViewModeIndex == VMI_LightmapDensity || ViewModeIndex == VMI_LitLightmapDensity);
	EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetPostProcessing(bPostProcessing);
	EngineShowFlags.AsMutable<FPrimitiveShowFlags>().SetBSPTriangles(ViewModeIndex != VMI_BrushWireframe && ViewModeIndex != VMI_LitLightmapDensity);
	EngineShowFlags.AsMutable<FEditorShowFlags>().SetBrushes(ViewModeIndex == VMI_BrushWireframe);
	EngineShowFlags.AsMutable<FPrimitiveShowFlags>().SetWireframe(ViewModeIndex == VMI_Wireframe || ViewModeIndex == VMI_BrushWireframe);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetCollisionPawn(ViewModeIndex == VMI_CollisionPawn);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetCollisionVisibility(ViewModeIndex == VMI_CollisionVisibility);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetLODColoration(ViewModeIndex == VMI_LODColoration);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetHLODColoration(ViewModeIndex == VMI_HLODColoration);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetStreamingTextureDeficit(ViewModeIndex == VMI_StreamingTextureDeficit);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetStreamingTextureResidency(ViewModeIndex == VMI_StreamingTextureResidency);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetStreamingMeshLODDeficit(ViewModeIndex == VMI_StreamingMeshLODDeficit);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetStreamingMeshLODResidency(ViewModeIndex == VMI_StreamingMeshLODResidency);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetRayTracingDebug(ViewModeIndex == VMI_RayTracingDebug);
	EngineShowFlags.AsMutable<FLightingShowFlags>().SetPathTracing(ViewModeIndex == VMI_PathTracing);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeGPUSkinCache(ViewModeIndex == VMI_VisualizeGPUSkinCache);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeLWCComplexity(ViewModeIndex == VMI_LWCComplexity);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeShadowCasters(ViewModeIndex == VMI_ShadowCasters);
	EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeFarShadowCasters(ViewModeIndex == VMI_FarShadowCasters);
	EngineShowFlags.AsMutable<FEditorShowFlags>().SetActorColoration(ViewModeIndex == VMI_VisualizeActorColoration);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetClay(ViewModeIndex == VMI_Clay);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetZebra(ViewModeIndex == VMI_Zebra);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetFrontBackFace(ViewModeIndex == VMI_FrontBackFace);
	EngineShowFlags.AsMutable<FViewModeShowFlags>().SetRandomColor(ViewModeIndex == VMI_RandomColor);
}

/** Whether the renderer only draws the view mode on screen, with on-screen debug. */
static bool IsOnScreenDebugViewMode(EViewModeIndex ViewModeIndex)
{
	switch (ViewModeIndex)
	{
		case VMI_ShaderComplexity:
		case VMI_QuadOverdraw:
		case VMI_ShaderComplexityWithQuadOverdraw:
		case VMI_LWCComplexity:
		case VMI_PrimitiveDistanceAccuracy:
		case VMI_MeshUVDensityAccuracy:
		case VMI_MaterialTextureScaleAccuracy:
		case VMI_RequiredTextureResolution:
		case VMI_LODColoration:
		case VMI_HLODColoration:
		case VMI_StreamingTextureDeficit:
		case VMI_StreamingTextureResidency:
		case VMI_StreamingMeshLODDeficit:
		case VMI_StreamingMeshLODResidency:
		case VMI_ShadowCasters:
		case VMI_FarShadowCasters:
		case VMI_StationaryLightOverlap:
		case VMI_VisualizeVirtualShadowMap:
		case VMI_VisualizeVirtualTexture:
			return true;
		default:
			return false;
	}
}

bool DisableOnScreenDebugVisualizations(FEngineShowFlags& EngineShowFlags)
{
	bool bAnyEnabled = false;
	auto Disable = [&EngineShowFlags, &bAnyEnabled](uint32 Index)
	{
		bAnyEnabled |= EngineShowFlags.GetSingleFlag(Index);
		EngineShowFlags.SetSingleFlag(Index, false);
	};

	// Debug view modes.
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::ShaderComplexity));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::QuadOverdraw));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::ShaderComplexityWithQuadOverdraw));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeLWCComplexity));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::PrimitiveDistanceAccuracy));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::MeshUVDensityAccuracy));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::MaterialTextureScaleAccuracy));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::RequiredTextureResolution));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::LODColoration));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::HLODColoration));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::StreamingTextureDeficit));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::StreamingTextureResidency));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::StreamingMeshLODDeficit));
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::StreamingMeshLODResidency));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeShadowCasters));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeFarShadowCasters));

	// Other visualizations.
	Disable(FViewModeShowFlags::IndexOf(FViewModeShowFlags::EIndex::StationaryLightOverlap));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeDistanceFieldAO));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeMeshDistanceFields));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeGlobalDistanceField));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeLocalExposure));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeMotionVectors));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeReprojection));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeHDR));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeColorGrading));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeDOF));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeShadingModels));
	Disable(FDebugShowFlags::IndexOf(FDebugShowFlags::EIndex::GBufferHints));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeSkyLightIlluminance));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeSSS));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeVirtualTexture));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeToonProfileAtlas));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeLightFunctionAtlas));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeLocalFogVolumes));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeSkyAtmosphere));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeAmbientLightingVolumes));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeVirtualShadowMap));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizePostProcessStack));
	Disable(FVisualizeShowFlags::IndexOf(FVisualizeShowFlags::EIndex::VisualizeBuffer));

	return bAnyEnabled;
}

void EngineShowFlagOverride(EShowFlagInitMode ShowFlagInitMode, EViewModeIndex ViewModeIndex, FEngineShowFlags& EngineShowFlags, bool bCanDisableTonemapper)
{
	// The flags forced at the end decide whether the renderer draws on-screen debug visualizations.
	FEngineShowFlags ForcedShowFlags = EngineShowFlags;
	ForcedShowFlags.ApplyForcedFlags();
	if (!ForcedShowFlags.As<FDebugShowFlags>().OnScreenDebug)
	{
		// The renderer doesn't draw these without on-screen debug: render the view as lit instead, without the view mode's
		// overrides below (e.g. no lighting for shader complexity), rather than with the overrides and no view mode.
		// Buffer visualization's only override below, disabling the tonemapper, follows its show flag, which is cleared here. Reapplying
		// the lit view mode for it would only undo the caller's own show flags.
		if (IsOnScreenDebugViewMode(ViewModeIndex))
		{
			ApplyViewMode(VMI_Lit, true, EngineShowFlags);
			ViewModeIndex = VMI_Lit;
		}
		DisableOnScreenDebugVisualizations(EngineShowFlags);
	}

	if (ShowFlagInitMode == ESFIM_Game)
	{
		// Editor only features
		EngineShowFlags.AsMutable<FEditorShowFlags>().SetAudioRadius(false);
	}

	{
		// When taking a high resolution screenshot
		if (GIsHighResScreenshot)
		{
			static const auto ICVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.HighResScreenshotDelay"));
			if(ICVar->GetValueOnGameThread() < 4)
			{
				// Disabled as it requires multiple frames, AA can be done by downsampling, more control and better masking
				EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetTemporalAA(false);
			}

			// No editor gizmos / selection
			EngineShowFlags.AsMutable<FEditorShowFlags>().SetModeWidgets(false);
			EngineShowFlags.AsMutable<FEditorShowFlags>().SetSelection(false);
			EngineShowFlags.AsMutable<FEditorShowFlags>().SetSelectionOutline(false);
		}
	}

	{
		static const auto ICVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.LightFunctionQuality"));
		if(ICVar->GetValueOnGameThread() <= 0)
		{
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetLightFunctions(false);
		}
	}

	{
		static const auto ICVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.EyeAdaptationQuality"));
		if(ICVar->GetValueOnGameThread() <= 0)
		{
			EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetEyeAdaptation(false);
		}
	}

	{
		static const auto ICVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.ShadowQuality"));
		if(ICVar->GetValueOnGameThread() <= 0)
		{
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetDynamicShadows(false);
		}
	}

	{
		static const auto ICVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.SkyLightingQuality"));
		if (ICVar->GetValueOnGameThread() <= 0)
		{
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetSkyLighting(false);
		}
	}

	{
		static const auto ICVar = IConsoleManager::Get().FindTConsoleVariableDataBool(TEXT("r.AlphaInvertPass"));
		if (ICVar->GetValueOnGameThread())
		{
			EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetAlphaInvert(true); 
		}
	}

	if (!IsRayTracingEnabled())
	{
		EngineShowFlags.AsMutable<FLightingShowFlags>().SetPathTracing(false);
		EngineShowFlags.AsMutable<FViewModeShowFlags>().SetRayTracingDebug(false);
	}

	// Some view modes want some features off or on (no state)
	{
		if (ViewModeIndex == VMI_BrushWireframe ||
			ViewModeIndex == VMI_Wireframe)
		{
			EngineShowFlags.AsMutable<FPrimitiveShowFlags>().SetWireframe(true);
		}
		else
		{
			EngineShowFlags.AsMutable<FPrimitiveShowFlags>().SetWireframe(false);
		}

		if( ViewModeIndex == VMI_BrushWireframe ||
			ViewModeIndex == VMI_Wireframe ||
			ViewModeIndex == VMI_Unlit ||
			ViewModeIndex == VMI_LightmapDensity ||
			ViewModeIndex == VMI_LitLightmapDensity)
		{
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetLightFunctions(false);
		}

		if( ViewModeIndex == VMI_BrushWireframe ||
			ViewModeIndex == VMI_Wireframe ||
			ViewModeIndex == VMI_Unlit ||
			ViewModeIndex == VMI_ShaderComplexity ||
			ViewModeIndex == VMI_QuadOverdraw ||
			ViewModeIndex == VMI_ShaderComplexityWithQuadOverdraw ||
			ViewModeIndex == VMI_PrimitiveDistanceAccuracy ||
			ViewModeIndex == VMI_MeshUVDensityAccuracy ||
			ViewModeIndex == VMI_MaterialTextureScaleAccuracy ||
			ViewModeIndex == VMI_RequiredTextureResolution ||
			ViewModeIndex == VMI_SampledTextures ||
			ViewModeIndex == VMI_LightmapDensity ||
			ViewModeIndex == VMI_LitLightmapDensity)
		{
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetDynamicShadows(false);
		}

		if( ViewModeIndex == VMI_BrushWireframe)
		{
			EngineShowFlags.AsMutable<FEditorShowFlags>().SetBrushes(true);
		}

		if( ViewModeIndex == VMI_Unlit ||
			ViewModeIndex == VMI_Wireframe ||
			ViewModeIndex == VMI_BrushWireframe ||
			ViewModeIndex == VMI_CollisionPawn ||
			ViewModeIndex == VMI_CollisionVisibility ||
			ViewModeIndex == VMI_StationaryLightOverlap ||
			ViewModeIndex == VMI_ShaderComplexity ||
			ViewModeIndex == VMI_QuadOverdraw ||
			ViewModeIndex == VMI_ShaderComplexityWithQuadOverdraw ||
			ViewModeIndex == VMI_PrimitiveDistanceAccuracy ||
			ViewModeIndex == VMI_MeshUVDensityAccuracy ||
			ViewModeIndex == VMI_MaterialTextureScaleAccuracy ||
			ViewModeIndex == VMI_RequiredTextureResolution ||
			ViewModeIndex == VMI_SampledTextures ||
			ViewModeIndex == VMI_LODColoration ||
			ViewModeIndex == VMI_HLODColoration ||
			ViewModeIndex == VMI_VisualizeActorColoration ||
			ViewModeIndex == VMI_VisualizeGPUSkinCache ||
			ViewModeIndex == VMI_LWCComplexity ||
			ViewModeIndex == VMI_LightmapDensity ||
			ViewModeIndex == VMI_ShadowCasters ||
			ViewModeIndex == VMI_FarShadowCasters ||
			ViewModeIndex == VMI_StreamingTextureDeficit ||
			ViewModeIndex == VMI_StreamingTextureResidency ||
			ViewModeIndex == VMI_StreamingMeshLODDeficit ||
			ViewModeIndex == VMI_StreamingMeshLODResidency)
		{
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetLighting(false);
			EngineShowFlags.AsMutable<FCoreShowFlags>().SetAtmosphere(false);
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetFog(false);
		}

		if (ViewModeIndex == VMI_Clay ||
			ViewModeIndex == VMI_Zebra ||
			ViewModeIndex == VMI_FrontBackFace ||
			ViewModeIndex == VMI_RandomColor)
		{
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetLighting(false);
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetCapsuleShadows(false);
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetContactShadows(false);
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetDynamicShadows(false);

			EngineShowFlags.AsMutable<FCoreShowFlags>().SetAtmosphere(false);
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetFog(false);
		}

		if (ViewModeIndex == VMI_ShadowCasters || ViewModeIndex == VMI_FarShadowCasters)
		{
			EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetTemporalAA(false);
			EngineShowFlags.AsMutable<FEditorShowFlags>().SetEditor(false);
		}

		if( ViewModeIndex == VMI_Lit ||
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
			ViewModeIndex == VMI_Lit_Wireframe ||
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
			ViewModeIndex == VMI_LightingOnly ||
			ViewModeIndex == VMI_LitLightmapDensity ||
			ViewModeIndex == VMI_VisualizeVirtualShadowMap )
		{
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetLighting(true);
		}

		if( ViewModeIndex == VMI_LightingOnly ||
			ViewModeIndex == VMI_BrushWireframe ||
			ViewModeIndex == VMI_StationaryLightOverlap)
		{
			EngineShowFlags.AsMutable<FPrimitiveShowFlags>().SetMaterials(false);
		}

		if( ViewModeIndex == VMI_LightComplexity )
		{
			EngineShowFlags.AsMutable<FPrimitiveShowFlags>().Translucency = 0;
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetFog(false);
			EngineShowFlags.AsMutable<FCoreShowFlags>().SetAtmosphere(false);
		}

		if (ViewModeIndex == VMI_PrimitiveDistanceAccuracy ||
			ViewModeIndex == VMI_MeshUVDensityAccuracy ||
			ViewModeIndex == VMI_MaterialTextureScaleAccuracy || 
			ViewModeIndex == VMI_RequiredTextureResolution ||
			ViewModeIndex == VMI_SampledTextures)
		{
			EngineShowFlags.AsMutable<FPrimitiveShowFlags>().SetDecals(false); // Decals require the use of FDebugPSInLean.
			EngineShowFlags.AsMutable<FPrimitiveShowFlags>().SetParticles(false); // FX are fully streamed.
			EngineShowFlags.AsMutable<FLightingShowFlags>().SetFog(false);
		}

		if (ViewModeIndex == VMI_LODColoration ||
			ViewModeIndex == VMI_HLODColoration ||
			ViewModeIndex == VMI_VisualizeGPUSkinCache ||
			ViewModeIndex == VMI_StreamingTextureDeficit ||
			ViewModeIndex == VMI_StreamingTextureResidency ||
			ViewModeIndex == VMI_StreamingMeshLODDeficit ||
			ViewModeIndex == VMI_StreamingMeshLODResidency)
		{
			EngineShowFlags.AsMutable<FPrimitiveShowFlags>().SetDecals(false); // Decals require the use of FDebugPSInLean.
		}

		if (IsRayTracingEnabled() && ViewModeIndex == VMI_RayTracingDebug)
		{
			EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeHDR(false);
			EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeLocalExposure(false);
			EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeMotionBlur(false);
			EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetDepthOfField(false);
			EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetPostProcessMaterial(false);

			if (bCanDisableTonemapper)
			{
				EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetTonemapper(false);
			}
		}

		if (ViewModeIndex == VMI_VisualizeNanite)
		{
			// TODO: NANITE_VIEW_MODES: Only disable these in fullscreen mode
			/*EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeHDR(false);
			EngineShowFlags.AsMutable<FVisualizeShowFlags>().SetVisualizeMotionBlur(false);
			EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetDepthOfField(false);
			EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetPostProcessMaterial(false);
			EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetTemporalAA(false);

			if (bCanDisableTonemapper)
			{
				EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetTonemapper(false);
			}*/
		}
		
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		if (ViewModeIndex == VMI_Lit_Wireframe)
		{
			EngineShowFlags.AsMutable<FEditorShowFlags>().SetMeshEdges(true);
		}
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
	}

	// Disable AA in full screen GBuffer visualization or calibration material visualization
	if (bCanDisableTonemapper && EngineShowFlags.As<FVisualizeShowFlags>().VisualizeBuffer)
	{
		EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetTonemapper(false);
	}
	
	if (EngineShowFlags.As<FEditorShowFlags>().MeshEdges)
	{
		// TAA-induced jittering causes a mismatch between the sampled positions for wireframe and lit-view pixels, resulting in z-fighting and flickering.
		// Enabling jittering on the wireframe means also enabling TAA, which doesn't need it (MSAA) and causes ghosting artifacts.
		EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetTemporalAA(false);
	}


	if (EngineShowFlags.As<FDebugShowFlags>().Bones)
	{
		// Disabling some post processing effects when debug rendering bones as they do not work properly together
		EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetTemporalAA(false);
		EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetMotionBlur(false);
		EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetBloom(false);
	}

	if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeColorGrading)
	{
		EngineShowFlags.AsMutable<FEditorShowFlags>().SetAuthoringOverlay(false);
		EngineShowFlags.AsMutable<FDebugShowFlags>().SetCompositeDebugPrimitives(false);
		EngineShowFlags.AsMutable<FEditorShowFlags>().SetAudioRadius(false);
		EngineShowFlags.AsMutable<FEditorShowFlags>().SetEditor(false);
		EngineShowFlags.AsMutable<FEditorShowFlags>().SetGrid(false);
		EngineShowFlags.AsMutable<FEditorShowFlags>().SetSplines(false);
		EngineShowFlags.AsMutable<FEditorShowFlags>().SetSelection(false);
		EngineShowFlags.AsMutable<FEditorShowFlags>().SetLightRadius(false);
	}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)
	{
		static const auto ICVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.LimitRenderingFeatures"));
		if (ICVar)
		{
			 int32 Value = ICVar->GetValueOnGameThread();

#define DISABLE_MODULAR_SHOWFLAG(Type, Name) if(Value-- >  0) EngineShowFlags.AsMutable<Type>().Set##Name(false);
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, AntiAliasing)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, EyeAdaptation)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, SeparateTranslucency)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, DepthOfField)
			 DISABLE_MODULAR_SHOWFLAG(FLightingShowFlags, AmbientOcclusion)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, CameraImperfections)
			 DISABLE_MODULAR_SHOWFLAG(FPrimitiveShowFlags, Decals)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, LensFlares)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, Bloom)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, ColorGrading)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, Tonemapper)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, Refraction)
			 DISABLE_MODULAR_SHOWFLAG(FLightingShowFlags, ReflectionEnvironment)
			 DISABLE_MODULAR_SHOWFLAG(FLightingShowFlags, AmbientCubemap)
			 DISABLE_MODULAR_SHOWFLAG(FPostProcessShowFlags, MotionBlur)
			 DISABLE_MODULAR_SHOWFLAG(FLightingShowFlags, DirectLighting)
			 DISABLE_MODULAR_SHOWFLAG(FLightingShowFlags, Lighting)
			 DISABLE_MODULAR_SHOWFLAG(FPrimitiveShowFlags, Translucency)
			 DISABLE_MODULAR_SHOWFLAG(FPrimitiveShowFlags, TextRender)
			 DISABLE_MODULAR_SHOWFLAG(FPrimitiveShowFlags, Particles)
			 DISABLE_MODULAR_SHOWFLAG(FPrimitiveShowFlags, SkeletalMeshes)
			 DISABLE_MODULAR_SHOWFLAG(FPrimitiveShowFlags, StaticMeshes)
			 DISABLE_MODULAR_SHOWFLAG(FPrimitiveShowFlags, NaniteMeshes)
			 DISABLE_MODULAR_SHOWFLAG(FPrimitiveShowFlags, BSP)
			 DISABLE_MODULAR_SHOWFLAG(FPrimitiveShowFlags, Paper2DSprites)
#undef DISABLE_MODULAR_SHOWFLAG
		}
	}
#endif

	EngineShowFlags.ApplyForcedFlags();
}

void EngineShowFlagOrthographicOverride(bool bIsPerspective, FEngineShowFlags& EngineShowFlags)
{
	if (!bIsPerspective)
	{
		/**
		 * Orthographic feature support has been improved so all features are now enabled by default.
		 * If you wish to disable a specific feature, add the showflag disable call here.
		 * e.g.	EngineShowFlags.AsMutable<FPostProcessShowFlags>().SetMotionBlur(false);
		 */
	}
}

EViewModeIndex FindViewMode(const FEngineShowFlags& EngineShowFlags)
{
	if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeBuffer)
	{
		return VMI_VisualizeBuffer;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeNanite)
	{
		return VMI_VisualizeNanite;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeLumen)
	{
		return VMI_VisualizeLumen;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeMegaLights)
	{
		return VMI_VisualizeMegaLights;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeSubstrate)
	{
		return VMI_VisualizeSubstrate;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeGroom)
	{
		return VMI_VisualizeGroom;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeVirtualShadowMap)
	{
		return VMI_VisualizeVirtualShadowMap;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().StationaryLightOverlap)
	{
		return VMI_StationaryLightOverlap;
	}
	// Test QuadComplexity before ShaderComplexity because QuadComplexity also use ShaderComplexity
	else if (EngineShowFlags.As<FViewModeShowFlags>().QuadOverdraw)
	{
		return VMI_QuadOverdraw;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().ShaderComplexityWithQuadOverdraw)
	{
		return VMI_ShaderComplexityWithQuadOverdraw;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().PrimitiveDistanceAccuracy)
	{
		return VMI_PrimitiveDistanceAccuracy;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().MeshUVDensityAccuracy)
	{
		return VMI_MeshUVDensityAccuracy;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().MaterialTextureScaleAccuracy)
	{
		return VMI_MaterialTextureScaleAccuracy;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().RequiredTextureResolution)
	{
		return VMI_RequiredTextureResolution;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().SampledTextures)
	{
		return VMI_SampledTextures;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeVirtualTexture)
	{
		return VMI_VisualizeVirtualTexture;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().ShaderComplexity)
	{
		return VMI_ShaderComplexity;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeLightCulling)
	{
		return VMI_LightComplexity;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().LightMapDensity)
	{
		if (EngineShowFlags.As<FLightingShowFlags>().Lighting)
		{
			return VMI_LitLightmapDensity;
		}
		else
		{
			return VMI_LightmapDensity;
		}
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().OverrideDiffuseAndSpecular)
	{
		return VMI_Lit_DetailLighting;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().LightingOnlyOverride)
	{
		return VMI_LightingOnly;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().ReflectionOverride)
	{
		return VMI_ReflectionOverride;
	}
	else if (EngineShowFlags.As<FPrimitiveShowFlags>().Wireframe)
	{
		if (EngineShowFlags.As<FEditorShowFlags>().Brushes)
		{
			return VMI_BrushWireframe;
		}
		else
		{
			return VMI_Wireframe;
		}
	}
	else if (!EngineShowFlags.As<FPrimitiveShowFlags>().Materials && EngineShowFlags.As<FLightingShowFlags>().Lighting)
	{
		return VMI_LightingOnly;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().CollisionPawn)
	{
		return VMI_CollisionPawn;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().CollisionVisibility)
	{
		return VMI_CollisionVisibility;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().LODColoration)
	{
		return VMI_LODColoration;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().HLODColoration)
	{
		return VMI_HLODColoration;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().StreamingTextureDeficit)
	{
		return VMI_StreamingTextureDeficit;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().StreamingTextureResidency)
	{
		return VMI_StreamingTextureResidency;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().StreamingMeshLODDeficit)
	{
		return VMI_StreamingMeshLODDeficit;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().StreamingMeshLODResidency)
	{
		return VMI_StreamingMeshLODResidency;
	}
	else if (EngineShowFlags.As<FLightingShowFlags>().PathTracing)
	{
		return VMI_PathTracing;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().RayTracingDebug)
	{
		return VMI_RayTracingDebug;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeGPUSkinCache)
	{
		return VMI_VisualizeGPUSkinCache;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeLWCComplexity)
	{
		return VMI_LWCComplexity;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeShadowCasters)
	{
		return VMI_ShadowCasters;
	}
	else if (EngineShowFlags.As<FVisualizeShowFlags>().VisualizeFarShadowCasters)
	{
		return VMI_FarShadowCasters;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().Clay)
	{
		return VMI_Clay;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().Zebra)
	{
		return VMI_Zebra;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().FrontBackFace)
	{
		return VMI_FrontBackFace;
	}
	else if (EngineShowFlags.As<FViewModeShowFlags>().RandomColor)
	{
		return VMI_RandomColor;
	}

	return EngineShowFlags.As<FLightingShowFlags>().Lighting ? VMI_Lit : VMI_Unlit;
}

const TCHAR* GetViewModeName(EViewModeIndex ViewModeIndex)
{
	switch (ViewModeIndex)
	{
		case VMI_Unknown:					return TEXT("Unknown");
		case VMI_BrushWireframe:			return TEXT("BrushWireframe");
		case VMI_Wireframe:					return TEXT("Wireframe");
		case VMI_Unlit:						return TEXT("Unlit");
		case VMI_Lit:						return TEXT("Lit");
		case VMI_Lit_DetailLighting:		return TEXT("Lit_DetailLighting");
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		case VMI_Lit_Wireframe:				return TEXT("Lit_Wireframe");
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
		case VMI_LightingOnly:				return TEXT("LightingOnly");
		case VMI_LightComplexity:			return TEXT("LightComplexity");
		case VMI_ShaderComplexity:			return TEXT("ShaderComplexity");
		case VMI_QuadOverdraw:				return TEXT("QuadOverdraw");
		case VMI_ShaderComplexityWithQuadOverdraw: return TEXT("ShaderComplexityWithQuadOverdraw");
		case VMI_PrimitiveDistanceAccuracy:	return TEXT("PrimitiveDistanceAccuracy");
		case VMI_MeshUVDensityAccuracy:		return TEXT("MeshUVDensityAccuracy");
		case VMI_MaterialTextureScaleAccuracy: return TEXT("MaterialTextureScaleAccuracy");
		case VMI_RequiredTextureResolution: return TEXT("RequiredTextureResolution");
		case VMI_SampledTextures:			return TEXT("SampledTextures");
		case VMI_StationaryLightOverlap:	return TEXT("StationaryLightOverlap");
		case VMI_LightmapDensity:			return TEXT("LightmapDensity");
		case VMI_LitLightmapDensity:		return TEXT("LitLightmapDensity");
		case VMI_ReflectionOverride:		return TEXT("ReflectionOverride");
		case VMI_VisualizeBuffer:			return TEXT("VisualizeBuffer");
		case VMI_VisualizeNanite:			return TEXT("VisualizeNanite");
		case VMI_VisualizeLumen:			return TEXT("VisualizeLumen");
		case VMI_VisualizeMegaLights:		return TEXT("VisualizeMegaLights");
		case VMI_VisualizeSubstrate:		return TEXT("VisualizeSubstrate");
		case VMI_VisualizeGroom:			return TEXT("VisualizeGroom");
		case VMI_VisualizeVirtualShadowMap:	return TEXT("VisualizeVirtualShadowMap");
		case VMI_VisualizeVirtualTexture:	return TEXT("VisualizeVirtualTexture");
		case VMI_RayTracingDebug:			return TEXT("RayTracingDebug");
		case VMI_PathTracing:				return TEXT("PathTracing");
		case VMI_CollisionPawn:				return TEXT("CollisionPawn");
		case VMI_CollisionVisibility:		return TEXT("CollisionVis");
		case VMI_LODColoration:				return TEXT("LODColoration");
		case VMI_HLODColoration:			return TEXT("HLODColoration");
		case VMI_VisualizeGPUSkinCache:		return TEXT("VisualizeGPUSkinCache");
		case VMI_LWCComplexity:				return TEXT("LWCComplexity");
		case VMI_ShadowCasters:				return TEXT("ShadowCasters");
		case VMI_FarShadowCasters:			return TEXT("FarShadowCasters");
		case VMI_Clay:						return TEXT("Clay");
		case VMI_Zebra:						return TEXT("Zebra");
		case VMI_FrontBackFace:				return TEXT("FrontBackFace");
		case VMI_RandomColor:				return TEXT("RandomColor");
		case VMI_StreamingTextureDeficit:	return TEXT("StreamingTextureDeficit");
		case VMI_StreamingTextureResidency:	return TEXT("StreamingTextureResidency");
		case VMI_StreamingMeshLODDeficit:	return TEXT("StreamingMeshLODDeficit");
		case VMI_StreamingMeshLODResidency:	return TEXT("StreamingMeshLODResidency");
	}
	return TEXT("");
}
