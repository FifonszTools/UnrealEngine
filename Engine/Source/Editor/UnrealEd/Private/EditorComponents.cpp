// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "EditorComponents.h"
#include "ShowFlags/ViewModeShowFlags.h"
#include "ShowFlags/LightingShowFlags.h"
#include "ShowFlags/EditorShowFlags.h"
#include "EditorModeManager.h"
#include "EditorViewportClient.h"
#include "Editor.h"
#include "Framework/Docking/TabManager.h"
#include "SEditorViewport.h"
#include "Widgets/Docking/SDockTab.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/IToolkitHost.h"
#include "Engine/Selection.h"
#include "EngineDefines.h"
#include "EngineGlobals.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/AxisDisplayInfo.h"
#include "PrimitiveDrawingUtils.h"
#include "SceneView.h"
#include "Settings/LevelEditorViewportSettings.h"
#include "Settings/ViewportGridSettings.h"
#include "Subsystems/GridAlignmentSubsystem.h"

static TAutoConsoleVariable<int32> CVarEditorNewLevelGrid(
	TEXT("r.Editor.NewLevelGrid"),
	2,
	TEXT("Wether to show the new editor level grid\n")
	TEXT("0: off\n")
	TEXT("1: Analytical Antialiasing\n")
	TEXT("2: Texture based(default)"),
	ECVF_RenderThreadSafe);

/** The settings-driven grid replaces every r.Editor.NewLevelGrid mode while it is on. */
static bool IsSettingsGridEnabled()
{
	return GetDefault<UViewportGridSettings>()->bUseNewViewportGrid;
}

