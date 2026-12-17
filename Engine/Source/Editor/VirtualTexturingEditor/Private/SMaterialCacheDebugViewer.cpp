// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SMaterialCacheDebugViewer.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/Notifications/NotificationManager.h"
#include "ImageUtils.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#include "TextureResource.h"
#include "WorkspaceMenuStructure.h"
#include "WorkspaceMenuStructureModule.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Paths.h"
#include "Styling/AppStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "MaterialCacheDebugViewer"

const FName SMaterialCacheDebugViewer::TabId(TEXT("MaterialCacheDebug"));

static FAutoConsoleCommand CCmdMaterialCacheDebugOpenViewer(
	TEXT("MaterialCache.Debug.OpenViewer"),
	TEXT("Open the material cache debug viewer"),
	FConsoleCommandDelegate::CreateLambda([]
	{
		FGlobalTabmanager::Get()->TryInvokeTab(SMaterialCacheDebugViewer::TabId);
	})
);

namespace MaterialCacheDebugViewer
{
	static constexpr float MinZoom = 1.0f / 4096.0f;
	static constexpr float MaxZoom = 64.0f;
	static constexpr int32 MaxViewportSize = 4096;

	static FString FormatTextureLabel(const MaterialCacheDebug::FTextureInfo& Info)
	{
		if (!Info.bHasBacking)
		{
			return FString::Printf(TEXT("VT%u  (no backing allocation)"), Info.AllocationIndex);
		}

		return FString::Printf(
			TEXT("VT%u  %d x %d  %d mips  %d layers  %d pages"),
			Info.AllocationIndex,
			Info.SizeInTexels.X, Info.SizeInTexels.Y,
			Info.NumMips,
			Info.Layers.Num(),
			Info.ResidentTileCount
		);
	}

	static FString FormatTextureTooltip(const MaterialCacheDebug::FTextureInfo& Info)
	{
		FString Text;

		Text += FString::Printf(TEXT("Source      : %d x %d tiles\n"), Info.SourceSizeInTiles.X, Info.SourceSizeInTiles.Y);
		Text += FString::Printf(TEXT("Allocated   : %d x %d tiles (mip bias %d)\n"), Info.SizeInTiles.X, Info.SizeInTiles.Y, Info.AdaptiveBias);
		Text += FString::Printf(TEXT("Tile        : %d texels (+%d border)\n"), Info.TileSize, Info.TileBorderSize);
		Text += FString::Printf(TEXT("Requested   : level %d\n"), Info.RequestedLevel);
		Text += FString::Printf(TEXT("Space       : %d\n"), Info.SpaceId);
		Text += FString::Printf(TEXT("Pages       : %d resident, %d locked\n"), Info.ResidentTileCount, Info.LockedTileCount);
		Text += FString::Printf(TEXT("Tag         : %s\n"), *Info.TagGuid.ToString(EGuidFormats::DigitsWithHyphens));

		Text += TEXT("Layers      :\n");

		for (int32 LayerIndex = 0; LayerIndex < Info.Layers.Num(); LayerIndex++)
		{
			const MaterialCacheDebug::FLayerInfo& Layer = Info.Layers[LayerIndex];

			Text += FString::Printf(
				TEXT("  %d  %s (%s%s%s)\n"),
				LayerIndex,
				*Layer.Name,
				GPixelFormats[Layer.StorageFormat].Name,
				Layer.bIsSRGB ? TEXT(", sRGB") : TEXT(""),
				Layer.bYCoCg ? TEXT(", YCoCg") : TEXT("")
			);
		}

		return Text;
	}

	static FString FormatTexelValue(const FVector4f& Value)
	{
		return FString::Printf(TEXT("(%.4f, %.4f, %.4f, %.4f)"), Value.X, Value.Y, Value.Z, Value.W);
	}
}

void SMaterialCacheDebugView::Construct(const FArguments& InArgs)
{
}

SMaterialCacheDebugView::~SMaterialCacheDebugView()
{
	RenderTarget.Reset();

	ENQUEUE_RENDER_COMMAND(MaterialCacheDebugReleaseProbe)([Probe = TexelProbe](FRHICommandListImmediate& RHICmdList)
	{
		Probe->Readback.Reset();
	});
}

void SMaterialCacheDebugView::SetTexture(const MaterialCacheDebug::FTextureInfo& InTexture)
{
	const bool bDifferentTexture = InTexture.Id != Texture.Id;

	Texture = InTexture;

	if (bDifferentTexture)
	{
		if (!Texture.Layers.IsValidIndex(LayerIndex))
		{
			LayerIndex = 0;
		}

		if (MipOverride >= Texture.NumMips)
		{
			MipOverride = INDEX_NONE;
		}

		bFitPending = true;
		ResetCursorProbe();
	}
}

void SMaterialCacheDebugView::RefreshTexture(const MaterialCacheDebug::FTextureInfo& InTexture)
{
	if (InTexture.Id != Texture.Id)
	{
		SetTexture(InTexture);
		return;
	}

	Texture = InTexture;

	LayerIndex = FMath::Clamp(LayerIndex, 0, FMath::Max(0, Texture.Layers.Num() - 1));
}

