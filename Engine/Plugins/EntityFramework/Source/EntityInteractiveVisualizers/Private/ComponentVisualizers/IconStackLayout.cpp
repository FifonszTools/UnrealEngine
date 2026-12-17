// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ComponentVisualizers/IconStackLayout.h"

#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "Component.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "Entity.h"
#include "EntityTypedElementSupport.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/ICursor.h"
#include "GlobalRenderResources.h"
#include "HitProxies.h"
#include "Misc/StringBuilder.h"
#include "Rendering/SlateRenderer.h"
#include "TextureResource.h"
#include "UObject/WeakObjectPtrTemplates.h"

/** A target of an open stack: selects its component, or its entity when there is no component. */
struct HEntityIconStackHitProxy : public HHitProxy
{
	DECLARE_HIT_PROXY();

	HEntityIconStackHitProxy(const verse::component* InComponent, const verse::entity* InEntity)
		: HHitProxy(HPP_Foreground)
		, Component(InComponent)
		, Entity(InEntity)
	{
	}

	virtual FTypedElementHandle GetElementHandle() const override
	{
		if (const verse::component* ResolvedComponent = Component.Get())
		{
			return UE::EntityTypedElementSupport::AcquireTypedElementHandle(ResolvedComponent, true);
		}

		const verse::entity* ResolvedEntity = Entity.Get();
		return ResolvedEntity ? UE::EntityTypedElementSupport::GetEntitySelectionElement(ResolvedEntity) : FTypedElementHandle();
	}

	virtual EMouseCursor::Type GetMouseCursor() override
	{
		return EMouseCursor::Crosshairs;
	}

	TWeakObjectPtr<const verse::component> Component;
	TWeakObjectPtr<const verse::entity> Entity;
};

IMPLEMENT_HIT_PROXY(HEntityIconStackHitProxy, HHitProxy);

namespace UE::InteractiveVisualizers::Entity::IconStackLayout
{

namespace IconStackLayoutLocals
{
	constexpr float BadgeRadius = 8.0f;
	constexpr float LabelPadding = 4.0f;
	constexpr float RootGap = 6.0f;
	constexpr float BackGap = 3.0f;
	constexpr float RootWidth = 200.0f;

	const FLinearColor BackingColor(0.012f, 0.012f, 0.014f, 0.9f);
	const FLinearColor AimedBackingColor(0.16f, 0.16f, 0.17f, 0.95f);
	const FLinearColor PanelColor(0.01f, 0.01f, 0.012f, 0.92f);
	const FLinearColor BorderColor(0.18f, 0.18f, 0.18f, 1.0f);
	const FLinearColor TextColor(0.92f, 0.92f, 0.92f, 1.0f);
	const FLinearColor DimTextColor(0.7f, 0.7f, 0.7f, 1.0f);
	const FLinearColor LineLight(0.85f, 0.85f, 0.85f, 1.0f);
	const FLinearColor LineDark(0.0f, 0.0f, 0.0f, 0.85f);

	const UFont* GetFont()
	{
		return GEngine ? GEngine->GetSmallFont() : nullptr;
	}

	// Only runtime cached fonts are drawn at the canvas's DPI scale.
	TSharedPtr<FSlateFontMeasure> GetScaledFontMeasure(const UFont& Font)
	{
		if (Font.FontCacheType != EFontCacheType::Runtime || !FSlateApplication::IsInitialized())
		{
			return nullptr;
		}
		const FSlateRenderer* Renderer = FSlateApplication::Get().GetRenderer();
		return Renderer ? Renderer->GetFontMeasureService().ToSharedPtr() : TSharedPtr<FSlateFontMeasure>();
	}

	FLinearColor GetSelectedColor()
	{
		return GEngine ? GEngine->GetSelectedMaterialColor() : FLinearColor(1.0f, 0.4f, 0.0f);
	}

	// One anti-aliased disc for every round shape, built once and kept rooted.
	const FTexture* GetDiscResource()
	{
		static UTexture2D* Disc = nullptr;
		if (Disc == nullptr)
		{
			constexpr int32 Size = 64;
			Disc = UTexture2D::CreateTransient(Size, Size, PF_B8G8R8A8);
			if (Disc == nullptr)
			{
				return GWhiteTexture;
			}
			Disc->AddToRoot();
			Disc->NeverStream = true;
			FByteBulkData& BulkData = Disc->GetPlatformData()->Mips[0].BulkData;
			uint8* Pixels = static_cast<uint8*>(BulkData.Lock(LOCK_READ_WRITE));
			const float Centre = 0.5f * (Size - 1);
			for (int32 Y = 0; Y < Size; ++Y)
			{
				for (int32 X = 0; X < Size; ++X)
				{
					const float Coverage = FMath::Clamp(0.5f * Size - FMath::Sqrt(FMath::Square(X - Centre) + FMath::Square(Y - Centre)), 0.0f, 1.0f);
					uint8* Pixel = Pixels + 4 * (Y * Size + X);
					Pixel[0] = Pixel[1] = Pixel[2] = 255;
					Pixel[3] = static_cast<uint8>(255.0f * Coverage);
				}
			}
			BulkData.Unlock();
			Disc->UpdateResource();
		}
		const FTexture* Resource = Disc->GetResource();
		return Resource ? Resource : GWhiteTexture;
	}

	/** Draws in view pixels on a canvas that may be DPI scaled. */
	class FPainter
	{
	public:
		explicit FPainter(FCanvas& InCanvas)
			: Canvas(InCanvas)
			, TextScale(FMath::Max(InCanvas.GetDPIScale(), 0.01f))
			, Scale(1.0f / TextScale)
		{
		}

		float GetTextScale() const
		{
			return TextScale;
		}

		void SetTarget(HHitProxy* HitProxy)
		{
			Canvas.SetHitProxy(HitProxy);
		}

		void Rect(const FBox2D& Box, const FLinearColor& Color)
		{
			Tile(Box, Color, GWhiteTexture, FVector2f(1.0f, 1.0f));
		}

		void Tile(const FBox2D& Box, const FLinearColor& Color, const FTexture* Texture, const FVector2f& TextureSize)
		{
			const FVector2D Size = Box.GetSize();
			Canvas.DrawTile(Box.Min.X * Scale, Box.Min.Y * Scale, Size.X * Scale, Size.Y * Scale, 0.0f, 0.0f, 1.0f, 1.0f, Color, Texture, SE_BLEND_Translucent);
		}

		void Disc(const FVector2D& Centre, float Radius, const FLinearColor& Color)
		{
			Tile(FBox2D(Centre - FVector2D(Radius), Centre + FVector2D(Radius)), Color, GetDiscResource(), FVector2f(1.0f, 1.0f));
		}

