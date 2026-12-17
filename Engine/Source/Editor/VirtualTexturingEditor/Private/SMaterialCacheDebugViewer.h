// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "MaterialCache/MaterialCacheDebug.h"
#include "Styling/SlateBrush.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Views/SListView.h"

#include <atomic>

class FRHIGPUBufferReadback;
class FSpawnTabArgs;
class SDockTab;
class STextBlock;
class UTextureRenderTarget2D;
template<typename OptionType>
class SComboBox;

class SMaterialCacheDebugView : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SMaterialCacheDebugView) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual ~SMaterialCacheDebugView() override;

	void SetTexture(const MaterialCacheDebug::FTextureInfo& InTexture);
	void RefreshTexture(const MaterialCacheDebug::FTextureInfo& InTexture);
	void ClearTexture();

	bool HasTexture() const { return Texture.Id != 0; }
	const MaterialCacheDebug::FTextureInfo& GetTexture() const { return Texture; }

	void SetLayerIndex(int32 InLayerIndex);
	void SetMipOverride(int32 InMipLevel);
	void SetChannelMode(MaterialCacheDebug::EChannelMode InChannelMode);
	void SetDecodeEnabled(bool bInDecode);

	int32 GetLayerIndex() const { return LayerIndex; }
	int32 GetMipOverride() const { return MipOverride; }
	int32 GetEffectiveMipLevel() const;

	MaterialCacheDebug::EChannelMode GetChannelMode() const { return ChannelMode; }
	bool IsDecodeEnabled() const { return bDecode; }

	float GetZoom() const { return Zoom; }
	void SetZoom(float InZoom);
	void ZoomBySteps(float InSteps);
	void FitToView();
	void ResetToOneToOne();

	FIntPoint GetCursorTexel() const { return CursorTexel; }

	struct FCursorProbe
	{
		FIntPoint SourceTexel = FIntPoint(INDEX_NONE, INDEX_NONE);

		MaterialCacheDebug::FTexelResult Result;
	};

	FCursorProbe GetCursorProbe() const;

	MaterialCacheDebug::FViewResult GetLastViewResult() const;

	bool SaveViewToFile(FString& OutPath);

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

	virtual int32 OnPaint(
		const FPaintArgs& Args,
		const FGeometry& AllottedGeometry,
		const FSlateRect& MyCullingRect,
		FSlateWindowElementList& OutDrawElements,
		int32 LayerId,
		const FWidgetStyle& InWidgetStyle,
		bool bParentEnabled
	) const override;

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& KeyEvent) override;
	virtual bool SupportsKeyboardFocus() const override { return true; }
	virtual FCursorReply OnCursorQuery(const FGeometry& MyGeometry, const FPointerEvent& CursorEvent) const override;
	virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override;

private:
	struct FSharedViewResult
	{
		std::atomic<int32> VisibleTileCount { 0 };

		std::atomic<int32> ResidentTileCount { 0 };

		std::atomic<int32> ClippedTileCount { 0 };

		std::atomic<int32> MipLevel { 0 };

		std::atomic<bool>  bValid { false };
	};

	struct FTexelProbeState
	{
		FCriticalSection Mutex;

		TUniquePtr<FRHIGPUBufferReadback> Readback;

		FCursorProbe Pending;

		FCursorProbe Landed;

		std::atomic<bool> bInFlight { false };
	};

	void UpdateRenderTarget(FIntPoint InSizeInPixels);
	void RenderView();
	void ProbeCursorTexel();
	void ResetCursorProbe();
	FVector2D PixelToTexel(FVector2D InPixel) const;
	void ClampView();
	FIntPoint GetTextureSizeInTexels() const;

	MaterialCacheDebug::FTextureInfo Texture;

	int32 LayerIndex  = 0;

	int32 MipOverride = INDEX_NONE;

	MaterialCacheDebug::EChannelMode ChannelMode = MaterialCacheDebug::EChannelMode::RGB;

	bool bDecode = true;

	FVector2D ViewCenterInTexels = FVector2D::ZeroVector;

	float Zoom = 1.0f;

	FIntPoint ViewportSizeInPixels = FIntPoint::ZeroValue;

	FIntPoint CursorTexel = FIntPoint(INDEX_NONE, INDEX_NONE);

	bool bPanning = false;

	bool bFitPending = false;

	TStrongObjectPtr<UTextureRenderTarget2D> RenderTarget;

	FSlateBrush Brush;

	TSharedRef<FSharedViewResult> SharedViewResult = MakeShared<FSharedViewResult>();

	TSharedRef<FTexelProbeState> TexelProbe = MakeShared<FTexelProbeState>();
};

class SMaterialCacheDebugViewer : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMaterialCacheDebugViewer) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual ~SMaterialCacheDebugViewer() override;

	static const FName TabId;

	static void RegisterTabSpawner();
	static void UnregisterTabSpawner();

private:
	struct FTextureItem
	{
		MaterialCacheDebug::FTextureInfo Info;
	};

	using FTextureItemPtr = TSharedPtr<FTextureItem>;

	static TSharedRef<SDockTab> SpawnTab(const FSpawnTabArgs& Args);

	EActiveTimerReturnType Refresh(double InCurrentTime, float InDeltaTime);
	TSharedRef<ITableRow> GenerateTextureRow(FTextureItemPtr Item, const TSharedRef<STableViewBase>& OwnerTable);
	void OnTextureSelectionChanged(FTextureItemPtr Item, ESelectInfo::Type SelectInfo);

	void RebuildLayerOptions();
	void RebuildMipOptions();

	FText GetStatusText() const;
	FText GetCursorText() const;
	FText GetZoomText() const;
	FText GetSelectionSummaryText() const;

	FReply OnSaveClicked();

	TSharedPtr<SMaterialCacheDebugView> View;

	TSharedPtr<SListView<FTextureItemPtr>> TextureListView;

	TArray<FTextureItemPtr> TextureItems;

	TSharedPtr<SComboBox<TSharedPtr<FString>>> LayerComboBox;

	TArray<TSharedPtr<FString>> LayerOptions;

	TSharedPtr<SComboBox<TSharedPtr<FString>>> MipComboBox;

	TArray<TSharedPtr<FString>> MipOptions;

	TSharedPtr<SComboBox<TSharedPtr<FString>>> ChannelComboBox;

	TArray<TSharedPtr<FString>> ChannelOptions;

	uint64 SelectedTextureId = 0;
};