void SMaterialCacheDebugView::ClearTexture()
{
	Texture     = MaterialCacheDebug::FTextureInfo();
	LayerIndex  = 0;
	MipOverride = INDEX_NONE;
	CursorTexel = FIntPoint(INDEX_NONE, INDEX_NONE);

	SharedViewResult->bValid.store(false);

	ResetCursorProbe();
}

void SMaterialCacheDebugView::ResetCursorProbe()
{
	FScopeLock Lock(&TexelProbe->Mutex);
	TexelProbe->Landed = FCursorProbe();
}

SMaterialCacheDebugView::FCursorProbe SMaterialCacheDebugView::GetCursorProbe() const
{
	FScopeLock Lock(&TexelProbe->Mutex);

	return TexelProbe->Landed;
}

void SMaterialCacheDebugView::SetLayerIndex(int32 InLayerIndex)
{
	LayerIndex = FMath::Clamp(InLayerIndex, 0, FMath::Max(0, Texture.Layers.Num() - 1));
}

void SMaterialCacheDebugView::SetMipOverride(int32 InMipLevel)
{
	MipOverride = InMipLevel;
}

void SMaterialCacheDebugView::SetChannelMode(MaterialCacheDebug::EChannelMode InChannelMode)
{
	ChannelMode = InChannelMode;
}

void SMaterialCacheDebugView::SetDecodeEnabled(bool bInDecode)
{
	bDecode = bInDecode;
}

int32 SMaterialCacheDebugView::GetEffectiveMipLevel() const
{
	const int32 NumMips = FMath::Max(1, Texture.NumMips);

	if (MipOverride != INDEX_NONE)
	{
		return FMath::Clamp(MipOverride, 0, NumMips - 1);
	}

	const int32 SourceLevel = FMath::FloorToInt32(FMath::Log2(1.0f / FMath::Max(Zoom, UE_SMALL_NUMBER)));

	return FMath::Clamp(SourceLevel - Texture.AdaptiveBias, 0, NumMips - 1);
}

void SMaterialCacheDebugView::SetZoom(float InZoom)
{
	Zoom = FMath::Clamp(InZoom, MaterialCacheDebugViewer::MinZoom, MaterialCacheDebugViewer::MaxZoom);
}

void SMaterialCacheDebugView::ZoomBySteps(float InSteps)
{
	SetZoom(Zoom * FMath::Pow(2.0f, InSteps * 0.25f));
}

void SMaterialCacheDebugView::FitToView()
{
	const FIntPoint SizeInTexels = GetTextureSizeInTexels();

	if (SizeInTexels.X <= 0 || SizeInTexels.Y <= 0 || ViewportSizeInPixels.X <= 0 || ViewportSizeInPixels.Y <= 0)
	{
		return;
	}

	SetZoom(FMath::Min(
		static_cast<float>(ViewportSizeInPixels.X) / static_cast<float>(SizeInTexels.X),
		static_cast<float>(ViewportSizeInPixels.Y) / static_cast<float>(SizeInTexels.Y)
	));

	ViewCenterInTexels = FVector2D(SizeInTexels) * 0.5;
}

void SMaterialCacheDebugView::ResetToOneToOne()
{
	SetZoom(1.0f);
}

MaterialCacheDebug::FViewResult SMaterialCacheDebugView::GetLastViewResult() const
{
	MaterialCacheDebug::FViewResult Result;
	Result.bValid            = SharedViewResult->bValid.load();
	Result.VisibleTileCount  = SharedViewResult->VisibleTileCount.load();
	Result.ResidentTileCount = SharedViewResult->ResidentTileCount.load();
	Result.ClippedTileCount  = SharedViewResult->ClippedTileCount.load();
	Result.MipLevel          = SharedViewResult->MipLevel.load();

	return Result;
}

FIntPoint SMaterialCacheDebugView::GetTextureSizeInTexels() const
{
	return Texture.SourceSizeInTiles * Texture.TileSize;
}

FVector2D SMaterialCacheDebugView::PixelToTexel(FVector2D InPixel) const
{
	return ViewCenterInTexels + (InPixel - FVector2D(ViewportSizeInPixels) * 0.5) / FMath::Max(Zoom, UE_SMALL_NUMBER);
}

void SMaterialCacheDebugView::ClampView()
{
	const FIntPoint SizeInTexels = GetTextureSizeInTexels();

	ViewCenterInTexels.X = FMath::Clamp(ViewCenterInTexels.X, 0.0, static_cast<double>(FMath::Max(1, SizeInTexels.X)));
	ViewCenterInTexels.Y = FMath::Clamp(ViewCenterInTexels.Y, 0.0, static_cast<double>(FMath::Max(1, SizeInTexels.Y)));
}

