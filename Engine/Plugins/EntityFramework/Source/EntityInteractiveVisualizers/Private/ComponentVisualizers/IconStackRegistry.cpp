// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ComponentVisualizers/IconStackRegistry.h"

#include "AccessSpecifier/VerseAccessUtil.h"
#include "Algo/Sort.h"
#include "Bounded.h"
#include "CanvasTypes.h"
#include "ClassViewerFilter.h"
#include "ClassViewerModule.h"
#include "Component.h"
#include "ComponentVisualizers/ComponentIconStacks.h"
#include "ComponentVisualizers/ComponentVisualizerFactory.h"
#include "ComponentVisualizers/DefaultComponentIcon.h"
#include "DataStorage/Features.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "EditorViewportClient.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementSelectionColumns.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityTypedElementSupport.h"
#include "Framework/Application/IInputProcessor.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "InputState.h"
#include "Misc/StringBuilder.h"
#include "Modules/ModuleManager.h"
#include "ReplicationEntityComponent.h"
#include "SceneGraphEditorUtil.h"
#include "SceneGraphUtil.h"
#include "SceneView.h"
#include "SceneViewStateReference.h"
#include "Selection.h"
#include "TextureResource.h"
#include "ToolContextInterfaces.h"
#include "TransformEntityComponent.h"
#include "VisualizerInterfaces.h"
#include "VisualizerRowUtils.h"

namespace UE::InteractiveVisualizers::Entity::IconStackPrivate
{
	using namespace UE::Editor::DataStorage;
	using namespace IconStackLayout;

	DEFINE_LOG_CATEGORY(LogEntityIconStacks);

	// Two icons, or one icon with a component nothing else shows.
	bool IsStack(const FStack& Stack)
	{
		return Stack.Num + Stack.NumUnseenComponents > 1;
	}

	FIconStackRegistry& GetRegistry()
	{
		static FIconStackRegistry Registry;
		return Registry;
	}

	void FIconStackRegistry::Register(IIconStackMember& Member)
	{
		check(IsInGameThread());
		const int32 SlotIndex = FreeSlots.IsEmpty() ? Slots.AddDefaulted() : FreeSlots.Pop(EAllowShrinking::No);
		Slots[SlotIndex] = FMemberSlot();
		Slots[SlotIndex].Member = &Member;
		Member.IconStackSlot = SlotIndex;
		InvalidateHierarchy();
	}

	void FIconStackRegistry::Unregister(IIconStackMember& Member)
	{
		check(IsInGameThread());
		if (Slots.IsValidIndex(Member.IconStackSlot) && Slots[Member.IconStackSlot].Member == &Member)
		{
			Slots[Member.IconStackSlot] = FMemberSlot();
			FreeSlots.Add(Member.IconStackSlot);
		}
		Member.IconStackSlot = INDEX_NONE;
		InvalidateHierarchy();
	}

	void FIconStackRegistry::InvalidateHierarchy()
	{
		bHierarchyDirty = true;
		UpdatedFrame = 0;
	}

	FAutoConsoleCommand CmdDump(TEXT("EntityIcons.Stack.Dump"), TEXT("Logs every icon stack of every world: count, position, root, entities."),
		FConsoleCommandDelegate::CreateLambda([]() { GetRegistry().Dump(); }));

	void FIconStackRegistry::Update()
	{
		if (UpdatedFrame == GFrameCounter + 1)
		{
			return;
		}
		UpdatedFrame = GFrameCounter + 1;
		const RowHandle EditingScope = Scope::GetCurrentScope();
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		const bool bEnforceAccess = Storage && UE::EntityEditor::AccessSpecifier::AreAccessSpecifiersEnforced(*Storage, EditingScope);
		const bool bRefreshHierarchy = bHierarchyDirty || LastEditingScope != EditingScope || bEnforceAccess != bLastEnforceAccess;
		bLastEnforceAccess = bEnforceAccess;
		bHierarchyDirty = false;
		LastEditingScope = EditingScope;

		Cells.Reset();
		Stacks.Reset();

		const double CellSize = 2.0 * PositionTolerance;
		for (FMemberSlot& Slot : Slots)
		{
			Slot.Stack = INDEX_NONE;
			Slot.NumShown = 0;
			if (Slot.Member == nullptr)
			{
				continue;
			}

			const verse::component* Component = ResolveObjectFromRow<verse::component>(Slot.Member->GetStackRow());
			const verse::entity* Entity = Component ? Component->GetEntity() : nullptr;
			if (bRefreshHierarchy || Slot.Entity.Get() != Entity)
			{
				Slot.EntriesFrame = 0;
				Slot.NumAtPositionDueFrame = 0;
				Slot.VisibleFrame = 0;
			}
			Slot.Component = Component;
			Slot.Entity = Entity;
			if (Entity == nullptr)
			{
				continue;
			}

			Slot.Position = UE::SceneGraphAPI::GetGlobalFTransform(Entity).GetTranslation();
			RefreshEntries(Slot);
			RefreshShownEntries(Slot, bEnforceAccess);
			if (Slot.NumShown == 0)
			{
				continue;
			}

			Slot.Stack = FindOrAddStack(Entity->GetWorld(), Slot.Position, CellSize, PositionTolerance);
			FStack& Stack = Stacks[Slot.Stack];
			++Stack.NumMembers;
			Stack.Num += Slot.NumShown;
			Stack.MembershipHash = HashCombineFast(Stack.MembershipHash, HashCombineFast(GetTypeHash(Slot.Member->IconStackSlot), GetTypeHash(Slot.NumShown)));
		}

		int32 Offset = 0;
		for (FStack& Stack : Stacks)
		{
			Stack.First = Offset;
			Offset += Stack.NumMembers;
			Stack.NumMembers = 0;
		}

		StackMembers.SetNumUninitialized(Offset, EAllowShrinking::No);
		for (int32 SlotIndex = 0; SlotIndex < Slots.Num(); ++SlotIndex)
		{
			if (Slots[SlotIndex].Stack != INDEX_NONE)
			{
				FStack& Stack = Stacks[Slots[SlotIndex].Stack];
				StackMembers[Stack.First + Stack.NumMembers++] = SlotIndex;
			}
		}

		for (FStack& Stack : Stacks)
		{
			if (Stack.Num > 1)
			{
				SortStack(Stack);
			}
			RefreshNumAtPosition(Stack);
		}

		// A state outlives its stack when members are hidden, moved or deleted: it must not keep covering other stacks.
		for (TPair<uint32, FStackViewState>& Pair : ViewStates)
		{
			FStackViewState& State = Pair.Value;
			if (State.bActive)
			{
				if (bRefreshHierarchy)
				{
					State.ItemsFrame = 0;
				}
				const int32 StackIndex = FindStack(State.World, State.Anchor, CellSize, PositionTolerance);
				if (StackIndex == INDEX_NONE || !IsStack(Stacks[StackIndex]))
				{
					Close(State);
				}
				else
				{
					Advance(State);
				}
			}
		}
	}