static TAutoConsoleVariable<float> CVarEditor2DGridFade(
	TEXT("r.Editor.2DGridFade"),
	0.15f,
	TEXT("Tweak to define the grid rendering in 2D viewports."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarEditor2DSnapFade(
	TEXT("r.Editor.2DSnapFade"),
	0.3f,
	TEXT("Tweak to define the grid rendering in 2D viewports."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarEditor3DGridFade(
	TEXT("r.Editor.3DGridFade"),
	0.5f,
	TEXT("Tweak to define the grid rendering in 3D viewports."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarEditor3DSnapFade(
	TEXT("r.Editor.3DSnapFade"),
	0.35f,
	TEXT("Tweak to define the grid rendering in 3D viewports."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarEditor2DSnapMin(
	TEXT("r.Editor.2DSnapMin"),
	0.25f,
	TEXT("Tweak to define the grid rendering in 2D viewports."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarEditor2DSnapScale(
	TEXT("r.Editor.2DSnapScale"),
	10.0f,
	TEXT("Tweak to define the grid rendering in 2D viewports."),
	ECVF_RenderThreadSafe);

static bool IsEditorCompositingMSAAEnabled(ERHIFeatureLevel::Type InFeatureLevel)
{
	bool Ret = false;

	if (InFeatureLevel >= ERHIFeatureLevel::SM5)
	{
		// only supported on SM5 yet
		static const auto CVar = IConsoleManager::Get().FindTConsoleVariableDataInt(TEXT("r.MSAA.CompositingSampleCount"));

		Ret = CVar->GetValueOnGameThread() > 1;
	}

	return Ret;
}

/*------------------------------------------------------------------------------
FGridWidget.
------------------------------------------------------------------------------*/

FGridWidget::FGridWidget()
	: GPUBasedGridMaterial(FSoftObjectPath(TEXT("/Engine/EditorMaterials/LevelGridMaterial.LevelGridMaterial")))
	, TextureBasedLevelGridMaterial(FSoftObjectPath(TEXT("/Engine/EditorMaterials/LevelGridMaterial2.LevelGridMaterial2")))
	, LevelGridMaterialInst(nullptr)
{
}

void FGridWidget::AddReferencedObjects( FReferenceCollector& Collector )
{
	Collector.AddReferencedObject( LevelGridMaterialInst );
}

UMaterial* FGridWidget::GetActiveLevelGridMaterial()
{
	bool bUseTextureSolution = CVarEditorNewLevelGrid.GetValueOnGameThread() > 1;

	if (bUseTextureSolution)
	{
		return TextureBasedLevelGridMaterial.LoadSynchronous();
	}
	
	return GPUBasedGridMaterial.LoadSynchronous();
}

UMaterialInstanceDynamic* FGridWidget::GetActiveLevelGridMID()
{
	bool bUseTextureSolution = CVarEditorNewLevelGrid.GetValueOnGameThread() > 1;

	UMaterial* BaseGridMat = GetActiveLevelGridMaterial();

	if (!LevelGridMaterialInst || LevelGridMaterialInst->Parent != BaseGridMat)
	{
		LevelGridMaterialInst = UMaterialInstanceDynamic::Create(BaseGridMat, nullptr);
	}

	return LevelGridMaterialInst;
}

static void GetAxisColors(FLinearColor Out[3], bool bIsPerspective)
{
	Out[0] = AxisDisplayInfo::GetAxisColor(EAxisList::Forward);
	Out[1] = AxisDisplayInfo::GetAxisColor(EAxisList::Left);
	Out[2] = AxisDisplayInfo::GetAxisColor(EAxisList::Up);

	// less prominent axis lines for perspective views
	if (bIsPerspective)
	{
		for (int i = 0; i < 3; ++i)
		{
			Out[i] += FLinearColor(0.2f, 0.2f, 0.2f, 0);
			Out[i] *= 0.3f;
		}
	}
}

static double FmodFloor(double X, double Y)
{
	const double Div = (X / Y);
	const double IntPortion = Y * FMath::FloorToDouble(Div);
	const double Result = X - IntPortion;
	return Result;
}

void FGridWidget::DrawNewGrid(const FSceneView* View, FPrimitiveDrawInterface* PDI, UWorld* InWorld)
{
	UMaterial* GridMaterial = GetActiveLevelGridMaterial();

	if (GridMaterial->IsCompilingOrHadCompileError(View->GetShaderPlatform()))
	{
		// The material would appear to be black (because we don't use a MaterialDomain but a UsageFlag - we should change that).
		// Here we rather want to hide it.
		return;
	}

	UMaterialInstanceDynamic* MaterialInst = GetActiveLevelGridMID();

	if(!MaterialInst)
	{
		return;
	}

	bool bMSAA = IsEditorCompositingMSAAEnabled(View->GetFeatureLevel());
	bool bIsPerspective = ( View->ViewMatrices.GetViewToClip().M[3][3] < 1.0f );

	// in unreal units
	float SnapGridSize = GEditor->GetGridSize();

	// not used yet
	const bool bSnapEnabled = GetDefault<ULevelEditorViewportSettings>()->GridEnabled;

	float SnapAlphaMultiplier = 1.0f;

	// to get a light grid in a black level but use a high opacity value to be able to see it in a bright level
	static float Darken = 0.11f;

	static FName GridColorName("GridColor");
	static FName SnapColorName("SnapColor");
	static FName ExponentName("Exponent");
	static FName AlphaBiasName("AlphaBias");
	
	if(bIsPerspective)
	{
		MaterialInst->SetVectorParameterValue(GridColorName, FLinearColor(0.6f * Darken, 0.6f * Darken, 0.6f * Darken, CVarEditor3DGridFade.GetValueOnGameThread()));
		MaterialInst->SetVectorParameterValue(SnapColorName, FLinearColor(0.5f, 0.0f, 0.0f, SnapAlphaMultiplier * CVarEditor3DSnapFade.GetValueOnGameThread()));
	}
	else
	{
		MaterialInst->SetVectorParameterValue(GridColorName, FLinearColor(0.6f * Darken, 0.6f * Darken, 0.6f * Darken, CVarEditor2DGridFade.GetValueOnGameThread()));
		MaterialInst->SetVectorParameterValue(SnapColorName, FLinearColor(0.5f, 0.0f, 0.0f, SnapAlphaMultiplier * CVarEditor2DSnapFade.GetValueOnGameThread()));
	}

	// true:1m, false:1dm ios smallest grid size
	bool bLarger1mGrid = true;

	const int Exponent = 10;

	// 2 is the default so we need to set it
	MaterialInst->SetScalarParameterValue(ExponentName, (float)Exponent);

	// without MSAA we need the grid to be more see through so lines behind it can be recognized
	MaterialInst->SetScalarParameterValue(AlphaBiasName, bMSAA ? 0.0f : 0.05f);

	// grid for size
	float GridSplit = 0.5f;
	// red dots to visualize the snap
	float SnapSplit = 0.075f;

	float WorldToUVScale = 0.001f;

	if(bLarger1mGrid)
	{
		WorldToUVScale *= 0.1f;
		GridSplit *= 0.1f;
	}

	// in 2D all grid lines are same size in world space (they are at different scale so we need to adjust here)
	FLinearColor GridSplitTriple(GridSplit * 0.01f, GridSplit * 0.1f, GridSplit);

	if(bIsPerspective)
	{
		// largest grid lines
		GridSplitTriple.R *= 8.0f;
		// medium grid lines
		GridSplitTriple.G *= 3.0f;
		// fine grid lines
		GridSplitTriple.B *= 1.0f;
	}

	if(!bIsPerspective)
	{
		// screenspace size looks better in 2d

		float ScaleX = static_cast<float>(View->ViewMatrices.GetViewToClip().M[0][0] * View->UnscaledViewRect.Width());
		float ScaleY = static_cast<float>(View->ViewMatrices.GetViewToClip().M[1][1] * View->UnscaledViewRect.Height());

		float Scale = FMath::Min(ScaleX, ScaleY);

		float GridScale = CVarEditor2DSnapScale.GetValueOnGameThread();
		float GridMin = CVarEditor2DSnapMin.GetValueOnGameThread();

		// we need to account for a larger grids setting
		SnapSplit = 1.25f * FMath::Min(GridScale / SnapGridSize / Scale, GridMin);

		// hack test
		GridSplitTriple.R = 0.25f * FMath::Min(GridScale / 100 / Scale * 0.01f, GridMin);
		GridSplitTriple.G = 0.25f * FMath::Min(GridScale / 100 / Scale * 0.1f, GridMin);
		GridSplitTriple.B = 0.25f * FMath::Min(GridScale / 100 / Scale, GridMin);
	}

	float SnapTile = (1.0f / WorldToUVScale) / FMath::Max(1.0f, SnapGridSize);

	MaterialInst->SetVectorParameterValue("GridSplit", GridSplitTriple);
	MaterialInst->SetScalarParameterValue("SnapSplit", SnapSplit);
	MaterialInst->SetScalarParameterValue("SnapTile", SnapTile);

	FMatrix ObjectToWorld = FMatrix::Identity;

	FVector CameraPos = View->ViewMatrices.GetViewOrigin();

	FVector UVCameraPos = FVector(CameraPos.X, CameraPos.Y, 0);

	ObjectToWorld.SetOrigin(UVCameraPos);

	FLinearColor AxisColors[3];
	GetAxisColors(AxisColors, bIsPerspective);

	FLinearColor UAxisColor = AxisColors[1];
	FLinearColor VAxisColor = AxisColors[0];

	const TOptional<FTransform> GridOffset = UGridAlignmentSubsystem::GetGridTransformOffsetForWorld(InWorld);
	const bool bHasGridOffset = GridOffset.IsSet();

	if(!bIsPerspective)
	{
		double FarZ = 100000.0;

		if(View->ViewMatrices.GetWorldToView().M[1][1] == -1.f )		// Top
		{
			ObjectToWorld.SetOrigin(FVector(CameraPos.X, CameraPos.Y, -FarZ));
		}
		if(View->ViewMatrices.GetWorldToView().M[1][2] == -1.f )		// Front
		{
			UVCameraPos = FVector(CameraPos.Z, CameraPos.X, 0);
			ObjectToWorld.SetAxis(0, FVector(0,0,1));
			ObjectToWorld.SetAxis(1, FVector(1,0,0));
			ObjectToWorld.SetAxis(2, FVector(0,1,0));
			ObjectToWorld.SetOrigin(FVector(CameraPos.X, -FarZ, CameraPos.Z));
			UAxisColor = AxisColors[0];
			VAxisColor = AxisColors[2];
		}
		else if(View->ViewMatrices.GetWorldToView().M[1][0] == 1.f )		// Side
		{
			UVCameraPos = FVector(CameraPos.Y, CameraPos.Z, 0);
			ObjectToWorld.SetAxis(0, FVector(0,1,0));
			ObjectToWorld.SetAxis(1, FVector(0,0,1));
			ObjectToWorld.SetAxis(2, FVector(1,0,0));
			ObjectToWorld.SetOrigin(FVector(FarZ, CameraPos.Y, CameraPos.Z));
			UAxisColor = AxisColors[2];
			VAxisColor = AxisColors[1];
		}
	}
	else if (bHasGridOffset)
	{
		// Perspective with grid offset: project camera onto grid plane in grid-local space
		FVector CameraPosLocal = GridOffset->InverseTransformPosition(CameraPos);
		UVCameraPos = FVector(CameraPosLocal.X, CameraPosLocal.Y, 0);

		// Build ObjectToWorld using grid rotation with origin at camera projected onto the grid plane
		FVector PlaneOriginWorld = GridOffset->TransformPosition(FVector(CameraPosLocal.X, CameraPosLocal.Y, 0));
		ObjectToWorld = GridOffset->ToMatrixNoScale();
		ObjectToWorld.SetOrigin(PlaneOriginWorld);
	}

	MaterialInst->SetVectorParameterValue("UAxisColor", UAxisColor);
	MaterialInst->SetVectorParameterValue("VAxisColor", VAxisColor);

	// We don't want to affect the mouse interaction.
	PDI->SetHitProxy(0);

	// good enough to avoid the AMD artifacts, horizon still appears to be a line
	double Radii = 100000;

	if(bIsPerspective)
	{
		// Scale the grid plane based on distance from the grid surface.
		// When a grid offset is active the plane may be rotated, so use the camera's
		// local-space Z (distance from the rotated grid plane) instead of world Z.
		double CameraGridDistance = CameraPos.Z;
		if (bHasGridOffset)
		{
			FVector CameraPosLocal = GridOffset->InverseTransformPosition(CameraPos);
			CameraGridDistance = CameraPosLocal.Z;
		}
		Radii *= FMath::Max( 1.0, FMath::Abs(CameraGridDistance) / 1000.0 );
	}
	else
	{
		double ScaleX = View->ViewMatrices.GetViewToClip().M[0][0];
		double ScaleY = View->ViewMatrices.GetViewToClip().M[1][1];

		double Scale = FMath::Min(ScaleX, ScaleY);

		Scale *= View->UnscaledViewRect.Width();

		// We render a larger grid if we are zoomed out more (good precision at any scale)
		Radii *= 1.0 / Scale;
	}

	// The grid tiles every 10 cells, so wrap the values here
	// This is needed to keep precision when position becomes very large
	UVCameraPos.X = FmodFloor(UVCameraPos.X, (double)SnapGridSize * 10.0);
	UVCameraPos.Y = FmodFloor(UVCameraPos.Y, (double)SnapGridSize * 10.0);

	FVector UVMid = UVCameraPos * WorldToUVScale;
	double UVRadi = Radii * WorldToUVScale;

	FVector UVMin = UVMid + FVector(-UVRadi, -UVRadi, 0);
	FVector UVMax = UVMid + FVector(UVRadi, UVRadi, 0);

	// vertex pos is in -1..1 range
	DrawPlane10x10(PDI, ObjectToWorld, static_cast<float>(Radii), FVector2D(UVMin), FVector2D(UVMax), MaterialInst->GetRenderProxy(), SDPG_World );
}


/*------------------------------------------------------------------------------
Settings-driven grid, enabled and driven by UViewportGridSettings.

Lines are grouped in ranks: rank R has spacing BaseSpacing * Step^R, where Step is Subdivisions
(or 10 when Subdivisions is 1). Every line belongs to its highest rank only, so it's drawn once.
Two adjacent ranks are drawn, a minor and a major one. Fixed mode always draws ranks 0 and 1 and
fades them out when they get too dense; Stepping mode moves the pair up a rank instead.
------------------------------------------------------------------------------*/

namespace UE::Editor::ViewportGrid
{
	/** Legacy FEdModes inherit a draw helper too; only the helpers owned by a viewport client are in here. */
	static TMap<const FEditorCommonDrawHelper*, const FEditorViewportClient*>& GetViewportOwnedHelpers()
	{
		static TMap<const FEditorCommonDrawHelper*, const FEditorViewportClient*> Helpers;
		return Helpers;
	}

	void RegisterViewportOwnedHelper(const FEditorCommonDrawHelper* Helper, const FEditorViewportClient* Client)
	{
		GetViewportOwnedHelpers().Add(Helper, Client);
	}

	static TMap<const FEditorViewportClient*, FName>& GetEditorTypeKeyCache();
	static void ForgetStepState(const FEditorCommonDrawHelper* Helper);

	void UnregisterViewportOwnedHelper(const FEditorCommonDrawHelper* Helper)
	{
		ForgetStepState(Helper);
		if (const FEditorViewportClient* const* Client = GetViewportOwnedHelpers().Find(Helper))
		{
			GetEditorTypeKeyCache().Remove(*Client);
		}
		GetViewportOwnedHelpers().Remove(Helper);
	}

	bool IsViewportOwnedHelper(const FEditorCommonDrawHelper* Helper)
	{
		return GetViewportOwnedHelpers().Contains(Helper);
	}

	static TMap<const FEditorViewportClient*, FName>& GetEditorTypeKeyCache()
	{
		static TMap<const FEditorViewportClient*, FName> Cache;
		return Cache;
	}

	/**
	 * Some editors put a per-instance id in their name (Widget Preview is "WidgetPreview" + an address). Drop a trailing
	 * run of 8+ hex digits so every instance shares one override.
	 */
	static FName NormalizeEditorTypeKey(FName Key)
	{
		FString Name = Key.ToString();
		int32 HexCount = 0;
		while (HexCount < Name.Len() && FChar::IsHexDigit(Name[Name.Len() - 1 - HexCount]))
		{
			++HexCount;
		}
		if (HexCount >= 8 && HexCount < Name.Len())
		{
			Name.LeftChopInline(HexCount);
			return FName(*Name);
		}
		return Key;
	}

	/** For editors that GetEditorTypeKey can't identify from the viewport alone (e.g. Niagara). */
	void SetEditorTypeKeyHint(const FEditorViewportClient* Client, FName EditorTypeKey)
	{
		if (Client && !EditorTypeKey.IsNone())
		{
			GetEditorTypeKeyCache().Add(Client, NormalizeEditorTypeKey(EditorTypeKey));
		}
	}

	/**
	 * E.g. "LevelEditor", "AnimationBlueprintEditor", "StaticMeshEditor". None if unknown: the viewport then uses the
	 * plain Asset Editor set and can't hold an override.
	 */
	FName GetEditorTypeKey(const FEditorViewportClient* Client)
	{
		if (!Client)
		{
			return NAME_None;
		}
		if (Client->IsLevelEditorClient())
		{
			return FName("LevelEditor");
		}
		if (const FName* Cached = GetEditorTypeKeyCache().Find(Client))
		{
			return *Cached;
		}

		if (!GEditor)
		{
			return NAME_None;
		}
		auto FindEditorForTabs = [Client](const TSharedPtr<FTabManager>& Tabs) -> FName
		{
			if (Tabs.IsValid())
			{
				for (IAssetEditorInstance* Editor : GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->GetAllOpenEditors())
				{
					if (Editor && Editor->GetAssociatedTabManager() == Tabs)
					{
						const FName Key = NormalizeEditorTypeKey(Editor->GetEditorName());
						GetEditorTypeKeyCache().Add(Client, Key);
						return Key;
					}
				}
			}
			return NAME_None;
		};

		FEditorModeTools* ModeTools = Client->GetModeTools();
		if (ModeTools && ModeTools->HasToolkitHost())
		{
			const FName Key = FindEditorForTabs(ModeTools->GetToolkitHost()->GetTabManager());
			if (!Key.IsNone())
			{
				return Key;
			}
		}

		// Some viewports have mode tools with no toolkit host (e.g. the Dataflow editor's Simulation viewport). Find the
		// editor whose major tab holds the viewport widget instead. A tab's content isn't parented under the SDockTab
		// itself, so match the content.
		if (const TSharedPtr<SEditorViewport> ViewportWidget = Client->GetEditorViewportWidget())
		{
			TSet<const SWidget*> Ancestors;
			for (TSharedPtr<SWidget> Widget = ViewportWidget->GetParentWidget(); Widget.IsValid(); Widget = Widget->GetParentWidget())
			{
				Ancestors.Add(Widget.Get());
			}
			if (Ancestors.Num() > 0)
			{
				for (IAssetEditorInstance* Editor : GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->GetAllOpenEditors())
				{
					if (!Editor)
					{
						continue;
					}
					const TSharedPtr<FTabManager> Tabs = Editor->GetAssociatedTabManager();
					const TSharedPtr<SDockTab> MajorTab = Tabs ? Tabs->GetOwnerTab() : nullptr;
					if (MajorTab && Ancestors.Contains(&MajorTab->GetContent().Get()))
					{
						const FName Key = NormalizeEditorTypeKey(Editor->GetEditorName());
						GetEditorTypeKeyCache().Add(Client, Key);
						return Key;
					}
				}
			}
		}
		return NAME_None; // not cached, so it's looked up again next time (the editor may still be opening)
	}

	FViewportGridOptions ResolveOptions(const FEditorViewportClient* Client)
	{
		const UViewportGridSettings* Settings = GetDefault<UViewportGridSettings>();
		const FViewportGridOptions& Base = (Client && Client->IsLevelEditorClient()) ? Settings->LevelEditorGrid : Settings->AssetEditorGrid;
		const FName Key = GetEditorTypeKey(Client);
		if (const FViewportGridOptions* Override = Key.IsNone() ? nullptr : Settings->EditorTypeOverrides.Find(Key))
		{
			FViewportGridOptions Result = *Override;
			// Thickness is Preferences-only: always from the base set.
			Result.MajorLineThickness = Base.MajorLineThickness;
			Result.MinorLineThickness = Base.MinorLineThickness;
			Result.OriginLineThickness = Base.OriginLineThickness;
			return Result;
		}
		return Base;
	}

	bool HasOverride(const FEditorViewportClient* Client)
	{
		const FName Key = GetEditorTypeKey(Client);
		return !Key.IsNone() && GetDefault<UViewportGridSettings>()->EditorTypeOverrides.Contains(Key);
	}

	void EditOverride(const FEditorViewportClient* Client, TFunctionRef<void(FViewportGridOptions&)> Edit, bool bSaveConfig)
	{
		const FName Key = GetEditorTypeKey(Client);
		if (Key.IsNone())
		{
			return;
		}
		UViewportGridSettings* Settings = GetMutableDefault<UViewportGridSettings>();
		if (!Settings->EditorTypeOverrides.Contains(Key))
		{
			Settings->EditorTypeOverrides.Add(Key, ResolveOptions(Client));
		}
		Edit(Settings->EditorTypeOverrides[Key]);
		if (bSaveConfig)
		{
			Settings->SaveConfig();
		}
		if (GEditor)
		{
			GEditor->RedrawAllViewports();
		}
	}

	void ResetOverride(const FEditorViewportClient* Client)
	{
		const FName Key = GetEditorTypeKey(Client);
		UViewportGridSettings* Settings = GetMutableDefault<UViewportGridSettings>();
		if (!Key.IsNone() && Settings->EditorTypeOverrides.Remove(Key) > 0)
		{
			Settings->SaveConfig();
			if (GEditor)
			{
				GEditor->RedrawAllViewports();
			}
		}
	}

	static FViewportGridOptions GetOptionsForHelper(const FEditorCommonDrawHelper* Helper, const UViewportGridSettings* Settings)
	{
		const FEditorViewportClient* const* Client = GetViewportOwnedHelpers().Find(Helper);
		if (Client && *Client)
		{
			return ResolveOptions(*Client);
		}
		return Settings->AssetEditorGrid;
	}

	struct FGridFrame
	{
		FVector Origin = FVector::ZeroVector;
		FVector U = FVector::XAxisVector;
		FVector V = FVector::YAxisVector;
		FVector N = FVector::ZAxisVector;
		int32 UAxis = 0; // world axis index used for the origin line color
		int32 VAxis = 1;
	};

	static FLinearColor GetOriginLineColor(int32 AxisIndex, const FViewportGridOptions& Options)
	{
		static const EAxisList::Type Axes[3] = { EAxisList::Forward, EAxisList::Left, EAxisList::Up };
		FLinearColor Color = AxisDisplayInfo::GetAxisColor(Axes[FMath::Clamp(AxisIndex, 0, 2)]);
		const float Gray = Color.GetLuminance();
		Color = FMath::Lerp(Color, FLinearColor(Gray, Gray, Gray), FMath::Clamp(Options.OriginDesaturation, 0.0f, 1.0f));
		Color.A = FMath::Clamp(Options.OriginOpacity, 0.0f, 1.0f);
		return Color;
	}

	static float GetGridAlpha(const FViewportGridOptions& Options)
	{
		return FMath::Clamp(Options.GridAlpha, 0.0f, 1.0f);
	}

	static FLinearColor WithGridAlpha(FLinearColor Color, const FViewportGridOptions& Options)
	{
		Color.A *= GetGridAlpha(Options);
		return Color;
	}

	/** 1 near the camera, 0 at Radius. */
	static float DistanceFade(double Distance, double Radius)
	{
		if (Radius <= 0.0)
		{
			return 0.0f;
		}
		return 1.0f - FMath::SmoothStep(0.35f, 1.0f, static_cast<float>(Distance / Radius));
	}

	/**
	 * Moves P toward the camera along its own view ray, so it stays on the same pixel but sits in front of surfaces lying
	 * on the grid by a margin that grows with distance. A fixed lift isn't enough far from the camera: the scene depth is
	 * jittered (Lit) or lower resolution than the screen, so at grazing angles a floor on the grid wins some pixels.
	 */
	static FVector PullTowardCamera(const FVector& P, const FVector& CameraPos, double PullScale)
	{
		if (PullScale <= 0.0)
		{
			return P;
		}
		const FVector ToPoint = P - CameraPos;
		const double Pull = FMath::Clamp(PullScale * ToPoint.Size(), 1e-4, 0.5);
		return CameraPos + ToPoint * (1.0 - Pull);
	}

	/**
	 * Draws Base + LineDir * [Along0, Along1]. In perspective the line is drawn in pieces that each fade with distance
	 * from the camera (bFade) and with the on-screen gap to the neighbor line, AcrossStep away. A zero AcrossStep skips
	 * the gap fade (origin lines, ortho views).
	 */
	static void DrawFadingLine(FPrimitiveDrawInterface* PDI, const FSceneView* View, const FVector& Base, const FVector& LineDir,
		double Along0, double Along1, FLinearColor Color, float Thickness, float DepthBias,
		bool bPerspective, bool bFade, const FVector& CameraPos, double FadeRadius, const FVector& AcrossStep, double MinPixels,
		double PullScale = 0.0)
	{
		if (!bPerspective || (!bFade && AcrossStep.IsZero()))
		{
			if (Color.A > 0.004f)
			{
				PDI->DrawTranslucentLine(PullTowardCamera(Base + LineDir * Along0, CameraPos, PullScale),
					PullTowardCamera(Base + LineDir * Along1, CameraPos, PullScale), Color, SDPG_World, Thickness, DepthBias, true);
			}
			return;
		}

		// Only the part of the line inside the view frustum is cut up and drawn: the grid spans the whole fade radius around
		// the camera, and most of it is behind or beside the view.
		for (const FPlane& Plane : View->ViewFrustum.Planes)
		{
			const double StartDist = Plane.PlaneDot(Base); // inside where <= 0
			const double Slope = FVector::DotProduct(FVector(Plane), LineDir);
			if (FMath::Abs(Slope) < UE_SMALL_NUMBER)
			{
				if (StartDist > 0.0)
				{
					return;
				}
				continue;
			}
			const double Cross = -StartDist / Slope;
			if (Slope > 0.0)
			{
				Along1 = FMath::Min(Along1, Cross);
			}
			else
			{
				Along0 = FMath::Max(Along0, Cross);
			}
			if (Along0 >= Along1)
			{
				return;
			}
		}

		// Each line is cut where it crosses a shared set of spheres around the camera (radii growing by ShellRatio from
		// the camera's height above the grid). Fades are evaluated once per piece, so cutting every line at the same
		// distances makes them line up from line to line and gives the grid a smooth far edge.
		const double Closest = FVector::DotProduct(CameraPos - Base, LineDir);
		const double LineDistance = FMath::Max(FVector::Dist(CameraPos, Base + LineDir * Closest), 1.0);
		double ShellBase = LineDistance; // single lines (origin lines) use their own distance
		if (!AcrossStep.IsZero())
		{
			const FVector PlaneNormal = FVector::CrossProduct(LineDir, AcrossStep.GetUnsafeNormal());
			ShellBase = FMath::Clamp(FMath::Abs(FVector::DotProduct(CameraPos - Base, PlaneNormal)), 1.0, LineDistance);
		}
		// Pieces get much shorter where the distance fade runs (DistanceFade starts at 0.35 of FadeRadius): each piece has
		// one alpha, so long pieces there step the fade into visible rings at the grid's far edge.
		constexpr double ShellRatio = 1.18;
		constexpr double FadeShellRatio = 1.05;
		const double FadeShellStart = bFade ? 0.3 * FadeRadius : TNumericLimits<double>::Max();
		constexpr int32 MaxShells = 128;
		auto NextShell = [&](double Radius) { return Radius * (Radius >= FadeShellStart ? FadeShellRatio : ShellRatio); };

		// Shells closer than the nearest point of the (clipped) line cut nothing: step past them without any per-shell work.
		const double NearestAlong = FMath::Clamp(Closest, Along0, Along1) - Closest;
		const double NearestRadius = FMath::Sqrt(LineDistance * LineDistance + NearestAlong * NearestAlong);
		double ShellRadius = ShellBase;
		for (int32 Guard = 0; ShellRadius <= NearestRadius && Guard < 4096; ++Guard)
		{
			ShellRadius = NextShell(ShellRadius);
		}

		// Cuts on each side of the closest point come out already ordered, so no sort is needed.
		TArray<double, TInlineAllocator<80>> BeforeCuts; // descending
		TArray<double, TInlineAllocator<80>> AfterCuts;  // ascending
		for (int32 Shell = 0; Shell < MaxShells; ++Shell, ShellRadius = NextShell(ShellRadius))
		{
			const double Offset = FMath::Sqrt(ShellRadius * ShellRadius - LineDistance * LineDistance);
			const bool bBeforeStart = Closest - Offset <= Along0;
			const bool bPastEnd = Closest + Offset >= Along1;
			if (!bBeforeStart && Closest - Offset < Along1)
			{
				BeforeCuts.Add(Closest - Offset);
			}
			if (!bPastEnd && Closest + Offset > Along0)
			{
				AfterCuts.Add(Closest + Offset);
			}
			if (bBeforeStart && bPastEnd)
			{
				break;
			}
		}
		TArray<double, TInlineAllocator<160>> Cuts;
		Cuts.Reserve(BeforeCuts.Num() + AfterCuts.Num() + 3);
		Cuts.Add(Along0);
		for (int32 Index = BeforeCuts.Num() - 1; Index >= 0; --Index)
		{
			Cuts.Add(BeforeCuts[Index]);
		}
		if (Closest > Along0 && Closest < Along1)
		{
			Cuts.Add(Closest);
		}
		Cuts.Append(AfterCuts);
		Cuts.Add(Along1);

		// Fades are worked out in view space, where a point on the line is just BaseView + LineView * t: no matrix work per
		// piece. The on-screen gap uses the projection's derivative at the piece's midpoint.
		const FMatrix& ViewMatrix = View->ViewMatrices.GetWorldToView();
		const FMatrix& Projection = View->ViewMatrices.GetViewToClip();
		const double ScaleX = FMath::Abs(Projection.M[0][0]) * FMath::Max(1, View->UnscaledViewRect.Width()) * 0.5;
		const double ScaleY = FMath::Abs(Projection.M[1][1]) * FMath::Max(1, View->UnscaledViewRect.Height()) * 0.5;
		const FVector BaseView = ViewMatrix.TransformVector(Base - CameraPos);
		const FVector LineView = ViewMatrix.TransformVector(LineDir);
		const FVector AcrossView = ViewMatrix.TransformVector(AcrossStep);
		const FVector LineStepView = LineView * FMath::Max(AcrossStep.Size(), 1.0);
		const bool bGapFade = !AcrossStep.IsZero();

		auto PieceAlpha = [&](double Along) -> float
		{
			const FVector P = BaseView + LineView * Along;
			float Alpha = Color.A;
			if (bFade)
			{
				Alpha *= DistanceFade(P.Size(), FadeRadius);
			}
			if (bGapFade && Alpha > 0.004f)
			{
				if (P.Z <= UE_KINDA_SMALL_NUMBER)
				{
					return 0.0f; // behind the camera
				}
				const double InvZ2 = 1.0 / (P.Z * P.Z);
				auto ToScreen = [&](const FVector& D) { return FVector2D(ScaleX * (D.X * P.Z - P.X * D.Z) * InvZ2, ScaleY * (D.Y * P.Z - P.Y * D.Z) * InvZ2); };
				// On-screen gap between neighbor lines, for this line's family and for the crossing family. Both fade by the
				// smaller gap: fading each family by its own gap leaves streaks of lines running toward the horizon after
				// the crossing lines have gone.
				const FVector2D Across = ToScreen(AcrossView);
				const FVector2D Along2D = ToScreen(LineStepView);
				const double Cross = FMath::Abs(Along2D.X * Across.Y - Along2D.Y * Across.X);
				const double AlongSize = Along2D.Size();
				const double AcrossSize = Across.Size();
				const double ThisGap = AlongSize > UE_KINDA_SMALL_NUMBER ? Cross / AlongSize : AcrossSize;
				const double CrossingGap = AcrossSize > UE_KINDA_SMALL_NUMBER ? Cross / AcrossSize : AlongSize;
				// Fades smoothly from 2.5x MinPixels down to MinPixels, so lines thin out before they crowd together.
				Alpha *= FMath::SmoothStep(static_cast<float>(MinPixels), static_cast<float>(2.5 * MinPixels), static_cast<float>(FMath::Min(ThisGap, CrossingGap)));
			}
			return Alpha;
		};

		// Neighboring pieces whose alpha barely differs are drawn as one line.
		constexpr float MergeTolerance = 0.004f;
		double RunStart = 0.0, RunEnd = 0.0;
		float RunAlpha = -1.0f;
		auto FlushRun = [&]()
		{
			if (RunAlpha > 0.004f)
			{
				FLinearColor RunColor = Color;
				RunColor.A = RunAlpha;
				PDI->DrawTranslucentLine(PullTowardCamera(Base + LineDir * RunStart, CameraPos, PullScale),
					PullTowardCamera(Base + LineDir * RunEnd, CameraPos, PullScale), RunColor, SDPG_World, Thickness, DepthBias, true);
			}
			RunAlpha = -1.0f;
		};
		auto AddPiece = [&](double Start, double End, float Alpha)
		{
			if (RunAlpha >= 0.0f && FMath::Abs(Alpha - RunAlpha) <= MergeTolerance && Start <= RunEnd + UE_KINDA_SMALL_NUMBER)
			{
				RunEnd = End;
				return;
			}
			FlushRun();
			RunStart = Start;
			RunEnd = End;
			RunAlpha = Alpha;
		};

		// The shells only bound how much the distance to the camera changes along a piece. The gap fade follows view depth
		// instead, which can change a lot along one piece: next to the line's closest point a piece is long and can run
		// straight away from the camera. So a piece whose two ends differ too much in alpha is cut further.
		constexpr float MaxAlphaStep = 0.06f;
		constexpr int32 MaxParts = 12;
		float StartAlpha = PieceAlpha(Cuts[0]);
		for (int32 Segment = 0; Segment + 1 < Cuts.Num(); ++Segment)
		{
			const double Start = Cuts[Segment];
			const double End = Cuts[Segment + 1];
			if (End - Start <= UE_KINDA_SMALL_NUMBER)
			{
				continue;
			}
			const float EndAlpha = PieceAlpha(End);
			const int32 NumParts = FMath::Clamp(FMath::CeilToInt32(FMath::Abs(EndAlpha - StartAlpha) / MaxAlphaStep), 1, MaxParts);
			double PartStart = Start;
			float PartStartAlpha = StartAlpha;
			for (int32 Part = 1; Part <= NumParts; ++Part)
			{
				const double PartEnd = Part == NumParts ? End : FMath::Lerp(Start, End, static_cast<double>(Part) / NumParts);
				const float PartEndAlpha = Part == NumParts ? EndAlpha : PieceAlpha(PartEnd);
				AddPiece(PartStart, PartEnd, 0.5f * (PartStartAlpha + PartEndAlpha));
				PartStart = PartEnd;
				PartStartAlpha = PartEndAlpha;
			}
			StartAlpha = EndAlpha;
		}
		FlushRun();
	}

	/**
	 * Ortho only: signed offset along the plane normal (positive is toward the camera) that keeps objects lying exactly on
	 * the grid from tying with it in the depth test. Pushing the grid behind them scales with the view's depth range,
	 * because ortho depth is linear across it and Unlit/Wireframe views use a huge range. Lifting it in front stays a
	 * fixed amount: a range-scaled lift would draw the grid over short objects in those views.
	 */
	static double GetOrthoPlaneOffset(const FSceneView* View, const FViewportGridOptions& Options)
	{
		if (!Options.bOrthoGridBehindObjects)
		{
			return 0.1;
		}
		const FMatrix& ClipToView = View->ViewMatrices.GetClipToView();
		const FVector4 P0 = ClipToView.TransformFVector4(FVector4(0.0, 0.0, 0.0, 1.0));
		const FVector4 P1 = ClipToView.TransformFVector4(FVector4(0.0, 0.0, 1.0, 1.0));
		const double Z0 = P0.W != 0.0 ? P0.Z / P0.W : 0.0;
		const double Z1 = P1.W != 0.0 ? P1.Z / P1.W : 0.0;
		const double Range = FMath::IsFinite(Z0) && FMath::IsFinite(Z1) ? FMath::Abs(Z1 - Z0) : 0.0;
		return -FMath::Max(0.1, Range * 1.0e-6);
	}

	struct FGridDrawSetup
	{
		FGridFrame Frame;
		bool bPerspective = true;
		double CameraU = 0.0, CameraV = 0.0, CameraHeight = 1.0;
		double CameraSide = 1.0; // +1 if the camera is on the grid normal's side of the plane, -1 if below it
		double RegionMinU = 0.0, RegionMaxU = 0.0, RegionMinV = 0.0, RegionMaxV = 0.0;
		double FadeRadius = 0.0;
		bool bFade = false;
		bool bLimitToSize = false;
		double FixedExtent = 0.0;
		bool bFixed = true;
		int32 TopFixedRank = 0;
		double BaseSpacing = 1.0, Step = 10.0, MinPixels = 8.0;
		double LevelAtBase = 0.0; // log_Step(MinPixels / on-screen spacing of rank 0) at the reference point
		double ReferenceDistance = 1.0; // perspective: the distance that decides stepping (see EViewportGridStepDistance)
		int32 BaseRank = 0; // finest rank drawn (the minor lines)
		// Stepping: how far the view has zoomed in since BaseRank became the finest rank, in steps. 0 where it has just
		// appeared, 1 where the next finer rank takes over; above 1 only at rank 0, which has no finer rank.
		double StepPhase = 0.0;
		FVector CameraPos = FVector::ZeroVector;
		double PixelScale = 1.0; // pixels per world unit, before dividing by view distance (perspective)
		double MajorSpacing = 100.0;
		int32 Subdivisions = 1;
		double QFade = 0.3;
	};

	struct FGridStepState
	{
		double Anchor = 0.0;           // steps (log_Step units) the grid is held finer than it would pick on its own
		double LastSpacing = -1.0;     // spacing and subdivisions last seen, to notice when they change
		int32 LastSubdivisions = -1;
	};

	static TMap<const FEditorCommonDrawHelper*, FGridStepState>& GetStepStates()
	{
		static TMap<const FEditorCommonDrawHelper*, FGridStepState> States;
		return States;
	}

	static void ForgetStepState(const FEditorCommonDrawHelper* Helper)
	{
		GetStepStates().Remove(Helper);
	}

	/** Returns false if nothing of the grid is in view. */
	static bool ComputeGridSetup(const FSceneView* View, UWorld* World, const FViewportGridOptions& Options, FGridDrawSetup& S,
		const FEditorCommonDrawHelper* Helper = nullptr)
	{
		const UViewportGridSettings* Settings = GetDefault<UViewportGridSettings>();

		S.bPerspective = View->IsPerspectiveProjection();
		const FMatrix& Projection = View->ViewMatrices.GetViewToClip();
		const double ViewWidthPixels = FMath::Max(1, View->UnscaledViewRect.Width());
		S.PixelScale = FMath::Abs(Projection.M[0][0]) * ViewWidthPixels * 0.5;
		S.CameraPos = View->ViewMatrices.GetViewOrigin();
		const FVector ViewDir = View->GetViewDirection();

		// Perspective follows grid alignment fully; ortho only takes its translation, matching the old ortho grid.
		const TOptional<FTransform> GridOffset = UGridAlignmentSubsystem::GetGridTransformOffsetForWorld(World);
		FGridFrame& Frame = S.Frame;
		if (S.bPerspective)
		{
			const FTransform Transform = GridOffset.Get(FTransform::Identity);
			Frame.Origin = Transform.GetTranslation();
			Frame.U = Transform.GetUnitAxis(EAxis::X);
			Frame.V = Transform.GetUnitAxis(EAxis::Y);
			Frame.N = Transform.GetUnitAxis(EAxis::Z);
		}
		else
		{
			const FVector AbsDir = ViewDir.GetAbs();
			const int32 NormalAxis = (AbsDir.Z >= AbsDir.X && AbsDir.Z >= AbsDir.Y) ? 2 : (AbsDir.Y >= AbsDir.X ? 1 : 0);
			Frame.UAxis = (NormalAxis == 0) ? 1 : 0;
			Frame.VAxis = (NormalAxis == 2) ? 1 : 2;
			Frame.U = FVector::ZeroVector; Frame.U[Frame.UAxis] = 1.0;
			Frame.V = FVector::ZeroVector; Frame.V[Frame.VAxis] = 1.0;
			Frame.N = FVector::ZeroVector; Frame.N[NormalAxis] = 1.0;
			Frame.Origin = GridOffset.IsSet() ? GridOffset->GetTranslation() : FVector::ZeroVector;
		}

		const FVector CameraRel = S.CameraPos - Frame.Origin;
		S.CameraU = FVector::DotProduct(CameraRel, Frame.U);
		S.CameraV = FVector::DotProduct(CameraRel, Frame.V);
		// In ortho the camera's position along the view axis is arbitrary (Unlit/Wireframe Top sits exactly on Z=0, and its
		// near plane can be behind it), so which side it looks from comes from the view direction.
		S.CameraSide = S.bPerspective
			? (FVector::DotProduct(CameraRel, Frame.N) >= 0.0 ? 1.0 : -1.0)
			: (FVector::DotProduct(ViewDir, Frame.N) <= 0.0 ? 1.0 : -1.0);
		S.CameraHeight = S.bPerspective ? FMath::Max(FMath::Abs(FVector::DotProduct(CameraRel, Frame.N)), 1.0) : 1.0;

		S.ReferenceDistance = S.CameraHeight;
		if (S.bPerspective)
		{
			// Capped at 8x camera height, which is also what looking near or above the horizon gives.
			const double TowardGrid = -FVector::DotProduct(ViewDir, Frame.N) * S.CameraSide;
			const double ViewCenterDistance = S.CameraHeight / FMath::Max(TowardGrid, 0.125);
			switch (Settings->StepDistance)
			{
			case EViewportGridStepDistance::ViewCenter:
				S.ReferenceDistance = ViewCenterDistance;
				break;
			case EViewportGridStepDistance::FocusPoint:
			{
				// Outside orbit mode the look-at point just follows the camera at a fixed distance, so trace for whatever
				// is at the center of the view instead.
				const FEditorViewportClient* const* Client = Helper ? GetViewportOwnedHelpers().Find(Helper) : nullptr;
				if (Client && *Client && (*Client)->ShouldOrbitCamera())
				{
					S.ReferenceDistance = FMath::Max(FVector::Dist(S.CameraPos, (*Client)->GetLookAtLocation()), 1.0);
				}
				else
				{
					S.ReferenceDistance = ViewCenterDistance;
					FHitResult Hit;
					if (World && World->LineTraceSingleByChannel(Hit, S.CameraPos, S.CameraPos + ViewDir * ViewCenterDistance, ECC_Visibility,
						FCollisionQueryParams(SCENE_QUERY_STAT(ViewportGridFocus), /*bTraceComplex*/ false)))
					{
						S.ReferenceDistance = FMath::Max(Hit.Distance, 1.0);
					}
				}
				break;
			}
			default:
				break;
			}
		}

		const double PixelsPerCm = S.bPerspective ? S.PixelScale / S.ReferenceDistance : S.PixelScale;
		S.MinPixels = FMath::Max(2.0f, Settings->MinLinePixelSpacing);

		S.Subdivisions = FMath::Max(1, Options.Subdivisions);
		S.Step = (S.Subdivisions > 1) ? static_cast<double>(S.Subdivisions) : 10.0;
		S.MajorSpacing = FMath::Max(static_cast<double>(Options.LineSpacing), 0.001);
		S.BaseSpacing = (S.Subdivisions > 1) ? S.MajorSpacing / S.Subdivisions : S.MajorSpacing;
		const EViewportGridMode Mode = S.bPerspective ? Options.PerspectiveMode : Options.OrthoMode;
		S.bFixed = Mode == EViewportGridMode::Fixed;
		// Size only limits perspective Fixed grids; ortho grids always fill the view.
		S.bLimitToSize = S.bFixed && S.bPerspective;
		S.FixedExtent = FMath::Max(static_cast<double>(Options.Size), 1.0);
		// The fade-in window covers one doubling of on-screen spacing.
		S.QFade = FMath::LogX(S.Step, 2.0);
		S.bFade = S.bPerspective && Options.bFadeWithDistance;

		if (S.bPerspective)
		{
			if (S.bFixed)
			{
				S.FadeRadius = (Options.bFadeWithDistance && Options.FadeDistance > 0.0f) ? Options.FadeDistance : S.CameraHeight * 150.0;
				S.FadeRadius = FMath::Max(S.FadeRadius, S.MajorSpacing * 4.0);
			}
			else
			{
				// The fade scales with the camera's height above the grid, so the grid reads the same at any scale. It must
				// not depend on where the camera looks: the grid's far edge would move in and out while just looking around.
				S.FadeRadius = FMath::Max(static_cast<double>(Options.SteppingFadeRange), 2.0) * S.CameraHeight;
			}
			S.RegionMinU = S.CameraU - S.FadeRadius; S.RegionMaxU = S.CameraU + S.FadeRadius;
			S.RegionMinV = S.CameraV - S.FadeRadius; S.RegionMaxV = S.CameraV + S.FadeRadius;
		}
		else
		{
			const double HalfWidth = 1.0 / FMath::Max(FMath::Abs(Projection.M[0][0]), UE_SMALL_NUMBER);
			const double HalfHeight = 1.0 / FMath::Max(FMath::Abs(Projection.M[1][1]), UE_SMALL_NUMBER);
			const FVector Right = View->GetViewRight() * HalfWidth;
			const FVector Up = View->GetViewUp() * HalfHeight;
			S.RegionMinU = S.RegionMinV = TNumericLimits<double>::Max();
			S.RegionMaxU = S.RegionMaxV = TNumericLimits<double>::Lowest();
			for (int32 Corner = 0; Corner < 4; ++Corner)
			{
				const FVector P = CameraRel + Right * ((Corner & 1) ? 1.0 : -1.0) + Up * ((Corner & 2) ? 1.0 : -1.0);
				const double PU = FVector::DotProduct(P, Frame.U);
				const double PV = FVector::DotProduct(P, Frame.V);
				S.RegionMinU = FMath::Min(S.RegionMinU, PU); S.RegionMaxU = FMath::Max(S.RegionMaxU, PU);
				S.RegionMinV = FMath::Min(S.RegionMinV, PV); S.RegionMaxV = FMath::Max(S.RegionMaxV, PV);
			}
		}
		if (S.bLimitToSize)
		{
			S.RegionMinU = FMath::Max(S.RegionMinU, -S.FixedExtent); S.RegionMaxU = FMath::Min(S.RegionMaxU, S.FixedExtent);
			S.RegionMinV = FMath::Max(S.RegionMinV, -S.FixedExtent); S.RegionMaxV = FMath::Min(S.RegionMaxV, S.FixedExtent);
			if (S.RegionMinU > S.RegionMaxU || S.RegionMinV > S.RegionMaxV)
			{
				return false;
			}
		}

		S.LevelAtBase = FMath::LogX(S.Step, S.MinPixels / (S.BaseSpacing * PixelsPerCm)); // q of rank 0 is -LevelAtBase
		S.TopFixedRank = (S.Subdivisions > 1) ? 1 : 0;

		// Stepping keeps minor lines at least 2x MinLinePixelSpacing apart.
		double RawRank = S.LevelAtBase + FMath::LogX(S.Step, 2.0);
		if (!S.bFixed && Helper)
		{
			// Changing the spacing never steps the grid: the new spacing is shown as is, however fine, and held (Anchor)
			// until zooming in far enough that the grid would show it on its own anyway.
			FGridStepState& State = GetStepStates().FindOrAdd(Helper);
			const bool bSpacingChanged = State.LastSubdivisions >= 0
				&& (State.LastSpacing != S.MajorSpacing || State.LastSubdivisions != S.Subdivisions);
			State.LastSpacing = S.MajorSpacing;
			State.LastSubdivisions = S.Subdivisions;
			// Hold point: halfway between step points, so the first step up takes about as much zoom as any other.
			constexpr double HoldOffset = 0.5;
			if (bSpacingChanged)
			{
				State.Anchor = FMath::Max(0.0, RawRank + HoldOffset);
			}
			else
			{
				State.Anchor = FMath::Min(State.Anchor, FMath::Max(0.0, RawRank + HoldOffset));
			}
			RawRank -= State.Anchor;
		}
		if (!S.bFixed)
		{
			S.BaseRank = FMath::Max(0, FMath::CeilToInt(RawRank));
			S.StepPhase = S.BaseRank - RawRank;
		}
		return true;
	}

	/** How strongly each kind of line adapts to the view's background color: 0 = exact color, 1 = full adaptation. */
	struct FGridLineContrast
	{
		float Major;
		float Minor;
		float Origin;
	};

	static FGridLineContrast GetGridLineContrast(bool bPerspective)
	{
		return bPerspective ? FGridLineContrast{ 0.5f, 0.5f, 0.0f } : FGridLineContrast{ 1.0f, 0.5f, 0.0f };
	}

	/**
	 * Target luminance (display space) for a line so it differs from the background by at least TargetContrast. A line
	 * darker than the background is pushed darker and a lighter one lighter; the side only switches when the line's own
	 * side has no room left, blended over a narrow window so dragging a color never snaps.
	 */
	static float AdaptedLuma(float LineL, float BackL, float TargetContrast)
	{
		const float DarkWant = FMath::Min(LineL, FMath::Max(0.0f, BackL - TargetContrast));
		const float LightWant = FMath::Max(LineL, FMath::Min(1.0f, BackL + TargetContrast));
		const float RoomBias = 2.0f * (FMath::Max(0.0f, TargetContrast - BackL) - FMath::Max(0.0f, TargetContrast - (1.0f - BackL)));
		const float TowardLight = FMath::SmoothStep(-0.06f, 0.06f, (LineL - BackL) + RoomBias);
		return FMath::Lerp(DarkWant, LightWant, TowardLight);
	}

	/** Nudges a line color lighter or darker, keeping its hue. */
	static FLinearColor AdaptToBackground(const FLinearColor& LineColor, const FLinearColor& Background, float TargetContrast, float Strength)
	{
		if (Strength <= 0.0f || TargetContrast <= 0.0f)
		{
			return LineColor;
		}
		auto ToSRGB = [](const FLinearColor& C) { return FVector3f(FMath::Pow(FMath::Max(C.R, 0.0f), 1.0f / 2.2f), FMath::Pow(FMath::Max(C.G, 0.0f), 1.0f / 2.2f), FMath::Pow(FMath::Max(C.B, 0.0f), 1.0f / 2.2f)); };
		auto Luma = [](const FVector3f& C) { return C.X * 0.2126f + C.Y * 0.7152f + C.Z * 0.0722f; };
		const FVector3f Line = ToSRGB(LineColor);
		const float LineL = Luma(Line);
		const float BackL = Luma(ToSRGB(Background));
		const float WantL = AdaptedLuma(LineL, BackL, TargetContrast);
		const FVector3f Adapted = (WantL > LineL)
			? FMath::Lerp(Line, FVector3f(1.0f), FMath::Clamp((WantL - LineL) / FMath::Max(1.0f - LineL, 1e-3f), 0.0f, 1.0f))
			: Line * FMath::Clamp(WantL / FMath::Max(LineL, 1e-3f), 0.0f, 1.0f);
		const FVector3f Out = FMath::Lerp(Line, Adapted, FMath::Clamp(Strength, 0.0f, 1.0f));
		FLinearColor Result(FMath::Pow(Out.X, 2.2f), FMath::Pow(Out.Y, 2.2f), FMath::Pow(Out.Z, 2.2f), LineColor.A);
		return Result;
	}

	static void DrawSettingsGrid(const FSceneView* View, FPrimitiveDrawInterface* PDI, UWorld* World, float DepthBias, const FViewportGridOptions& Options,
		const FEditorCommonDrawHelper* Helper)
	{
		FGridDrawSetup S;
		if (!ComputeGridSetup(View, World, Options, S, Helper))
		{
			return;
		}
		// Keep surfaces lying exactly on the grid from tying with it in the depth test: see PullTowardCamera
		// (perspective, by about PullPixels pixels' worth of depth) and GetOrthoPlaneOffset (ortho).
		constexpr double PullPixels = 2.5;
		const double PullScale = S.bPerspective ? PullPixels / FMath::Max(S.CameraHeight * S.PixelScale, UE_SMALL_NUMBER) : 0.0;
		if (!S.bPerspective)
		{
			S.Frame.Origin += S.Frame.N * (S.CameraSide * GetOrthoPlaneOffset(View, Options));
		}
		const bool bPerspective = S.bPerspective;
		const FGridFrame& Frame = S.Frame;
		const double PixelScale = S.PixelScale;
		const FVector CameraPos = S.CameraPos;
		const double CameraU = S.CameraU, CameraV = S.CameraV, CameraHeight = S.CameraHeight;
		const double MinPixels = S.MinPixels;
		const int32 Subdivisions = S.Subdivisions;
		const double Step = S.Step, BaseSpacing = S.BaseSpacing;
		const bool bFixed = S.bFixed;
		const double FadeRadius = S.FadeRadius;
		const double RegionMinU = S.RegionMinU, RegionMaxU = S.RegionMaxU, RegionMinV = S.RegionMinV, RegionMaxV = S.RegionMaxV;
		const double LevelAtBase = S.LevelAtBase;
		const int32 TopFixedRank = S.TopFixedRank;

		const int32 FirstRank = S.BaseRank;
		// Stepping always has a rank above the finest one, so the finest can fade in and out against it.
		const int32 LastRank = FirstRank + (bFixed ? TopFixedRank : 1);

		const FGridLineContrast Contrast = GetGridLineContrast(bPerspective);
		// Grid Alpha is applied after adaptive contrast, so it only changes the strength of the finished colors.
		const FLinearColor MajorLineColor = WithGridAlpha(AdaptToBackground(Options.MajorLineColor, View->BackgroundColor, 0.40f, Contrast.Major), Options);
		const FLinearColor MinorLineColor = WithGridAlpha(AdaptToBackground(Options.MinorLineColor, View->BackgroundColor, 0.22f, Contrast.Minor), Options);
		auto OriginColor = [&](int32 Axis) { return WithGridAlpha(AdaptToBackground(GetOriginLineColor(Axis, Options), View->BackgroundColor, 0.30f, Contrast.Origin), Options); };

		// Origin lines at 0 thickness count as off, so the regular grid line at 0 is drawn in their place.
		const bool bDrawOriginLines = Options.bShowOriginLines && Options.OriginLineThickness > 0.0f;
		const float MajorThickness = Options.MajorLineThickness;
		const float MinorThickness = Options.MinorLineThickness;
		const bool bFade = bPerspective && Options.bFadeWithDistance;
		constexpr int64 MaxLinesPerRank = 4000;

		// Perspective: shrink the line range to the part of the plane the camera can see (within the fade radius), so
		// lines off to the sides or behind the camera are never visited. Rays along the view's edges are followed to the
		// plane, or to the fade radius when they miss it. Rays cover the whole view, not just its edges, since the fade circle
		// can bulge past the edges straight ahead; the margin covers what falls between rays.
		double VisMinU = RegionMinU, VisMaxU = RegionMaxU, VisMinV = RegionMinV, VisMaxV = RegionMaxV;
		if (bPerspective)
		{
			const FMatrix& ViewToClip = View->ViewMatrices.GetViewToClip();
			const double TanX = 1.0 / FMath::Max(FMath::Abs(ViewToClip.M[0][0]), UE_SMALL_NUMBER);
			const double TanY = 1.0 / FMath::Max(FMath::Abs(ViewToClip.M[1][1]), UE_SMALL_NUMBER);
			const FVector Forward = View->GetViewDirection(), Right = View->GetViewRight(), Up = View->GetViewUp();
			const FVector CameraRel = CameraPos - Frame.Origin;
			const double Height = FVector::DotProduct(CameraRel, Frame.N);
			double FootMinU = CameraU, FootMaxU = CameraU, FootMinV = CameraV, FootMaxV = CameraV;
			constexpr int32 RaySteps = 8;
			for (int32 Column = 0; Column <= RaySteps; ++Column)
			{
				for (int32 Row = 0; Row <= RaySteps; ++Row)
				{
					const double X = (-1.0 + 2.0 * Column / RaySteps) * TanX;
					const double Y = (-1.0 + 2.0 * Row / RaySteps) * TanY;
					const FVector Dir = (Forward + Right * X + Up * Y).GetSafeNormal();
					const double Toward = -FVector::DotProduct(Dir, Frame.N) * FMath::Sign(Height); // > 0 heading toward the plane
					double Distance = FadeRadius;
					if (Toward > UE_SMALL_NUMBER)
					{
						Distance = FMath::Min(Distance, FMath::Abs(Height) / Toward);
					}
					const FVector Point = CameraRel + Dir * Distance;
					const double PU = FVector::DotProduct(Point, Frame.U);
					const double PV = FVector::DotProduct(Point, Frame.V);
					FootMinU = FMath::Min(FootMinU, PU); FootMaxU = FMath::Max(FootMaxU, PU);
					FootMinV = FMath::Min(FootMinV, PV); FootMaxV = FMath::Max(FootMaxV, PV);
				}
			}
			const double Margin = 0.05 * FadeRadius;
			VisMinU = FMath::Max(VisMinU, FootMinU - Margin); VisMaxU = FMath::Min(VisMaxU, FootMaxU + Margin);
			VisMinV = FMath::Max(VisMinV, FootMinV - Margin); VisMaxV = FMath::Min(VisMaxV, FootMaxV + Margin);
		}

		// Stepping perspective grids keep going past the major lines with coarser ones (every Step-th major line, and so on),
		// until a rank is coarse enough to stay visible all the way to the fade radius. Then the grid's far edge is the
		// smooth distance fade alone: it doesn't sit where the major lines get crowded, which jumps by a whole Step every
		// time the grid steps.
		int32 DrawLastRank = LastRank;
		if (bPerspective && !bFixed)
		{
			// Distance at which a rank's lines get MinPixels apart on screen. Toward the horizon the foreshortened gap to the
			// crossing lines (spacing * height / distance^2) runs out long before the gap to the neighbor line
			// (spacing / distance), and lines fade by the smaller of the two.
			auto RankReach = [&](int32 Rank)
			{
				const double NeighborReach = BaseSpacing * FMath::Pow(Step, Rank) * PixelScale / MinPixels;
				return FMath::Min(NeighborReach, FMath::Sqrt(NeighborReach * CameraHeight));
			};
			constexpr int32 MaxExtraRanks = 16;
			while (DrawLastRank < LastRank + MaxExtraRanks && RankReach(DrawLastRank) < FadeRadius)
			{
				++DrawLastRank;
			}
		}

		for (int32 Rank = FirstRank; Rank <= DrawLastRank; ++Rank)
		{
			const double Spacing = BaseSpacing * FMath::Pow(Step, Rank);
			const double Q = LastRank - LevelAtBase; // log_Step(major on-screen spacing / MinPixels) at the reference point

			float Alpha = bFixed ? FMath::Clamp(static_cast<float>(Q / S.QFade), 0.0f, 1.0f) : 1.0f;
			// With 1 subdivision every line is a major line.
			float MajorAmount = (Subdivisions == 1 || Rank >= LastRank) ? 1.0f : 0.0f;
			if (!bFixed && Rank == FirstRank)
			{
				// A step swaps which rank is the finest. So that nothing changes on screen at that moment, the finest rank
				// fades in from nothing over its first doubling in on-screen spacing, and looks like a major line (which it
				// is again after the next step) by the time the next finer rank takes over.
				const float Phase = static_cast<float>(S.StepPhase);
				Alpha *= FMath::SmoothStep(0.0f, FMath::Min(static_cast<float>(S.QFade), 0.5f), Phase);
				if (FirstRank > 0)
				{
					MajorAmount = FMath::Max(MajorAmount, FMath::SmoothStep(0.75f, 1.0f, Phase));
				}
			}

			// A thickness of 0 turns those lines off (the line drawer would otherwise draw 0 as a 1-pixel line). A rank
			// that is between minor and major then fades instead of thinning.
			FLinearColor Color = FMath::Lerp(MinorLineColor, MajorLineColor, MajorAmount);
			float Thickness = FMath::Lerp(MinorThickness, MajorThickness, MajorAmount);
			if (MinorThickness <= 0.0f)
			{
				Color = MajorLineColor;
				Thickness = MajorThickness;
				Alpha *= MajorAmount;
			}
			else if (MajorThickness <= 0.0f)
			{
				Color = MinorLineColor;
				Thickness = MinorThickness;
				Alpha *= 1.0f - MajorAmount;
			}
			if (Alpha <= 0.0f || Thickness <= 0.0f)
			{
				continue;
			}
			Color.A *= Alpha;

			// Minor lines may get closer together on screen than major lines before they fade, so they reach most of the way
			// to where the major lines fade. Going all the way would pile them into a sub-pixel haze and cost ~10x the lines.
			constexpr double MinorFadeScale = 0.25;
			const double RankMinPixels = MinPixels * FMath::Lerp(MinorFadeScale, 1.0, static_cast<double>(MajorAmount));

			double RankRadius = FadeRadius;
			double MinU = VisMinU, MaxU = VisMaxU, MinV = VisMinV, MaxV = VisMaxV;
			if (bPerspective)
			{
				// Twice the distance at which this rank's lines reach RankMinPixels apart: the per-segment gap fade has faded
				// every line out before this edge, so the grid never ends in a hard square. Each rank fades by its own spacing.
				RankRadius = FMath::Min(FadeRadius, 2.0 * Spacing * PixelScale / RankMinPixels);
				// Stay under the line cap by shortening the rank's reach instead of dropping the whole rank.
				RankRadius = FMath::Min(RankRadius, 0.5 * MaxLinesPerRank * Spacing);
				MinU = FMath::Max(MinU, CameraU - RankRadius); MaxU = FMath::Min(MaxU, CameraU + RankRadius);
				MinV = FMath::Max(MinV, CameraV - RankRadius); MaxV = FMath::Min(MaxV, CameraV + RankRadius);
				if (MinU > MaxU || MinV > MaxV)
				{
					continue;
				}
			}

			const bool bSkipCoarserLines = Rank < DrawLastRank; // those are drawn by their own rank
			const int64 StepInt = FMath::RoundToInt64(Step);

			// Lines along V (constant u), then lines along U (constant v).
			for (int32 Direction = 0; Direction < 2; ++Direction)
			{
				const double Lo = Direction == 0 ? MinU : MinV;
				const double Hi = Direction == 0 ? MaxU : MaxV;
				const double AlongLo = Direction == 0 ? MinV : MinU;
				const double AlongHi = Direction == 0 ? MaxV : MaxU;
				const FVector& AcrossDir = Direction == 0 ? Frame.U : Frame.V;
				const FVector& LineDir = Direction == 0 ? Frame.V : Frame.U;
				const FVector AcrossStep = bPerspective ? AcrossDir * Spacing : FVector::ZeroVector;

				const int64 First = FMath::CeilToInt64(Lo / Spacing);
				const int64 Last = FMath::FloorToInt64(Hi / Spacing);
				if (Last - First > MaxLinesPerRank)
				{
					continue;
				}
				for (int64 Index = First; Index <= Last; ++Index)
				{
					if (Index == 0 && bDrawOriginLines)
					{
						continue;
					}
					if (bSkipCoarserLines && StepInt > 1 && (Index % StepInt) == 0)
					{
						continue;
					}
					DrawFadingLine(PDI, View, Frame.Origin + AcrossDir * (Index * Spacing), LineDir, AlongLo, AlongHi, Color, Thickness, DepthBias,
						bPerspective, bPerspective, CameraPos, RankRadius, AcrossStep, RankMinPixels, PullScale);
				}
			}
		}

		if (bDrawOriginLines)
		{
			const float Thickness = Options.OriginLineThickness;
			if (RegionMinV <= 0.0 && RegionMaxV >= 0.0)
			{
				DrawFadingLine(PDI, View, Frame.Origin, Frame.U, RegionMinU, RegionMaxU, OriginColor(Frame.UAxis), Thickness, DepthBias,
					bPerspective, bFade, CameraPos, FadeRadius, FVector::ZeroVector, MinPixels, PullScale);
			}
			if (RegionMinU <= 0.0 && RegionMaxU >= 0.0)
			{
				DrawFadingLine(PDI, View, Frame.Origin, Frame.V, RegionMinV, RegionMaxV, OriginColor(Frame.VAxis), Thickness, DepthBias,
					bPerspective, bFade, CameraPos, FadeRadius, FVector::ZeroVector, MinPixels, PullScale);
			}
			if (bPerspective && Options.bShowVerticalOriginLine)
			{
				const double Extent = FMath::Max(FadeRadius, CameraHeight * 2.0);
				DrawFadingLine(PDI, View, Frame.Origin, Frame.N, -Extent, Extent, OriginColor(2), Thickness, DepthBias,
					bPerspective, bFade, CameraPos, Extent, FVector::ZeroVector, MinPixels, PullScale);
			}
		}
	}

	void ApplyBackgroundColor(const FEditorViewportClient* Client, FLinearColor& InOutColor)
	{
		if (!IsSettingsGridEnabled())
		{
			return;
		}
		const FViewportGridOptions Options = ResolveOptions(Client);
		if (!Options.bCustomBackgroundColor)
		{
			return;
		}
		InOutColor = Options.BackgroundColor;
		InOutColor.A = 1.0f;
	}
}

/*------------------------------------------------------------------------------
FEditorCommonDrawHelper.
------------------------------------------------------------------------------*/
FEditorCommonDrawHelper::FEditorCommonDrawHelper()
	: bDrawGrid(true)
	, bDrawPivot(false)
	, bDrawBaseInfo(true)
	, bDrawWorldBox(false)
	, bDrawKillZ(false)
	, AxesLineThickness(0.0f)
	, GridColorAxis(70, 70, 70)
	, GridColorMajor(40, 40, 40)
	, GridColorMinor(20, 20, 20)
	, PerspectiveGridSize(UE_OLD_HALF_WORLD_MAX1)
	, PivotColor(FColor::Red)
	, PivotSize(0.02f)
	, NumCells(64)
	, BaseBoxColor(FColor::Green)
	, DepthPriorityGroup(SDPG_World)
	, GridDepthBias(0.000001f)
	, GridWidget(nullptr)
{
}

FEditorCommonDrawHelper::~FEditorCommonDrawHelper()
{
	delete GridWidget;
}

void FEditorCommonDrawHelper::Draw(const FSceneView* View,class FPrimitiveDrawInterface* PDI)
{
	if( !PDI->IsHitTesting() )
	{
		if(bDrawBaseInfo)
		{
			DrawBaseInfo(View, PDI);
		}

		// Only draw the pivot if an actor is selected
		if( bDrawPivot && GEditor->GetSelectedActors()->CountSelections<AActor>() > 0 && View->Family->EngineShowFlags.As<FEditorShowFlags>().Pivot )
		{
			DrawPivot(View, PDI);
		}

		if( View->Family->EngineShowFlags.As<FEditorShowFlags>().Grid && bDrawGrid)
		{
			const bool bSettingsGrid = IsSettingsGridEnabled();
			const bool bViewportOwned = UE::Editor::ViewportGrid::IsViewportOwnedHelper(this);

			if (bSettingsGrid)
			{
				// Only the viewport's own helper draws; legacy FEdModes inherit a helper too and would draw a second grid.
				if (bViewportOwned)
				{
					UE::Editor::ViewportGrid::DrawSettingsGrid(View, PDI, DrawWorld.Get(), GridDepthBias,
						UE::Editor::ViewportGrid::GetOptionsForHelper(this, GetDefault<UViewportGridSettings>()), this);
				}
				return;
			}

			bool bShouldUseNewLevelGrid = CVarEditorNewLevelGrid.GetValueOnGameThread() != 0;

			if(!View->IsPerspectiveProjection())
			{
				// 3D looks better with the old grid (no thick lines)
				bShouldUseNewLevelGrid = false;
			}

			if(bShouldUseNewLevelGrid)
			{
				if(!GridWidget)
				{
					// defer creation to avoid GC issues
					GridWidget = new FGridWidget;
				}

				GridWidget->DrawNewGrid(View, PDI, DrawWorld.Get());
			}
			else
			{
				DrawOldGrid(View, PDI);
			}
		}
	}
}

/** Draw green lines to indicate what the selected actor(s) are based on. */
void FEditorCommonDrawHelper::DrawBaseInfo(const FSceneView* View,FPrimitiveDrawInterface* PDI)
{
// @todo UE - reimplement with new component attachment system
}

void FEditorCommonDrawHelper::DrawOldGrid(const FSceneView* View,FPrimitiveDrawInterface* PDI)
{
	ESceneDepthPriorityGroup eDPG = (ESceneDepthPriorityGroup)DepthPriorityGroup;

	bool bIsPerspective = ( View->ViewMatrices.GetViewToClip().M[3][3] < 1.0f );

	static double MaxGridExtent = 8.0 * 1024 * 1024 * 1024;

	// Draw 3D perspective grid
	if( bIsPerspective)
	{
		const TOptional<FTransform> GridTransformOffset = UGridAlignmentSubsystem::GetGridTransformOffsetForWorld(DrawWorld.Get());
		const bool bHasGridOffset = GridTransformOffset.IsSet();

		// @todo: Persp grid should be changed to be adaptive and use same settings as ortho grid, including grid interval!
		const int32 RangeInCells = NumCells / 2;
		const int32 MajorLineInterval = NumCells / 8;

		const int32 NumLines = NumCells + 1;
		const int32 AxesIndex = NumCells / 2;
		for( int32 LineIndex = 0; LineIndex < NumLines; ++LineIndex )
		{
			bool bIsMajorLine = ( ( LineIndex - RangeInCells ) % MajorLineInterval ) == 0;

			FVector A,B;
			A.X=(PerspectiveGridSize/4.f)*(-1.0+2.0*LineIndex/NumCells);	B.X=A.X;

			A.Y=(PerspectiveGridSize/4.f);		B.Y=-(PerspectiveGridSize/4.f);
			A.Z=0.0;							B.Z=0.0;

			FColor LineColor;
			float LineThickness = 0.f;

			if ( LineIndex==AxesIndex )
			{
				LineColor = GridColorAxis;
				LineThickness = AxesLineThickness;
			}
			else if ( bIsMajorLine )
			{
				LineColor = GridColorMajor;
			}
			else
			{
				LineColor = GridColorMinor;
			}

			if (bHasGridOffset)
			{
				FVector WorldA = GridTransformOffset->TransformPosition(A);
				FVector WorldB = GridTransformOffset->TransformPosition(B);
				PDI->DrawLine(WorldA, WorldB, LineColor, static_cast<uint8>(eDPG), LineThickness, GridDepthBias);

				A.Y = A.X;							B.Y = B.X;
				A.X = (PerspectiveGridSize / 4.f);	B.X = -(PerspectiveGridSize / 4.f);
				WorldA = GridTransformOffset->TransformPosition(A);
				WorldB = GridTransformOffset->TransformPosition(B);
				PDI->DrawLine(WorldA, WorldB, LineColor, static_cast<uint8>(eDPG), LineThickness, GridDepthBias);
			}
			else
			{
				PDI->DrawLine(A, B, LineColor, static_cast<uint8>(eDPG), LineThickness, GridDepthBias);

				A.Y=A.X;							B.Y=B.X;
				A.X=(PerspectiveGridSize/4.f);		B.X=-(PerspectiveGridSize/4.f);
				PDI->DrawLine(A, B, LineColor, static_cast<uint8>(eDPG), LineThickness, GridDepthBias);
			}
		}
	}
	// Draw ortho grid.
	else
	{
		const bool bIsOrthoXY = ( FMath::Abs(View->ViewMatrices.GetWorldToView().M[2][2]) > 0 );
		const bool bIsOrthoXZ = ( FMath::Abs(View->ViewMatrices.GetWorldToView().M[1][2]) > 0 );
		const bool bIsOrthoYZ = ( FMath::Abs(View->ViewMatrices.GetWorldToView().M[0][2]) > 0 );

		FLinearColor AxisColors[3];
		GetAxisColors(AxisColors, bIsPerspective);

		// Ortho grid only applies translation offset, not rotation. This is intentional —
		// ortho views are axis-aligned by design. Users needing an arbitrarily rotated grid
		// plane should use the perspective viewport.
		const FVector OrthoGridOrigin = UGridAlignmentSubsystem::GetGridTransformOffsetForWorld(DrawWorld.Get()).Get(FTransform::Identity).GetTranslation();

		if (bIsOrthoXY)
		{
			const bool bNegative = View->ViewMatrices.GetWorldToView().M[2][2] > 0;

			FVector StartY(0, +MaxGridExtent, bNegative ? MaxGridExtent : -MaxGridExtent);
			FVector EndY(0, -MaxGridExtent, bNegative ? MaxGridExtent : -MaxGridExtent);
			FVector StartX(+MaxGridExtent, 0, bNegative ? MaxGridExtent : -MaxGridExtent);
			FVector EndX(-MaxGridExtent, 0, bNegative ? MaxGridExtent : -MaxGridExtent);

			DrawGridSection( GEditor->GetGridSize(), MaxGridExtent, &StartY, &EndY, &StartY.X, &EndY.X, 0, View, PDI, OrthoGridOrigin);
			DrawGridSection( GEditor->GetGridSize(), MaxGridExtent, &StartX, &EndX, &StartX.Y, &EndX.Y, 1, View, PDI, OrthoGridOrigin);
			DrawOriginAxisLine( &StartY, &EndY, &StartY.X, &EndY.X, 0, View, PDI, AxisColors[1], OrthoGridOrigin);
			DrawOriginAxisLine( &StartX, &EndX, &StartX.Y, &EndX.Y, 1, View, PDI, AxisColors[0], OrthoGridOrigin);
		}
		else if( bIsOrthoXZ )
		{
			const bool bNegative = View->ViewMatrices.GetWorldToView().M[1][2] > 0;

			FVector StartZ(0, bNegative ? MaxGridExtent : -MaxGridExtent, +MaxGridExtent);
			FVector EndZ(0, bNegative ? MaxGridExtent : -MaxGridExtent, -MaxGridExtent);
			FVector StartX(+MaxGridExtent, bNegative ? MaxGridExtent : -MaxGridExtent, 0);
			FVector EndX(-MaxGridExtent, bNegative ? MaxGridExtent : -MaxGridExtent, 0);

			DrawGridSection( GEditor->GetGridSize(), MaxGridExtent, &StartZ, &EndZ, &StartZ.X, &EndZ.X, 0, View, PDI, OrthoGridOrigin);
			DrawGridSection( GEditor->GetGridSize(), MaxGridExtent, &StartX, &EndX, &StartX.Z, &EndX.Z, 2, View, PDI, OrthoGridOrigin);
			DrawOriginAxisLine( &StartZ, &EndZ, &StartZ.X, &EndZ.X, 0, View, PDI, AxisColors[2], OrthoGridOrigin);
			DrawOriginAxisLine( &StartX, &EndX, &StartX.Z, &EndX.Z, 2, View, PDI, AxisColors[0], OrthoGridOrigin);
		}
		else if( bIsOrthoYZ )
		{
			const bool bNegative = View->ViewMatrices.GetWorldToView().M[0][2] < 0;

			FVector StartZ(bNegative ? -MaxGridExtent : MaxGridExtent, 0, +MaxGridExtent);
			FVector EndZ(bNegative ? -MaxGridExtent : MaxGridExtent, 0, -MaxGridExtent);
			FVector StartY(bNegative ? -MaxGridExtent : MaxGridExtent, +MaxGridExtent, 0);
			FVector EndY(bNegative ? -MaxGridExtent : MaxGridExtent, -MaxGridExtent, 0);

			DrawGridSection( GEditor->GetGridSize(), MaxGridExtent, &StartZ, &EndZ, &StartZ.Y, &EndZ.Y, 1, View, PDI, OrthoGridOrigin);
			DrawGridSection( GEditor->GetGridSize(), MaxGridExtent, &StartY, &EndY, &StartY.Z, &EndY.Z, 2, View, PDI, OrthoGridOrigin);
			DrawOriginAxisLine( &StartZ, &EndZ, &StartZ.Y, &EndZ.Y, 1, View, PDI, AxisColors[2], OrthoGridOrigin);
			DrawOriginAxisLine( &StartY, &EndY, &StartY.Z, &EndY.Z, 2, View, PDI, AxisColors[1], OrthoGridOrigin);
		}

		if( bDrawKillZ && ( bIsOrthoXZ || bIsOrthoYZ ) && GWorld->GetWorldSettings()->AreWorldBoundsChecksEnabled() )
		{
			float KillZ = GWorld->GetWorldSettings()->KillZ;

			PDI->DrawLine(FVector(-MaxGridExtent, 0, KillZ), FVector(MaxGridExtent, 0, KillZ), FColor::Red, SDPG_Foreground);
			PDI->DrawLine(FVector(0, -MaxGridExtent, KillZ), FVector(0, MaxGridExtent, KillZ), FColor::Red, SDPG_Foreground);
		}
	}

	// Draw orthogonal worldframe.
	if(bDrawWorldBox)
	{
		DrawWireBox(PDI, FBox(FVector(-MaxGridExtent, -MaxGridExtent, -MaxGridExtent), FVector(MaxGridExtent, MaxGridExtent, MaxGridExtent)), GEngine->C_WorldBox, static_cast<uint8>(eDPG));
	}
}


void FEditorCommonDrawHelper::DrawGridSection(double ViewportGridY, double MaxSize, FVector* A, FVector* B, FVector::FReal* AX, FVector::FReal* BX, int32 Axis, const FSceneView* View, FPrimitiveDrawInterface* PDI, const FVector& GridOrigin)
{
	if (FMath::IsNearlyZero(ViewportGridY))
	{
		// Don't draw zero-size grid
		return;
	}

	const double SizeX = View->UnscaledViewRect.Width();
	const double Zoom = (1.0 / View->ViewMatrices.GetViewToClip().M[0][0]) * 2.0 / SizeX;
	const double Dist = SizeX * Zoom / ViewportGridY;

	// when the grid fades
	constexpr double Tweak = 6.0;
	const int32 Exponent = GEditor->IsGridSizePowerOfTwo() ? 8 : 10;
	const double IncValue = FMath::LogX(Exponent, Dist / (double)(SizeX / Tweak));
	int32 IncScale = 1;

	for (double x = 0; x < IncValue; ++x)
	{
		IncScale *= Exponent;
	}

	if (IncScale == 0)
	{
		// Prevent divide by zero
		return;
	}

	const double GridAxisOffset = GridOrigin[Axis];

	const FMatrix InvViewProjMatrix = View->ViewMatrices.GetClipToWorld();
	int64 FirstLine = FMath::TruncToInt((InvViewProjMatrix.TransformPosition(FVector(-1, -1, 0.5f)).Component(Axis) - GridAxisOffset) / ViewportGridY);
	int64 LastLine = FMath::TruncToInt((InvViewProjMatrix.TransformPosition(FVector(+1, +1, 0.5f)).Component(Axis) - GridAxisOffset) / ViewportGridY);
	if (FirstLine > LastLine)
	{
		Exchange(FirstLine, LastLine);
	}

	// Check if we're in a mode that is not using the view background (uses lighting)
	const FLinearColor Background = View->BackgroundColor;
	bool bIsLitMode = Background.GetLuminance() > 0.5;
	if (View->Family 
		&& View->Family->EngineShowFlags.As<FLightingShowFlags>().Lighting > 0 
		&& View->Family->EngineShowFlags.As<FViewModeShowFlags>().LightingOnlyOverride == 0)
	{
		bIsLitMode = true;
	}

	// Reduce grid density when further away by removing minor lines
	const double Fract = IncValue - FMath::FloorToDouble(IncValue);
	const float MinorLineAlpha = Fract < 0.5 || Zoom < 1.f ? 0.1 : 0;
	constexpr float MajorLineAlpha = 0.25f;

	// Use contrasting color based on lit/unlit mode
	const FLinearColor LineColor = bIsLitMode ? FLinearColor::Black : FLinearColor::White;

	// Draw major and minor grid lines
	const int32 FirstLineClamped = FMath::Max<int32>(FirstLine - 1, -MaxSize / ViewportGridY) / IncScale;
	const int32 LastLineClamped = FMath::Min<int32>(LastLine + 1, +MaxSize / ViewportGridY) / IncScale;
	const int32 MajorLineInterval = FMath::TruncToInt(GEditor->GetGridInterval());
	for (int32 LineIndex = FirstLineClamped; LineIndex <= LastLineClamped; ++LineIndex)
	{
		*AX = FPlatformMath::TruncToDouble(LineIndex * ViewportGridY) * IncScale + GridAxisOffset;
		*BX = FPlatformMath::TruncToDouble(LineIndex * ViewportGridY) * IncScale + GridAxisOffset;

		// Only minor lines fade out with ortho zoom distance
		const bool bIsMajorLine = (MajorLineInterval == 0) || ((LineIndex % MajorLineInterval) == 0);

		FLinearColor Color;

		if (bIsMajorLine)
		{
			Color = FMath::Lerp(FLinearColor::Transparent, LineColor, MajorLineAlpha);
		}
		else
		{
			Color = FMath::Lerp(FLinearColor::Transparent, LineColor, MinorLineAlpha);
		}

		PDI->DrawTranslucentLine(*A, *B, Color, SDPG_World);
	}
}


void FEditorCommonDrawHelper::DrawOriginAxisLine(FVector* A, FVector* B, FVector::FReal* AX, FVector::FReal* BX, int32 Axis, const FSceneView* View, FPrimitiveDrawInterface* PDI, const FLinearColor& Color, const FVector& GridOrigin)
{
	*AX = GridOrigin[Axis];
	*BX = GridOrigin[Axis];

	PDI->DrawLine(*A,*B,Color,SDPG_World);
}


void FEditorCommonDrawHelper::DrawPivot(const FSceneView* View,FPrimitiveDrawInterface* PDI)
{
	const FMatrix CameraToWorld = View->ViewMatrices.GetViewToWorld();

	const FVector PivLoc = GLevelEditorModeTools().SnappedLocation;

	const FVector::FReal ZoomFactor = FMath::Min<FVector::FReal>(View->ViewMatrices.GetViewToClip().M[0][0], View->ViewMatrices.GetViewToClip().M[1][1]);
	const FVector::FReal WidgetRadius = View->ViewMatrices.GetWorldToClip().TransformPosition(PivLoc).W * (PivotSize / ZoomFactor);

	const FVector CamX = CameraToWorld.TransformVector( FVector(1,0,0) );
	const FVector CamY = CameraToWorld.TransformVector( FVector(0,1,0) );


	PDI->DrawLine( PivLoc - (WidgetRadius*CamX), PivLoc + (WidgetRadius*CamX), PivotColor, SDPG_Foreground );
	PDI->DrawLine( PivLoc - (WidgetRadius*CamY), PivLoc + (WidgetRadius*CamY), PivotColor, SDPG_Foreground );
}