void SMaterialCacheDebugView::UpdateRenderTarget(FIntPoint InSizeInPixels)
{
	if (!RenderTarget.IsValid())
	{
		UTextureRenderTarget2D* NewRenderTarget = NewObject<UTextureRenderTarget2D>();
		NewRenderTarget->RenderTargetFormat = RTF_RGBA8_SRGB;
		NewRenderTarget->ClearColor         = FLinearColor::Black;
		NewRenderTarget->AddressX           = TA_Clamp;
		NewRenderTarget->AddressY           = TA_Clamp;
		NewRenderTarget->bAutoGenerateMips  = false;
		NewRenderTarget->InitAutoFormat(InSizeInPixels.X, InSizeInPixels.Y);
		NewRenderTarget->UpdateResourceImmediate(true);

		RenderTarget.Reset(NewRenderTarget);
	}
	else if (RenderTarget->SizeX != static_cast<uint32>(InSizeInPixels.X) || RenderTarget->SizeY != static_cast<uint32>(InSizeInPixels.Y))
	{
		RenderTarget->ResizeTarget(InSizeInPixels.X, InSizeInPixels.Y);
	}

	const FVector2f ImageSize(static_cast<float>(InSizeInPixels.X), static_cast<float>(InSizeInPixels.Y));

	if (Brush.GetResourceObject() != RenderTarget.Get() || Brush.ImageSize != ImageSize)
	{
		Brush.SetResourceObject(RenderTarget.Get());
		Brush.ImageSize = ImageSize;
		Brush.DrawAs    = ESlateBrushDrawType::Image;
		Brush.Tiling    = ESlateBrushTileType::NoTile;
	}
}

void SMaterialCacheDebugView::RenderView()
{
	if (!HasTexture() || !RenderTarget.IsValid() || !Texture.bHasBacking)
	{
		return;
	}

	FTextureRenderTargetResource* Resource = RenderTarget->GameThread_GetRenderTargetResource();
	if (!Resource)
	{
		return;
	}

	const int32 MipLevel = GetEffectiveMipLevel();

	// Source texels covered by a single texel of the surveyed mip
	const float SourceScale = static_cast<float>(1 << (MipLevel + Texture.AdaptiveBias));

	MaterialCacheDebug::FViewRequest Request;
	Request.TextureId      = Texture.Id;
	Request.LayerIndex     = LayerIndex;
	Request.MipLevel       = MipLevel;
	Request.TexelsPerPixel = 1.0f / FMath::Max(Zoom * SourceScale, UE_SMALL_NUMBER);
	Request.ChannelMode    = ChannelMode;
	Request.bDecode        = bDecode;

	const FVector2D OriginInTexels = ViewCenterInTexels / SourceScale - FVector2D(ViewportSizeInPixels) * 0.5 * Request.TexelsPerPixel;
	Request.ViewOriginInTexels = FVector2f(static_cast<float>(OriginInTexels.X), static_cast<float>(OriginInTexels.Y));

	TSharedRef<FSharedViewResult> Result = SharedViewResult;

	ENQUEUE_RENDER_COMMAND(MaterialCacheDebugRenderView)([Resource, Request, Result](FRHICommandListImmediate& RHICmdList)
	{
		FRHITexture* OutputTexture = Resource->GetRenderTargetTexture();
		if (!OutputTexture)
		{
			return;
		}

		FRDGBuilder GraphBuilder(RHICmdList);

		FRDGTextureRef Output = RegisterExternalTexture(GraphBuilder, OutputTexture, TEXT("MaterialCacheDebugView"));

		const MaterialCacheDebug::FViewResult ViewResult = MaterialCacheDebug::RenderView(GraphBuilder, Request, Output);

		GraphBuilder.Execute();

		Result->VisibleTileCount.store(ViewResult.VisibleTileCount);
		Result->ResidentTileCount.store(ViewResult.ResidentTileCount);
		Result->ClippedTileCount.store(ViewResult.ClippedTileCount);
		Result->MipLevel.store(ViewResult.MipLevel);
		Result->bValid.store(ViewResult.bValid);
	});
}

bool SMaterialCacheDebugView::SaveViewToFile(FString& OutPath)
{
	if (!RenderTarget.IsValid() || !HasTexture())
	{
		return false;
	}

	FTextureRenderTargetResource* Resource = RenderTarget->GameThread_GetRenderTargetResource();
	if (!Resource)
	{
		return false;
	}

	const FIntPoint SizeInPixels(static_cast<int32>(RenderTarget->SizeX), static_cast<int32>(RenderTarget->SizeY));

	TArray<FColor> Pixels;
	if (!Resource->ReadPixels(Pixels) || Pixels.Num() < SizeInPixels.X * SizeInPixels.Y)
	{
		return false;
	}

	// The survey never writes alpha
	for (FColor& Pixel : Pixels)
	{
		Pixel.A = 255;
	}

	const FString Directory = FPaths::ProjectSavedDir() / TEXT("MaterialCacheDebug");
	IFileManager::Get().MakeDirectory(*Directory, true);

	OutPath = Directory / FString::Printf(
		TEXT("VT%u_Layer%d_Mip%d_%s.png"),
		Texture.AllocationIndex,
		LayerIndex,
		GetEffectiveMipLevel(),
		*FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S"))
	);

	return FImageUtils::SaveImageByExtension(*OutPath, FImageView(Pixels.GetData(), SizeInPixels.X, SizeInPixels.Y));
}

