// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ComponentVisualizers/ComponentIconStacks.h"
#include "ComponentVisualizers/IconStackLayout.h"
#include "Containers/Map.h"
#include "Containers/Ticker.h"
#include "Logging/LogMacros.h"
#include "Math/IntVector.h"

class IInputProcessor;
class UObject;
class UWorld;

namespace UE::InteractiveVisualizers::Entity::IconStackPrivate
{
	DECLARE_LOG_CATEGORY_EXTERN(LogEntityIconStacks, Log, All);

	inline constexpr double PositionTolerance = 1.0;
	inline constexpr TCHAR NoCommonParentName[] = TEXT("At this position");

	struct FCellKey
	{
		const UWorld* World = nullptr;
		FIntVector Cell = FIntVector::ZeroValue;

		bool operator==(const FCellKey& Other) const
		{
			return World == Other.World && Cell == Other.Cell;
		}

		friend uint32 GetTypeHash(const FCellKey& Key)
		{
			return HashCombineFast(PointerHash(Key.World), GetTypeHash(Key.Cell));
		}
	};

	struct FStackEntry
	{
		TWeakObjectPtr<const verse::entity> Entity;
		bool bShown = false;
	};

	struct FMemberSlot
	{
		IIconStackMember* Member = nullptr;
		TWeakObjectPtr<const verse::component> Component;
		TWeakObjectPtr<const verse::entity> Entity;
		FVector Position = FVector::ZeroVector;
		int32 Stack = INDEX_NONE;
		int32 Depth = 0;
		FString Label;
		uint64 SortKeyFrame = 0;
		// A default icon stands for every entity using its transform that has no visual of its own.
		TArray<FStackEntry, TInlineAllocator<1>> Entries;
		uint64 EntriesFrame = 0;
		int32 NumShown = 0;
		uint64 VisibleFrame = 0;
		uint32 VisibleView = 0;
		bool bVisible = false;
		// Counted in its stack, even where a show flag hides the icon drawn alone.
		bool bListed = false;
		// Kept by a stack's first member: stacks are built again every frame.
		int32 NumAtPosition = 0;
		int32 NumUnseenComponents = 0;
		uint64 NumAtPositionDueFrame = 0;
		uint32 CountedMembershipHash = 0;
	};

	using FTopEntities = TArray<const verse::entity*, TInlineAllocator<8>>;

	struct FStack
	{
		const UWorld* World = nullptr;
		FVector Anchor = FVector::ZeroVector;
		int32 NextInCell = INDEX_NONE;
		int32 First = 0;
		int32 NumMembers = 0;
		uint32 MembershipHash = 0;
		// Icons.
		int32 Num = 0;
		// Entities at the position and their listed components: the count shown.
		int32 NumAtPosition = 0;
		// Components at the position that neither a mesh nor an icon shows.
		int32 NumUnseenComponents = 0;

		uint64 EvaluatedFrame = 0;
		uint32 EvaluatedView = 0;
		int32 NumListed = 0;
		bool bDrawnInView = false;
		int32 FaceSlot = INDEX_NONE;
		bool bAnyHighlighted = false;
		TWeakObjectPtr<const verse::entity> Root;
	};

	struct FStackViewState
	{
		bool bActive = false;
		const UWorld* World = nullptr;
		FVector Anchor = FVector::ZeroVector;
		bool bInside = false;
		bool bOpen = false;
		bool bPinned = false;
		bool bSuppressed = false;
		bool bLogLayout = false;
		IconStackLayout::EForm Form = IconStackLayout::EForm::Arc;
		double HoverStart = 0.0;
		double LeaveTime = 0.0;
		double LastHoverTime = 0.0;
		FVector2D Cursor = FVector2D::ZeroVector;
		FVector2D SlateCursor = FVector2D::ZeroVector;
		FBox2D BadgeRect = FBox2D(ForceInit);
		IconStackLayout::FTarget Aimed;
		TWeakObjectPtr<const verse::entity> Root;
		// Entities opened one inside the other, below the stack's top.
		TArray<TWeakObjectPtr<const verse::entity>> OpenedPath;
		// The entity whose elements are shown. Null: entities with no common parent at the position.
		TWeakObjectPtr<const verse::entity> Current;
		FString BackName;
		// What the stack covered before a step in or out: the cursor may be outside the new bounds.
		FBox2D KeptBounds = FBox2D(ForceInit);
		uint64 ItemsFrame = 0;
		uint32 ContentHash = 0;
		TArray<IconStackLayout::FItem> Items;
		IconStackLayout::FLayout Layout;
	};