		void Pill(const FVector2D& Centre, double HalfStretch, float Radius, const FLinearColor& Color)
		{
			Disc(Centre - FVector2D(HalfStretch, 0.0), Radius, Color);
			Disc(Centre + FVector2D(HalfStretch, 0.0), Radius, Color);
			if (HalfStretch > 0.0)
			{
				Rect(FBox2D(Centre - FVector2D(HalfStretch, Radius), Centre + FVector2D(HalfStretch, Radius)), Color);
			}
		}

		void Line(const FVector2D& Start, const FVector2D& End, const FLinearColor& Color, float Thickness)
		{
			FCanvasLineItem Item(Start * Scale, End * Scale);
			Item.SetColor(Color);
			Item.LineThickness = Thickness;
			Canvas.DrawItem(Item);
		}

		/** Visible on bright and dark backgrounds alike. */
		void Leader(const FVector2D& Start, const FVector2D& End)
		{
			Line(Start, End, LineDark, 3.0f);
			Line(Start, End, LineLight, 1.0f);
		}

		void Outline(const FBox2D& Box, const FLinearColor& Color, float Thickness)
		{
			FCanvasBoxItem Item(Box.Min * Scale, Box.GetSize() * Scale);
			Item.SetColor(Color);
			Item.LineThickness = Thickness;
			Canvas.DrawItem(Item);
		}

		void Text(const FVector2D& TopLeft, FStringView String, const FLinearColor& Color)
		{
			if (const UFont* Font = GetFont())
			{
				Canvas.DrawShadowedString(TopLeft.X * Scale, TopLeft.Y * Scale, String, Font, Color);
			}
		}

		void CentredText(const FVector2D& Centre, FStringView String, const FLinearColor& Color)
		{
			Text(Centre - 0.5 * MeasureText(String, TextScale), String, Color);
		}

		bool IsHitTesting() const
		{
			return Canvas.IsHitTesting();
		}

	private:
		FCanvas& Canvas;
		float TextScale;
		float Scale;
	};

	FVector2D GetBadgeCentre(const FBox2D& FaceRect)
	{
		return FaceRect.GetCenter() + 0.8 * FVector2D(FaceRect.GetExtent().X, -FaceRect.GetExtent().Y);
	}

	float GetBadgeRadius(float TextScale)
	{
		return FMath::Max(BadgeRadius, 0.5f * GetLineHeight(TextScale));
	}

	double GetBadgeHalfStretch(FStringView CountText, float TextScale)
	{
		return FMath::Max(0.0, 0.5 * (MeasureText(CountText, TextScale).X + 6.0) - GetBadgeRadius(TextScale));
	}

	FLinearColor Tint(const FLinearColor& Color, bool bSelected)
	{
		return bSelected ? FLinearColor(Color.R * GetSelectedColor().R, Color.G * GetSelectedColor().G, Color.B * GetSelectedColor().B, Color.A) : Color;
	}

	HHitProxy* MakeItemTarget(const FItem& Item)
	{
		return new HEntityIconStackHitProxy(Item.Component.Get(), Item.Entity.Get());
	}

	void DrawCount(FPainter& Painter, const FVector2D& Centre, int32 Count, const FLinearColor& Color)
	{
		TStringBuilder<16> CountText;
		CountText << Count;
		const float Radius = GetBadgeRadius(Painter.GetTextScale());
		const double HalfStretch = GetBadgeHalfStretch(CountText.ToView(), Painter.GetTextScale());
		Painter.Pill(Centre, HalfStretch, Radius + 1.5f, Color);
		Painter.Pill(Centre, HalfStretch, Radius, FLinearColor(0.02f, 0.02f, 0.02f));
		Painter.CentredText(Centre, CountText.ToView(), Color);
	}

	void DrawOrigin(FPainter& Painter, const FLayout& Layout, const verse::entity* Root, bool bRootSelected, const FTarget& Aimed)
	{
		const bool bAimed = Aimed.Kind == ETargetKind::Origin;
		const FLinearColor OriginColor = bRootSelected ? GetSelectedColor() : (bAimed && Root ? FLinearColor::White : LineLight);
		Painter.SetTarget(Root ? new HEntityIconStackHitProxy(nullptr, Root) : nullptr);
		Painter.Disc(Layout.Origin, OriginRadius + 1.5f, LineDark);
		Painter.Disc(Layout.Origin, Root ? OriginRadius : OriginRadius - 2.0f, OriginColor);
		if (Layout.RootRect.bIsValid)
		{
			Painter.Rect(Layout.RootRect, bAimed ? AimedBackingColor : BackingColor);
			Painter.Outline(Layout.RootRect, bRootSelected ? GetSelectedColor() : BorderColor, bRootSelected ? 2.0f : 1.0f);
			Painter.CentredText(Layout.RootRect.GetCenter(), *Layout.RootName, bRootSelected ? GetSelectedColor() : TextColor);
		}
		Painter.SetTarget(nullptr);

		if (Layout.BackRect.bIsValid)
		{
			const bool bBackAimed = Aimed.Kind == ETargetKind::Back;
			Painter.Rect(Layout.BackRect, bBackAimed ? AimedBackingColor : BackingColor);
			Painter.Outline(Layout.BackRect, BorderColor, 1.0f);
			Painter.CentredText(Layout.BackRect.GetCenter(), *Layout.BackName, bBackAimed ? TextColor : DimTextColor);
		}
	}

