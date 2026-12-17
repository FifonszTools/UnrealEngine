// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ComponentVisualizers/DefaultComponentIcon.h"

#include "Bounded.h"
#include "Component.h"
#include "ComponentVisualizers/ComponentIconVisualizer.h"
#include "ComponentVisualizers/ComponentIconStacks.h"
#include "ComponentVisualizers/ComponentVisualizerFactory.h"
#include "Components/PrimitiveComponent.h"
#include "Containers/Ticker.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementVisibilityColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityEditorStyle.h"
#include "EntityTypedElementSupport.h"
#include "GameFramework/Actor.h"
#include "IForwardsSelectionToTypedElement.h"
#include "Misc/CoreDelegates.h"
#include "Rendering/SlateSVGRasterizer.h"
#include "SceneGraphUtil.h"
#include "TextureResource.h"
#include "TransformEntityComponent.h"
#include "UObject/ObjectKey.h"
#include "UObject/UObjectIterator.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VisualizerColumns.h"

namespace UE::InteractiveVisualizers::Entity
{

namespace DefaultComponentIconLocals
{
	using namespace UE::Editor::DataStorage;

	// Each mip is rasterized from the SVG, not downsampled.
	UTexture2D* CreateIconTextureFromSvg(const FString& SvgPath, int32 MaxPixelSize)
	{
		FIntPoint Size;
		TArray<uint8> Pixels = FSlateSVGRasterizer::RasterizeSVGFromFile(SvgPath, MaxPixelSize, Size);
		if (Pixels.IsEmpty())
		{
			return nullptr;
		}

		UTexture2D* const Texture = UTexture2D::CreateTransient(Size.X, Size.Y, PF_B8G8R8A8);
		if (Texture == nullptr)
		{
			return nullptr;
		}

		// Nothing to stream the mips from.
		Texture->NeverStream = true;

		TIndirectArray<FTexture2DMipMap>& Mips = Texture->GetPlatformData()->Mips;
		const int32 NumMips = FMath::FloorLog2(static_cast<uint32>(FMath::Max(Size.X, Size.Y))) + 1;
		for (int32 MipIndex = 0; MipIndex < NumMips; ++MipIndex)
		{
			if (MipIndex > 0)
			{
				const FIntPoint MipSize(FMath::Max(1, Size.X >> MipIndex), FMath::Max(1, Size.Y >> MipIndex));
				Pixels = FSlateSVGRasterizer::RasterizeSVGFromFile(SvgPath, MipSize);
				if (Pixels.IsEmpty())
				{
					break;
				}
				Mips.Add(new FTexture2DMipMap(MipSize.X, MipSize.Y, 1));
			}

			FByteBulkData& BulkData = Mips[MipIndex].BulkData;
			BulkData.Lock(LOCK_READ_WRITE);
			FMemory::Memcpy(BulkData.Realloc(Pixels.Num()), Pixels.GetData(), Pixels.Num());
			BulkData.Unlock();
		}

		Texture->UpdateResource();
		return Texture;
	}

	struct FStyleIcon
	{
		UTexture2D* Texture = nullptr;
		bool bCreationFailed = false;
	};

	// Built once and kept rooted. Failures are not retried.
	UTexture2D* GetStyleIconTexture(FStyleIcon& Icon, const TCHAR* IconName)
	{
		check(IsInGameThread());

		if (Icon.Texture == nullptr && !Icon.bCreationFailed)
		{
			const FString SvgPath = FEntityEditorStyle::Get().RootToContentDir(IconName, TEXT(".svg"));
			Icon.Texture = CreateIconTextureFromSvg(SvgPath, 256);
			Icon.bCreationFailed = Icon.Texture == nullptr;
			if (ensureMsgf(Icon.Texture != nullptr, TEXT("Icon '%s' could not be rasterized."), *SvgPath))
			{
				Icon.Texture->AddToRoot();
			}
		}
		return Icon.Texture;
	}

	FComponentIconVisualizerParams MakeDefaultIconParams()
	{
		FComponentIconVisualizerParams Params;
		Params.bUseEntityIconsShowFlag = true;
		Params.bStandsForSharedTransform = true;

		// Size and scale of most actor sprites.
		Params.Icon.Reset(GetDefaultEntityIcon());
		Params.SpriteScale = 0.5f;
		if (!Params.Icon.IsValid())
		{
			// UBillboardComponent's default sprite and scale.
			Params.Icon.Reset(LoadObject<UTexture2D>(nullptr, TEXT("/Engine/EditorResources/S_Actor.S_Actor")));
			Params.SpriteScale = 1.0f;
		}
		return Params;
	}

