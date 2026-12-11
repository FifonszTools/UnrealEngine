// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraRenderTargetSimCacheVisualizer.h"

#include "DataInterface/NDIRenderTargetSimCacheData.h"

#include "Engine/Canvas.h"
#include "Engine/Texture2D.h"
#include "UObject/StrongObjectPtr.h"
#include "Slate/SceneViewport.h"
#include "ViewModels/NiagaraSimCacheViewModel.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Input/STextComboBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/Text/STextBlock.h"
#include "CanvasItem.h"
#include "DetailLayoutBuilder.h"
#include "EditorViewportClient.h"
#include "SCommonEditorViewportToolbarBase.h"
#include "SEnumCombo.h"
#include "SEditorViewport.h"
#include "TextureResource.h"
#include "RenderCooker/TextureBuildData.h"

#define LOCTEXT_NAMESPACE "NiagaraRenderTargetSimCacheVisualizer"

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

namespace NDIRenderTargetSimCacheVisualizer
{
static constexpr int32 NumHistogramBins = 128;
static const FLinearColor ChannelColors[4] = { FLinearColor(1.0f, 0.2f, 0.2f), FLinearColor(0.2f, 1.0f, 0.2f), FLinearColor(0.3f, 0.5f, 1.0f), FLinearColor(0.8f, 0.8f, 0.8f) };
static const TCHAR* ChannelNames[4] = { TEXT("R"), TEXT("G"), TEXT("B"), TEXT("A") };

// Decodes the selected frame / attribute, applies the channel mask and range, and owns the texture the viewport draws.
class FDisplayModel
{
public:
	FDisplayModel(TSharedPtr<FNiagaraSimCacheViewModel> InViewModel, const UNDIRenderTargetSimCacheData* InCacheData)
		: ViewModel(InViewModel)
		, CacheData(InCacheData)
	{
		bNormalize = CacheData->Attributes.Num() > 0;
		bFlipVertical = CacheData->Attributes.Num() > 0;
		Rebuild();
	}

	void Rebuild()
	{
		DecodeSource();
		BuildDisplay();
	}

	void BuildDisplay()
	{
		const TArray<int32, TInlineAllocator<4>> Channels = GetEnabledChannels();

		NumNonFinite = 0;
		RangeMin = 0.0f;
		RangeMax = 1.0f;
		if (bNormalize && Channels.Num() > 0 && SourcePixels.Num() > 0)
		{
			RangeMin = UE_MAX_FLT;
			RangeMax = -UE_MAX_FLT;
			for (const FLinearColor& Pixel : SourcePixels)
			{
				for (int32 Channel : Channels)
				{
					const float Value = Pixel.Component(Channel);
					if (FMath::IsFinite(Value))
					{
						RangeMin = FMath::Min(RangeMin, Value);
						RangeMax = FMath::Max(RangeMax, Value);
					}
				}
			}
			if (RangeMin > RangeMax)
			{
				RangeMin = 0.0f;
				RangeMax = 1.0f;
			}
		}

		const float RangeScale = RangeMax > RangeMin ? 1.0f / (RangeMax - RangeMin) : 0.0f;
		auto Normalize = [&](float Value) { return (Value - RangeMin) * RangeScale; };

		for (int32 Channel = 0; Channel < 4; ++Channel)
		{
			Histogram[Channel].Reset();
		}
		for (int32 Channel : Channels)
		{
			Histogram[Channel].SetNumZeroed(NumHistogramBins);
		}

		DisplayPixels.SetNumUninitialized(SourcePixels.Num());
		for (int32 i = 0; i < SourcePixels.Num(); ++i)
		{
			const FLinearColor& Source = SourcePixels[i];
			bool bNonFinite = false;
			for (int32 Channel : Channels)
			{
				const float Value = Source.Component(Channel);
				if (!FMath::IsFinite(Value))
				{
					bNonFinite = true;
					continue;
				}
				const int32 Bin = FMath::Min(int32(FMath::Clamp(Normalize(Value), 0.0f, 1.0f) * float(NumHistogramBins)), NumHistogramBins - 1);
				++Histogram[Channel][Bin];
			}

			FLinearColor& Display = DisplayPixels[i];
			if (bNonFinite)
			{
				++NumNonFinite;
				Display = FLinearColor(1.0f, 0.0f, 1.0f, 1.0f);
			}
			else if (Channels.Num() == 1)
			{
				const float Value = Normalize(Source.Component(Channels[0]));
				Display = FLinearColor(Value, Value, Value, 1.0f);
			}
			else
			{
				Display = FLinearColor::Black;
				for (int32 Channel : Channels)
				{
					if (Channel < 3)
					{
						Display.Component(Channel) = Normalize(Source.Component(Channel));
					}
				}
			}
		}

		UpdateTexture();
	}