void SMaterialCacheDebugView::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	const FVector2f LocalSize = AllottedGeometry.GetLocalSize();

	const FIntPoint SizeInPixels(
		FMath::Clamp(FMath::CeilToInt(LocalSize.X * AllottedGeometry.Scale), 0, MaterialCacheDebugViewer::MaxViewportSize),
		FMath::Clamp(FMath::CeilToInt(LocalSize.Y * AllottedGeometry.Scale), 0, MaterialCacheDebugViewer::MaxViewportSize)
	);

	if (SizeInPixels.X <= 0 || SizeInPixels.Y <= 0)
	{
		return;
	}

	ViewportSizeInPixels = SizeInPixels;
	UpdateRenderTarget(SizeInPixels);

	// The initial fit needs a known viewport
	if (bFitPending)
	{
		bFitPending = false;
		FitToView();
	}

	ClampView();
	RenderView();
	ProbeCursorTexel();
}

void SMaterialCacheDebugView::ProbeCursorTexel()
{
	TSharedRef<FTexelProbeState> Probe = TexelProbe;

	if (Probe->bInFlight.load())
	{
		ENQUEUE_RENDER_COMMAND(MaterialCacheDebugCollectProbe)([Probe](FRHICommandListImmediate& RHICmdList)
		{
			if (!Probe->Readback || !Probe->Readback->IsReady())
			{
				return;
			}

			MaterialCacheDebug::ResolveTexel(Probe->Readback.Get(), Probe->Pending.Result);

			{
				FScopeLock Lock(&Probe->Mutex);
				Probe->Landed = Probe->Pending;
			}

			Probe->bInFlight.store(false);
		});

		return;
	}

	if (!HasTexture() || !Texture.bHasBacking || CursorTexel.X == INDEX_NONE)
	{
		return;
	}

	const int32 MipLevel = GetEffectiveMipLevel();

	// Source texels covered by a single texel of the surveyed mip
	const int32 SourceShift = MipLevel + Texture.AdaptiveBias;

	MaterialCacheDebug::FTexelRequest Request;
	Request.TextureId = Texture.Id;
	Request.MipLevel  = MipLevel;
	Request.Texel     = FIntPoint(CursorTexel.X >> SourceShift, CursorTexel.Y >> SourceShift);

	const FIntPoint SourceTexel = CursorTexel;

	Probe->bInFlight.store(true);

	ENQUEUE_RENDER_COMMAND(MaterialCacheDebugIssueProbe)([Probe, Request, SourceTexel](FRHICommandListImmediate& RHICmdList)
	{
		if (!Probe->Readback)
		{
			Probe->Readback = MakeUnique<FRHIGPUBufferReadback>(TEXT("MaterialCacheDebug.Probe"));
		}

		FRDGBuilder GraphBuilder(RHICmdList);

		Probe->Pending.SourceTexel = SourceTexel;
		Probe->Pending.Result      = MaterialCacheDebug::ReadTexel(GraphBuilder, Request, Probe->Readback.Get());

		GraphBuilder.Execute();

		// Nothing was enqueued for an invalid probe, publish it as is
		if (!Probe->Pending.Result.bValid)
		{
			{
				FScopeLock Lock(&Probe->Mutex);
				Probe->Landed = Probe->Pending;
			}

			Probe->bInFlight.store(false);
		}
	});
}

int32 SMaterialCacheDebugView::OnPaint(
	const FPaintArgs& Args,
	const FGeometry& AllottedGeometry,
	const FSlateRect& MyCullingRect,
	FSlateWindowElementList& OutDrawElements,
	int32 LayerId,
	const FWidgetStyle& InWidgetStyle,
	bool bParentEnabled
) const
{
	if (HasTexture() && Texture.bHasBacking && Brush.GetResourceObject())
	{
		FSlateDrawElement::MakeBox(
			OutDrawElements,
			LayerId,
			AllottedGeometry.ToPaintGeometry(),
			&Brush,
			ESlateDrawEffect::None,
			FLinearColor::White
		);
	}
	else
	{
		const FText Message = HasTexture()
			? LOCTEXT("NoBacking", "The selected virtual texture has no backing allocation")
			: LOCTEXT("NoTexture", "Select a virtual texture");

		FSlateDrawElement::MakeText(
			OutDrawElements,
			LayerId,
			AllottedGeometry.ToPaintGeometry(FVector2f(AllottedGeometry.GetLocalSize().X, 20.0f), FSlateLayoutTransform(FVector2f(8.0f, 8.0f))),
			Message,
			FAppStyle::GetFontStyle("NormalFont"),
			ESlateDrawEffect::None,
			FLinearColor(0.6f, 0.6f, 0.6f, 1.0f)
		);
	}

	return LayerId + 1;
}

FReply SMaterialCacheDebugView::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const bool bPanButton =
		MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton ||
		MouseEvent.GetEffectingButton() == EKeys::MiddleMouseButton;

	if (bPanButton)
	{
		bPanning = true;

		return FReply::Handled()
			.CaptureMouse(SharedThis(this))
			.SetUserFocus(SharedThis(this), EFocusCause::Mouse);
	}

	return FReply::Unhandled();
}

FReply SMaterialCacheDebugView::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (bPanning)
	{
		bPanning = false;
		return FReply::Handled().ReleaseMouseCapture();
	}

	return FReply::Unhandled();
}

