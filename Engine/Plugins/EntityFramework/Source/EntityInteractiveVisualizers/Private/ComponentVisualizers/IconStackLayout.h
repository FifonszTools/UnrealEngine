// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Math/Box2D.h"
#include "Math/Color.h"
#include "Math/Vector2D.h"
#include "UObject/WeakObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class FCanvas;
class FTexture;

namespace verse
{
	class component;
	class entity;
}

/** The open stack: what it holds, where each part lands in the view (pixels), and how it is drawn. */
namespace UE::InteractiveVisualizers::Entity::IconStackLayout
{
	enum class EForm : uint8
	{
		Arc,
		List,
	};

	/** One element of the entity an open stack shows: a child entity, or one of its components. */
	struct FItem
	{
		const FTexture* Texture = nullptr;
		FVector2f TextureSize = FVector2f::ZeroVector;
		FLinearColor Color = FLinearColor::White;
		/** Set on a component item, with its entity. */
		TWeakObjectPtr<const verse::component> Component;
		TWeakObjectPtr<const verse::entity> Entity;
		FString Name;
		/** Entities and components below it at the stack's position. Above zero, a click opens the item. */
		int32 NumChildren = 0;
		bool bSelected = false;

		/** The count drawn on a foldable item: itself and what is below it, as on a closed stack. */
		int32 GetNumAtPosition() const
		{
			return 1 + NumChildren;
		}
	};

	enum class ETargetKind : uint8
	{
		None,
		Item,
		More,
		Fewer,
		Origin,
		Back,
		Panel,
	};

	struct FTarget
	{
		ETargetKind Kind = ETargetKind::None;
		int32 Item = INDEX_NONE;

		bool operator==(const FTarget& Other) const
		{
			return Kind == Other.Kind && Item == Other.Item;
		}
	};

	/** Where one item landed. Item is INDEX_NONE for the arc's "+N". */
	struct FPlaced
	{
		int32 Item = INDEX_NONE;
		FBox2D IconRect = FBox2D(ForceInit);
		FBox2D LabelRect = FBox2D(ForceInit);
		FString Name;
	};

	struct FLayout
	{
		EForm Form = EForm::Arc;
		FVector2D Origin = FVector2D::ZeroVector;
		bool bBelow = false;
		TArray<FPlaced> Placed;
		int32 NumMore = 0;
		int32 NumLeft = 0;
		FBox2D PanelRect = FBox2D(ForceInit);
		FBox2D FewerRect = FBox2D(ForceInit);
		FVector2D LeaderEnd = FVector2D::ZeroVector;
		FString Header;
		FString Footer;
		FString RootName;
		FBox2D RootRect = FBox2D(ForceInit);
		FString BackName;
		FBox2D BackRect = FBox2D(ForceInit);
		FBox2D Bounds = FBox2D(ForceInit);
	};

	struct FInputs
	{
		TConstArrayView<FItem> Items;
		/** The entity whose elements are shown. */
		FString RootName;
		/** Where a step back leads. Empty at the top. */
		FString BackName;
		FVector2D Origin = FVector2D::ZeroVector;
		/** Absolute viewport pixel bounds, matching the canvas and input coordinates. */
		FBox2D ViewRect = FBox2D(ForceInit);
		/** The canvas's DPI scale: text is drawn that much larger. */
		float TextScale = 1.0f;
		/** The list replaced the arc: it gets a row that returns to it. */
		bool bOpenedFromArc = false;
	};

	constexpr float EdgeMargin = 6.0f;
	constexpr float HoverMargin = 14.0f;
	constexpr float OriginRadius = 5.0f;

	void BuildArc(const FInputs& Inputs, FLayout& Out);
	void BuildList(const FInputs& Inputs, FLayout& Out);

	/** Shared by both forms: the root's label, then the step back, on the origin's side away from the items. Grows Out.Bounds. */
	void PlaceRoot(const FInputs& Inputs, FLayout& Out);

	FTarget FindTarget(const FLayout& Layout, const FVector2D& Pixel);

	/** In view pixels, as a canvas with that DPI scale draws it. */
	FVector2D MeasureText(FStringView Text, float TextScale);
	float GetLineHeight(float TextScale);

	/** Cut to Width pixels, keeping the end when the name shares its start with a sibling, else the start. */
	FString FitName(const FString& Name, TConstArrayView<FItem> Siblings, float Width, float TextScale);
	FString FitText(const FString& Text, float Width, float TextScale);

	void DrawOpenStack(FCanvas& Canvas, const FLayout& Layout, TConstArrayView<FItem> Items, const FTarget& Aimed, const verse::entity* Root, bool bRootSelected);

	/** The count drawn on an item that opens. */
	FVector2D GetCountSize(int32 Count, float TextScale);

	/** The count drawn on a closed stack's face, at the face's upper right corner. */
	FBox2D GetBadgeRect(const FBox2D& FaceRect, int32 Count, float TextScale);
	void DrawBadge(FCanvas& Canvas, const FBox2D& FaceRect, int32 Count, const FLinearColor& Color);

	/** Hover feedback on a closed stack: an outline, and the delay's progress around the badge (Progress < 0: none). */
	void DrawHoverCue(FCanvas& Canvas, const FBox2D& FaceRect, int32 Count, float Progress);

	/** Text about the aimed item, placed outside Bounds when possible and clipped to the absolute viewport. */
	void DrawCaption(FCanvas& Canvas, const FBox2D& Bounds, const FBox2D& ViewRect, const FString& Text);
}