	TArray<int32, TInlineAllocator<4>> GetEnabledChannels() const
	{
		TArray<int32, TInlineAllocator<4>> Channels;
		for (int32 Channel = 0; Channel < NumSourceChannels; ++Channel)
		{
			if (bChannelEnabled[Channel])
			{
				Channels.Add(Channel);
			}
		}
		return Channels;
	}

	UTexture2D* GetTexture() const { return Texture.Get(); }
	FVector2D GetTextureSize() const { return Texture ? FVector2D(Texture->GetSizeX(), Texture->GetSizeY()) : FVector2D(1.0f); }

	TSharedPtr<FNiagaraSimCacheViewModel>					ViewModel;
	TStrongObjectPtr<const UNDIRenderTargetSimCacheData>	CacheData;

	int32	SelectedAttribute = 0;
	bool	bChannelEnabled[4] = { true, true, true, false };
	bool	bNormalize = false;
	bool	bFlipVertical = false;

	int32	NumSourceChannels = 0;
	bool	bCanDecode = true;
	float	RangeMin = 0.0f;
	float	RangeMax = 1.0f;
	int32	NumNonFinite = 0;
	TArray<int32> Histogram[4];

	FSimpleMulticastDelegate OnDisplayChanged;

private:
	void DecodeSource()
	{
		SourcePixels.Reset();
		SourceSize = FIntPoint(1, 1);
		NumSourceChannels = 0;
		bCanDecode = true;

		const int32 FrameIndex = ViewModel->GetFrameIndex();
		if (!CacheData->HasPixelData(FrameIndex))
		{
			return;
		}

		const FIntVector TextureSize = CacheData->GetTextureSize(FrameIndex);
		const EPixelFormat TextureFormat = CacheData->GetTextureFormat(FrameIndex);
		bCanDecode = UNDIRenderTargetSimCacheData::CanDecodePixelFormat(TextureFormat);
		if (!bCanDecode)
		{
			return;
		}

		TArray<FLinearColor> SliceColors;
		if (CacheData->Attributes.IsValidIndex(SelectedAttribute))
		{
			const FNDIRenderTargetSimCacheAttribute& Attribute = CacheData->Attributes[SelectedAttribute];
			NumSourceChannels = FMath::Clamp(Attribute.NumComponents, 1, 4);
			SourcePixels.SetNumZeroed(TextureSize.X * TextureSize.Y);
			for (int32 Component = 0; Component < NumSourceChannels; ++Component)
			{
				if (CacheData->GetSliceAsLinearColors(FrameIndex, Attribute.FirstSlice + Component, SliceColors))
				{
					for (int32 i = 0; i < SliceColors.Num(); ++i)
					{
						SourcePixels[i].Component(Component) = SliceColors[i].R;
					}
				}
			}
		}
		else if (CacheData->GetSliceAsLinearColors(FrameIndex, 0, SliceColors))
		{
			NumSourceChannels = FMath::Clamp<int32>(GPixelFormats[TextureFormat].NumComponents, 1, 4);
			SourcePixels = MoveTemp(SliceColors);
		}
		SourceSize = FIntPoint(TextureSize.X, TextureSize.Y);

		if (SourcePixels.Num() != SourceSize.X * SourceSize.Y)
		{
			SourcePixels.Reset();
			SourceSize = FIntPoint(1, 1);
		}
	}