FReply SMaterialCacheDebugView::OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const FVector2f LocalPosition = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
	const FVector2D PixelPosition = FVector2D(LocalPosition) * MyGeometry.Scale;

	const FVector2D Texel        = PixelToTexel(PixelPosition);
	const FIntPoint SizeInTexels = GetTextureSizeInTexels();

	CursorTexel = (Texel.X >= 0.0 && Texel.Y >= 0.0 && Texel.X < SizeInTexels.X && Texel.Y < SizeInTexels.Y)
		? FIntPoint(FMath::FloorToInt32(Texel.X), FMath::FloorToInt32(Texel.Y))
		: FIntPoint(INDEX_NONE, INDEX_NONE);

	if (bPanning && HasMouseCapture())
	{
		const FVector2D Delta = FVector2D(MouseEvent.GetCursorDelta()) * MyGeometry.Scale;

		ViewCenterInTexels -= Delta / FMath::Max(Zoom, UE_SMALL_NUMBER);

		ClampView();

		return FReply::Handled();
	}

	return FReply::Unhandled();
}

FReply SMaterialCacheDebugView::OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const FVector2f LocalPosition = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
	const FVector2D PixelPosition = FVector2D(LocalPosition) * MyGeometry.Scale;

	const FVector2D AnchorTexel = PixelToTexel(PixelPosition);

	ZoomBySteps(MouseEvent.GetWheelDelta());

	ViewCenterInTexels = AnchorTexel - (PixelPosition - FVector2D(ViewportSizeInPixels) * 0.5) / FMath::Max(Zoom, UE_SMALL_NUMBER);

	ClampView();

	return FReply::Handled();
}

FReply SMaterialCacheDebugView::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& KeyEvent)
{
	const FKey Key = KeyEvent.GetKey();

	if (Key == EKeys::Add || Key == EKeys::Equals)
	{
		ZoomBySteps(1.0f);
		return FReply::Handled();
	}

	if (Key == EKeys::Subtract || Key == EKeys::Hyphen)
	{
		ZoomBySteps(-1.0f);
		return FReply::Handled();
	}

	if (Key == EKeys::F)
	{
		FitToView();
		return FReply::Handled();
	}

	if (Key == EKeys::One)
	{
		ResetToOneToOne();
		return FReply::Handled();
	}

	return FReply::Unhandled();
}

FCursorReply SMaterialCacheDebugView::OnCursorQuery(const FGeometry& MyGeometry, const FPointerEvent& CursorEvent) const
{
	return FCursorReply::Cursor(bPanning ? EMouseCursor::GrabHandClosed : EMouseCursor::Crosshairs);
}

FVector2D SMaterialCacheDebugView::ComputeDesiredSize(float LayoutScaleMultiplier) const
{
	return FVector2D(512.0, 512.0);
}

void SMaterialCacheDebugViewer::RegisterTabSpawner()
{
	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(TabId, FOnSpawnTab::CreateStatic(&SMaterialCacheDebugViewer::SpawnTab))
		.SetDisplayName(LOCTEXT("TabTitle", "Material Cache Debug"))
		.SetTooltipText(LOCTEXT("TabTooltip", "Survey the virtual textures owned by the material cache allocator"))
		.SetGroup(WorkspaceMenu::GetMenuStructure().GetDeveloperToolsDebugCategory());
}

void SMaterialCacheDebugViewer::UnregisterTabSpawner()
{
	FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(TabId);
}

TSharedRef<SDockTab> SMaterialCacheDebugViewer::SpawnTab(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab)
		.TabRole(ETabRole::NomadTab)
		[
			SNew(SMaterialCacheDebugViewer)
		];
}