	const verse::entity* ResolveBridgedEntity(const AActor& BridgeActor)
	{
		const IForwardsSelectionToTypedElement* Forwarder = Cast<IForwardsSelectionToTypedElement>(&BridgeActor);
		const FTypedElementHandle Handle = Forwarder
			? Forwarder->GetSelectionElement(nullptr, ETypedElementSelectionMethod::Primary)
			: FTypedElementHandle();
		return Handle.IsSet() && UE::EntityTypedElementSupport::IsEntityHandle(Handle)
			? UE::EntityTypedElementSupport::GetEntity(Handle)
			: nullptr;
	}

	bool HasEditorVisiblePrimitive(const AActor& Actor)
	{
		bool bHasVisiblePrimitive = false;
		Actor.ForEachComponent<UPrimitiveComponent>(/*bIncludeFromChildActors*/ false,
			[&bHasVisiblePrimitive](const UPrimitiveComponent* Primitive)
			{
				// Not IsVisible: editor-only meshes such as the camera's are hidden in game.
				bHasVisiblePrimitive |= Primitive->IsRegistered() && Primitive->IsVisibleInEditor();
			});
		return bHasVisiblePrimitive;
	}

	bool IsRowVisibleInEditor(const ICoreProvider& DataStorage, RowHandle Row)
	{
		const FVisibleInEditorColumn* Visibility = DataStorage.IsRowAvailable(Row) ? DataStorage.GetColumn<FVisibleInEditorColumn>(Row) : nullptr;
		return Visibility == nullptr || Visibility->bIsVisibleInEditor;
	}

	// The selection highlight of a transform's icon depends on which entities share it.
	void MarkSelectionDirty(ICoreProvider& DataStorage, RowHandle TransformRow)
	{
		if (DataStorage.IsRowAvailable(TransformRow))
		{
			DataStorage.AddColumn<FEntityComponentVisualizerReconcileTag>(TransformRow);
		}
	}

	bool VisitEntitiesSharingTransform(const verse::transform_component& Transform, const verse::entity& Entity,
		TFunctionRef<bool(const verse::entity&)> Visitor)
	{
		if (!Visitor(Entity))
		{
			return false;
		}

		bool bContinue = true;
		FForEachEntityHelper::ForEachEntity(TNotNull<const verse::entity*>(&Entity),
			[&Transform, &Visitor, &bContinue](TNotNull<const verse::entity*> Child)
			{
				// A child with a transform component of its own does not share this one.
				if (UE::SceneGraphAPI::GetRelevantTransformComponent(Child) == &Transform)
				{
					bContinue = VisitEntitiesSharingTransform(Transform, *Child, Visitor);
				}
				return bContinue;
			});
		return bContinue;
	}

	template <typename KeyType, typename ValueType>
	void RemoveStaleKeys(TMap<TObjectKey<KeyType>, ValueType>& Map)
	{
		for (auto It = Map.CreateIterator(); It; ++It)
		{
			if (It.Key().ResolveObjectPtr() == nullptr)
			{
				It.RemoveCurrent();
			}
		}
	}

	class FDefaultComponentIconReconciler
	{
	public:
		void Startup();
		void Shutdown();

		void MarkEntityDirty(const verse::entity* Entity);
		void MarkEntityRowDirty(RowHandle EntityRow);

		bool HasEditorVisual(const ICoreProvider& DataStorage, const ICompatibilityProvider& Compatibility, const verse::entity& Entity) const;

	private:
		void BindToEngine();
		void OnLevelActorAdded(AActor* Actor);
		void OnLevelActorDeleted(AActor* Actor);
		bool Tick(float DeltaTime);

		void ResolveNewBridgeActors();
		void GatherTransformRows(ICoreProvider& DataStorage, const ICompatibilityProvider& Compatibility,
			const verse::entity& Entity, TSet<RowHandle>& OutTransformRows);
		void ReconcileTransformRow(ICoreProvider& DataStorage, const ICompatibilityProvider& Compatibility, RowHandle TransformRow) const;