	void DrawArc(FPainter& Painter, const FLayout& Layout, TConstArrayView<FItem> Items, const FTarget& Aimed)
	{
		for (const FPlaced& Placed : Layout.Placed)
		{
			const FVector2D Centre = Placed.IconRect.GetCenter();
			const FVector2D ToOrigin = (Layout.Origin - Centre).GetSafeNormal();
			Painter.Leader(Layout.Origin, Centre + ToOrigin * Placed.IconRect.GetExtent().X);
		}

		for (int32 Index = 0; Index < Layout.Placed.Num(); ++Index)
		{
			const FPlaced& Placed = Layout.Placed[Index];
			const FVector2D Centre = Placed.IconRect.GetCenter();
			const float Backing = static_cast<float>(Placed.IconRect.GetExtent().X);
			if (!Items.IsValidIndex(Placed.Item))
			{
				const bool bAimed = Aimed.Kind == ETargetKind::More;
				Painter.Disc(Centre, Backing + 1.0f, BorderColor);
				Painter.Disc(Centre, Backing, bAimed ? AimedBackingColor : BackingColor);
				Painter.CentredText(Centre, *FString::Printf(TEXT("+%d"), Layout.NumMore), TextColor);
				continue;
			}

			const FItem& Item = Items[Placed.Item];
			const bool bAimed = Aimed.Kind == ETargetKind::Item && Aimed.Item == Placed.Item;

			Painter.SetTarget(MakeItemTarget(Item));
			Painter.Disc(Centre, Backing + 1.5f, Item.bSelected ? GetSelectedColor() : BorderColor);
			Painter.Disc(Centre, Backing, bAimed ? AimedBackingColor : BackingColor);
			if (Item.Texture != nullptr)
			{
				const FVector2D Half(Backing - 5.0f);
				Painter.Tile(FBox2D(Centre - Half, Centre + Half), Tint(Item.Color, Item.bSelected), Item.Texture, Item.TextureSize);
			}

			if (Placed.LabelRect.bIsValid)
			{
				Painter.Rect(Placed.LabelRect, bAimed ? AimedBackingColor : BackingColor);
				Painter.CentredText(Placed.LabelRect.GetCenter(), *Placed.Name, Item.bSelected ? GetSelectedColor() : TextColor);
			}
			if (Item.NumChildren > 0)
			{
				// On the corner away from the leader.
				const double AwayFromOrigin = Centre.Y <= Layout.Origin.Y ? -1.0 : 1.0;
				DrawCount(Painter, Centre + 0.8 * FVector2D(Backing, AwayFromOrigin * Backing), Item.GetNumAtPosition(), Item.bSelected ? GetSelectedColor() : LineLight);
			}
			Painter.SetTarget(nullptr);
		}
	}

	void DrawList(FPainter& Painter, const FLayout& Layout, TConstArrayView<FItem> Items, const FTarget& Aimed)
	{
		Painter.Leader(Layout.Origin, Layout.LeaderEnd);
		Painter.Rect(Layout.PanelRect.ExpandBy(1.0), BorderColor);
		Painter.Rect(Layout.PanelRect, PanelColor);

		const double LineHeight = GetLineHeight(Painter.GetTextScale());
		const double FewerHeight = Layout.FewerRect.bIsValid ? Layout.FewerRect.GetSize().Y : 0.0;
		if (!Layout.Header.IsEmpty())
		{
			Painter.Text(Layout.PanelRect.Min + FVector2D(6.0, 5.0 + (Layout.bBelow ? FewerHeight : 0.0)), *Layout.Header, DimTextColor);
		}
		if (!Layout.Footer.IsEmpty())
		{
			const double FooterY = Layout.PanelRect.Max.Y - LineHeight - 6.0 - (Layout.bBelow ? 0.0 : FewerHeight);
			Painter.Text(FVector2D(Layout.PanelRect.Min.X + 6.0, FooterY), *Layout.Footer, DimTextColor);
		}
		if (Layout.FewerRect.bIsValid)
		{
			const FBox2D& Row = Layout.FewerRect;
			const bool bAimed = Aimed.Kind == ETargetKind::Fewer;
			if (bAimed)
			{
				Painter.Rect(Row, AimedBackingColor);
			}
			const double EdgeY = Layout.bBelow ? Row.Max.Y : Row.Min.Y;
			Painter.Rect(FBox2D(FVector2D(Row.Min.X, EdgeY - 0.5), FVector2D(Row.Max.X, EdgeY + 0.5)), BorderColor);
			Painter.CentredText(Row.GetCenter(), TEXT("Show fewer"), bAimed ? TextColor : DimTextColor);
		}

		for (const FPlaced& Placed : Layout.Placed)
		{
			if (!Items.IsValidIndex(Placed.Item))
			{
				continue;
			}
			const FItem& Item = Items[Placed.Item];
			const bool bAimed = Aimed.Kind == ETargetKind::Item && Aimed.Item == Placed.Item;
			const FBox2D& Row = Placed.LabelRect;

			Painter.SetTarget(MakeItemTarget(Item));
			Painter.Rect(Row, bAimed ? AimedBackingColor : FLinearColor(0.0f, 0.0f, 0.0f, 0.01f));
			if (Item.bSelected)
			{
				Painter.Rect(FBox2D(Row.Min, FVector2D(Row.Min.X + 2.0, Row.Max.Y)), GetSelectedColor());
			}
			if (Item.Texture != nullptr)
			{
				Painter.Tile(Placed.IconRect, Tint(Item.Color, Item.bSelected), Item.Texture, Item.TextureSize);
			}
			const double TextY = Row.GetCenter().Y - 0.5 * LineHeight;
			const double NameX = Placed.IconRect.Max.X + 6.0;
			Painter.Text(FVector2D(NameX, TextY), *Placed.Name, Item.bSelected ? GetSelectedColor() : TextColor);
			if (Item.NumChildren > 0)
			{
				const double CountX = NameX + MeasureText(Placed.Name, Painter.GetTextScale()).X + 6.0 + 0.5 * GetCountSize(Item.GetNumAtPosition(), Painter.GetTextScale()).X;
				DrawCount(Painter, FVector2D(CountX, Row.GetCenter().Y), Item.GetNumAtPosition(), DimTextColor);
			}
			Painter.SetTarget(nullptr);
		}
	}

	namespace Arc
	{
		// Above it, the last item is "+N", which opens the list.
		constexpr int32 MaxIcons = 8;
		constexpr double MinFanRadius = 80.0;
		constexpr float FanIconSize = 32.0f;
		constexpr double FanSpreadDegrees = 150.0;
		constexpr float MaxLabelWidth = 120.0f;

		constexpr float BackingPadding = 5.0f;
		constexpr float LabelPadding = 4.0f;
		constexpr float ItemGap = 6.0f;

		FBox2D GetPlacedBounds(const FLayout& Layout)
		{
			FBox2D Bounds(Layout.Origin - FVector2D(OriginRadius), Layout.Origin + FVector2D(OriginRadius));
			for (const FPlaced& Placed : Layout.Placed)
			{
				Bounds += Placed.IconRect;
				if (Placed.LabelRect.bIsValid)
				{
					Bounds += Placed.LabelRect;
				}
			}
			return Bounds;
		}
	}