	class FIconStackRegistry
	{
	public:
		void Register(IIconStackMember& Member);
		void Unregister(IIconStackMember& Member);
		void InvalidateHierarchy();
		void Shutdown();

		EIconStackRole GetRole(const IIconStackMember& Member, const FSceneView& View, uint32 ViewKey);
		const verse::entity* GetClickEntity(const IIconStackMember& Member, EIconStackRole Role) const;
		FBox2D GetFaceHoverRect(const IIconStackMember& Member, const FBox2D& FaceRect, float TextScale) const;
		void DrawHUD(const IIconStackMember& Member, EIconStackRole Role, const FBox2D& FaceRect, FCanvas& Canvas, IToolsContextRenderAPI& RenderAPI);
		FInputRayHit OpenHoverHitTest(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey) const;
		ESelectorHoverClaim GetOpenStackClaim(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey) const;
		void OnHoverUpdate(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey);
		void OnHoverExit(const IIconStackMember& Member);
		bool OnMouseButtonDown(const FPointerEvent& MouseEvent);
		bool OnMouseButtonUp(const FPointerEvent& MouseEvent);
		bool OnEscape();
		void CloseAllStacks();
		void Dump();

	private:
		void Update();
		int32 FindStack(const UWorld* World, const FVector& Position, double CellSize, double Tolerance) const;
		int32 FindOrAddStack(const UWorld* World, const FVector& Position, double CellSize, double Tolerance);
		void RefreshEntries(FMemberSlot& Slot);
		void RefreshShownEntries(FMemberSlot& Slot, bool bEnforceAccess);
		void RefreshSortKey(FMemberSlot& Slot);
		void SortStack(const FStack& Stack);
		void GatherTops(const FStack& Stack, FTopEntities& OutTops) const;
		void RefreshNumAtPosition(FStack& Stack);
		void RefreshVisibility(FMemberSlot& Slot, const FSceneView& View, uint32 ViewKey);
		bool IsVisible(FMemberSlot& Slot, const FSceneView& View, uint32 ViewKey);
		bool IsListed(FMemberSlot& Slot, const FSceneView& View, uint32 ViewKey);
		void Evaluate(FStack& Stack, const FSceneView& View, uint32 ViewKey);
		const FStack* FindStackOf(const IIconStackMember& Member) const;
		bool IsStateFor(const FStackViewState& State, const FStack& Stack) const;
		bool IsCoveredByOpenStack(const FStackViewState& State, const IIconStackMember& Member, const FStack& Stack, const FSceneView& View) const;
		void Advance(FStackViewState& State);
		void Open(FStackViewState& State);
		void Close(FStackViewState& State);
		void ShowOtherEntity(FStackViewState& State);
		void RefreshItems(FStackViewState& State, const FStack& Stack);
		FString GetCaption(const FStackViewState& State, uint32 ViewKey) const;
		void LogLayout(const FStackViewState& State) const;
		void EnsureTicker();
		bool TickPending(float DeltaTime);

		TArray<FMemberSlot> Slots;
		TArray<int32> FreeSlots;
		TArray<FStack> Stacks;
		TArray<int32> StackMembers;
		TMap<FCellKey, int32> Cells;
		uint64 UpdatedFrame = 0;
		bool bHierarchyDirty = false;
		UE::Editor::DataStorage::RowHandle LastEditingScope = UE::Editor::DataStorage::InvalidRowHandle;
		bool bLastEnforceAccess = false;

		TMap<uint32, FStackViewState> ViewStates;
		uint32 LastHoveredView = 0;
		bool bConsumeNextRelease = false;
		FTSTicker::FDelegateHandle TickerHandle;
		TSharedPtr<IInputProcessor> InputWatcher;
	};

	FIconStackRegistry& GetRegistry();

	bool IsHighlighted(UE::Editor::DataStorage::RowHandle Row);
	bool IsOwnRowSelected(UE::Editor::DataStorage::RowHandle Row);
	bool IsObjectSelected(const UObject* Object);
	FString GetDisplayName(const verse::entity* Entity);
	bool IsSamePosition(const FVector& A, const FVector& B);
	const verse::entity* NarrowCommonAncestor(const verse::entity* Ancestor, const verse::entity& Entity);
	bool IsEntityReadable(const verse::entity& Entity);
	const verse::entity* GetStackRoot(const verse::entity* CommonAncestor, const FVector& Anchor);
	bool IsAtStackPosition(const verse::entity& Entity, const FVector& Anchor);
	bool IsListedComponent(const verse::component& Component);
}