		bool HasVisibleBridgeActor(const verse::entity& Entity) const;

		TSet<TWeakObjectPtr<const verse::entity>> DirtyEntities;
		TSet<RowHandle> DirtyEntityRows;

		// Actors standing in for a component until it presents itself, such as the camera's mesh.
		TArray<TWeakObjectPtr<AActor>> NewBridgeActors;
		TMap<TObjectKey<verse::entity>, TArray<TWeakObjectPtr<AActor>>> BridgeActorsPerEntity;
		TMap<TObjectKey<AActor>, TObjectKey<verse::entity>> EntityPerBridgeActor;

		// Entities using an ancestor's transform: moving one to another parent must also reconcile the transform it left.
		TMap<TObjectKey<verse::entity>, RowHandle> TransformRowPerSharingEntity;

		FTSTicker::FDelegateHandle TickHandle;
		FDelegateHandle PostEngineInitHandle;
		FDelegateHandle ActorAddedHandle;
		FDelegateHandle ActorDeletedHandle;
		bool bIsStarted = false;
	};

	void FDefaultComponentIconReconciler::Startup()
	{
		if (bIsStarted)
		{
			return;
		}
		bIsStarted = true;

		TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FDefaultComponentIconReconciler::Tick));

		if (GEngine != nullptr)
		{
			BindToEngine();
		}
		else
		{
			PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FDefaultComponentIconReconciler::BindToEngine);
		}
	}

	void FDefaultComponentIconReconciler::Shutdown()
	{
		if (!bIsStarted)
		{
			return;
		}
		bIsStarted = false;

		FTSTicker::RemoveTicker(TickHandle);
		TickHandle.Reset();

		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		PostEngineInitHandle.Reset();

		if (GEngine != nullptr)
		{
			GEngine->OnLevelActorAdded().Remove(ActorAddedHandle);
			GEngine->OnLevelActorDeleted().Remove(ActorDeletedHandle);
		}
		ActorAddedHandle.Reset();
		ActorDeletedHandle.Reset();

		DirtyEntities.Empty();
		DirtyEntityRows.Empty();
		NewBridgeActors.Empty();
		BridgeActorsPerEntity.Empty();
		EntityPerBridgeActor.Empty();
		TransformRowPerSharingEntity.Empty();
	}

	void FDefaultComponentIconReconciler::MarkEntityDirty(const verse::entity* Entity)
	{
		if (ensure(IsInGameThread()) && Entity != nullptr)
		{
			DirtyEntities.Add(Entity);
			IconStacks::InvalidateHierarchy();
		}
	}

	void FDefaultComponentIconReconciler::MarkEntityRowDirty(RowHandle EntityRow)
	{
		if (ensure(IsInGameThread()) && EntityRow != InvalidRowHandle)
		{
			DirtyEntityRows.Add(EntityRow);
			IconStacks::InvalidateHierarchy();
		}
	}

	void FDefaultComponentIconReconciler::BindToEngine()
	{
		ActorAddedHandle = GEngine->OnLevelActorAdded().AddRaw(this, &FDefaultComponentIconReconciler::OnLevelActorAdded);
		ActorDeletedHandle = GEngine->OnLevelActorDeleted().AddRaw(this, &FDefaultComponentIconReconciler::OnLevelActorDeleted);

		for (TObjectIterator<AActor> ActorIt; ActorIt; ++ActorIt)
		{
			OnLevelActorAdded(*ActorIt);
		}
	}

	void FDefaultComponentIconReconciler::OnLevelActorAdded(AActor* Actor)
	{
		// Queued: the actor is told which entity it stands in for only once spawned.
		if (Actor != nullptr && Actor->GetClass()->ImplementsInterface(UForwardsSelectionToTypedElement::StaticClass()))
		{
			NewBridgeActors.Add(Actor);
		}
	}

	void FDefaultComponentIconReconciler::OnLevelActorDeleted(AActor* Actor)
	{
		TObjectKey<verse::entity> EntityKey;
		if (!EntityPerBridgeActor.RemoveAndCopyValue(Actor, EntityKey))
		{
			return;
		}

		if (TArray<TWeakObjectPtr<AActor>>* BridgeActors = BridgeActorsPerEntity.Find(EntityKey))
		{
			BridgeActors->RemoveAll([Actor](const TWeakObjectPtr<AActor>& BridgeActor)
				{
					return BridgeActor.Get() == Actor || !BridgeActor.IsValid();
				});
			if (BridgeActors->IsEmpty())
			{
				BridgeActorsPerEntity.Remove(EntityKey);
			}
		}

		MarkEntityDirty(EntityKey.ResolveObjectPtr());
	}

	bool FDefaultComponentIconReconciler::Tick(float DeltaTime)
	{
		ResolveNewBridgeActors();

		if (DirtyEntities.IsEmpty() && DirtyEntityRows.IsEmpty())
		{
			return true;
		}

		ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		if (DataStorage == nullptr || Compatibility == nullptr)
		{
			DirtyEntities.Reset();
			DirtyEntityRows.Reset();
			return true;
		}

		for (const RowHandle EntityRow : DirtyEntityRows)
		{
			const FTypedElementUObjectColumn* ObjectColumn = DataStorage->IsRowAvailable(EntityRow)
				? DataStorage->GetColumn<FTypedElementUObjectColumn>(EntityRow)
				: nullptr;
			MarkEntityDirty(ObjectColumn ? Cast<verse::entity>(ObjectColumn->Object.Get()) : nullptr);
		}
		DirtyEntityRows.Reset();

		RemoveStaleKeys(BridgeActorsPerEntity);
		RemoveStaleKeys(EntityPerBridgeActor);

		// Entities sharing a transform reconcile it once.
		TSet<RowHandle> TransformRows;

		// A destroyed entity's shared transform may have lost its only visual.
		for (auto It = TransformRowPerSharingEntity.CreateIterator(); It; ++It)
		{
			if (It.Key().ResolveObjectPtr() == nullptr)
			{
				if (It.Value() != InvalidRowHandle)
				{
					TransformRows.Add(It.Value());
					MarkSelectionDirty(*DataStorage, It.Value());
				}
				It.RemoveCurrent();
			}
		}

		for (const TWeakObjectPtr<const verse::entity>& DirtyEntity : DirtyEntities)
		{
			if (const verse::entity* Entity = DirtyEntity.Get())
			{
				GatherTransformRows(*DataStorage, *Compatibility, *Entity, TransformRows);
			}
		}
		DirtyEntities.Reset();

		for (const RowHandle TransformRow : TransformRows)
		{
			ReconcileTransformRow(*DataStorage, *Compatibility, TransformRow);
		}
		if (!TransformRows.IsEmpty())
		{
			IconStacks::InvalidateHierarchy();
		}

		return true;
	}

	void FDefaultComponentIconReconciler::ResolveNewBridgeActors()
	{
		for (const TWeakObjectPtr<AActor>& NewBridgeActor : NewBridgeActors)
		{
			AActor* Actor = NewBridgeActor.Get();
			const UWorld* World = Actor ? Actor->GetWorld() : nullptr;
			if (World == nullptr || World->IsGameWorld() || Actor->IsActorBeingDestroyed())
			{
				continue;
			}

			if (const verse::entity* Entity = ResolveBridgedEntity(*Actor))
			{
				const TObjectKey<verse::entity> EntityKey(Entity);
				BridgeActorsPerEntity.FindOrAdd(EntityKey).AddUnique(Actor);
				EntityPerBridgeActor.Add(Actor, EntityKey);
				MarkEntityDirty(Entity);
			}
		}
		NewBridgeActors.Reset();
	}

	void FDefaultComponentIconReconciler::GatherTransformRows(ICoreProvider& DataStorage, const ICompatibilityProvider& Compatibility,
		const verse::entity& Entity, TSet<RowHandle>& OutTransformRows)
	{
		// Game worlds get no icon and can spawn entities at a high rate.
		const UWorld* World = Entity.GetWorld();
		if (World != nullptr && World->IsGameWorld())
		{
			return;
		}

		const verse::transform_component* Transform = UE::SceneGraphAPI::GetRelevantTransformComponent(&Entity);
		const RowHandle TransformRow = Transform ? Compatibility.FindRowWithCompatibleObject(Transform) : InvalidRowHandle;
		const bool bSharesTransform = Transform != nullptr && Transform->GetEntity() != &Entity;
		const RowHandle SharedTransformRow = bSharesTransform ? TransformRow : InvalidRowHandle;

		const TObjectKey<verse::entity> EntityKey(&Entity);
		const RowHandle* KnownTransformRow = TransformRowPerSharingEntity.Find(EntityKey);
		const RowHandle PreviousTransformRow = KnownTransformRow ? *KnownTransformRow : InvalidRowHandle;
		if (PreviousTransformRow != SharedTransformRow)
		{
			MarkSelectionDirty(DataStorage, PreviousTransformRow);
			MarkSelectionDirty(DataStorage, SharedTransformRow);

			if (SharedTransformRow != InvalidRowHandle)
			{
				TransformRowPerSharingEntity.Add(EntityKey, SharedTransformRow);
			}
			else
			{
				TransformRowPerSharingEntity.Remove(EntityKey);
			}
		}

		for (const RowHandle Row : { TransformRow, PreviousTransformRow })
		{
			if (Row != InvalidRowHandle)
			{
				OutTransformRows.Add(Row);
			}
		}
	}

	void FDefaultComponentIconReconciler::ReconcileTransformRow(
		ICoreProvider& DataStorage, const ICompatibilityProvider& Compatibility, RowHandle TransformRow) const
	{
		if (!DataStorage.IsRowAvailable(TransformRow))
		{
			return;
		}

		const FTypedElementUObjectColumn* ObjectColumn = DataStorage.GetColumn<FTypedElementUObjectColumn>(TransformRow);
		const verse::transform_component* Transform = ObjectColumn ? Cast<verse::transform_component>(ObjectColumn->Object.Get()) : nullptr;
		const verse::entity* Entity = Transform ? Transform->GetEntity() : nullptr;
		UWorld* World = Entity ? Entity->GetWorld() : nullptr;

		bool bIsDesired = false;

		// The topmost simulation and level entities are not shown to the user.
		if (World != nullptr && !World->IsGameWorld() && !UE::SceneGraphUtil::IsTopRootEntityInWorld(Entity))
		{
			VisitEntitiesSharingTransform(*Transform, *Entity,
				[this, &DataStorage, &Compatibility, &bIsDesired](const verse::entity& SharingEntity)
				{
					bIsDesired = IsRowVisibleInEditor(DataStorage, Compatibility.FindRowWithCompatibleObject(&SharingEntity))
						&& !HasEditorVisual(DataStorage, Compatibility, SharingEntity);
					return !bIsDesired;
				});
		}

		const bool bHasDefaultIcon = DataStorage.HasColumns<FEntityDefaultComponentIconTag>(TransformRow);
		if (bIsDesired && !bHasDefaultIcon)
		{
			// UVisualizerTool matches visualizers to its world through this column.
			if (!DataStorage.HasColumns<FTypedElementWorldColumn>(TransformRow))
			{
				DataStorage.AddColumn(TransformRow, FTypedElementWorldColumn{ .World = World });
			}
			DataStorage.AddColumn(TransformRow, FITFPersistentVisualizerColumn{ .Visualizer = MakeComponentIconVisualizer(TransformRow, MakeDefaultIconParams()) });
			DataStorage.AddColumn<FEntityDefaultComponentIconTag>(TransformRow);
		}
		else if (!bIsDesired && bHasDefaultIcon)
		{
			DataStorage.RemoveColumn<FITFPersistentVisualizerColumn>(TransformRow);
			DataStorage.RemoveColumn<FEntityDefaultComponentIconTag>(TransformRow);
		}
	}

	bool FDefaultComponentIconReconciler::HasEditorVisual(
		const ICoreProvider& DataStorage, const ICompatibilityProvider& Compatibility, const verse::entity& Entity) const
	{
		if (HasVisibleBridgeActor(Entity))
		{
			return true;
		}

		bool bHasVisual = false;
		FForEachEntityComponentHelper::ForEachComponent(TNotNull<const verse::entity*>(&Entity),
			[&DataStorage, &Compatibility, &bHasVisual](TNotNull<const verse::component*> Component)
			{
				const RowHandle ComponentRow = Compatibility.FindRowWithCompatibleObject(&*Component);
				if (!IsRowVisibleInEditor(DataStorage, ComponentRow))
				{
					return true;
				}

				// Class level: asking a component for its bounds calls into Verse.
				bHasVisual = Component->GetClass()->ImplementsInterface(verse::bounded::StaticClass());
				if (!bHasVisual)
				{
					// A provider's icon, as opposed to the default one.
					bHasVisual = DataStorage.IsRowAvailable(ComponentRow)
						&& DataStorage.HasColumns<FITFPersistentVisualizerColumn>(ComponentRow)
						&& !DataStorage.HasColumns<FEntityDefaultComponentIconTag>(ComponentRow);
				}
				return !bHasVisual;
			});
		return bHasVisual;
	}

	bool FDefaultComponentIconReconciler::HasVisibleBridgeActor(const verse::entity& Entity) const
	{
		const TArray<TWeakObjectPtr<AActor>>* BridgeActors = BridgeActorsPerEntity.Find(TObjectKey<verse::entity>(&Entity));
		return BridgeActors != nullptr && BridgeActors->ContainsByPredicate([](const TWeakObjectPtr<AActor>& BridgeActor)
			{
				const AActor* Actor = BridgeActor.Get();
				return Actor != nullptr
					&& !Actor->IsActorBeingDestroyed()
					&& !Actor->IsTemporarilyHiddenInEditor()
					&& HasEditorVisiblePrimitive(*Actor);
			});
	}

	FDefaultComponentIconReconciler& GetReconciler()
	{
		static FDefaultComponentIconReconciler Reconciler;
		return Reconciler;
	}
}