void SMaterialCacheDebugViewer::Construct(const FArguments& InArgs)
{
	MaterialCacheDebug::AddStateRef();

	ChannelOptions.Add(MakeShared<FString>(TEXT("RGB")));
	ChannelOptions.Add(MakeShared<FString>(TEXT("R")));
	ChannelOptions.Add(MakeShared<FString>(TEXT("G")));
	ChannelOptions.Add(MakeShared<FString>(TEXT("B")));
	ChannelOptions.Add(MakeShared<FString>(TEXT("A")));

	View = SNew(SMaterialCacheDebugView);

	ChildSlot
	[
		SNew(SVerticalBox)

		// Toolbar
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(4.0f)
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(STextBlock).Text(LOCTEXT("LayerLabel", "Layer"))
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SAssignNew(LayerComboBox, SComboBox<TSharedPtr<FString>>)
					.OptionsSource(&LayerOptions)
					.OnGenerateWidget_Lambda([](TSharedPtr<FString> Item)
					{
						return SNew(STextBlock).Text(FText::FromString(*Item));
					})
					.OnSelectionChanged_Lambda([this](TSharedPtr<FString> NewValue, ESelectInfo::Type)
					{
						const int32 Index = LayerOptions.IndexOfByKey(NewValue);
						if (Index != INDEX_NONE)
						{
							View->SetLayerIndex(Index);
						}
					})
					[
						SNew(STextBlock)
						.Text_Lambda([this]
						{
							const MaterialCacheDebug::FTextureInfo& Info = View->GetTexture();
							return Info.Layers.IsValidIndex(View->GetLayerIndex())
								? FText::FromString(Info.Layers[View->GetLayerIndex()].Name)
								: LOCTEXT("NoLayer", "None");
						})
					]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(STextBlock).Text(LOCTEXT("MipLabel", "Mip"))
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SAssignNew(MipComboBox, SComboBox<TSharedPtr<FString>>)
					.OptionsSource(&MipOptions)
					.OnGenerateWidget_Lambda([](TSharedPtr<FString> Item)
					{
						return SNew(STextBlock).Text(FText::FromString(*Item));
					})
					.OnSelectionChanged_Lambda([this](TSharedPtr<FString> NewValue, ESelectInfo::Type)
					{
						const int32 Index = MipOptions.IndexOfByKey(NewValue);
						if (Index != INDEX_NONE)
						{
							// The first option surveys whichever mip matches the current zoom
							View->SetMipOverride(Index == 0 ? INDEX_NONE : Index - 1);
						}
					})
					[
						SNew(STextBlock)
						.Text_Lambda([this]
						{
							return View->GetMipOverride() == INDEX_NONE
								? FText::Format(LOCTEXT("MipAutoFormat", "Auto ({0})"), FText::AsNumber(View->GetEffectiveMipLevel()))
								: FText::AsNumber(View->GetMipOverride());
						})
					]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(STextBlock).Text(LOCTEXT("ChannelLabel", "Channels"))
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SAssignNew(ChannelComboBox, SComboBox<TSharedPtr<FString>>)
					.OptionsSource(&ChannelOptions)
					.InitiallySelectedItem(ChannelOptions[0])
					.OnGenerateWidget_Lambda([](TSharedPtr<FString> Item)
					{
						return SNew(STextBlock).Text(FText::FromString(*Item));
					})
					.OnSelectionChanged_Lambda([this](TSharedPtr<FString> NewValue, ESelectInfo::Type)
					{
						const int32 Index = ChannelOptions.IndexOfByKey(NewValue);
						if (Index != INDEX_NONE)
						{
							View->SetChannelMode(static_cast<MaterialCacheDebug::EChannelMode>(Index));
						}
					})
					[
						SNew(STextBlock)
						.Text_Lambda([this]
						{
							return FText::FromString(*ChannelOptions[static_cast<int32>(View->GetChannelMode())]);
						})
					]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([this]
					{
						return View->IsDecodeEnabled() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
					})
					.OnCheckStateChanged_Lambda([this](ECheckBoxState NewState)
					{
						View->SetDecodeEnabled(NewState == ECheckBoxState::Checked);
					})
					.ToolTipText(LOCTEXT("DecodeTooltip", "Unpack the stored layer contents, e.g. YCoCg base color, otherwise the raw storage is shown"))
					[
						SNew(STextBlock).Text(LOCTEXT("DecodeLabel", "Decode"))
					]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("FitLabel", "Fit"))
					.ToolTipText(LOCTEXT("FitTooltip", "Fit the whole texture in the view (F)"))
					.OnClicked_Lambda([this]
					{
						View->FitToView();
						return FReply::Handled();
					})
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("OneToOneLabel", "1:1"))
					.ToolTipText(LOCTEXT("OneToOneTooltip", "One output pixel per texel (1)"))
					.OnClicked_Lambda([this]
					{
						View->ResetToOneToOne();
						return FReply::Handled();
					})
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(STextBlock).Text(this, &SMaterialCacheDebugViewer::GetZoomText)
				]

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				[
					SNullWidget::NullWidget
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SButton)
					.Text(LOCTEXT("SaveLabel", "Save View"))
					.ToolTipText(LOCTEXT("SaveTooltip", "Write the current view out as a png under Saved/MaterialCacheDebug"))
					.OnClicked(this, &SMaterialCacheDebugViewer::OnSaveClicked)
				]
			]
		]

		// Texture list and view
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SNew(SSplitter)
			.Orientation(Orient_Horizontal)

			+ SSplitter::Slot()
			.Value(0.28f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
				[
					SNew(SVerticalBox)

					+ SVerticalBox::Slot()
					.AutoHeight()
					.Padding(4.0f)
					[
						SNew(STextBlock).Text(this, &SMaterialCacheDebugViewer::GetSelectionSummaryText)
					]

					+ SVerticalBox::Slot()
					.FillHeight(1.0f)
					[
						SAssignNew(TextureListView, SListView<FTextureItemPtr>)
						.ListItemsSource(&TextureItems)
						.SelectionMode(ESelectionMode::Single)
						.OnGenerateRow(this, &SMaterialCacheDebugViewer::GenerateTextureRow)
						.OnSelectionChanged(this, &SMaterialCacheDebugViewer::OnTextureSelectionChanged)
					]
				]
			]

			+ SSplitter::Slot()
			.Value(0.72f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
				.Padding(0.0f)
				[
					View.ToSharedRef()
				]
			]
		]

		// Status
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(4.0f)
			[
				SNew(STextBlock).Text(this, &SMaterialCacheDebugViewer::GetStatusText)
			]
		]

		// Cursor texel contents
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(4.0f)
			[
				SNew(STextBlock)
				.Font(FAppStyle::GetFontStyle("MonospacedText"))
				.Text(this, &SMaterialCacheDebugViewer::GetCursorText)
			]
		]
	];

	RegisterActiveTimer(0.25f, FWidgetActiveTimerDelegate::CreateSP(this, &SMaterialCacheDebugViewer::Refresh));
}

SMaterialCacheDebugViewer::~SMaterialCacheDebugViewer()
{
	MaterialCacheDebug::ReleaseStateRef();
}