	namespace List
	{
		constexpr float IconSize = 16.0f;
		constexpr float MaxLabelWidth = 280.0f;
		constexpr float Padding = 4.0f;
		constexpr float Gap = 6.0f;
		constexpr float LeaderLength = 24.0f;
		constexpr float MinColumnWidth = 120.0f;
	}
}

void BuildArc(const FInputs& Inputs, FLayout& Out)
{
	using namespace IconStackLayoutLocals::Arc;

	Out = FLayout();
	Out.Form = EForm::Arc;
	const FBox2D ViewRect = Inputs.ViewRect;
	const FVector2D ViewSize = ViewRect.GetSize();
	const double Edge = FMath::Min<double>(EdgeMargin, 0.5 * FMath::Min(ViewSize.X, ViewSize.Y));
	const FVector2D InnerMin = ViewRect.Min + FVector2D(Edge);
	const FVector2D InnerMax = ViewRect.Max - FVector2D(Edge);
	Out.Origin = Inputs.Origin;
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		const double Radius = FMath::Min<double>(OriginRadius, 0.5 * FMath::Max(0.0, InnerMax[Axis] - InnerMin[Axis]));
		Out.Origin[Axis] = FMath::Clamp(Out.Origin[Axis], InnerMin[Axis] + Radius, InnerMax[Axis] - Radius);
	}

	const int32 NumItems = Inputs.Items.Num();
	const int32 NumShown = NumItems > MaxIcons ? MaxIcons - 1 : NumItems;
	Out.NumMore = NumItems - NumShown;

	const float Backing = 0.5f * FanIconSize + BackingPadding;
	const float TextScale = Inputs.TextScale;
	const float LineHeight = GetLineHeight(TextScale);
	const float LabelWidth = MaxLabelWidth * TextScale;

	TArray<FVector2D, TInlineAllocator<16>> LabelSizes;
	for (int32 Index = 0; Index < NumShown; ++Index)
	{
		const FItem& Item = Inputs.Items[Index];
		FPlaced& Placed = Out.Placed.AddDefaulted_GetRef();
		Placed.Item = Index;
		Placed.Name = FitName(Item.Name, Inputs.Items, LabelWidth, TextScale);
		LabelSizes.Emplace(MeasureText(Placed.Name, TextScale).X + 2.0 * LabelPadding, LineHeight + LabelPadding);
	}
	if (Out.NumMore > 0)
	{
		Out.Placed.AddDefaulted();
		LabelSizes.Add(FVector2D::ZeroVector);
	}

	const int32 NumPlaced = Out.Placed.Num();
	const double Spread = FMath::DegreesToRadians(FanSpreadDegrees);
	TArray<double, TInlineAllocator<16>> ArcPositions;
	ArcPositions.SetNumZeroed(NumPlaced);
	double Radius = MinFanRadius;
	double FirstAngle = UE_HALF_PI;
	for (int32 Pass = 0; Pass < 3; ++Pass)
	{
		for (int32 Index = 1; Index < NumPlaced; ++Index)
		{
			const FVector2D& A = LabelSizes[Index - 1];
			const FVector2D& B = LabelSizes[Index];
			const double Across = 0.5 * (FMath::Max(2.0 * Backing, A.X) + FMath::Max(2.0 * Backing, B.X)) + ItemGap;
			const double Along = 2.0 * Backing + FMath::Max(A.Y, B.Y) + ItemGap;
			const double Angle = Pass == 0 ? UE_HALF_PI : FirstAngle - 0.5 * (ArcPositions[Index - 1] + ArcPositions[Index]) / Radius;
			const double Step = FMath::Min(Across / FMath::Max(FMath::Abs(FMath::Sin(Angle)), 0.05), Along / FMath::Max(FMath::Abs(FMath::Cos(Angle)), 0.05));
			ArcPositions[Index] = ArcPositions[Index - 1] + Step;
		}
		const double ArcLength = NumPlaced > 1 ? ArcPositions.Last() : 0.0;
		Radius = FMath::Max(MinFanRadius, ArcLength / Spread);
		FirstAngle = UE_HALF_PI + 0.5 * ArcLength / Radius;
	}

	const auto Place = [&Out, &LabelSizes, &ArcPositions, NumPlaced, FirstAngle, Radius, Backing](double VerticalSign)
	{
		for (int32 Index = 0; Index < NumPlaced; ++Index)
		{
			const double Angle = FirstAngle - ArcPositions[Index] / Radius;
			const FVector2D Centre = Out.Origin + FVector2D(Radius * FMath::Cos(Angle), -VerticalSign * Radius * FMath::Sin(Angle));
			FPlaced& Placed = Out.Placed[Index];
			Placed.IconRect = FBox2D(Centre - FVector2D(Backing), Centre + FVector2D(Backing));
			const FVector2D& Size = LabelSizes[Index];
			if (Size.IsZero())
			{
				Placed.LabelRect = FBox2D(ForceInit);
				continue;
			}
			const FVector2D LabelCentre = Centre - FVector2D(0.0, VerticalSign * (Backing + 2.0 + 0.5 * Size.Y));
			Placed.LabelRect = FBox2D(LabelCentre - 0.5 * Size, LabelCentre + 0.5 * Size);
		}
	};

	Place(1.0);
	FBox2D Bounds = GetPlacedBounds(Out);
	if (Bounds.Min.Y < InnerMin.Y)
	{
		Out.bBelow = true;
		Place(-1.0);
		Bounds = GetPlacedBounds(Out);
	}

	FVector2D Shift = FVector2D::ZeroVector;
	bool bTooLarge = false;
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		const double Available = InnerMax[Axis] - InnerMin[Axis];
		if (Bounds.GetSize()[Axis] > Available)
		{
			bTooLarge = true;
			break;
		}
		if (Bounds.Min[Axis] < InnerMin[Axis])
		{
			Shift[Axis] = InnerMin[Axis] - Bounds.Min[Axis];
		}
		else if (Bounds.Max[Axis] > InnerMax[Axis])
		{
			Shift[Axis] = InnerMax[Axis] - Bounds.Max[Axis];
		}
	}

	if (bTooLarge && NumItems > 0)
	{
		// A single hit-tested +N keeps the list reachable when the fan cannot fit.
		Out.Placed.Reset();
		Out.NumMore = NumItems;
		FPlaced& Fallback = Out.Placed.AddDefaulted_GetRef();
		Out.bBelow = Out.Origin.Y < ViewRect.GetCenter().Y;
		const double Side = FMath::Max(1.0, FMath::Min(2.0 * Backing, FMath::Min(InnerMax.X - InnerMin.X, (InnerMax.Y - InnerMin.Y) / 3.0)));
		const FVector2D Half(0.5 * Side);
		const FVector2D Center(FMath::Clamp(Out.Origin.X, InnerMin.X + Half.X, InnerMax.X - Half.X), Out.bBelow ? InnerMax.Y - Half.Y : InnerMin.Y + Half.Y);
		Fallback.IconRect = FBox2D(Center - Half, Center + Half);
	}
	else
	{
		for (FPlaced& Placed : Out.Placed)
		{
			Placed.IconRect = Placed.IconRect.ShiftBy(Shift);
			if (Placed.LabelRect.bIsValid)
			{
				Placed.LabelRect = Placed.LabelRect.ShiftBy(Shift);
			}
		}
	}

	Out.Bounds = GetPlacedBounds(Out);
	PlaceRoot(Inputs, Out);
}

