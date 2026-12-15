// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DisplayClusterScriptErrors.h"

#include "Blueprints/DisplayClusterBlueprint.h"
#include "ClusterConfiguration/DisplayClusterConfiguratorClusterUtils.h"
#include "ClusterConfiguration/DisplayClusterConfiguratorReferenceFixup.h"
#include "DisplayClusterConfigurationTypes.h"
#include "DisplayClusterConfigurationTypes_Viewport.h"
#include "DisplayClusterConfiguratorUtils.h"
#include "DisplayClusterRootActor.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "ObjectTools.h"
#include "ScopedTransaction.h"
#include "UObject/UnrealType.h"

class UDisplayClusterConfiguratorFactory;

namespace UE::DisplayClusterConfigurator
{
	/** Makes Factory create assets without the default screen. Not a factory member, so the public factory header keeps its layout. */
	void SkipDefaultComponents(UDisplayClusterConfiguratorFactory* Factory);
}

/** Helpers shared by the Configurator subsystem's asset functions (DisplayClusterConfiguratorEditorSubsystem_*.cpp). */
namespace UE::DisplayClusterConfiguratorTopologyScript
{
	using UE::DisplayCluster::Script::RaiseError;
	using UE::DisplayClusterConfiguratorReferenceFixup::EItemType;

	/** The asset objects every topology function works on. */
	struct FAssetContext
	{
		UDisplayClusterBlueprint* Blueprint = nullptr;
		UDisplayClusterConfigurationData* Config = nullptr;
		UDisplayClusterConfigurationCluster* Cluster = nullptr;
	};

	/** Validates the asset argument. Raises and returns false on failure. */
	inline bool GetAssetContext(const TCHAR* FunctionName, UDisplayClusterBlueprint* Blueprint, FAssetContext& OutContext)
	{
		if (Blueprint == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: Blueprint is null"), FunctionName));
			return false;
		}

		UDisplayClusterConfigurationData* Config = Blueprint->GetOrLoadConfig();
		if (Config == nullptr || !IsValid(Config->Cluster))
		{
			RaiseError(FString::Printf(TEXT("%s: %s has no cluster configuration; compile the asset first"), FunctionName, *Blueprint->GetPathName()));
			return false;
		}

		OutContext.Blueprint = Blueprint;
		OutContext.Config = Config;
		OutContext.Cluster = Config->Cluster;
		return true;
	}

	inline UDisplayClusterConfigurationClusterNode* FindNode(const FAssetContext& Context, const FString& NodeId)
	{
		if (Context.Cluster == nullptr)
		{
			return nullptr;
		}

		const TObjectPtr<UDisplayClusterConfigurationClusterNode>* Node = Context.Cluster->Nodes.Find(NodeId);
		return (Node != nullptr && IsValid(*Node)) ? Node->Get() : nullptr;
	}

	/** Finds an existing node. Raises and returns null if it doesn't exist. */
	inline UDisplayClusterConfigurationClusterNode* FindNodeChecked(const TCHAR* FunctionName, const FAssetContext& Context, const FString& NodeId)
	{
		UDisplayClusterConfigurationClusterNode* Node = FindNode(Context, NodeId);
		if (Node == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: %s has no cluster node '%s'"), FunctionName, *GetNameSafe(Context.Blueprint), *NodeId));
		}
		return Node;
	}

	/** Finds an existing viewport anywhere in the cluster. Raises and returns null if it doesn't exist. */
	inline UDisplayClusterConfigurationViewport* FindViewportChecked(const TCHAR* FunctionName, const FAssetContext& Context, const FString& ViewportId, FString* OutNodeId = nullptr)
	{
		UDisplayClusterConfigurationViewport* Viewport = UE::DisplayClusterConfiguratorReferenceFixup::FindViewportInCluster(Context.Cluster, ViewportId, OutNodeId);
		if (Viewport == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: %s has no viewport '%s'"), FunctionName, *GetNameSafe(Context.Blueprint), *ViewportId));
		}
		return Viewport;
	}