EActiveTimerReturnType SMaterialCacheDebugViewer::Refresh(double InCurrentTime, float InDeltaTime)
{
	TArray<MaterialCacheDebug::FTextureInfo> Textures;
	MaterialCacheDebug::GetTextures(Textures);

	// Allocation slots are recycled, keep the list order stable
	Textures.Sort([](const MaterialCacheDebug::FTextureInfo& Lhs, const MaterialCacheDebug::FTextureInfo& Rhs)
	{
		return Lhs.Id < Rhs.Id;
	});

	// Reuse the existing items so the list keeps its selection
	TMap<uint64, FTextureItemPtr> ExistingItems;
	for (const FTextureItemPtr& Item : TextureItems)
	{
		ExistingItems.Add(Item->Info.Id, Item);
	}

	bool bListChanged = Textures.Num() != TextureItems.Num();

	TArray<FTextureItemPtr> NewItems;
	NewItems.Reserve(Textures.Num());

	for (const MaterialCacheDebug::FTextureInfo& Info : Textures)
	{
		FTextureItemPtr* Found = ExistingItems.Find(Info.Id);

		FTextureItemPtr Item = Found ? *Found : MakeShared<FTextureItem>();
		Item->Info = Info;

		bListChanged |= !Found;

		NewItems.Add(Item);
	}

	TextureItems = MoveTemp(NewItems);

	if (bListChanged)
	{
		TextureListView->RequestListRefresh();
	}

	// Track the selection across refreshes, allocations may come and go at any time
	FTextureItemPtr SelectedItem;
	for (const FTextureItemPtr& Item : TextureItems)
	{
		if (Item->Info.Id == SelectedTextureId)
		{
			SelectedItem = Item;
			break;
		}
	}

	if (SelectedItem)
	{
		// The tag layout can change under us, keep the layer options in sync
		const bool bLayerCountChanged = LayerOptions.Num() != SelectedItem->Info.Layers.Num();
		View->RefreshTexture(SelectedItem->Info);

		if (bLayerCountChanged)
		{
			RebuildLayerOptions();
			RebuildMipOptions();
		}

		if (TextureListView->GetNumItemsSelected() == 0)
		{
			TextureListView->SetSelection(SelectedItem, ESelectInfo::Direct);
		}
	}
	else if (SelectedTextureId != 0)
	{
		SelectedTextureId = 0;

		View->ClearTexture();

		RebuildLayerOptions();
		RebuildMipOptions();
	}
	else if (TextureItems.Num() > 0)
	{
		TextureListView->SetSelection(TextureItems[0], ESelectInfo::Direct);
	}

	return EActiveTimerReturnType::Continue;
}

TSharedRef<ITableRow> SMaterialCacheDebugViewer::GenerateTextureRow(FTextureItemPtr Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	return SNew(STableRow<FTextureItemPtr>, OwnerTable)
		[
			SNew(STextBlock)
			.Margin(FMargin(4.0f, 2.0f))
			.Text_Lambda([Item]
			{
				return FText::FromString(MaterialCacheDebugViewer::FormatTextureLabel(Item->Info));
			})
			.ToolTipText_Lambda([Item]
			{
				return FText::FromString(MaterialCacheDebugViewer::FormatTextureTooltip(Item->Info));
			})
		];
}

void SMaterialCacheDebugViewer::OnTextureSelectionChanged(FTextureItemPtr Item, ESelectInfo::Type SelectInfo)
{
	if (!Item)
	{
		return;
	}

	SelectedTextureId = Item->Info.Id;

	View->SetTexture(Item->Info);

	RebuildLayerOptions();
	RebuildMipOptions();
}

void SMaterialCacheDebugViewer::RebuildLayerOptions()
{
	const MaterialCacheDebug::FTextureInfo& Info = View->GetTexture();

	LayerOptions.Reset(Info.Layers.Num());

	for (int32 LayerIndex = 0; LayerIndex < Info.Layers.Num(); LayerIndex++)
	{
		LayerOptions.Add(MakeShared<FString>(FString::Printf(TEXT("%d  %s"), LayerIndex, *Info.Layers[LayerIndex].Name)));
	}

	if (LayerComboBox)
	{
		LayerComboBox->RefreshOptions();

		if (LayerOptions.IsValidIndex(View->GetLayerIndex()))
		{
			LayerComboBox->SetSelectedItem(LayerOptions[View->GetLayerIndex()]);
		}
		else
		{
			LayerComboBox->ClearSelection();
		}
	}
}

void SMaterialCacheDebugViewer::RebuildMipOptions()
{
	const MaterialCacheDebug::FTextureInfo& Info = View->GetTexture();

	MipOptions.Reset(Info.NumMips + 1);
	MipOptions.Add(MakeShared<FString>(TEXT("Auto")));

	for (int32 MipLevel = 0; MipLevel < Info.NumMips; MipLevel++)
	{
		const FIntPoint SizeInTexels(
			FMath::Max(1, Info.SizeInTexels.X >> MipLevel),
			FMath::Max(1, Info.SizeInTexels.Y >> MipLevel)
		);

		MipOptions.Add(MakeShared<FString>(FString::Printf(TEXT("%d  (%d x %d)"), MipLevel, SizeInTexels.X, SizeInTexels.Y)));
	}

	if (MipComboBox)
	{
		MipComboBox->RefreshOptions();

		const int32 MipOverride = View->GetMipOverride();
		MipComboBox->SetSelectedItem(MipOptions[MipOverride == INDEX_NONE ? 0 : MipOverride + 1]);
	}
}