void StartupDefaultComponentIcons()
{
	DefaultComponentIconLocals::GetReconciler().Startup();
}

void ShutdownDefaultComponentIcons()
{
	DefaultComponentIconLocals::GetReconciler().Shutdown();
	IconStacks::Shutdown();
}

void ForEachEntitySharingTransform(const verse::transform_component& Transform, TFunctionRef<bool(const verse::entity&)> Visitor)
{
	if (const verse::entity* Entity = Transform.GetEntity())
	{
		DefaultComponentIconLocals::VisitEntitiesSharingTransform(Transform, *Entity, Visitor);
	}
}

bool IsEntityVisibleInEditor(const verse::entity& Entity)
{
	using namespace DefaultComponentIconLocals;

	const ICoreProvider* DataStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	return DataStorage == nullptr || Compatibility == nullptr || IsRowVisibleInEditor(*DataStorage, Compatibility->FindRowWithCompatibleObject(&Entity));
}

void ForEachEntityOfDefaultIcon(const verse::transform_component& Transform, TFunctionRef<bool(const verse::entity&)> Visitor)
{
	using namespace DefaultComponentIconLocals;

	const ICoreProvider* DataStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (DataStorage == nullptr || Compatibility == nullptr)
	{
		return;
	}

	const FDefaultComponentIconReconciler& Reconciler = GetReconciler();
	ForEachEntitySharingTransform(Transform,
		[DataStorage, Compatibility, &Reconciler, &Visitor](const verse::entity& SharingEntity)
		{
			return Reconciler.HasEditorVisual(*DataStorage, *Compatibility, SharingEntity) || Visitor(SharingEntity);
		});
}