	/** Checks a caller-chosen id: not empty, and unchanged by the object name sanitizer. Raises and returns false otherwise. */
	inline bool ValidateIdFormat(const TCHAR* FunctionName, const TCHAR* What, const FString& Id)
	{
		if (Id.IsEmpty())
		{
			RaiseError(FString::Printf(TEXT("%s: the %s is empty"), FunctionName, What));
			return false;
		}

		const FString SanitizedId = ObjectTools::SanitizeObjectName(Id);
		if (!SanitizedId.Equals(Id, ESearchCase::CaseSensitive))
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' is not a valid %s: it contains characters that object names can't contain (a valid id would be '%s')"),
				FunctionName, *Id, What, *SanitizedId));
			return false;
		}

		return true;
	}

	/** Sets a node's host as the details panel does, so listeners (the Output Mapping view) update. */
	inline void SetNodeHost(UDisplayClusterConfigurationClusterNode* Node, const FString& NewHost)
	{
		if (Node == nullptr)
		{
			return;
		}

		FProperty* HostProperty = FindFProperty<FProperty>(UDisplayClusterConfigurationClusterNode::StaticClass(), GET_MEMBER_NAME_CHECKED(UDisplayClusterConfigurationClusterNode, Host));
		if (HostProperty == nullptr)
		{
			Node->Modify();
			Node->Host = NewHost;
			return;
		}

		FEditPropertyChain PropertyChain;
		PropertyChain.AddHead(HostProperty);
		PropertyChain.SetActivePropertyNode(HostProperty);
		PropertyChain.SetActiveMemberPropertyNode(HostProperty);

		// PreEditChange calls Modify()
		Node->PreEditChange(PropertyChain);
		Node->Host = NewHost;

		FPropertyChangedEvent PropertyChangedEvent(HostProperty, EPropertyChangeType::ValueSet);
		FPropertyChangedChainEvent PropertyChangedChainEvent(PropertyChain, PropertyChangedEvent);
		Node->PostEditChangeChainProperty(PropertyChangedChainEvent);
	}

	/**
	 * The stages (root actors) of an asset placed in loaded editor worlds and in game worlds outside play sessions (as the
	 * automation tests create). PIE copies and preview scenes (the Config Editor's own preview) are not included.
	 */
	inline TArray<ADisplayClusterRootActor*> FindPlacedStages(UDisplayClusterBlueprint* Blueprint)
	{
		TArray<ADisplayClusterRootActor*> Stages;

		UClass* GeneratedClass = nullptr;
		if (Blueprint)
		{
			GeneratedClass = Blueprint->GeneratedClass;
		}

		if (GEngine == nullptr || GeneratedClass == nullptr)
		{
			return Stages;
		}

		for (const FWorldContext& WorldContext : GEngine->GetWorldContexts())
		{
			UWorld* World = WorldContext.World();
			if (World == nullptr || (WorldContext.WorldType != EWorldType::Editor && WorldContext.WorldType != EWorldType::Game))
			{
				continue;
			}

			for (TActorIterator<ADisplayClusterRootActor> It(World); It; ++It)
			{
				ADisplayClusterRootActor* Stage = *It;
				if (IsValid(Stage) && !Stage->IsTemplate() && Stage->GetClass()->IsChildOf(GeneratedClass))
				{
					Stages.AddUnique(Stage);
				}
			}
		}

		return Stages;
	}

	/**
	 * Applies one asset topology change to the asset's placed stages inside the caller's transaction. Construct it before
	 * changing the asset: it records the stages' config objects, because the asset's map edits can reach instances directly.
	 * Then change the asset and call Finish().
	 */
	class FStageSync
	{
	public:
		explicit FStageSync(const FAssetContext& InContext)
			: Context(InContext)
			, Stages(FindPlacedStages(InContext.Blueprint))
			, OldPrimaryNodeId(InContext.Cluster ? InContext.Cluster->PrimaryNode.Id : FString())
		{
			for (ADisplayClusterRootActor* Stage : Stages)
			{
				Stage->Modify();

				UDisplayClusterConfigurationData* StageConfig = Stage->GetConfigData();
				if (StageConfig == nullptr)
				{
					continue;
				}

				StageConfig->Modify();
				if (UDisplayClusterConfigurationCluster* StageCluster = StageConfig->Cluster)
				{
					StageCluster->Modify();
					for (const TPair<FString, TObjectPtr<UDisplayClusterConfigurationClusterNode>>& NodePair : StageCluster->Nodes)
					{
						if (UDisplayClusterConfigurationClusterNode* StageNode = NodePair.Value)
						{
							StageNode->Modify();
							for (const TPair<FString, TObjectPtr<UDisplayClusterConfigurationViewport>>& ViewportPair : StageNode->Viewports)
							{
								if (UDisplayClusterConfigurationViewport* StageViewport = ViewportPair.Value)
								{
									StageViewport->Modify();
								}
							}
						}
					}
				}
			}
		}

		/** Renames (NewId set) or removes references on the stages after the asset change. */
		void AddReferenceFixup(EItemType Type, const FString& Id, const TOptional<FString>& NewId = {})
		{
			ReferenceFixups.Add({ Type, Id, NewId });
		}

		/** Changes the host of the stages' nodes that still use OldHost. */
		void AddHostChange(const FString& NodeId, const FString& OldHost, const FString& NewHost)
		{
			HostChanges.Add({ NodeId, OldHost, NewHost });
		}

		/** Syncs the stages' node and viewport maps with the asset, then applies the primary node, host and reference changes. */
		void Finish()
		{
			const FString NewPrimaryNodeId = Context.Cluster ? Context.Cluster->PrimaryNode.Id : FString();

			for (ADisplayClusterRootActor* Stage : Stages)
			{
				if (!IsValid(Stage))
				{
					continue;
				}

				// Syncs the instance node and viewport maps (PropagateDataFromDefaultConfig_Editor); through AActor, where it is public
				static_cast<AActor*>(Stage)->RerunConstructionScripts();

				UDisplayClusterConfigurationData* StageConfig = Stage->GetConfigData();
				UDisplayClusterConfigurationCluster* StageCluster = StageConfig ? StageConfig->Cluster.Get() : nullptr;
				if (StageCluster == nullptr)
				{
					continue;
				}

				// A stage that kept the asset's primary node follows it; a stage override stays
				if (!NewPrimaryNodeId.Equals(OldPrimaryNodeId, ESearchCase::CaseSensitive)
					&& StageCluster->PrimaryNode.Id.Equals(OldPrimaryNodeId, ESearchCase::CaseSensitive))
				{
					StageCluster->Modify();
					StageCluster->PrimaryNode.Id = NewPrimaryNodeId;
				}

				for (const FHostChange& HostChange : HostChanges)
				{
					UDisplayClusterConfigurationClusterNode* StageNode = StageCluster->Nodes.FindRef(HostChange.NodeId);
					if (StageNode != nullptr && StageNode->Host == HostChange.OldHost)
					{
						SetNodeHost(StageNode, HostChange.NewHost);
					}
				}

				for (const FReferenceFixup& Fixup : ReferenceFixups)
				{
					UE::DisplayClusterConfiguratorReferenceFixup::FixupStage(Stage, Fixup.Type, Fixup.Id, Fixup.NewId);
				}
			}
		}

	private:
		struct FReferenceFixup
		{
			EItemType Type;
			FString Id;
			TOptional<FString> NewId;
		};

		struct FHostChange
		{
			FString NodeId;
			FString OldHost;
			FString NewHost;
		};

		const FAssetContext& Context;
		TArray<ADisplayClusterRootActor*> Stages;
		FString OldPrimaryNodeId;
		TArray<FReferenceFixup> ReferenceFixups;
		TArray<FHostChange> HostChanges;
	};

	/** Records the asset objects that every topology change touches. */
	inline void ModifyAsset(const FAssetContext& Context)
	{
		if (Context.Blueprint)
		{
			Context.Blueprint->Modify();
		}

		if (Context.Config)
		{
			Context.Config->Modify();
		}

		if (Context.Cluster)
		{
			Context.Cluster->Modify();
		}
	}

	inline void MarkAssetModified(const FAssetContext& Context, bool bIsStructuralChange)
	{
		FDisplayClusterConfiguratorUtils::MarkDisplayClusterBlueprintAsModified(Context.Blueprint, bIsStructuralChange);

		if (Context.Blueprint)
		{
			Context.Blueprint->MarkPackageDirty();
		}
	}

	/** Raises for a ClusterUtils call that failed after validation passed, and cancels the transaction. */
	inline void FailInternal(const TCHAR* FunctionName, FScopedTransaction& Transaction, const FString& What)
	{
		Transaction.Cancel();
		RaiseError(FString::Printf(TEXT("%s: %s failed; the asset was not changed"), FunctionName, *What));
	}
}
