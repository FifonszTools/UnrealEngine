// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Math/Color.h"
#include "Math/Box2D.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/Optional.h"

class FCanvas;
class FSceneView;
class FText;
class FTexture;
class IToolsContextQueriesAPI;
class IToolsContextRenderAPI;
class UTypedElementSelectionSet;
struct FInputDeviceRay;
struct FInputRayHit;
struct FPointerEvent;
struct FTypedElementHandle;

namespace verse
{
	class entity;
}

namespace UE::InteractiveVisualizers
{
	enum class ESelectorHoverClaim : uint8;
}

namespace UE::InteractiveVisualizers::Entity
{
	/** What a stack needs from the icon of one row. */
	class IIconStackMember
	{
	public:
		virtual UE::Editor::DataStorage::RowHandle GetStackRow() const = 0;
		virtual bool StandsForSharedTransform() const = 0;

		/** Every test that keeps the icon from being drawn in View, as if it were alone. */
		virtual bool IsVisibleInView(const FSceneView& View) const = 0;

		/** As IsVisibleInView, minus the tests that only hide an icon drawn alone. */
		virtual bool IsListedInView(const FSceneView& View) const = 0;

		virtual const FTexture* GetIconResource(FVector2f& OutTextureSize) const = 0;
		virtual FLinearColor GetIconColor() const = 0;
		virtual FVector2f GetHalfExtentsInView(const FSceneView& View, const FVector& Position) const = 0;

		/** Owned by the stack registry. */
		int32 IconStackSlot = INDEX_NONE;

	protected:
		~IIconStackMember() = default;
	};

	enum class EIconStackRole : uint8
	{
		/** Not drawn in this view: hidden, or another member stands for the stack. */
		Hidden,
		/** Alone at its position in this view: drawn, hovered and clicked as without stacks. */
		Single,
		/** Stands for its closed stack: drawn as a single icon, with the badge. */
		Face,
		/** Stands for its open stack, which is drawn on the canvas. */
		Open,
	};

	/** Groups the icons of each world by position and draws a stack as one icon with a count, opened on hover. */
	namespace IconStacks
	{
		bool SelectElementDirectly(UTypedElementSelectionSet& SelectionSet, const FTypedElementHandle& Handle, const FPointerEvent& MouseEvent, const FText& TransactionLabel);

		/** EntityIcons.Stack.Enabled: off, every icon is drawn alone and nothing else of the stacks runs. */
		bool IsEnabled();

		void Shutdown();
		void InvalidateHierarchy();
		void Register(IIconStackMember& Member);
		void Unregister(IIconStackMember& Member);

		/** Includes the visibility tests: Hidden when the member is not drawn in View. */
		EIconStackRole GetRole(const IIconStackMember& Member, const FSceneView& View, uint32 ViewKey);

		/** What a click on the icon, drawn in Role, selects instead of the icon's entity. Null: the icon's entity. */
		const verse::entity* GetClickEntity(const IIconStackMember& Member, EIconStackRole Role);

		/** The face's rectangle grown by its badge: what answers hover on a closed stack. */
		FBox2D GetFaceHoverRect(const IIconStackMember& Member, const FBox2D& FaceRect, float TextScale);

		void DrawHUD(const IIconStackMember& Member, EIconStackRole Role, const FBox2D& FaceRect, FCanvas& Canvas, IToolsContextRenderAPI& RenderAPI);

		/** The hovered viewport's view key: the queries' camera state follows the focused viewport instead. */
		uint32 GetHoveredViewKey(const IToolsContextQueriesAPI& QueriesAPI);

		/** Where a sprite of HalfExtents (world units) at Position lands in View, in pixels. */
		TOptional<FBox2D> GetPixelRect(const FSceneView& View, const FVector& Position, const FVector2f& HalfExtents);

		/** For the member standing for an open stack: the whole stack answers hover. */
		FInputRayHit OpenHoverHitTest(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey);

		ESelectorHoverClaim GetOpenStackClaim(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey);
		void OnHoverUpdate(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey);
		void OnHoverExit(const IIconStackMember& Member);
	}
} // namespace UE::InteractiveVisualizers::Entity
