// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Delegates/IDelegateInstance.h"
#include "Mass/EntityHandle.h"
#include "Math/Transform.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/GCObject.h"
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/WeakObjectPtrTemplates.h"

#define UE_API ENTITYMETADATAPROXIES_API

class UObject;
class UWorld;
struct FBodyInstance;

namespace UE::SceneGraphAPI::Mass
{
	struct FDetachedMassEntityDesc;
}

namespace UE::SceneGraph::PackedMesh
{
	class FDetachedPackedMeshInstance;
}

namespace UE::EntityMetaData
{
	/** A request for asset packages in flight. Destroying it gives up on the request: its completion is not called anymore. */
	class IProxyAssetRequest
	{
	public:
		virtual ~IProxyAssetRequest() = default;
	};

	/**
	 * Loads assets and calls OnLoaded on the game thread once they all are in memory, or could not be loaded: possibly before
	 * returning, when there is nothing to wait for. The assets must stay in memory until OnLoaded returns; who asked keeps them from there.
	 * Returns the request to keep while waiting for OnLoaded, null when there is nothing to wait for.
	 */
	using FRequestProxyAssets = TFunction<TUniquePtr<IProxyAssetRequest>(TConstArrayView<FSoftObjectPath> AssetPaths, TFunction<void()> OnLoaded)>;

	/**
	 * Presents the entities of a world that are not loaded: one detached Mass entity per node of the resolved entity tree whose mesh
	 * component values put a mesh in the world, carrying what the loaded mesh component would stage on its own Mass entity
	 * (UE::SceneGraphMass::AddMeshToDetachedEntity), so the Mass processors that draw loaded entities draw these the same way.
	 *
	 * A consumer of the resolved entity tree (Read::FResolvedEntityTree): it reads the nodes through the node readers and follows
	 * OnChanged and OnRebuilt.
	 * - A node gets a proxy when its mesh values and materials read (Valid or Stale), the mesh is in the world, its world transform
	 *   reads, and its entity is not in memory.
	 * - The mesh, the materials and their textures are loaded asynchronously, one request for the nodes of a tree read or change;
	 *   their proxies are created together, in one tick, once the assets are in memory, and keep them there while they live.
	 * - World transforms come from the tree (Read::BuildWorldTransform), relative to the nearest ancestor that is loaded when there is
	 *   one: proxies follow a loaded ancestor that moves, saved or not.
	 * - A mesh that collides with something gets a static body in the world's physics scene, set up like the body of a loaded mesh
	 *   component (UE::SceneGraphPhysics), from its recorded collision values. Nothing owns it: a hit on it resolves to no entity. Its
	 *   interaction trace response is the one content authored: only a loaded entity can say that it is interactable.
	 * - An entity that enters the scene loses its proxy, and gets none again until the tree is rebuilt: the metadata says what was
	 *   saved, not whether the entity was unloaded or deleted since.
	 * Proxies carry no typed element: they cannot be selected. Game thread only.
	 */
	class FEntityMetaDataProxies : public FGCObject
	{
	public:
		enum class EProxyState : uint8
		{
			/** Nothing to present: no mesh in the world, values that do not read, or no asset to present it with. */
			None,
			/** Its assets are being loaded. */
			WaitingForAssets,
			/** A detached Mass entity presents it. */
			Built,
			/** The entity itself is in memory and presents itself. */
			Loaded,
		};

		/**
		 * Presents the nodes of the tree. The world and the tree must outlive the proxies: destroy them in
		 * UEntityWorldMetaData::OnResolvedTreeRemoving at the latest. RequestAssets defaults to asynchronous loads through the asset
		 * manager's FStreamableManager, skipping the assets whose package has no file.
		 */
		UE_API FEntityMetaDataProxies(UWorld& InWorld, Read::FResolvedEntityTree& InTree, FRequestProxyAssets InRequestAssets = FRequestProxyAssets());
		UE_API virtual ~FEntityMetaDataProxies() override;
		FEntityMetaDataProxies(const FEntityMetaDataProxies&) = delete;
		FEntityMetaDataProxies& operator=(const FEntityMetaDataProxies&) = delete;

		/** Destroys every proxy and starts over from the nodes the tree holds now. Called by the tree's OnRebuilt. */
		UE_API void Rebuild();

		/**
		 * Creates the proxies whose assets arrived, and moves the ones whose loaded ancestor moved. To call once per frame outside Mass
		 * processing: what Mass refuses while it processes is retried by the next call.
		 */
		UE_API void Tick();