void BuildList(const FInputs& Inputs, FLayout& Out)
{
	using namespace IconStackLayoutLocals::List;

	Out = FLayout();
	Out.Form = EForm::List;
	const FBox2D ViewRect = Inputs.ViewRect;
	const FVector2D ViewSize = ViewRect.GetSize();
	const double EdgeX = FMath::Min<double>(EdgeMargin, 0.5 * ViewSize.X);
	const double EdgeY = FMath::Min<double>(EdgeMargin, 0.5 * ViewSize.Y);
	Out.Origin = Inputs.Origin;
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		const double Radius = FMath::Min<double>(OriginRadius, 0.5 * FMath::Max(0.0, ViewSize[Axis] - 2.0 * (Axis == 0 ? EdgeX : EdgeY)));
		Out.Origin[Axis] = FMath::Clamp(Out.Origin[Axis], ViewRect.Min[Axis] + (Axis == 0 ? EdgeX : EdgeY) + Radius, ViewRect.Max[Axis] - (Axis == 0 ? EdgeX : EdgeY) - Radius);
	}

	const int32 NumItems = Inputs.Items.Num();
	const float TextScale = FMath::Max(Inputs.TextScale, 0.01f);
	const float MaxPanelHeight = FMath::Max(1.0f, static_cast<float>(ViewSize.Y - 2.0 * EdgeY));
	const float MaxRowsWithChrome = Inputs.bOpenedFromArc ? 4.0f : 3.0f;
	const float RowHeight = FMath::Min(FMath::Max(IconSize, GetLineHeight(TextScale)) + 4.0f, FMath::Max(1.0f, (MaxPanelHeight - 2.0f * Padding) / MaxRowsWithChrome));
	const float RowIconSize = FMath::Min(IconSize, RowHeight);
	const float LabelWidth = MaxLabelWidth * TextScale;
	const float FewerHeight = Inputs.bOpenedFromArc ? RowHeight : 0.0f;

	Out.Placed.SetNum(NumItems);
	float ColumnWidth = MinColumnWidth;
	for (int32 Index = 0; Index < NumItems; ++Index)
	{
		const FItem& Item = Inputs.Items[Index];
		FPlaced& Placed = Out.Placed[Index];
		Placed.Item = Index;
		Placed.Name = FitName(Item.Name, Inputs.Items, LabelWidth, TextScale);
		const double CountWidth = Item.NumChildren > 0 ? Gap + GetCountSize(Item.GetNumAtPosition(), TextScale).X : 0.0;
		ColumnWidth = FMath::Max(ColumnWidth, static_cast<float>(2.0 * Padding + RowIconSize + Gap + MeasureText(Placed.Name, TextScale).X + CountWidth));
	}

	if (NumItems == 0)
	{
		const double AvailableWidth = FMath::Max(1.0, ViewSize.X - 2.0 * EdgeX);
		const double AvailableHeight = FMath::Max(1.0, ViewSize.Y - 2.0 * EdgeY);
		const double PanelWidth = Inputs.bOpenedFromArc ? FMath::Min(AvailableWidth, FMath::Max<double>(MinColumnWidth, 2.0 * Padding)) : FMath::Min(AvailableWidth, 2.0 * Padding);
		const FVector2D PanelSize(PanelWidth, FMath::Min(AvailableHeight, 2.0 * Padding + FewerHeight));
		const double PanelY = Out.bBelow ? Out.Origin.Y + LeaderLength : Out.Origin.Y - LeaderLength - PanelSize.Y;
		const FVector2D PanelMin(FMath::Clamp(Out.Origin.X - 0.5 * PanelSize.X, ViewRect.Min.X + EdgeX, ViewRect.Max.X - EdgeX - PanelSize.X), FMath::Clamp(PanelY, ViewRect.Min.Y + EdgeY, ViewRect.Max.Y - EdgeY - PanelSize.Y));
		Out.PanelRect = FBox2D(PanelMin, PanelMin + PanelSize);
		Out.LeaderEnd = FVector2D(Out.Origin.X, Out.bBelow ? PanelMin.Y : PanelMin.Y + PanelSize.Y);
		if (Inputs.bOpenedFromArc && PanelSize.X > 0.0 && PanelSize.Y > 0.0)
		{
			Out.FewerRect = Out.PanelRect;
		}
		Out.Bounds = Out.PanelRect;
		Out.Bounds += FBox2D(Out.Origin - FVector2D(OriginRadius), Out.Origin + FVector2D(OriginRadius));
		PlaceRoot(Inputs, Out);
		return;
	}

	const double MaxColumnWidth = FMath::Max(1.0, ViewSize.X - 2.0 * EdgeX - 2.0 * Padding);
	ColumnWidth = FMath::Min(ColumnWidth, static_cast<float>(MaxColumnWidth));

	const float Above = static_cast<float>(Out.Origin.Y - ViewRect.Min.Y - LeaderLength - EdgeY);
	const float Below = static_cast<float>(ViewRect.Max.Y - Out.Origin.Y - LeaderLength - EdgeY);
	const float OneColumn = NumItems * RowHeight + 2.0f * Padding + FewerHeight;
	float Available = Above;
	if (OneColumn > Above)
	{
		Out.bBelow = OneColumn <= Below || Below > Above;
		Available = Out.bBelow ? Below : Above;
	}

	float HeaderHeight = 0.0f;
	float FooterHeight = 0.0f;
	int32 NumColumns = 1;
	int32 NumShown = NumItems;
	if (OneColumn > Available)
	{
		HeaderHeight = RowHeight;
		int32 RowsPerColumn = FMath::Max(1, FMath::FloorToInt((Available - 2.0f * Padding - HeaderHeight - FewerHeight) / RowHeight));
		NumColumns = FMath::DivideAndRoundUp(NumItems, RowsPerColumn);
		const int32 MaxColumns = FMath::Max(1, FMath::FloorToInt((ViewSize.X - 2.0f * EdgeX - 2.0f * Padding) / ColumnWidth));
		if (NumColumns > MaxColumns)
		{
			FooterHeight = RowHeight;
			RowsPerColumn = FMath::Max(1, FMath::FloorToInt((Available - 2.0f * Padding - HeaderHeight - FooterHeight - FewerHeight) / RowHeight));
			NumColumns = MaxColumns;
			NumShown = FMath::Min(NumItems, NumColumns * RowsPerColumn);
		}
	}
	Out.NumLeft = NumItems - NumShown;
	Out.Placed.SetNum(NumShown);

	const int32 NumRows = FMath::Max(1, FMath::DivideAndRoundUp(NumShown, NumColumns));
	const FVector2D PanelSize(NumColumns * ColumnWidth + 2.0f * Padding, 2.0f * Padding + HeaderHeight + NumRows * RowHeight + FooterHeight + FewerHeight);
	FVector2D PanelMin(Out.Origin.X - 0.5 * PanelSize.X, Out.bBelow ? Out.Origin.Y + LeaderLength : Out.Origin.Y - LeaderLength - PanelSize.Y);
	PanelMin.X = FMath::Clamp(PanelMin.X, ViewRect.Min.X + EdgeX, FMath::Max(ViewRect.Min.X + EdgeX, ViewRect.Max.X - EdgeX - PanelSize.X));
	PanelMin.Y = FMath::Clamp(PanelMin.Y, ViewRect.Min.Y + EdgeY, FMath::Max(ViewRect.Min.Y + EdgeY, ViewRect.Max.Y - EdgeY - PanelSize.Y));
	Out.PanelRect = FBox2D(PanelMin, PanelMin + PanelSize);
	const double LeaderInset = FMath::Min(8.0, 0.5 * PanelSize.X);
	Out.LeaderEnd = FVector2D(FMath::Clamp(Out.Origin.X, PanelMin.X + LeaderInset, PanelMin.X + PanelSize.X - LeaderInset), Out.bBelow ? PanelMin.Y : PanelMin.Y + PanelSize.Y);

	if (HeaderHeight > 0.0f)
	{
		Out.Header = FString::Printf(TEXT("%d here"), NumItems);
	}
	if (Out.NumLeft > 0)
	{
		Out.Footer = FString::Printf(TEXT("%d more: pick them in the Outliner"), Out.NumLeft);
	}

	// On the origin's side: the arc's bounds then keep the hover.
	if (FewerHeight > 0.0f)
	{
		const double FewerY = Out.bBelow ? PanelMin.Y + Padding : PanelMin.Y + PanelSize.Y - Padding - FewerHeight;
		Out.FewerRect = FBox2D(FVector2D(PanelMin.X + Padding, FewerY), FVector2D(PanelMin.X + PanelSize.X - Padding, FewerY + FewerHeight));
	}

	const float RowsTop = Padding + HeaderHeight + (Out.bBelow ? FewerHeight : 0.0f);
	for (int32 Index = 0; Index < NumShown; ++Index)
	{
		const int32 Column = Index / NumRows;
		const int32 Row = Index % NumRows;
		const FVector2D RowMin(PanelMin.X + Padding + Column * ColumnWidth, PanelMin.Y + RowsTop + Row * RowHeight);
		FPlaced& Placed = Out.Placed[Index];
		Placed.LabelRect = FBox2D(RowMin, RowMin + FVector2D(ColumnWidth, RowHeight));
		const FVector2D IconMin(RowMin.X + Padding, RowMin.Y + 0.5 * (RowHeight - RowIconSize));
		Placed.IconRect = FBox2D(IconMin, IconMin + FVector2D(RowIconSize));
	}

	Out.Bounds = Out.PanelRect;
	Out.Bounds += FBox2D(Out.Origin - FVector2D(OriginRadius), Out.Origin + FVector2D(OriginRadius));
	PlaceRoot(Inputs, Out);
}