	void UpdateTexture()
	{
		if (DisplayPixels.Num() == 0)
		{
			DisplayPixels.Add(FLinearColor::Black);
			SourceSize = FIntPoint(1, 1);
		}

		if (Texture == nullptr || Texture->GetSizeX() != SourceSize.X || Texture->GetSizeY() != SourceSize.Y)
		{
			Texture.Reset(UTexture2D::CreateTransient(SourceSize.X, SourceSize.Y, PF_A32B32G32R32F));
			if (Texture == nullptr)
			{
				return;
			}
			Texture->GetPartial<FTextureBuildData>().MipGenSettings = TMGS_NoMipmaps;
			Texture->Filter = TF_Nearest;
			Texture->SRGB = false;
			Texture->UpdateResource();
		}

		void* MipData = Texture->GetPlatformData()->Mips[0].BulkData.Lock(LOCK_READ_WRITE);
		if (bFlipVertical)
		{
			for (int32 Y = 0; Y < SourceSize.Y; ++Y)
			{
				FMemory::Memcpy(static_cast<FLinearColor*>(MipData) + (SourceSize.Y - 1 - Y) * SourceSize.X, DisplayPixels.GetData() + Y * SourceSize.X, SourceSize.X * sizeof(FLinearColor));
			}
		}
		else
		{
			FMemory::Memcpy(MipData, DisplayPixels.GetData(), DisplayPixels.Num() * sizeof(FLinearColor));
		}
		Texture->GetPlatformData()->Mips[0].BulkData.Unlock();
		Texture->UpdateResource();

		OnDisplayChanged.Broadcast();
	}

	FIntPoint				SourceSize = FIntPoint(1, 1);
	TArray<FLinearColor>	SourcePixels;
	TArray<FLinearColor>	DisplayPixels;
	TStrongObjectPtr<UTexture2D> Texture;
};

class FTextureViewportClient final : public FEditorViewportClient
{
public:
	FTextureViewportClient(const TSharedRef<SEditorViewport>& InOwnerViewport, TSharedRef<FDisplayModel> InDisplayModel)
		: FEditorViewportClient(nullptr, nullptr, StaticCastSharedRef<SEditorViewport>(InOwnerViewport))
		, DisplayModel(InDisplayModel)
	{
		DisplayModel->OnDisplayChanged.AddRaw(this, &FTextureViewportClient::OnDisplayChanged);
	}

	virtual ~FTextureViewportClient()
	{
		DisplayModel->OnDisplayChanged.RemoveAll(this);
	}

	virtual void Draw(const FViewportDrawContext& DrawContext) override
	{
		FCanvas* Canvas = DrawContext.Canvas;

		Canvas->Clear(FLinearColor::Transparent);

		UTexture2D* Texture = DisplayModel->GetTexture();
		if (Texture == nullptr)
		{
			return;
		}

		const float DPIScaleFactor = ShouldDPIScaleSceneCanvas() ? GetDPIScale() : 1.0f;
		const FIntRect ViewRect(
			FMath::Floor(Canvas->GetViewRect().Min.X / DPIScaleFactor) + 2,
			FMath::Floor(Canvas->GetViewRect().Min.Y / DPIScaleFactor) + 2,
			FMath::Floor(Canvas->GetViewRect().Max.X / DPIScaleFactor) - 2,
			FMath::Floor(Canvas->GetViewRect().Max.Y / DPIScaleFactor) - 2
		);
		if (ViewRect.Width() <= 0 || ViewRect.Height() <= 0)
		{
			return;
		}

		const FVector2D HalfPixel(0.5f / float(Texture->GetSizeX()), 0.5f / float(Texture->GetSizeY()));
		FCanvasTileItem TileItem(
			FVector2D(0.0f, 0.0f),
			Texture->GetResource(),
			FVector2D(ViewRect.Width(), ViewRect.Height()),
			FVector2D(HalfPixel.X, HalfPixel.Y),
			FVector2D(1.0f - HalfPixel.X, 1.0f - HalfPixel.Y),
			FLinearColor::White
		);
		TileItem.BlendMode = SE_BLEND_Opaque;
		Canvas->DrawItem(TileItem);
	}

	void OnDisplayChanged()
	{
		bNeedsRedraw = true;
	}

	FVector2D GetTextureSize() const
	{
		return DisplayModel->GetTextureSize();
	}

private:
	TSharedRef<FDisplayModel> DisplayModel;
};

class STextureViewport : public SEditorViewport
{
public:
	SLATE_BEGIN_ARGS(STextureViewport) {}
		SLATE_ARGUMENT(TSharedPtr<FDisplayModel>, DisplayModel)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		DisplayModel = InArgs._DisplayModel;

		SEditorViewport::Construct(
			SEditorViewport::FArguments()
			.ViewportSize(this, &STextureViewport::GetViewportSize)
		);
	}