		/** Tells the proxies that an entity entered the scene: it presents itself from now on. Entities the tree has no node for are ignored. */
		UE_API void NotifyEntityAddedToScene(const UObject* Entity);

		/**
		 * Tells the proxies that SceneGraph entities got their Mass entity, which is when they enter the scene. For a Mass creation
		 * observer, which cannot tell which entities they are: FVerseEntityFragment is filled once the creation observers ran. The
		 * next Tick reads it and does what NotifyEntityAddedToScene does.
		 */
		UE_API void NotifyMassEntitiesAddedToScene(TConstArrayView<FMassEntityHandle> MassEntities);

		UE_API EProxyState GetProxyState(Read::FResolvedEntityId Node) const;

		/** The detached Mass entity presenting the node's entity, unset unless its state is Built. */
		UE_API FMassEntityHandle GetProxyMassEntity(Read::FResolvedEntityId Node) const;

		/** The body the node's entity is collided with, null when it has none. */
		UE_API const FBodyInstance* GetProxyBodyInstance(Read::FResolvedEntityId Node) const;

		/** The detached packed mesh presentation for the node's entity, null unless it is a Built packed mesh proxy. */
		UE_API const UE::SceneGraph::PackedMesh::FDetachedPackedMeshInstance* GetProxyPackedMesh(Read::FResolvedEntityId Node) const;

		/** Number of nodes in the given state. */
		UE_API int32 Num(EProxyState State) const;

		/** Number of nodes that have a body in the physics scene. */
		UE_API int32 NumBodies() const;

		//~ Begin FGCObject interface
		UE_API virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
		UE_API virtual FString GetReferencerName() const override;
		//~ End FGCObject interface

	private:
		struct FBatch;
		struct FPendingProxy;
		struct FPresentation;

		struct FProxy
		{
			/** Serial of the node the slot belongs to; 0 for a free slot. */
			uint32 Serial = 0;
			EProxyState State = EProxyState::None;

			/** While WaitingForAssets: the batch whose assets it waits for. Only compared, never read through. */
			const FBatch* Batch = nullptr;

			/** While Built. */
			FMassEntityHandle MassEntity;

			/** While Built: what it is presented with, shared with the proxies presented alike. Keeps the assets in memory. */
			TSharedPtr<FPresentation> Presentation;

			/** While Built: the loaded entity its world transform was last computed relative to, when there is one (see LiveAncestors). */
			TWeakObjectPtr<const UObject> LiveAncestor;

			/** While Built: the body it is collided with, when its mesh collides with something. */
			TSharedPtr<FBodyInstance> BodyInstance;

			/** While Built (for UPackedMesh): the detached instanced batch render & physics presentation. */
			TUniquePtr<UE::SceneGraph::PackedMesh::FDetachedPackedMeshInstance> PackedMeshInstance;
		};

		void OnTreeChanged(const Read::FResolvedEntityTree& InTree, const Read::FResolvedEntityTreeChanges& Changes);
		void OnTreeRebuilt(const Read::FResolvedEntityTree& InTree, const Read::FResolvedEntityTreeChanges& Changes);

		FProxy* FindProxy(Read::FResolvedEntityId Node);
		const FProxy* FindProxy(Read::FResolvedEntityId Node) const;

		/** The slot of a valid node, claimed for it when it held nothing or another node's leftovers. */
		FProxy& GetOrAddProxy(Read::FResolvedEntityId Node);

		/** Reads what the node is presented with. False when it is not presented: a value does not read, the mesh is not in the world, or its class does not decide its mesh. */
		bool ReadPendingProxy(Read::FResolvedEntityId Node, FPendingProxy& OutPending) const;

		/** Decides what the node is from its values and whether its entity is in memory; adds it to OutPending when it needs a proxy. */
		void Evaluate(Read::FResolvedEntityId Node, TArray<FPendingProxy>& OutPending);

		/** A node whose values may have changed: a built proxy presented the same way only moves, any other is evaluated again. */
		void UpdateNode(Read::FResolvedEntityId Node, TArray<FPendingProxy>& OutPending);

		/** Requests the assets of the nodes, as one batch. */
		void RequestAssets(TArray<FPendingProxy>&& Pending);
		void OnBatchLoaded(FBatch& Batch);

		/** Creates the proxies of the batches whose assets arrived. False when Mass refused: to retry. */
		bool BuildLoadedBatches();