FText SMaterialCacheDebugViewer::GetZoomText() const
{
	return FText::FromString(FString::Printf(TEXT("%.0f%%"), View->GetZoom() * 100.0f));
}

FText SMaterialCacheDebugViewer::GetCursorText() const
{
	if (!View->HasTexture() || View->GetCursorTexel().X == INDEX_NONE)
	{
		return LOCTEXT("CursorNoTexel", "Hover the view to inspect a texel");
	}

	const SMaterialCacheDebugView::FCursorProbe Probe = View->GetCursorProbe();
	if (Probe.SourceTexel.X == INDEX_NONE)
	{
		return LOCTEXT("CursorProbePending", "Probing...");
	}

	if (!Probe.Result.bValid)
	{
		return FText::FromString(FString::Printf(TEXT("Texel %d, %d  |  outside the current backing allocation"), Probe.SourceTexel.X, Probe.SourceTexel.Y));
	}

	const MaterialCacheDebug::FTextureInfo& Info = View->GetTexture();

	FString Text = FString::Printf(
		TEXT("Texel %d, %d  |  mip %d  tile %d, %d  texel %d, %d"),
		Probe.SourceTexel.X, Probe.SourceTexel.Y,
		Probe.Result.MipLevel,
		Probe.Result.Tile.X, Probe.Result.Tile.Y,
		Probe.Result.TexelInTile.X, Probe.Result.TexelInTile.Y
	);

	for (int32 LayerIndex = 0; LayerIndex < Probe.Result.Layers.Num(); LayerIndex++)
	{
		const MaterialCacheDebug::FTexelLayerValue& Value = Probe.Result.Layers[LayerIndex];
		const FString                               Name  = Info.Layers.IsValidIndex(LayerIndex) ? Info.Layers[LayerIndex].Name : TEXT("Unknown");

		if (!Value.bResident)
		{
			Text += FString::Printf(TEXT("\n%d  %-16s  not resident"), LayerIndex, *Name);
			continue;
		}

		Text += FString::Printf(
			TEXT("\n%d  %-16s  page %3d, %3d  raw %s  decoded %s"),
			LayerIndex,
			*Name,
			Value.PhysicalPage.X, Value.PhysicalPage.Y,
			*MaterialCacheDebugViewer::FormatTexelValue(Value.Raw),
			*MaterialCacheDebugViewer::FormatTexelValue(Value.Decoded)
		);
	}

	return FText::FromString(Text);
}

FText SMaterialCacheDebugViewer::GetSelectionSummaryText() const
{
	return FText::Format(
		LOCTEXT("SummaryFormat", "{0} virtual texture(s)"),
		FText::AsNumber(TextureItems.Num())
	);
}

FText SMaterialCacheDebugViewer::GetStatusText() const
{
	if (!View->HasTexture())
	{
		return LOCTEXT("StatusNoSelection", "No virtual texture selected");
	}

	const MaterialCacheDebug::FTextureInfo& Info   = View->GetTexture();
	const MaterialCacheDebug::FViewResult   Result = View->GetLastViewResult();

	FString Text = FString::Printf(
		TEXT("Mip %d of %d (source level %d)  |  %d of %d visible pages resident  |  %d pages held (%d locked)"),
		Result.MipLevel,
		Info.NumMips,
		Result.MipLevel + Info.AdaptiveBias,
		Result.ResidentTileCount,
		Result.VisibleTileCount,
		Info.ResidentTileCount,
		Info.LockedTileCount
	);

	const FIntPoint CursorTexel = View->GetCursorTexel();
	if (CursorTexel.X != INDEX_NONE)
	{
		Text += FString::Printf(TEXT("  |  Texel %d, %d"), CursorTexel.X, CursorTexel.Y);
	}

	if (Result.ClippedTileCount > 0)
	{
		Text += FString::Printf(TEXT("  |  %d tiles beyond the survey window (r.MaterialCache.Debug.MaxSurveyTiles)"), Result.ClippedTileCount);
	}

	return FText::FromString(Text);
}

FReply SMaterialCacheDebugViewer::OnSaveClicked()
{
	FString Path;
	if (!View->SaveViewToFile(Path))
	{
		FNotificationInfo Info(LOCTEXT("SaveFailed", "Failed to write the material cache view"));
		Info.ExpireDuration = 5.0f;
		FSlateNotificationManager::Get().AddNotification(Info);

		return FReply::Handled();
	}

	FNotificationInfo Info(FText::Format(LOCTEXT("SaveSucceeded", "Wrote {0}"), FText::FromString(FPaths::GetCleanFilename(Path))));
	Info.ExpireDuration = 5.0f;
	Info.HyperlinkText  = LOCTEXT("SaveOpenFolder", "Open folder");
	Info.Hyperlink      = FSimpleDelegate::CreateLambda([Path]
	{
		FPlatformProcess::ExploreFolder(*FPaths::ConvertRelativePathToFull(FPaths::GetPath(Path)));
	});

	FSlateNotificationManager::Get().AddNotification(Info);

	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