	virtual ~STextureViewport() override
	{
	}

	TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override
	{
		ViewportClient = MakeShareable(new FTextureViewportClient(SharedThis(this), DisplayModel.ToSharedRef()));
		return ViewportClient.ToSharedRef();
	}

	FVector2D GetViewportSize() const
	{
		return ViewportClient ? ViewportClient->GetTextureSize() * ZoomLevel : FVector2D(1.0f);
	}

	TOptional<float> GetZoomLevel() const
	{
		return TOptional<float>(ZoomLevel);
	}

	void SetZoomLevel(float InZoomLevel)
	{
		if (FMath::IsNearlyEqual(ZoomLevel, InZoomLevel))
		{
			return;
		}
		ViewportClient->RedrawRequested(nullptr);
		ZoomLevel = InZoomLevel;
	}

private:
	TSharedPtr<FDisplayModel>				DisplayModel;
	TSharedPtr<FTextureViewportClient>		ViewportClient;

	float	ZoomLevel = 1.0f;
};

// Draws one line per enabled channel, log scaled so sparse bins stay visible.
class SHistogram : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SHistogram) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, TSharedRef<FDisplayModel> InDisplayModel)
	{
		DisplayModel = InDisplayModel;
	}

	virtual FVector2D ComputeDesiredSize(float) const override
	{
		return FVector2D(256.0f, 96.0f);
	}

	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
	{
		const FVector2f Size = AllottedGeometry.GetLocalSize();
		FSlateDrawElement::MakeBox(OutDrawElements, LayerId, AllottedGeometry.ToPaintGeometry(), FAppStyle::GetBrush("WhiteBrush"), ESlateDrawEffect::None, FLinearColor(0.02f, 0.02f, 0.02f));

		int32 MaxCount = 0;
		for (const TArray<int32>& Bins : DisplayModel->Histogram)
		{
			for (int32 Count : Bins)
			{
				MaxCount = FMath::Max(MaxCount, Count);
			}
		}
		if (MaxCount == 0)
		{
			return LayerId + 1;
		}

		const float LogMax = FMath::Loge(1.0f + float(MaxCount));
		TArray<FVector2f> Points;
		for (int32 Channel = 0; Channel < 4; ++Channel)
		{
			const TArray<int32>& Bins = DisplayModel->Histogram[Channel];
			if (Bins.Num() == 0)
			{
				continue;
			}

			Points.Reset();
			for (int32 Bin = 0; Bin < Bins.Num(); ++Bin)
			{
				const float X = (float(Bin) + 0.5f) / float(Bins.Num()) * Size.X;
				const float Y = Size.Y - FMath::Loge(1.0f + float(Bins[Bin])) / LogMax * (Size.Y - 2.0f);
				Points.Emplace(X, Y);
			}
			FSlateDrawElement::MakeLines(OutDrawElements, LayerId + 1, AllottedGeometry.ToPaintGeometry(), Points, ESlateDrawEffect::None, ChannelColors[Channel], true, 1.5f);
		}
		return LayerId + 2;
	}

private:
	TSharedPtr<FDisplayModel> DisplayModel;
};