FVector2D MeasureText(FStringView Text, float TextScale)
{
	using namespace IconStackLayoutLocals;
	const UFont* Font = GetFont();
	if (Font == nullptr)
	{
		return FVector2D(7.0 * Text.Len(), 14.0);
	}
	if (const TSharedPtr<FSlateFontMeasure> FontMeasure = GetScaledFontMeasure(*Font))
	{
		return FVector2D(FontMeasure->Measure(Text, Font->GetLegacySlateFontInfo(), TextScale));
	}
	int32 Height = 0;
	int32 Width = 0;
	Font->GetStringHeightAndWidth(FString(Text), Height, Width);
	return FVector2D(Width, Height);
}

float GetLineHeight(float TextScale)
{
	using namespace IconStackLayoutLocals;
	const UFont* Font = GetFont();
	if (Font == nullptr)
	{
		return 14.0f;
	}
	if (const TSharedPtr<FSlateFontMeasure> FontMeasure = GetScaledFontMeasure(*Font))
	{
		return FontMeasure->GetMaxCharacterHeight(Font->GetLegacySlateFontInfo(), TextScale);
	}
	return Font->GetMaxCharHeight();
}

FString FitText(const FString& Text, float Width, float TextScale)
{
	if (MeasureText(Text, TextScale).X <= Width)
	{
		return Text;
	}
	const FString Ellipsis(TEXT("\u2026"));
	int32 Keep = Text.Len() - 1;
	while (Keep > 1 && MeasureText(Text.Left(Keep) + Ellipsis, TextScale).X > Width)
	{
		--Keep;
	}
	return Text.Left(Keep) + Ellipsis;
}

FString FitName(const FString& Name, TConstArrayView<FItem> Siblings, float Width, float TextScale)
{
	if (MeasureText(Name, TextScale).X <= Width)
	{
		return Name;
	}

	int32 SharedStart = 0;
	for (const FItem& Sibling : Siblings)
	{
		if (Sibling.Name.Equals(Name))
		{
			continue;
		}
		int32 Common = 0;
		while (Common < Name.Len() && Common < Sibling.Name.Len() && FChar::ToLower(Name[Common]) == FChar::ToLower(Sibling.Name[Common]))
		{
			++Common;
		}
		SharedStart = FMath::Max(SharedStart, Common);
	}

	if (SharedStart < 3)
	{
		return FitText(Name, Width, TextScale);
	}

	// Siblings that start alike differ at the end ("Collected_VFX", "Collected_VFX_PrimeCopy"): keep the end.
	const FString Ellipsis(TEXT("\u2026"));
	int32 Keep = Name.Len() - 1;
	while (Keep > 1 && MeasureText(Ellipsis + Name.Right(Keep), TextScale).X > Width)
	{
		--Keep;
	}
	return Ellipsis + Name.Right(Keep);
}