		/** What the node is presented with, from its values and the assets in memory. False when there is nothing to present. */
		bool MakeProxyDesc(const FPendingProxy& Pending, UE::SceneGraphAPI::Mass::FDetachedMassEntityDesc& OutDesc, FProxy& InOutProxy, FTransform& OutWorldTransform);

		/**
		 * What nodes with equal mesh values and materials are presented with, which is everything but where they are: made once and
		 * shared by their proxies, so Mass groups them without comparing each one. Null when there is nothing to present.
		 */
		TSharedPtr<FPresentation> FindOrMakePresentation(const FPendingProxy& Pending);

		/**
		 * The node's world transform, relative to its nearest loaded ancestor when there is one, which is then recorded on the proxy.
		 * False when the tree cannot give the node's world transform.
		 */
		bool ComputeProxyWorldTransform(Read::FResolvedEntityId Node, FProxy* InOutProxy, FTransform& OutWorldTransform);

		/** The node's entity when it is in memory. Cached until the next Tick: resolving a path is not free, and proxies share their ancestors. */
		const UObject* FindLoadedEntity(Read::FResolvedEntityId Node);

		/** Flags the built proxies of the subtree: their world transform is recomputed by the next Tick. */
		void MarkSubtreeTransformDirty(Read::FResolvedEntityId Node);

		/** Flags the built proxies whose loaded ancestor moved or went away. Only the ancestors are looked at, unless one of them did. */
		void MarkMovedLiveAncestorsDirty();

		/** Recomputes the flagged transforms and writes them. False when Mass refused: to retry. */
		bool FlushDirtyTransforms();

		/** Stops presenting the node, whatever its state, which becomes NewState. Its Mass entity is destroyed by FlushDestroyedMassEntities. */
		void ReleaseProxy(FProxy& Proxy, EProxyState NewState);
		void FlushDestroyedMassEntities();

		/** Lets go of the assets of the released proxies once Mass has destroyed their entities. */
		void ReleaseDestroyedPresentations();

		/** Creates the proxy's body where the proxy is, when its presentation collides with something. */
		void CreateBody(FProxy& Proxy, const FTransform& WorldTransform);
		void MoveBody(FProxy& Proxy, const FTransform& WorldTransform);
		void DestroyBody(FProxy& Proxy);

		/** Notifies the entities of the Mass entities NotifyMassEntitiesAddedToScene was given. They are kept for the next Tick while Mass is processing. */
		void FlushAddedMassEntities();

		TWeakObjectPtr<UWorld> World;
		Read::FResolvedEntityTree& Tree;
		FRequestProxyAssets RequestAssetsFunction;

		FDelegateHandle ChangedHandle;
		FDelegateHandle RebuiltHandle;

		/** By FResolvedEntityId::Index. */
		TArray<FProxy> Proxies;

		/** Shared with the completions of their requests, which a batch that is gone does not hear. */
		TArray<TSharedRef<FBatch>> Batches;

		/** The presentations in use, by a hash of their values (FindOrMakePresentation). One dies with the last proxy that uses it. */
		TMultiMap<uint32, TWeakPtr<FPresentation>> Presentations;

		/** Slots of the built proxies whose world transform must be recomputed. */
		TSet<int32> DirtyTransforms;

		/**
		 * The loaded entities proxies are relative to, each with its world transform when it was last looked at. A few entities for any
		 * number of proxies, which is what makes following them cheap: they are compared every Tick, the proxies only when one moved.
		 */
		TMap<TWeakObjectPtr<const UObject>, FTransform> LiveAncestors;

		/** Mass entities of released proxies, destroyed together. */
		TArray<FMassEntityHandle> DestroyedMassEntities;

		/** Those Mass was asked to destroy, which it does at its next flush. */
		TArray<FMassEntityHandle> DestroyingMassEntities;

		/** What the proxies of those entities were presented with: keeps their assets in memory until the entities are gone. */
		TSet<TSharedPtr<FPresentation>> ReleasedPresentations;

		/** See NotifyMassEntitiesAddedToScene. */
		TArray<FMassEntityHandle> AddedMassEntities;

		/** See FindLoadedEntity. */
		TMap<Read::FResolvedEntityId, TWeakObjectPtr<const UObject>> LoadedEntityCache;

		/** When Rebuild last ran (FPlatformTime::Seconds), to log how long the proxies took to appear. */
		double RebuildSeconds = 0.0;

		/** Asset paths already reported as missing since the last Rebuild, so each is reported once. */
		TSet<FName> ReportedMissingAssets;
	};
}

#undef UE_API