class SSimCacheView : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SSimCacheView)
	{}
	SLATE_END_ARGS()

	virtual ~SSimCacheView() override
	{
		ViewModel->OnViewDataChanged().RemoveAll(this);
	}

	void Construct(const FArguments& InArgs, TSharedPtr<FNiagaraSimCacheViewModel> InViewModel, const UNDIRenderTargetSimCacheData* InCacheData)
	{
		ViewModel = InViewModel;
		CacheData.Reset(InCacheData);
		DisplayModel = MakeShared<FDisplayModel>(ViewModel, InCacheData);

		ViewModel->OnViewDataChanged().AddSP(this, &SSimCacheView::OnViewDataChanged);

		for (const FNDIRenderTargetSimCacheAttribute& Attribute : CacheData->Attributes)
		{
			AttributeOptions.Add(MakeShared<FString>(FString::Printf(TEXT("%s (%d)"), *Attribute.Name.ToString(), Attribute.NumComponents)));
		}

		TSharedRef<STextureViewport> Viewport =
			SNew(STextureViewport)
			.DisplayModel(DisplayModel);

		TSharedRef<SHorizontalBox> ChannelBox = SNew(SHorizontalBox);
		for (int32 Channel = 0; Channel < 4; ++Channel)
		{
			ChannelBox->AddSlot()
			.AutoWidth()
			.Padding(0, 0, 8, 0)
			[
				SNew(SCheckBox)
				.IsChecked(this, &SSimCacheView::IsChannelChecked, Channel)
				.IsEnabled(this, &SSimCacheView::IsChannelAvailable, Channel)
				.OnCheckStateChanged(this, &SSimCacheView::OnChannelChanged, Channel)
				[
					SNew(STextBlock)
					.Text(FText::FromString(ChannelNames[Channel]))
					.ColorAndOpacity(ChannelColors[Channel])
				]
			];
		}
		ChannelBox->AddSlot()
		.AutoWidth()
		.Padding(8, 0, 0, 0)
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([this]() { return DisplayModel->bNormalize ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState NewState) { DisplayModel->bNormalize = NewState == ECheckBoxState::Checked; DisplayModel->BuildDisplay(); })
			.ToolTipText(LOCTEXT("NormalizeTooltip", "Remap the min / max of the visible channels to black / white, otherwise values are shown as is."))
			[
				SNew(STextBlock)
				.Text(LOCTEXT("Normalize", "Normalize"))
			]
		];
		ChannelBox->AddSlot()
		.AutoWidth()
		.Padding(8, 0, 0, 0)
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([this]() { return DisplayModel->bFlipVertical ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState NewState) { DisplayModel->bFlipVertical = NewState == ECheckBoxState::Checked; DisplayModel->BuildDisplay(); })
			.ToolTipText(LOCTEXT("FlipVerticalTooltip", "Show the first row at the bottom, so grids match their world orientation."))
			[
				SNew(STextBlock)
				.Text(LOCTEXT("FlipVertical", "Flip Vertical"))
			]
		];

		TSharedRef<SGridPanel> DetailsGrid = SNew(SGridPanel);
		int32 Row = 0;
		auto AddRow = [&DetailsGrid, &Row](const FText& Label, const TSharedRef<SWidget>& Content)
		{
			DetailsGrid->AddSlot(0, Row)
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Center)
			.Padding(5, 2)
			[
				SNew(STextBlock)
				.Text(Label)
			];
			DetailsGrid->AddSlot(1, Row)
			.VAlign(VAlign_Center)
			.Padding(5, 2)
			[
				Content
			];
			++Row;
		};

		AddRow(LOCTEXT("TextureDetails", "Texture Details:"), SNew(STextBlock).Text(this, &SSimCacheView::GetTextureDetails));
		AddRow(LOCTEXT("TextureMemory", "Texture Memory:"), SNew(STextBlock).Text(this, &SSimCacheView::GetTextureMemoryDetails));
		if (AttributeOptions.Num() > 0)
		{
			AddRow(
				LOCTEXT("Attribute", "Attribute:"),
				SNew(STextComboBox)
				.OptionsSource(&AttributeOptions)
				.InitiallySelectedItem(AttributeOptions[0])
				.OnSelectionChanged(this, &SSimCacheView::OnAttributeChanged)
			);
		}
		AddRow(LOCTEXT("Channels", "Channels:"), ChannelBox);
		AddRow(LOCTEXT("Range", "Range:"), SNew(STextBlock).Text(this, &SSimCacheView::GetRangeDetails));
		AddRow(
			LOCTEXT("Zoom", "Zoom:"),
			SNew(SNumericEntryBox<float>)
			.AllowSpin(true)
			.MinDesiredValueWidth(80)
			.MinSliderValue(0.25f)
			.MaxSliderValue(16.0f)
			.Delta(0.25f)
			.Value(Viewport, &STextureViewport::GetZoomLevel)
			.OnValueChanged(Viewport, &STextureViewport::SetZoomLevel)
		);

		ChildSlot
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.Padding(10.0f)
			.AutoHeight()
			[
				DetailsGrid
			]
			+ SVerticalBox::Slot()
			.Padding(10.0f, 0.0f, 10.0f, 10.0f)
			.AutoHeight()
			[
				SNew(SHistogram, DisplayModel.ToSharedRef())
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					Viewport
				]
			]
		];
	}

	void OnViewDataChanged(bool)
	{
		DisplayModel->Rebuild();
	}

	void OnAttributeChanged(TSharedPtr<FString> Selection, ESelectInfo::Type)
	{
		DisplayModel->SelectedAttribute = AttributeOptions.IndexOfByKey(Selection);
		DisplayModel->Rebuild();
	}

	ECheckBoxState IsChannelChecked(int32 Channel) const
	{
		return DisplayModel->bChannelEnabled[Channel] && IsChannelAvailable(Channel) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
	}

	bool IsChannelAvailable(int32 Channel) const
	{
		return Channel < DisplayModel->NumSourceChannels;
	}

	void OnChannelChanged(ECheckBoxState NewState, int32 Channel)
	{
		DisplayModel->bChannelEnabled[Channel] = NewState == ECheckBoxState::Checked;
		DisplayModel->BuildDisplay();
	}

	FText GetTextureDetails() const
	{
		const int32 FrameIndex = ViewModel->GetFrameIndex();
		const bool bIsValid = CacheData->IsValidFrame(FrameIndex);
		const FIntVector TextureSize = bIsValid ? CacheData->GetTextureSize(FrameIndex) : FIntVector(0,0,0);
		const EPixelFormat TextureFormat = bIsValid ? CacheData->GetTextureFormat(FrameIndex) : EPixelFormat::PF_Unknown;
		if (!DisplayModel->bCanDecode)
		{
			return FText::Format(
				LOCTEXT("TextureDetailsUnsupportedFormat", "{0}x{1}x{2} {3} (format can not be displayed)"),
				TextureSize.X, TextureSize.Y, TextureSize.Z,
				FText::FromString(GPixelFormats[TextureFormat].Name)
			);
		}
		return FText::Format(
			LOCTEXT("TextureDetailsFormat", "{0}x{1}x{2} {3}"),
			TextureSize.X, TextureSize.Y, TextureSize.Z,
			FText::FromString(GPixelFormats[TextureFormat].Name)
		);
	}

	FText GetTextureMemoryDetails() const
	{
		const int32 FrameIndex = ViewModel->GetFrameIndex();
		if (!CacheData->IsValidFrame(FrameIndex))
		{
			return FText::GetEmpty();
		}
		const int32 CompressedSize = CacheData->GetCompressedSize(FrameIndex);
		const int32 UncompressedSize = CacheData->GetUncompressedSize(FrameIndex);
		return FText::Format(
			LOCTEXT("TextureMemoryDetailsFormat", "{0}mb (Compressed) {1}mb (Decompressed)"),
			FText::AsNumber(float(CompressedSize) / 1024.0f / 1024.0f),
			FText::AsNumber(float(UncompressedSize) / 1024.0f / 1024.0f)
		);
	}

	FText GetRangeDetails() const
	{
		if (DisplayModel->NumNonFinite > 0)
		{
			return FText::Format(
				LOCTEXT("RangeDetailsNonFiniteFormat", "{0} to {1}, {2} NaN / Inf pixels (magenta)"),
				FText::AsNumber(DisplayModel->RangeMin),
				FText::AsNumber(DisplayModel->RangeMax),
				FText::AsNumber(DisplayModel->NumNonFinite)
			);
		}
		return FText::Format(
			LOCTEXT("RangeDetailsFormat", "{0} to {1}"),
			FText::AsNumber(DisplayModel->RangeMin),
			FText::AsNumber(DisplayModel->RangeMax)
		);
	}

private:
	TSharedPtr<FNiagaraSimCacheViewModel>					ViewModel;
	TStrongObjectPtr<const UNDIRenderTargetSimCacheData>	CacheData;
	TSharedPtr<FDisplayModel>								DisplayModel;
	TArray<TSharedPtr<FString>>								AttributeOptions;
};

} // NDIRenderTargetSimCacheVisualizer

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////

TSharedPtr<SWidget> FNiagaraRenderTargetSimCacheVisualizer::CreateWidgetFor(const UObject* InCachedData, TSharedPtr<FNiagaraSimCacheViewModel> ViewModel)
{
	using namespace NDIRenderTargetSimCacheVisualizer;

	if (const UNDIRenderTargetSimCacheData* CachedData = Cast<const UNDIRenderTargetSimCacheData>(InCachedData))
	{
		return SNew(SSimCacheView, ViewModel, CachedData);
	}
	return TSharedPtr<SWidget>();
}

#undef LOCTEXT_NAMESPACE