const verse::entity* FindVisibleEntityOfDefaultIcon(const verse::transform_component& Transform)
{
	const verse::entity* VisibleEntity = nullptr;
	ForEachEntityOfDefaultIcon(Transform,
		[&VisibleEntity](const verse::entity& Entity)
		{
			if (IsEntityVisibleInEditor(Entity))
			{
				VisibleEntity = &Entity;
			}
			return VisibleEntity == nullptr;
		});
	return VisibleEntity;
}

UTexture2D* GetDefaultEntityIcon()
{
	static DefaultComponentIconLocals::FStyleIcon Icon;
	return DefaultComponentIconLocals::GetStyleIconTexture(Icon, TEXT("Entity_64"));
}

UTexture2D* GetDefaultComponentIcon()
{
	static DefaultComponentIconLocals::FStyleIcon Icon;
	return DefaultComponentIconLocals::GetStyleIconTexture(Icon, TEXT("Component"));
}

void MarkDefaultComponentIconDirty(const verse::entity* Entity)
{
	DefaultComponentIconLocals::GetReconciler().MarkEntityDirty(Entity);
}

void MarkDefaultComponentIconDirtyForRow(UE::Editor::DataStorage::RowHandle EntityRow)
{
	DefaultComponentIconLocals::GetReconciler().MarkEntityRowDirty(EntityRow);
}

} // namespace UE::InteractiveVisualizers::Entity