void PlaceRoot(const FInputs& Inputs, FLayout& Out)
{
	using namespace IconStackLayoutLocals;

	Out.RootRect = FBox2D(ForceInit);
	Out.RootName.Reset();
	Out.BackRect = FBox2D(ForceInit);
	Out.BackName.Reset();
	if (!Inputs.ViewRect.bIsValid)
	{
		return;
	}

	const FVector2D ViewSize = Inputs.ViewRect.GetSize();
	const double EdgeX = FMath::Min<double>(EdgeMargin, 0.5 * ViewSize.X);
	const double EdgeY = FMath::Min<double>(EdgeMargin, 0.5 * ViewSize.Y);
	const double InnerWidth = FMath::Max(1.0, ViewSize.X - 2.0 * EdgeX);
	double MinY = Inputs.ViewRect.Min.Y + EdgeY;
	double MaxY = Inputs.ViewRect.Max.Y - EdgeY;
	if (Out.Form == EForm::Arc && Out.NumMore > 0 && Out.Placed.Num() == 1)
	{
		const FBox2D& Button = Out.Placed[0].IconRect;
		if (Out.bBelow)
		{
			MaxY = Button.Min.Y;
		}
		else
		{
			MinY = Button.Max.Y;
		}
	}
	else if (Out.PanelRect.bIsValid)
	{
		const double Above = Out.PanelRect.Min.Y - MinY;
		const double Below = MaxY - Out.PanelRect.Max.Y;
		if (FMath::Max(Above, Below) >= GetLineHeight(Inputs.TextScale))
		{
			if (Below >= Above)
			{
				MinY = Out.PanelRect.Max.Y;
			}
			else
			{
				MaxY = Out.PanelRect.Min.Y;
			}
		}
	}
	const double InnerHeight = FMath::Max(1.0, MaxY - MinY);
	const int32 NumLabels = int32(!Inputs.RootName.IsEmpty()) + int32(!Inputs.BackName.IsEmpty());
	if (NumLabels == 0)
	{
		return;
	}

	const float TextScale = FMath::Max(Inputs.TextScale, 0.01f);
	const double LabelWidth = FMath::Min<double>(RootWidth * TextScale, FMath::Max(0.0, InnerWidth - 2.0 * LabelPadding - 4.0));
	const double Gap = NumLabels > 1 ? FMath::Min<double>(BackGap, InnerHeight / (2.0 * NumLabels)) : 0.0;
	const double LabelHeight = (InnerHeight - Gap * (NumLabels - 1)) / NumLabels;
	TArray<FString*, TInlineAllocator<2>> Texts;
	TArray<FBox2D*, TInlineAllocator<2>> Rects;
	if (!Inputs.RootName.IsEmpty())
	{
		Texts.Add(&Out.RootName);
		Rects.Add(&Out.RootRect);
	}
	if (!Inputs.BackName.IsEmpty())
	{
		Texts.Add(&Out.BackName);
		Rects.Add(&Out.BackRect);
	}

	TArray<FVector2D, TInlineAllocator<2>> Sizes;
	double GroupWidth = 0.0;
	double GroupHeight = Gap * (NumLabels - 1);
	for (int32 Index = 0; Index < NumLabels; ++Index)
	{
		const FString& Source = Index == 0 && !Inputs.RootName.IsEmpty() ? Inputs.RootName : Inputs.BackName;
		*Texts[Index] = FitText(Source, static_cast<float>(LabelWidth), TextScale);
		const FVector2D Measured = MeasureText(*Texts[Index], TextScale) + FVector2D(2.0 * LabelPadding + 4.0, LabelPadding + 2.0);
		Sizes.Add(FVector2D(FMath::Min(InnerWidth, Measured.X), FMath::Min(LabelHeight, Measured.Y)));
		GroupWidth = FMath::Max(GroupWidth, Sizes.Last().X);
		GroupHeight += Sizes.Last().Y;
	}

	const double Side = Out.bBelow ? -1.0 : 1.0;
	const double Offset = OriginRadius + RootGap;
	double GroupMinY = Side > 0.0 ? Out.Origin.Y + Offset : Out.Origin.Y - Offset - GroupHeight;
	GroupMinY = FMath::Clamp(GroupMinY, MinY, MaxY - GroupHeight);
	const double CenterX = FMath::Clamp(Out.Origin.X, Inputs.ViewRect.Min.X + EdgeX + 0.5 * GroupWidth, Inputs.ViewRect.Max.X - EdgeX - 0.5 * GroupWidth);
	double Y = GroupMinY;
	for (int32 Index = 0; Index < NumLabels; ++Index)
	{
		const FVector2D& Size = Sizes[Index];
		const FVector2D Center(CenterX, Y + 0.5 * Size.Y);
		*Rects[Index] = FBox2D(Center - 0.5 * Size, Center + 0.5 * Size);
		Out.Bounds += *Rects[Index];
		Y += Size.Y + Gap;
	}
}

FTarget FindTarget(const FLayout& Layout, const FVector2D& Pixel)
{
	// DrawOrigin is painted after the items, so its hit targets must win overlaps too.
	if (Layout.BackRect.bIsValid && Layout.BackRect.IsInside(Pixel))
	{
		return FTarget{ ETargetKind::Back, INDEX_NONE };
	}
	if (FVector2D::DistSquared(Pixel, Layout.Origin) <= FMath::Square(OriginRadius + 4.0f) || (Layout.RootRect.bIsValid && Layout.RootRect.IsInside(Pixel)))
	{
		return FTarget{ ETargetKind::Origin, INDEX_NONE };
	}
	if (Layout.FewerRect.bIsValid && Layout.FewerRect.IsInside(Pixel))
	{
		return FTarget{ ETargetKind::Fewer, INDEX_NONE };
	}

	for (int32 Index = Layout.Placed.Num() - 1; Index >= 0; --Index)
	{
		const FPlaced& Placed = Layout.Placed[Index];
		if (Layout.Form == EForm::List)
		{
			if (Placed.LabelRect.IsInside(Pixel))
			{
				return FTarget{ ETargetKind::Item, Placed.Item };
			}
			continue;
		}
		if (Placed.IconRect.IsInside(Pixel))
		{
			return Placed.Item == INDEX_NONE ? FTarget{ ETargetKind::More, INDEX_NONE } : FTarget{ ETargetKind::Item, Placed.Item };
		}
		if (Placed.LabelRect.bIsValid && Placed.LabelRect.IsInside(Pixel))
		{
			return FTarget{ ETargetKind::Item, Placed.Item };
		}
	}

	if (Layout.Bounds.bIsValid && Layout.Bounds.ExpandBy(HoverMargin).IsInside(Pixel))
	{
		return FTarget{ ETargetKind::Panel, INDEX_NONE };
	}
	return FTarget();
}