	int32 FIconStackRegistry::FindStack(const UWorld* World, const FVector& Position, double CellSize, double Tolerance) const
	{
		const FVector Scaled = Position / CellSize;
		const FIntVector Base(FMath::RoundToInt(Scaled.X), FMath::RoundToInt(Scaled.Y), FMath::RoundToInt(Scaled.Z));
		const FIntVector Side(Scaled.X >= Base.X ? 1 : -1, Scaled.Y >= Base.Y ? 1 : -1, Scaled.Z >= Base.Z ? 1 : -1);
		const double ToleranceSquared = Tolerance * Tolerance;

		// A position within the tolerance lies in the cell or in a neighbour on the side of the fraction.
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FIntVector Cell = Base + FIntVector((Corner & 1) ? Side.X : 0, (Corner & 2) ? Side.Y : 0, (Corner & 4) ? Side.Z : 0);
			if (const int32* FirstInCell = Cells.Find(FCellKey{ World, Cell }))
			{
				for (int32 StackIndex = *FirstInCell; StackIndex != INDEX_NONE; StackIndex = Stacks[StackIndex].NextInCell)
				{
					if (FVector::DistSquared(Stacks[StackIndex].Anchor, Position) <= ToleranceSquared)
					{
						return StackIndex;
					}
				}
			}
		}
		return INDEX_NONE;
	}

	int32 FIconStackRegistry::FindOrAddStack(const UWorld* World, const FVector& Position, double CellSize, double Tolerance)
	{
		const int32 Found = FindStack(World, Position, CellSize, Tolerance);
		if (Found != INDEX_NONE)
		{
			return Found;
		}

		const FVector Scaled = Position / CellSize;
		const FIntVector Base(FMath::RoundToInt(Scaled.X), FMath::RoundToInt(Scaled.Y), FMath::RoundToInt(Scaled.Z));
		const int32 NewIndex = Stacks.AddDefaulted();
		FStack& NewStack = Stacks[NewIndex];
		NewStack.World = World;
		NewStack.Anchor = Position;
		int32& FirstInCell = Cells.FindOrAdd(FCellKey{ World, Base }, INDEX_NONE);
		NewStack.NextInCell = FirstInCell;
		FirstInCell = NewIndex;
		return NewIndex;
	}

	void FIconStackRegistry::SortStack(const FStack& Stack)
	{
		for (int32 Index = Stack.First; Index < Stack.First + Stack.NumMembers; ++Index)
		{
			RefreshSortKey(Slots[StackMembers[Index]]);
		}

		TArrayView<int32> Members(StackMembers.GetData() + Stack.First, Stack.NumMembers);
		Algo::Sort(Members, [this](int32 A, int32 B)
		{
			const FMemberSlot& SlotA = Slots[A];
			const FMemberSlot& SlotB = Slots[B];
			// The first member is the face: a default icon only when there is no other.
			const bool bIsDefaultA = SlotA.Member->StandsForSharedTransform();
			const bool bIsDefaultB = SlotB.Member->StandsForSharedTransform();
			if (bIsDefaultA != bIsDefaultB)
			{
				return bIsDefaultB;
			}
			if (SlotA.Depth != SlotB.Depth)
			{
				return SlotA.Depth < SlotB.Depth;
			}
			const int32 LabelOrder = SlotA.Label.Compare(SlotB.Label, ESearchCase::IgnoreCase);
			return LabelOrder != 0 ? LabelOrder < 0 : SlotA.Member->GetStackRow() < SlotB.Member->GetStackRow();
		});
	}

	void FIconStackRegistry::RefreshVisibility(FMemberSlot& Slot, const FSceneView& View, uint32 ViewKey)
	{
		if (Slot.VisibleFrame != GFrameCounter + 1 || Slot.VisibleView != ViewKey)
		{
			Slot.VisibleFrame = GFrameCounter + 1;
			Slot.VisibleView = ViewKey;
			const bool bHasShownEntry = Slot.Member != nullptr && Slot.NumShown > 0;
			Slot.bVisible = bHasShownEntry && Slot.Member->IsVisibleInView(View);
			Slot.bListed = Slot.bVisible || (bHasShownEntry && Slot.Member->IsListedInView(View));
		}
	}

	bool FIconStackRegistry::IsVisible(FMemberSlot& Slot, const FSceneView& View, uint32 ViewKey)
	{
		RefreshVisibility(Slot, View, ViewKey);
		return Slot.bVisible;
	}

	bool FIconStackRegistry::IsListed(FMemberSlot& Slot, const FSceneView& View, uint32 ViewKey)
	{
		RefreshVisibility(Slot, View, ViewKey);
		return Slot.bListed;
	}

	void FIconStackRegistry::Evaluate(FStack& Stack, const FSceneView& View, uint32 ViewKey)
	{
		if (Stack.EvaluatedFrame == GFrameCounter + 1 && Stack.EvaluatedView == ViewKey)
		{
			return;
		}

		Stack.EvaluatedFrame = GFrameCounter + 1;
		Stack.EvaluatedView = ViewKey;
		Stack.NumListed = 0;
		Stack.bDrawnInView = false;
		Stack.FaceSlot = INDEX_NONE;
		Stack.bAnyHighlighted = false;
		Stack.Root.Reset();

		const verse::entity* CommonAncestor = nullptr;
		bool bHasAncestor = false;
		int32 NumListedSlots = 0;
		int32 FirstDrawnAlone = INDEX_NONE;
		int32 SelectedSlot = INDEX_NONE;
		int32 FirstHighlighted = INDEX_NONE;
		int32 NumHighlighted = 0;
		for (int32 Index = Stack.First; Index < Stack.First + Stack.NumMembers; ++Index)
		{
			const int32 SlotIndex = StackMembers[Index];
			FMemberSlot& Slot = Slots[SlotIndex];
			if (!IsListed(Slot, View, ViewKey))
			{
				continue;
			}

			++NumListedSlots;
			Stack.NumListed += Slot.NumShown;
			for (const FStackEntry& Entry : Slot.Entries)
			{
				const verse::entity* Entity = Entry.bShown ? Entry.Entity.Get() : nullptr;
				if (Entity != nullptr)
				{
					CommonAncestor = bHasAncestor ? NarrowCommonAncestor(CommonAncestor, *Entity) : Entity;
					bHasAncestor = true;
				}
			}

			const RowHandle Row = Slot.Member->GetStackRow();
			if (Stack.FaceSlot == INDEX_NONE)
			{
				Stack.FaceSlot = SlotIndex;
			}
			if (FirstDrawnAlone == INDEX_NONE && Slot.bVisible)
			{
				FirstDrawnAlone = SlotIndex;
			}
			if (IsHighlighted(Row))
			{
				++NumHighlighted;
				FirstHighlighted = FirstHighlighted == INDEX_NONE ? SlotIndex : FirstHighlighted;
			}
			if (SelectedSlot == INDEX_NONE && IsOwnRowSelected(Row))
			{
				SelectedSlot = SlotIndex;
			}
		}

		Stack.bAnyHighlighted = NumHighlighted > 0;

		// With no icon drawn on its own, nothing marks the position: the stack is not drawn either.
		Stack.bDrawnInView = FirstDrawnAlone != INDEX_NONE;
		if (FirstDrawnAlone != INDEX_NONE)
		{
			Stack.FaceSlot = FirstDrawnAlone;
		}

		if (SelectedSlot != INDEX_NONE)
		{
			Stack.FaceSlot = SelectedSlot;
		}
		else if (NumHighlighted > 0 && NumHighlighted < NumListedSlots)
		{
			Stack.FaceSlot = FirstHighlighted;
		}

		if (Stack.NumListed > 1)
		{
			Stack.Root = GetStackRoot(CommonAncestor, Stack.Anchor);
		}
	}

	const FStack* FIconStackRegistry::FindStackOf(const IIconStackMember& Member) const
	{
		const int32 StackIndex = Slots.IsValidIndex(Member.IconStackSlot) ? Slots[Member.IconStackSlot].Stack : INDEX_NONE;
		return Stacks.IsValidIndex(StackIndex) ? &Stacks[StackIndex] : nullptr;
	}

	const verse::entity* FIconStackRegistry::GetClickEntity(const IIconStackMember& Member, EIconStackRole Role) const
	{
		const FStack* Stack = Role == EIconStackRole::Face ? FindStackOf(Member) : nullptr;
		return Stack ? Stack->Root.Get() : nullptr;
	}

	EIconStackRole FIconStackRegistry::GetRole(const IIconStackMember& Member, const FSceneView& View, uint32 ViewKey)
	{
		if (!IconStacks::IsEnabled())
		{
			return Member.IsVisibleInView(View) ? EIconStackRole::Single : EIconStackRole::Hidden;
		}

		Update();

		if (!Slots.IsValidIndex(Member.IconStackSlot))
		{
			return Member.IsVisibleInView(View) ? EIconStackRole::Single : EIconStackRole::Hidden;
		}

		FMemberSlot& Slot = Slots[Member.IconStackSlot];
		const bool bDrawnAlone = IsVisible(Slot, View, ViewKey);
		if (!Stacks.IsValidIndex(Slot.Stack) || !IsStack(Stacks[Slot.Stack]))
		{
			return bDrawnAlone ? EIconStackRole::Single : EIconStackRole::Hidden;
		}

		FStack& Stack = Stacks[Slot.Stack];
		Evaluate(Stack, View, ViewKey);
		if (Stack.NumListed + Stack.NumUnseenComponents < 2 || !Stack.bDrawnInView)
		{
			return bDrawnAlone ? EIconStackRole::Single : EIconStackRole::Hidden;
		}
		if (Stack.FaceSlot != Member.IconStackSlot)
		{
			return EIconStackRole::Hidden;
		}

		FStackViewState* State = ViewStates.Find(ViewKey);
		if (State == nullptr || !State->bActive)
		{
			return EIconStackRole::Face;
		}
		if (!IsStateFor(*State, Stack))
		{
			return State->bOpen && IsCoveredByOpenStack(*State, Member, Stack, View) ? EIconStackRole::Hidden : EIconStackRole::Face;
		}

		Advance(*State);
		return State->bOpen ? EIconStackRole::Open : EIconStackRole::Face;
	}

	void FIconStackRegistry::Dump()
	{
		Update();
		TMap<const UWorld*, TArray<int32>> StacksPerWorld;
		for (int32 StackIndex = 0; StackIndex < Stacks.Num(); ++StackIndex)
		{
			StacksPerWorld.FindOrAdd(Stacks[StackIndex].World).Add(StackIndex);
		}

		for (TPair<const UWorld*, TArray<int32>>& Pair : StacksPerWorld)
		{
			TArray<int32>& WorldStacks = Pair.Value;
			WorldStacks.Sort([this](int32 A, int32 B) { return Stacks[A].Num > Stacks[B].Num; });
			int32 NumIcons = 0;
			int32 NumStacked = 0;
			int32 NumStacks = 0;
			TMap<int32, int32> Histogram;
			for (const int32 StackIndex : WorldStacks)
			{
				const int32 Num = Stacks[StackIndex].Num;
				NumIcons += Num;
				++Histogram.FindOrAdd(Num);
				if (IsStack(Stacks[StackIndex]))
				{
					++NumStacks;
					NumStacked += Num;
				}
			}
			Histogram.KeySort(TLess<int32>());
			TStringBuilder<256> HistogramText;
			for (const TPair<int32, int32>& Bucket : Histogram)
			{
				HistogramText << Bucket.Key << TEXT('x') << Bucket.Value << TEXT(' ');
			}
			UE_LOGF(LogEntityIconStacks, Display, "Stack dump world=%ls icons=%d positions=%d stacks=%d stacked_icons=%d sizes=%ls",
				*GetPathNameSafe(Pair.Key), NumIcons, WorldStacks.Num(), NumStacks, NumStacked, HistogramText.ToString());
			for (const int32 StackIndex : WorldStacks)
			{
				const FStack& Stack = Stacks[StackIndex];
				if (!IsStack(Stack))
				{
					continue;
				}
				TStringBuilder<512> Names;
				int32 NumDefault = 0;
				int32 NumNamed = 0;
				const verse::entity* CommonAncestor = nullptr;
				bool bHasAncestor = false;
				for (int32 Index = Stack.First; Index < Stack.First + Stack.NumMembers; ++Index)
				{
					const FMemberSlot& Slot = Slots[StackMembers[Index]];
					NumDefault += Slot.Member && Slot.Member->StandsForSharedTransform() ? Slot.NumShown : 0;
					for (const FStackEntry& Entry : Slot.Entries)
					{
						const verse::entity* Entity = Entry.bShown ? Entry.Entity.Get() : nullptr;
						if (Entity == nullptr)
						{
							continue;
						}
						CommonAncestor = bHasAncestor ? NarrowCommonAncestor(CommonAncestor, *Entity) : Entity;
						bHasAncestor = true;
						if (NumNamed < 8)
						{
							Names << (NumNamed > 0 ? TEXT(", ") : TEXT("")) << GetDisplayName(Entity);
							++NumNamed;
						}
					}
				}
				const FString RootName = GetDisplayName(GetStackRoot(CommonAncestor, Stack.Anchor));
				UE_LOGF(LogEntityIconStacks, Display, "Stack n=%d shown=%d unseen=%d default=%d at=(%.1f,%.1f,%.1f) root='%ls' %ls", Stack.Num, Stack.NumAtPosition, Stack.NumUnseenComponents, NumDefault,
					Stack.Anchor.X, Stack.Anchor.Y, Stack.Anchor.Z, *RootName, Names.ToString());
			}
		}
	}

	constexpr int32 SortKeyRefreshFrames = 30;

	const ICoreProvider* GetDataStorage()
	{
		return GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	}

	bool IsHighlighted(RowHandle Row)
	{
		const ICoreProvider* DataStorage = GetDataStorage();
		return DataStorage != nullptr && DataStorage->HasColumns<FEntityComponentVisualizerSelectedTag>(Row);
	}

	bool IsOwnRowSelected(RowHandle Row)
	{
		const ICoreProvider* DataStorage = GetDataStorage();
		return DataStorage != nullptr && DataStorage->HasColumns<FTypedElementSelectionColumn>(Row);
	}

	// In any selection set: an asset editor's entities are selected in its own.
	bool IsObjectSelected(const UObject* Object)
	{
		const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		return Object != nullptr && Compatibility != nullptr && IsOwnRowSelected(Compatibility->FindRowWithCompatibleObject(Object));
	}

	FString GetEntityLabel(const verse::entity& Entity)
	{
		const ICoreProvider* DataStorage = GetDataStorage();
		const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		const RowHandle EntityRow = Compatibility ? Compatibility->FindRowWithCompatibleObject(&Entity) : InvalidRowHandle;
		const FTypedElementLabelColumn* Label = DataStorage && EntityRow != InvalidRowHandle ? DataStorage->GetColumn<FTypedElementLabelColumn>(EntityRow) : nullptr;
		return Label ? Label->Label : Entity.GetName();
	}

	// Entity labels end in "_<guid>_<number>", a uniquifier the Outliner does not show either.
	FString TrimUniqueSuffix(const FString& Label)
	{
		int32 LastUnderscore = INDEX_NONE;
		if (!Label.FindLastChar(TEXT('_'), LastUnderscore) || LastUnderscore + 1 >= Label.Len())
		{
			return Label;
		}

		for (int32 Index = LastUnderscore + 1; Index < Label.Len(); ++Index)
		{
			if (!FChar::IsDigit(Label[Index]))
			{
				return Label;
			}
		}

		const FString Head = Label.Left(LastUnderscore);
		int32 GuidUnderscore = INDEX_NONE;
		if (!Head.FindLastChar(TEXT('_'), GuidUnderscore) || GuidUnderscore == 0)
		{
			return Label;
		}

		const int32 GuidLength = Head.Len() - GuidUnderscore - 1;
		if (GuidLength < 8 || GuidLength > 16)
		{
			return Label;
		}

		for (int32 Index = GuidUnderscore + 1; Index < Head.Len(); ++Index)
		{
			if (!FChar::IsAlnum(Head[Index]) || FChar::IsUpper(Head[Index]))
			{
				return Label;
			}
		}

		return Head.Left(GuidUnderscore);
	}

	FString GetDisplayName(const verse::entity* Entity)
	{
		if (Entity == nullptr)
		{
			return FString();
		}

		FString Label = GetEntityLabel(*Entity);
		// The prefab editor's root is the prefab's class default object: the Outliner names it after the prefab.
		if (Entity->HasAnyFlags(RF_ClassDefaultObject))
		{
			Label.RemoveFromStart(TEXT("Default__"));
			Label.RemoveFromEnd(TEXT("_C"));
			return Label;
		}
		return TrimUniqueSuffix(Label);
	}

	int32 GetDepth(const verse::entity& Entity)
	{
		int32 Depth = 0;
		for (const verse::entity* Parent = Entity.GetParentNative(); Parent != nullptr; Parent = Parent->GetParentNative())
		{
			++Depth;
		}
		return Depth;
	}

	bool IsSamePosition(const FVector& A, const FVector& B)
	{
		return FVector::DistSquared(A, B) <= PositionTolerance * PositionTolerance;
	}

	bool IsAncestorOrSelf(const verse::entity& Ancestor, const verse::entity& Entity)
	{
		for (const verse::entity* Current = &Entity; Current != nullptr; Current = Current->GetParentNative())
		{
			if (Current == &Ancestor)
			{
				return true;
			}
		}
		return false;
	}

	const verse::entity* NarrowCommonAncestor(const verse::entity* Ancestor, const verse::entity& Entity)
	{
		while (Ancestor != nullptr && !IsAncestorOrSelf(*Ancestor, Entity))
		{
			Ancestor = Ancestor->GetParentNative();
		}
		return Ancestor;
	}

	bool IsReadableFromEditingScope(RowHandle Row, UE::EntityEditor::AccessSpecifier::EVisibleAs VisibleAs)
	{
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		return Storage == nullptr || !Storage->IsRowAvailable(Row)
			|| UE::EntityEditor::AccessSpecifier::CanReachValueFieldFromScope(*Storage, Scope::GetCurrentScope(), Row, VisibleAs).bAllowed;
	}

	bool IsEntityReadable(const verse::entity& Entity)
	{
		const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		return Compatibility == nullptr || IsReadableFromEditingScope(Compatibility->FindRowWithCompatibleObject(&Entity), UE::EntityEditor::AccessSpecifier::EVisibleAs::OwnClass);
	}

	const verse::entity* GetStackRoot(const verse::entity* CommonAncestor, const FVector& Anchor)
	{
		if (CommonAncestor == nullptr || CommonAncestor->IsRootEntity() || !IsEntityVisibleInEditor(*CommonAncestor) || !IsEntityReadable(*CommonAncestor))
		{
			return nullptr;
		}

		const FVector Position = UE::SceneGraphAPI::GetGlobalFTransform(CommonAncestor).GetTranslation();
		return IsSamePosition(Position, Anchor) ? CommonAncestor : nullptr;
	}

	bool IsAtStackPosition(const verse::entity& Entity, const FVector& Anchor)
	{
		return IsSamePosition(UE::SceneGraphAPI::GetGlobalFTransform(&Entity).GetTranslation(), Anchor) && IsEntityVisibleInEditor(Entity) && IsEntityReadable(Entity);
	}

	// The outermost ancestor reached without leaving the stack's position.
	const verse::entity* FindTopAtStackPosition(const verse::entity& Entity, const FVector& Anchor)
	{
		const verse::entity* Top = &Entity;
		for (const verse::entity* Parent = Top->GetParentNative(); Parent != nullptr; Parent = Parent->GetParentNative())
		{
			if (UE::SceneGraphUtil::IsTopRootEntityInWorld(Parent) || !IsAtStackPosition(*Parent, Anchor))
			{
				break;
			}
			Top = Parent;
		}
		return Top;
	}

	void ForEachChildAtStackPosition(const verse::entity& Entity, const FVector& Anchor, TFunctionRef<void(const verse::entity&)> Visitor)
	{
		FForEachEntityHelper::ForEachEntity(TNotNull<const verse::entity*>(&Entity),
			[&Anchor, &Visitor](TNotNull<const verse::entity*> Child)
			{
				if (IsAtStackPosition(*Child, Anchor))
				{
					Visitor(*Child);
				}
				return true;
			});
	}

	// Same tests as the Details panel: FEntityDetailsViewObjectFilter::FilterObjects.
	bool IsClassShownByEditor(const UClass& Class)
	{
		if (Class.HasAnyClassFlags(CLASS_Hidden))
		{
			return false;
		}

		FClassViewerModule* ClassViewer = FModuleManager::GetModulePtr<FClassViewerModule>("ClassViewer");
		if (ClassViewer == nullptr)
		{
			return true;
		}

		const TSharedPtr<IClassViewerFilter>& GlobalFilter = ClassViewer->GetGlobalClassViewerFilter();
		return !GlobalFilter.IsValid() || GlobalFilter->IsClassAllowed(FClassViewerInitializationOptions(), &Class, ClassViewer->CreateFilterFuncs());
	}

	// Every entity has a transform and a replication component: a stack does not list them.
	bool IsListedComponent(const verse::component& Component)
	{
		if (Component.IsA<verse::transform_component>() || Component.IsA<verse::replication_component>())
		{
			return false;
		}

		if (!IsClassShownByEditor(*Component.GetClass()))
		{
			return false;
		}

		const ICoreProvider* DataStorage = GetDataStorage();
		const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		const RowHandle Row = Compatibility ? Compatibility->FindRowWithCompatibleObject(&Component) : InvalidRowHandle;
		const FVisibleInEditorColumn* Visibility = DataStorage && DataStorage->IsRowAvailable(Row) ? DataStorage->GetColumn<FVisibleInEditorColumn>(Row) : nullptr;
		if (Visibility != nullptr && !Visibility->bIsVisibleInEditor)
		{
			return false;
		}

		return IsReadableFromEditingScope(Row, UE::EntityEditor::AccessSpecifier::EVisibleAs::Supertype);
	}

	void ForEachListedComponent(const verse::entity& Entity, TFunctionRef<void(const verse::component&)> Visitor)
	{
		FForEachEntityComponentHelper::ForEachComponent(TNotNull<const verse::entity*>(&Entity),
			[&Visitor](TNotNull<const verse::component*> Component)
			{
				if (IsListedComponent(*Component))
				{
					Visitor(*Component);
				}
				return true;
			});
	}

	// The entities below Entity at the stack's position, and the listed components of all of them.
	int32 CountBelow(const verse::entity& Entity, const FVector& Anchor)
	{
		int32 Num = 0;
		ForEachListedComponent(Entity, [&Num](const verse::component&) { ++Num; });
		ForEachChildAtStackPosition(Entity, Anchor, [&Num, &Anchor](const verse::entity& Child) { Num += 1 + CountBelow(Child, Anchor); });
		return Num;
	}

	using FIconComponents = TSet<const verse::component*, DefaultKeyFuncs<const verse::component*>, TInlineSetAllocator<16>>;

	struct FPositionCount
	{
		int32 Num = 0;
		int32 NumUnseenComponents = 0;
	};

	// Unseen: a listed component with no bounds and no icon of its own.
	void CountAtPosition(const verse::entity& Entity, const FVector& Anchor, const FIconComponents& IconComponents, FPositionCount& Count)
	{
		++Count.Num;
		ForEachListedComponent(Entity, [&Count, &IconComponents](const verse::component& Component)
		{
			++Count.Num;
			const bool bHasBounds = Component.GetClass()->ImplementsInterface(verse::bounded::StaticClass());
			if (!bHasBounds && !IconComponents.Contains(&Component))
			{
				++Count.NumUnseenComponents;
			}
		});
		ForEachChildAtStackPosition(Entity, Anchor, [&Anchor, &IconComponents, &Count](const verse::entity& Child)
		{
			CountAtPosition(Child, Anchor, IconComponents, Count);
		});
	}

	void SetIcon(FItem& Item, UTexture2D* Icon)
	{
		Item.Texture = Icon ? Icon->GetResource() : nullptr;
		Item.TextureSize = Item.Texture ? FVector2f(static_cast<float>(Item.Texture->GetSizeX()), static_cast<float>(Item.Texture->GetSizeY())) : FVector2f::ZeroVector;
	}

	const UObject* GetItemObject(const FItem& Item)
	{
		if (const verse::component* Component = Item.Component.Get())
		{
			return Component;
		}
		return Item.Entity.Get();
	}

	// Items are sorted again every frame: equal names need a fixed order.
	bool IsNameBefore(const FItem& A, const FItem& B)
	{
		const int32 Order = A.Name.Compare(B.Name, ESearchCase::IgnoreCase);
		return Order != 0 ? Order < 0 : GetNameSafe(GetItemObject(A)) < GetNameSafe(GetItemObject(B));
	}

	void FIconStackRegistry::RefreshEntries(FMemberSlot& Slot)
	{
		if (Slot.EntriesFrame != 0 && GFrameCounter - Slot.EntriesFrame < SortKeyRefreshFrames)
		{
			return;
		}

		Slot.EntriesFrame = FMath::Max<uint64>(GFrameCounter, 1);
		Slot.SortKeyFrame = 0;
		Slot.Entries.Reset();
		const verse::transform_component* SharedTransform = Slot.Member->StandsForSharedTransform() ? Cast<verse::transform_component>(Slot.Component.Get()) : nullptr;
		if (SharedTransform != nullptr)
		{
			ForEachEntityOfDefaultIcon(*SharedTransform, [&Slot](const verse::entity& SharingEntity)
			{
				Slot.Entries.AddDefaulted_GetRef().Entity = &SharingEntity;
				return true;
			});
		}
		else
		{
			Slot.Entries.AddDefaulted_GetRef().Entity = Slot.Entity;
		}
	}

	void FIconStackRegistry::RefreshShownEntries(FMemberSlot& Slot, bool bEnforceAccess)
	{
		for (FStackEntry& Entry : Slot.Entries)
		{
			const verse::entity* Entity = Entry.Entity.Get();
			Entry.bShown = Entity != nullptr && IsEntityVisibleInEditor(*Entity) && (!bEnforceAccess || IsEntityReadable(*Entity));
			Slot.NumShown += Entry.bShown ? 1 : 0;
		}
	}

	void FIconStackRegistry::RefreshSortKey(FMemberSlot& Slot)
	{
		if (Slot.SortKeyFrame != 0 && GFrameCounter - Slot.SortKeyFrame < SortKeyRefreshFrames)
		{
			return;
		}

		Slot.SortKeyFrame = FMath::Max<uint64>(GFrameCounter, 1);
		// A default icon may not stand for the entity that owns its transform.
		const verse::entity* Entity = Slot.Entries.IsEmpty() ? Slot.Entity.Get() : Slot.Entries[0].Entity.Get();
		Slot.Depth = Entity ? GetDepth(*Entity) : 0;
		Slot.Label = GetDisplayName(Entity);
	}

	// The outermost entities at the stack's position: what an open stack starts from.
	void FIconStackRegistry::GatherTops(const FStack& Stack, FTopEntities& OutTops) const
	{
		for (int32 Index = Stack.First; Index < Stack.First + Stack.NumMembers; ++Index)
		{
			for (const FStackEntry& Entry : Slots[StackMembers[Index]].Entries)
			{
				const verse::entity* Entity = Entry.bShown ? Entry.Entity.Get() : nullptr;
				if (Entity != nullptr)
				{
					OutTops.AddUnique(FindTopAtStackPosition(*Entity, Stack.Anchor));
				}
			}
		}
	}

	void FIconStackRegistry::RefreshNumAtPosition(FStack& Stack)
	{
		const int32 KeeperIndex = StackMembers[Stack.First];
		FMemberSlot& Keeper = Slots[KeeperIndex];
		const uint32 CountKey = HashCombineFast(GetTypeHash(Stack.Anchor), Stack.MembershipHash);
		if (Keeper.CountedMembershipHash != CountKey || GFrameCounter >= Keeper.NumAtPositionDueFrame)
		{
			Keeper.CountedMembershipHash = CountKey;
			// Every icon position is counted: spread them over the frames.
			const int32 Delay = Keeper.NumAtPositionDueFrame == 0 ? 1 + KeeperIndex % SortKeyRefreshFrames : SortKeyRefreshFrames;
			Keeper.NumAtPositionDueFrame = GFrameCounter + Delay;

			FIconComponents IconComponents;
			for (int32 Index = Stack.First; Index < Stack.First + Stack.NumMembers; ++Index)
			{
				IconComponents.Add(Slots[StackMembers[Index]].Component.Get());
			}

			FPositionCount Count;
			FTopEntities Tops;
			GatherTops(Stack, Tops);
			for (const verse::entity* Top : Tops)
			{
				CountAtPosition(*Top, Stack.Anchor, IconComponents, Count);
			}
			Keeper.NumAtPosition = Count.Num;
			Keeper.NumUnseenComponents = Count.NumUnseenComponents;
		}
		Stack.NumAtPosition = Keeper.NumAtPosition;
		Stack.NumUnseenComponents = Keeper.NumUnseenComponents;
	}

	void FIconStackRegistry::RefreshItems(FStackViewState& State, const FStack& Stack)
	{
		if (State.ItemsFrame == GFrameCounter + 1)
		{
			return;
		}
		State.ItemsFrame = GFrameCounter + 1;

		FTopEntities Tops;
		GatherTops(Stack, Tops);

		TMap<const verse::component*, const IIconStackMember*> IconPerComponent;
		for (int32 Index = Stack.First; Index < Stack.First + Stack.NumMembers; ++Index)
		{
			const FMemberSlot& Slot = Slots[StackMembers[Index]];
			if (!Slot.Member->StandsForSharedTransform())
			{
				IconPerComponent.Add(Slot.Component.Get(), Slot.Member);
			}
		}
		const verse::entity* Top = Tops.Num() == 1 ? Tops[0] : nullptr;

		// An opened entity may have been moved, hidden, deleted or given another parent since.
		for (int32 Index = 0; Index < State.OpenedPath.Num(); ++Index)
		{
			const verse::entity* Opened = State.OpenedPath[Index].Get();
			const verse::entity* Above = Index > 0 ? State.OpenedPath[Index - 1].Get() : Top;
			const bool bIsBelow = Opened != nullptr && (Above ? Opened->GetParentNative() == Above : Tops.Contains(Opened));
			if (!bIsBelow || !IsAtStackPosition(*Opened, Stack.Anchor))
			{
				State.OpenedPath.SetNum(Index);
				break;
			}
		}

		const verse::entity* Current = State.OpenedPath.IsEmpty() ? Top : State.OpenedPath.Last().Get();
		State.Current = Current;
		State.BackName.Reset();
		if (!State.OpenedPath.IsEmpty())
		{
			const verse::entity* Above = State.OpenedPath.Num() > 1 ? State.OpenedPath.Last(1).Get() : Top;
			State.BackName = Above ? GetDisplayName(Above) : FString(NoCommonParentName);
		}

		State.Items.Reset();
		UTexture2D* EntityIcon = GetDefaultEntityIcon();
		const auto AddEntity = [&State, &Stack, EntityIcon](const verse::entity& Entity)
		{
			FItem& Item = State.Items.AddDefaulted_GetRef();
			Item.Entity = &Entity;
			Item.Name = GetDisplayName(&Entity);
			Item.NumChildren = CountBelow(Entity, Stack.Anchor);
			SetIcon(Item, EntityIcon);
		};

		if (Current == nullptr)
		{
			for (const verse::entity* TopEntity : Tops)
			{
				AddEntity(*TopEntity);
			}
			Algo::Sort(State.Items, &IsNameBefore);
		}
		else
		{
			ForEachChildAtStackPosition(*Current, Stack.Anchor, AddEntity);
			Algo::Sort(State.Items, &IsNameBefore);

			const int32 NumEntities = State.Items.Num();
			UTexture2D* ComponentIcon = GetDefaultComponentIcon();
			ForEachListedComponent(*Current, [&State, &IconPerComponent, Current, ComponentIcon](const verse::component& Component)
			{
				FItem& Item = State.Items.AddDefaulted_GetRef();
				Item.Component = &Component;
				Item.Entity = Current;
				Item.Name = UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(Component.GetClass()).ToString();
				if (const IIconStackMember* const* Icon = IconPerComponent.Find(&Component))
				{
					Item.Texture = (*Icon)->GetIconResource(Item.TextureSize);
					Item.Color = (*Icon)->GetIconColor();
				}
				else
				{
					SetIcon(Item, ComponentIcon);
				}
			});
			Algo::Sort(MakeArrayView(State.Items.GetData() + NumEntities, State.Items.Num() - NumEntities), &IsNameBefore);
		}

		uint32 Hash = GetTypeHash(State.Current);
		for (FItem& Item : State.Items)
		{
			const UObject* Object = GetItemObject(Item);
			Item.bSelected = IsObjectSelected(Object);
			Hash = HashCombineFast(Hash, HashCombineFast(PointerHash(Object), GetTypeHash(Item.NumChildren)));
		}
		Hash = FMath::Max<uint32>(Hash, 1);
		State.bLogLayout |= Hash != State.ContentHash;
		State.ContentHash = Hash;
	}

	constexpr double OpenDelaySeconds = 0.25;
	constexpr double CloseDelaySeconds = 0.3;
	constexpr float CoverMargin = 8.0f;
	constexpr float BadgeAllowance = 20.0f;

	// Views that are not realtime draw only on request, and only one of them per frame: ask for realtime frames instead.
	static void RequestRedraw()
	{
		if (GEditor)
		{
			for (FEditorViewportClient* Client : GEditor->GetAllViewportClients())
			{
				if (Client != nullptr)
				{
					Client->RequestRealTimeFrames(2);
				}
			}
		}
	}

	static void InvalidateHitProxies()
	{
		if (GEditor)
		{
			GEditor->RedrawAllViewports(true);
		}
	}

	// An asset editor's viewport selects into its own selection set, not the level editor's.
	UTypedElementSelectionSet* FindSelectionSetOfView(uint32 ViewKey)
	{
		if (GEditor == nullptr)
		{
			return nullptr;
		}

		for (FEditorViewportClient* Client : GEditor->GetAllViewportClients())
		{
			const FSceneViewStateInterface* ViewState = Client ? Client->ViewState.GetForWorld(Client->GetWorld()) : nullptr;
			if (ViewState != nullptr && ViewState->GetViewKey() == ViewKey)
			{
				const FEditorModeTools* ModeTools = Client->GetModeTools();
				return ModeTools ? ModeTools->GetEditorSelectionSet() : nullptr;
			}
		}

		return nullptr;
	}

	// A viewport click on an entity first climbs to the outermost prefab instance; a name in an open stack means that entity.
	bool SelectEntityDirectly(const verse::entity* Entity, const FPointerEvent& MouseEvent, uint32 ViewKey)
	{
		UTypedElementSelectionSet* SelectionSet = FindSelectionSetOfView(ViewKey);
		if (SelectionSet == nullptr || Entity == nullptr || !IsEntityVisibleInEditor(*Entity) || !IsEntityReadable(*Entity))
		{
			return false;
		}

		const FTypedElementHandle Handle = UE::EntityTypedElementSupport::GetEntitySelectionElement(Entity);
		return IconStacks::SelectElementDirectly(*SelectionSet, Handle, MouseEvent, NSLOCTEXT("EntityIconStacks", "SelectEntity", "Select Entity"));
	}

	bool IsLevelEditorSelectionSet(const UTypedElementSelectionSet& SelectionSet)
	{
		const USelection* SelectedActors = GEditor ? GEditor->GetSelectedActors() : nullptr;
		return SelectedActors != nullptr && SelectedActors->GetElementSelectionSet() == &SelectionSet;
	}

	// Through the viewport, a gizmo over the item would take the press.
	bool SelectComponentDirectly(const verse::component* Component, const FPointerEvent& MouseEvent, uint32 ViewKey)
	{
		UTypedElementSelectionSet* SelectionSet = FindSelectionSetOfView(ViewKey);
		if (SelectionSet == nullptr || Component == nullptr || !IsListedComponent(*Component)
			|| !Component->GetEntity() || !IsEntityReadable(*Component->GetEntity()))
		{
			return false;
		}

		// The level editor's Outliner lists entities only.
		if (IsLevelEditorSelectionSet(*SelectionSet))
		{
			return SelectEntityDirectly(Component->GetEntity(), MouseEvent, ViewKey);
		}

		const FTypedElementHandle ComponentHandle = UE::EntityTypedElementSupport::AcquireTypedElementHandle(Component, true);
		const FTypedElementHandle Handle = ComponentHandle ? SelectionSet->GetSelectionElement(ComponentHandle, ETypedElementSelectionMethod::Primary) : FTypedElementHandle();
		return IconStacks::SelectElementDirectly(*SelectionSet, Handle, MouseEvent, NSLOCTEXT("EntityIconStacks", "SelectComponent", "Select Component"));
	}

	/** Clicks that open, switch or close a stack instead of selecting, and Escape on a pinned list. */
	class FStackInputWatcher final : public IInputProcessor
	{
	public:
		virtual void Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override
		{
		}

		virtual bool HandleMouseButtonDownEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override
		{
			return GetRegistry().OnMouseButtonDown(MouseEvent);
		}

		virtual bool HandleMouseButtonDoubleClickEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override
		{
			return GetRegistry().OnMouseButtonDown(MouseEvent);
		}

		virtual bool HandleMouseButtonUpEvent(FSlateApplication& SlateApp, const FPointerEvent& MouseEvent) override
		{
			return GetRegistry().OnMouseButtonUp(MouseEvent);
		}

		virtual bool HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override
		{
			return InKeyEvent.GetKey() == EKeys::Escape && GetRegistry().OnEscape();
		}

		virtual const TCHAR* GetDebugName() const override
		{
			return TEXT("EntityIconStacks");
		}
	};

	bool FIconStackRegistry::IsStateFor(const FStackViewState& State, const FStack& Stack) const
	{
		return State.bActive && State.World == Stack.World && IsSamePosition(State.Anchor, Stack.Anchor);
	}

	bool FIconStackRegistry::IsCoveredByOpenStack(const FStackViewState& State, const IIconStackMember& Member, const FStack& Stack, const FSceneView& View) const
	{
		if (!State.Layout.Bounds.bIsValid)
		{
			return false;
		}
		const TOptional<FBox2D> FaceRect = IconStacks::GetPixelRect(View, Stack.Anchor, Member.GetHalfExtentsInView(View, Stack.Anchor));
		if (!FaceRect.IsSet())
		{
			return false;
		}
		const FBox2D Covered(FaceRect->Min - FVector2D(0.0, BadgeAllowance), FaceRect->Max + FVector2D(BadgeAllowance, 0.0));
		return State.Layout.Bounds.ExpandBy(CoverMargin).Intersect(Covered);
	}

	FBox2D FIconStackRegistry::GetFaceHoverRect(const IIconStackMember& Member, const FBox2D& FaceRect, float TextScale) const
	{
		const FStack* Stack = FindStackOf(Member);
		FBox2D Rect = FaceRect;
		if (Stack != nullptr && FaceRect.bIsValid)
		{
			Rect += GetBadgeRect(FaceRect, Stack->NumAtPosition, TextScale);
		}
		return Rect;
	}

	void FIconStackRegistry::Open(FStackViewState& State)
	{
		State.bOpen = true;
		State.Form = EForm::Arc;
		State.bLogLayout = true;
		State.ContentHash = 0;
		State.Aimed = FTarget();
		InvalidateHitProxies();
		EnsureTicker();
	}

	void FIconStackRegistry::Close(FStackViewState& State)
	{
		if (State.bOpen)
		{
			InvalidateHitProxies();
		}
		State = FStackViewState();
	}

	void FIconStackRegistry::Advance(FStackViewState& State)
	{
		const double Now = FPlatformTime::Seconds();
		if (State.bInside || State.bPinned)
		{
			if (!State.bOpen && State.bInside && !State.bSuppressed && Now - State.HoverStart >= OpenDelaySeconds)
			{
				Open(State);
			}
		}
		else if (!State.bOpen || Now - State.LeaveTime >= CloseDelaySeconds)
		{
			Close(State);
		}
	}

	// Another entity replaces the one shown: back to an arc that follows hover.
	void FIconStackRegistry::ShowOtherEntity(FStackViewState& State)
	{
		State.KeptBounds += State.Layout.Bounds;
		State.Form = EForm::Arc;
		State.bPinned = false;
		State.ItemsFrame = 0;
		State.Aimed = FTarget();
		InvalidateHitProxies();
	}

	FString FIconStackRegistry::GetCaption(const FStackViewState& State, uint32 ViewKey) const
	{
		const FTarget& Aimed = State.Aimed;
		switch (Aimed.Kind)
		{
		case ETargetKind::Item:
			if (State.Items.IsValidIndex(Aimed.Item))
			{
				const FItem& Item = State.Items[Aimed.Item];
				if (Item.NumChildren > 0)
				{
					return FString::Printf(TEXT("%s\nclick opens it: %d inside"), *Item.Name, Item.NumChildren);
				}
				if (!Item.Component.IsValid())
				{
					return FString::Printf(TEXT("%s\nclick selects the entity"), *Item.Name);
				}

				const UTypedElementSelectionSet* SelectionSet = FindSelectionSetOfView(ViewKey);
				const bool bSelectsEntity = SelectionSet != nullptr && IsLevelEditorSelectionSet(*SelectionSet);
				return FString::Printf(TEXT("%s\nclick selects %s"), *Item.Name, bSelectsEntity ? TEXT("its entity") : TEXT("the component"));
			}
			return FString();

		case ETargetKind::More:
			return FString::Printf(TEXT("Show all %d"), State.Items.Num());

		case ETargetKind::Back:
			return FString::Printf(TEXT("Back to %s"), *State.BackName);

		case ETargetKind::Origin:
			return State.Current.IsValid() ? FString::Printf(TEXT("%s\nclick selects the entity"), *GetDisplayName(State.Current.Get())) : FString(TEXT("No common parent at this position"));

		default:
			return FString();
		}
	}

	void FIconStackRegistry::LogLayout(const FStackViewState& State) const
	{
		const FLayout& Layout = State.Layout;
		const FVector2D Back = Layout.BackRect.bIsValid ? Layout.BackRect.GetCenter() : FVector2D::ZeroVector;
		UE_LOGF(LogEntityIconStacks, Verbose, "Open stack form=%d below=%d items=%d placed=%d more=%d left=%d origin=(%.0f,%.0f) root='%ls' rootat=(%.0f,%.0f) back='%ls' backat=(%.0f,%.0f)",
			static_cast<int32>(Layout.Form), Layout.bBelow ? 1 : 0, State.Items.Num(), Layout.Placed.Num(), Layout.NumMore, Layout.NumLeft,
			Layout.Origin.X, Layout.Origin.Y, *Layout.RootName, Layout.RootRect.GetCenter().X, Layout.RootRect.GetCenter().Y, *State.BackName, Back.X, Back.Y);
		for (const FPlaced& Placed : Layout.Placed)
		{
			const FVector2D Icon = Placed.IconRect.GetCenter();
			const FVector2D Label = Placed.LabelRect.bIsValid ? Placed.LabelRect.GetCenter() : Icon;
			const FItem* Item = State.Items.IsValidIndex(Placed.Item) ? &State.Items[Placed.Item] : nullptr;
			UE_LOGF(LogEntityIconStacks, Verbose, "Open stack item index=%d name='%ls' component=%d inside=%d icon=(%.0f,%.0f) label=(%.0f,%.0f)",
				Placed.Item, *Placed.Name, Item && Item->Component.IsValid() ? 1 : 0, Item ? Item->NumChildren : 0, Icon.X, Icon.Y, Label.X, Label.Y);
		}
	}

	void FIconStackRegistry::DrawHUD(const IIconStackMember& Member, EIconStackRole Role, const FBox2D& FaceRect, FCanvas& Canvas, IToolsContextRenderAPI& RenderAPI)
	{
		Update();
		const FSceneView* View = RenderAPI.GetSceneView();
		const uint32 ViewKey = RenderAPI.GetCameraState().ViewKey.Get(0);
		const int32 StackIndex = Slots.IsValidIndex(Member.IconStackSlot) ? Slots[Member.IconStackSlot].Stack : INDEX_NONE;
		if (View == nullptr || !Stacks.IsValidIndex(StackIndex))
		{
			return;
		}

		const FBox2D ViewRect(FVector2D(View->UnscaledViewRect.Min), FVector2D(View->UnscaledViewRect.Max));
		const float TextScale = FMath::Max(Canvas.GetDPIScale(), 0.01f);
		FStack& Stack = Stacks[StackIndex];
		Evaluate(Stack, *View, ViewKey);
		FStackViewState* State = ViewStates.Find(ViewKey);
		const bool bOwnState = State != nullptr && IsStateFor(*State, Stack);

		if (Role == EIconStackRole::Face)
		{
			if (!FaceRect.bIsValid)
			{
				return;
			}
			const FLinearColor Color = Stack.bAnyHighlighted ? GEngine->GetSelectedMaterialColor() : FLinearColor(0.85f, 0.85f, 0.85f);
			DrawBadge(Canvas, FaceRect, Stack.NumAtPosition, Color);
			if (bOwnState)
			{
				State->Root = Stack.Root;
				State->BadgeRect = GetBadgeRect(FaceRect, Stack.NumAtPosition, TextScale);
				if (State->bInside)
				{
					const float Progress = State->bSuppressed ? -1.0f : static_cast<float>((FPlatformTime::Seconds() - State->HoverStart) / OpenDelaySeconds);
					DrawHoverCue(Canvas, FaceRect, Stack.NumAtPosition, Progress);
					const verse::entity* Root = Stack.Root.Get();
					const FStackEntry* FaceEntry = Slots.IsValidIndex(Stack.FaceSlot)
						? Slots[Stack.FaceSlot].Entries.FindByPredicate([](const FStackEntry& Entry) { return Entry.bShown; })
						: nullptr;
					const verse::entity* ClickTarget = Root ? Root : FaceEntry ? FaceEntry->Entity.Get() : nullptr;
					const FString Caption = FString::Printf(TEXT("%s\nclick selects it, rest to open"), *GetDisplayName(ClickTarget));
					FBox2D Covered = FaceRect;
					Covered += State->BadgeRect;
					DrawCaption(Canvas, Covered, ViewRect, Caption);
				}
			}
			return;
		}

		if (Role != EIconStackRole::Open || !bOwnState)
		{
			return;
		}

		RefreshItems(*State, Stack);
		State->Root = Stack.Root;
		FInputs Inputs;
		Inputs.Items = State->Items;
		Inputs.RootName = State->Current.IsValid() ? GetDisplayName(State->Current.Get()) : FString(NoCommonParentName);
		Inputs.BackName = State->BackName.IsEmpty() ? FString() : FString::Printf(TEXT("< %s"), *State->BackName);
		Inputs.ViewRect = ViewRect;
		Inputs.TextScale = TextScale;
		Inputs.bOpenedFromArc = State->bPinned;
		const FVector4 Clip = View->WorldToScreen(Stack.Anchor);
		if (Clip.W <= 0.0 || !View->ScreenToPixel(Clip, Inputs.Origin) || !ViewRect.IsInside(Inputs.Origin))
		{
			Close(*State);
			return;
		}

		if (State->Form == EForm::List)
		{
			BuildList(Inputs, State->Layout);
		}
		else
		{
			BuildArc(Inputs, State->Layout);
		}
		if (State->bLogLayout && !Canvas.IsHitTesting())
		{
			State->bLogLayout = false;
			LogLayout(*State);
		}

		const verse::entity* Current = State->Current.Get();
		DrawOpenStack(Canvas, State->Layout, State->Items, State->Aimed, Current, IsObjectSelected(Current));
		DrawCaption(Canvas, State->Layout.Bounds, ViewRect, GetCaption(*State, ViewKey));
	}

	FInputRayHit FIconStackRegistry::OpenHoverHitTest(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey) const
	{
		const FStackViewState* State = ViewStates.Find(ViewKey);
		const FStack* Stack = FindStackOf(Member);
		if (State == nullptr || Stack == nullptr || !State->bOpen || !IsStateFor(*State, *Stack) || !Ray.bHas2D || !State->Layout.Bounds.bIsValid)
		{
			return FInputRayHit();
		}

		const bool bIsInside = State->Layout.Bounds.ExpandBy(HoverMargin).IsInside(Ray.ScreenPosition)
			|| (State->KeptBounds.bIsValid && State->KeptBounds.ExpandBy(HoverMargin).IsInside(Ray.ScreenPosition));
		// Depth 0: an open stack sits in front of everything it covers.
		return bIsInside ? FInputRayHit(0.0) : FInputRayHit();
	}

	ESelectorHoverClaim FIconStackRegistry::GetOpenStackClaim(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey) const
	{
		const FStackViewState* State = ViewStates.Find(ViewKey);
		const FStack* Stack = FindStackOf(Member);
		if (!State || !Stack || !State->bOpen || !IsStateFor(*State, *Stack) || !Ray.bHas2D || !State->Layout.Bounds.bIsValid)
		{
			return ESelectorHoverClaim::None;
		}

		switch (FindTarget(State->Layout, Ray.ScreenPosition).Kind)
		{
		case ETargetKind::None:
			return ESelectorHoverClaim::None;
		case ETargetKind::Panel:
			return ESelectorHoverClaim::OverSelectedTargets;
		default:
			return ESelectorHoverClaim::OverGizmos;
		}
	}

	void FIconStackRegistry::OnHoverUpdate(const IIconStackMember& Member, const FInputDeviceRay& Ray, uint32 ViewKey)
	{
		const FStack* Stack = FindStackOf(Member);
		if (Stack == nullptr)
		{
			return;
		}

		FStackViewState& State = ViewStates.FindOrAdd(ViewKey);
		if (!IsStateFor(State, *Stack))
		{
			if (State.bPinned)
			{
				return;
			}
			Close(State);
			State.bActive = true;
			State.World = Stack->World;
			State.Anchor = Stack->Anchor;
			State.HoverStart = FPlatformTime::Seconds();
			UE_LOGF(LogEntityIconStacks, Verbose, "Hover start view=%u", ViewKey);
		}

		LastHoveredView = ViewKey;
		const bool bWasInside = State.bInside;
		State.bInside = true;
		State.LastHoverTime = FPlatformTime::Seconds();
		if (Ray.bHas2D)
		{
			State.Cursor = Ray.ScreenPosition;
		}
		if (FSlateApplication::IsInitialized())
		{
			State.SlateCursor = FVector2D(FSlateApplication::Get().GetCursorPos());
		}

		// ItemsFrame: the layout is the new entity's only once its items are built.
		if (State.KeptBounds.bIsValid && State.ItemsFrame != 0 && State.Layout.Bounds.ExpandBy(HoverMargin).IsInside(State.Cursor))
		{
			State.KeptBounds = FBox2D(ForceInit);
		}

		const FTarget Aimed = State.bOpen ? FindTarget(State.Layout, State.Cursor) : FTarget();
		if (!bWasInside || !(Aimed == State.Aimed))
		{
			State.Aimed = Aimed;
			RequestRedraw();
		}
		EnsureTicker();
	}

	void FIconStackRegistry::OnHoverExit(const IIconStackMember& Member)
	{
		FStackViewState* State = ViewStates.Find(LastHoveredView);
		const FStack* Stack = FindStackOf(Member);
		if (State != nullptr && Stack != nullptr && IsStateFor(*State, *Stack))
		{
			State->bInside = false;
			State->LeaveTime = FPlatformTime::Seconds();
			State->Aimed = FTarget();
			RequestRedraw();
			EnsureTicker();
		}
	}

	bool FIconStackRegistry::OnMouseButtonDown(const FPointerEvent& MouseEvent)
	{
		if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
		{
			return false;
		}

		bool bConsume = false;
		for (TPair<uint32, FStackViewState>& Pair : ViewStates)
		{
			FStackViewState& State = Pair.Value;
			if (!State.bActive)
			{
				continue;
			}

			const bool bUnderCursor = State.bInside && FVector2D::Distance(FVector2D(MouseEvent.GetScreenSpacePosition()), State.SlateCursor) < 3.0;
			if (!State.bOpen)
			{
				if (bUnderCursor && State.BadgeRect.bIsValid && State.BadgeRect.IsInside(State.Cursor))
				{
					State.bSuppressed = false;
					Open(State);
					bConsume = true;
				}
				else if (bUnderCursor)
				{
					// A press on the face selects the root (else through the hit proxy); the stack then stays closed until the cursor leaves.
					State.bSuppressed = true;
					if (State.Root.IsValid())
					{
						bConsume |= SelectEntityDirectly(State.Root.Get(), MouseEvent, Pair.Key);
					}
				}
				continue;
			}

			if (!bUnderCursor)
			{
				if (State.bPinned)
				{
					Close(State);
				}
				continue;
			}

			const FTarget Target = FindTarget(State.Layout, State.Cursor);
			switch (Target.Kind)
			{
			case ETargetKind::More:
				State.Form = EForm::List;
				State.bPinned = true;
				State.bLogLayout = true;
				State.Aimed = FTarget();
				InvalidateHitProxies();
				bConsume = true;
				break;

			case ETargetKind::Fewer:
				State.Form = EForm::Arc;
				State.bPinned = false;
				State.bLogLayout = true;
				State.Aimed = FTarget();
				InvalidateHitProxies();
				bConsume = true;
				break;

			case ETargetKind::Panel:
				bConsume = true;
				break;

			case ETargetKind::None:
				if (State.bPinned)
				{
					Close(State);
				}
				break;

			case ETargetKind::Back:
				if (!State.OpenedPath.IsEmpty())
				{
					State.OpenedPath.Pop();
					ShowOtherEntity(State);
				}
				bConsume = true;
				break;

			case ETargetKind::Origin:
				SelectEntityDirectly(State.Current.Get(), MouseEvent, Pair.Key);
				State.bPinned = false;
				bConsume = true;
				break;

			case ETargetKind::Item:
				if (State.Items.IsValidIndex(Target.Item))
				{
					const FItem& Item = State.Items[Target.Item];
					bConsume = true;
					const verse::entity* Entity = Item.Entity.Get();
					if (!Entity || !IsAtStackPosition(*Entity, State.Anchor))
					{
						break;
					}
					if (Item.NumChildren > 0)
					{
						State.OpenedPath.Add(Item.Entity);
						ShowOtherEntity(State);
					}
					else if (!Item.Component.IsExplicitlyNull())
					{
						SelectComponentDirectly(Item.Component.Get(), MouseEvent, Pair.Key);
						State.bPinned = false;
					}
					else
					{
						SelectEntityDirectly(Entity, MouseEvent, Pair.Key);
						State.bPinned = false;
					}
				}
				break;
			}
		}

		bConsumeNextRelease |= bConsume;
		if (bConsume)
		{
			RequestRedraw();
		}
		return bConsume;
	}

	bool FIconStackRegistry::OnMouseButtonUp(const FPointerEvent& MouseEvent)
	{
		if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton || !bConsumeNextRelease)
		{
			return false;
		}
		bConsumeNextRelease = false;
		return true;
	}

	bool FIconStackRegistry::OnEscape()
	{
		bool bClosed = false;
		for (TPair<uint32, FStackViewState>& Pair : ViewStates)
		{
			if (Pair.Value.bPinned)
			{
				Close(Pair.Value);
				bClosed = true;
			}
		}
		return bClosed;
	}

	void FIconStackRegistry::CloseAllStacks()
	{
		for (TPair<uint32, FStackViewState>& Pair : ViewStates)
		{
			Close(Pair.Value);
		}

		// Hit proxies are only rendered again on request.
		InvalidateHitProxies();
	}

	void FIconStackRegistry::Shutdown()
	{
		FTSTicker::RemoveTicker(TickerHandle);
		TickerHandle.Reset();
		if (InputWatcher && FSlateApplication::IsInitialized())
		{
			FSlateApplication::Get().UnregisterInputPreProcessor(InputWatcher);
		}
		InputWatcher.Reset();
		ViewStates.Reset();
		bConsumeNextRelease = false;
	}

	void FIconStackRegistry::EnsureTicker()
	{
		if (!InputWatcher.IsValid() && FSlateApplication::IsInitialized())
		{
			InputWatcher = MakeShared<FStackInputWatcher>();
			FSlateApplication::Get().RegisterInputPreProcessor(InputWatcher);
		}
		if (!TickerHandle.IsValid())
		{
			TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FIconStackRegistry::TickPending));
		}
	}

	bool FIconStackRegistry::TickPending(float DeltaTime)
	{
		const double Now = FPlatformTime::Seconds();
		const FVector2D CursorNow = FSlateApplication::IsInitialized() ? FVector2D(FSlateApplication::Get().GetCursorPos()) : FVector2D::ZeroVector;
		bool bPending = false;
		bool bActive = false;
		for (auto It = ViewStates.CreateIterator(); It; ++It)
		{
			FStackViewState& State = It.Value();
			if (!State.bActive || Slots.Num() == FreeSlots.Num() || !FindSelectionSetOfView(It.Key()))
			{
				It.RemoveCurrent();
				continue;
			}
			// The visualizer tool ends no hover when the cursor leaves the viewport: a cursor that moved without hover updates has left.
			if (State.bActive && State.bInside && Now - State.LastHoverTime > 0.15 && FVector2D::Distance(CursorNow, State.SlateCursor) > 2.0)
			{
				State.bInside = false;
				State.LeaveTime = Now;
				State.Aimed = FTarget();
			}
			Advance(State);
			if (!State.bActive)
			{
				It.RemoveCurrent();
				continue;
			}
			const bool bClosing = !State.bInside && !State.bPinned;
			const bool bOpening = State.bInside && !State.bOpen && !State.bSuppressed;
			bPending |= State.bActive && (bClosing || bOpening);
			bActive |= State.bActive;
		}

		if (bPending)
		{
			RequestRedraw();
		}
		if (bActive)
		{
			return true;
		}

		TickerHandle.Reset();
		return false;
	}
}