void DrawOpenStack(FCanvas& Canvas, const FLayout& Layout, TConstArrayView<FItem> Items, const FTarget& Aimed, const verse::entity* Root, bool bRootSelected)
{
	using namespace IconStackLayoutLocals;

	FPainter Painter(Canvas);
	if (Layout.Form == EForm::List)
	{
		DrawList(Painter, Layout, Items, Aimed);
	}
	else
	{
		DrawArc(Painter, Layout, Items, Aimed);
	}
	DrawOrigin(Painter, Layout, Root, bRootSelected, Aimed);
}

FVector2D GetCountSize(int32 Count, float TextScale)
{
	using namespace IconStackLayoutLocals;
	TStringBuilder<16> CountText;
	CountText << Count;
	const double Radius = GetBadgeRadius(TextScale) + 1.5;
	return FVector2D(2.0 * (GetBadgeHalfStretch(CountText.ToView(), TextScale) + Radius), 2.0 * Radius);
}

FBox2D GetBadgeRect(const FBox2D& FaceRect, int32 Count, float TextScale)
{
	using namespace IconStackLayoutLocals;
	const FVector2D Centre = GetBadgeCentre(FaceRect);
	const FVector2D Half = 0.5 * GetCountSize(Count, TextScale);
	return FBox2D(Centre - Half, Centre + Half);
}

void DrawBadge(FCanvas& Canvas, const FBox2D& FaceRect, int32 Count, const FLinearColor& Color)
{
	using namespace IconStackLayoutLocals;

	FPainter Painter(Canvas);
	if (Painter.IsHitTesting())
	{
		return;
	}
	DrawCount(Painter, GetBadgeCentre(FaceRect), Count, Color);
}

void DrawHoverCue(FCanvas& Canvas, const FBox2D& FaceRect, int32 Count, float Progress)
{
	using namespace IconStackLayoutLocals;

	FPainter Painter(Canvas);
	if (Painter.IsHitTesting())
	{
		return;
	}
	const FBox2D Outline = FaceRect.ExpandBy(3.0);
	Painter.Outline(Outline, LineDark, 3.0f);
	Painter.Outline(Outline, FLinearColor::White, 1.0f);
	if (Progress < 0.0f)
	{
		return;
	}

	TStringBuilder<16> CountText;
	CountText << Count;
	const FVector2D Centre = GetBadgeCentre(FaceRect);
	const float TextScale = Painter.GetTextScale();
	const float Radius = static_cast<float>(GetBadgeHalfStretch(CountText.ToView(), TextScale)) + GetBadgeRadius(TextScale) + 5.0f;
	constexpr int32 NumSegments = 32;
	const int32 NumDrawn = FMath::CeilToInt(NumSegments * FMath::Clamp(Progress, 0.0f, 1.0f));
	TArray<FVector2D, TInlineAllocator<NumSegments + 1>> Points;
	for (int32 Segment = 0; Segment <= NumDrawn; ++Segment)
	{
		const float Angle = UE_TWO_PI * Segment / NumSegments;
		Points.Add(Centre + FVector2D(Radius * FMath::Sin(Angle), -Radius * FMath::Cos(Angle)));
	}
	for (const TPair<FLinearColor, float>& Pass : { TPair<FLinearColor, float>(LineDark, 5.0f), TPair<FLinearColor, float>(FLinearColor::White, 3.0f) })
	{
		for (int32 Index = 1; Index < Points.Num(); ++Index)
		{
			Painter.Line(Points[Index - 1], Points[Index], Pass.Key, Pass.Value);
		}
	}
}

void DrawCaption(FCanvas& Canvas, const FBox2D& Bounds, const FBox2D& ViewRect, const FString& Text)
{
	using namespace IconStackLayoutLocals;

	FPainter Painter(Canvas);
	if (Painter.IsHitTesting() || Text.IsEmpty() || !Bounds.bIsValid || !ViewRect.bIsValid)
	{
		return;
	}

	const FVector2D ViewSize = ViewRect.GetSize();
	const double EdgeX = FMath::Min<double>(EdgeMargin, 0.5 * ViewSize.X);
	const double EdgeY = FMath::Min<double>(EdgeMargin, 0.5 * ViewSize.Y);
	const double MaxWidth = FMath::Max(1.0, ViewSize.X - 2.0 * EdgeX);
	const double MaxHeight = FMath::Max(1.0, ViewSize.Y - 2.0 * EdgeY);
	const double LineHeight = FMath::Max(1.0, GetLineHeight(Painter.GetTextScale()));
	TArray<FString> Lines;
	Text.ParseIntoArrayLines(Lines);
	if (Lines.IsEmpty())
	{
		return;
	}
	const int32 MaxLines = FMath::Max(1, FMath::FloorToInt((MaxHeight - LabelPadding - 2.0) / LineHeight));
	if (Lines.Num() > MaxLines)
	{
		Lines.SetNum(MaxLines);
		Lines.Last() = FitText(Lines.Last(), static_cast<float>(MaxWidth - 2.0 * LabelPadding - 4.0), Painter.GetTextScale());
	}

	double Width = 0.0;
	for (FString& Line : Lines)
	{
		Line = FitText(Line, static_cast<float>(MaxWidth - 2.0 * LabelPadding - 4.0), Painter.GetTextScale());
		Width = FMath::Max(Width, MeasureText(Line, Painter.GetTextScale()).X);
	}
	const FVector2D Size(FMath::Min(MaxWidth, Width + 2.0 * LabelPadding + 4.0), FMath::Min(MaxHeight, Lines.Num() * LineHeight + LabelPadding + 2.0));
	const double Gap = HoverMargin + 2.0;
	FVector2D Min(Bounds.Min.X, Bounds.Max.Y + Gap);
	if (Min.Y + Size.Y > ViewRect.Max.Y - EdgeY)
	{
		Min.Y = Bounds.Min.Y - Gap - Size.Y;
	}
	Min.X = FMath::Clamp(Min.X, ViewRect.Min.X + EdgeX, ViewRect.Max.X - EdgeX - Size.X);
	Min.Y = FMath::Clamp(Min.Y, ViewRect.Min.Y + EdgeY, ViewRect.Max.Y - EdgeY - Size.Y);
	const FBox2D Box(Min, Min + Size);
	Painter.Rect(Box, PanelColor);
	Painter.Outline(Box, BorderColor, 1.0f);
	for (int32 Index = 0; Index < Lines.Num(); ++Index)
	{
		Painter.Text(Min + FVector2D(LabelPadding + 2.0, 0.5 * LabelPadding + 1.0 + Index * LineHeight), *Lines[Index], Index == 0 ? TextColor : DimTextColor);
	}
}

} // namespace UE::InteractiveVisualizers::Entity::IconStackLayout
