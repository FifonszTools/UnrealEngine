// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ClusterConfiguration/DisplayClusterConfiguratorComponentUtils.h"

#include "Blueprints/DisplayClusterBlueprint.h"
#include "Blueprints/DisplayClusterBlueprintGeneratedClass.h"
#include "DisplayClusterConfigurationTypes.h"
#include "DisplayClusterConfigurationTypes_Viewport.h"
#include "DisplayClusterProjectionStrings.h"

#include "Components/ActorComponent.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "GameFramework/Actor.h"

namespace UE::DisplayClusterConfiguratorComponentUtils::Private
{
	/** The Blueprint generated classes of the asset's parent Blueprints, nearest first. */
	TArray<UBlueprintGeneratedClass*> GetParentBlueprintClasses(const UDisplayClusterBlueprint* Blueprint)
	{
		TArray<UBlueprintGeneratedClass*> Classes;
		for (UBlueprintGeneratedClass* Class = Cast<UBlueprintGeneratedClass>(Blueprint->ParentClass); Class != nullptr; Class = Cast<UBlueprintGeneratedClass>(Class->GetSuperClass()))
		{
			Classes.Add(Class);
		}

		return Classes;
	}

	/** The root actor class default object, whose components are the native ones. */
	const AActor* GetDefaultActor(const UDisplayClusterBlueprint* Blueprint)
	{
		UBlueprintGeneratedClass* GeneratedClass = Blueprint->GetGeneratedClass();
		const UClass* ActorClass = GeneratedClass ? static_cast<const UClass*>(GeneratedClass) : Blueprint->ParentClass.Get();
		return ActorClass ? Cast<AActor>(ActorClass->GetDefaultObject(false)) : nullptr;
	}

	/** A node's template as the asset's generated class instantiates it (a child override if there is one). */
	UActorComponent* GetNodeTemplate(const USCS_Node* Node, UBlueprintGeneratedClass* GeneratedClass)
	{
		return GeneratedClass ? Node->GetActualComponentTemplate(GeneratedClass) : Node->ComponentTemplate.Get();
	}
}

TArray<const TCHAR*> UE::DisplayClusterConfiguratorComponentUtils::GetComponentKeys(const FString& PolicyType)
{
	using namespace DisplayClusterProjectionStrings;

	if (PolicyType.Equals(projection::Mesh, ESearchCase::IgnoreCase))
	{
		return { cfg::mesh::Component };
	}
	if (PolicyType.Equals(projection::Camera, ESearchCase::IgnoreCase))
	{
		return { cfg::camera::Component };
	}
	if (PolicyType.Equals(projection::MPCDI, ESearchCase::IgnoreCase))
	{
		return { cfg::mpcdi::Component, cfg::mpcdi::Origin };
	}
	if (PolicyType.Equals(projection::EasyBlend, ESearchCase::IgnoreCase))
	{
		return { cfg::easyblend::Origin };
	}
	if (PolicyType.Equals(projection::VIOSO, ESearchCase::IgnoreCase))
	{
		return { cfg::VIOSO::Origin };
	}
	if (PolicyType.Equals(projection::Domeprojection, ESearchCase::IgnoreCase))
	{
		return { cfg::domeprojection::Origin };
	}

	return {};
}

UActorComponent* UE::DisplayClusterConfiguratorComponentUtils::FindComponentTemplate(const UDisplayClusterBlueprint* Blueprint, FName Name, USCS_Node** OutNode)
{
	if (OutNode != nullptr)
	{
		*OutNode = nullptr;
	}

	if (Blueprint == nullptr || Name.IsNone())
	{
		return nullptr;
	}

	UBlueprintGeneratedClass* GeneratedClass = Blueprint->GetGeneratedClass();

	// The asset's own nodes first, then its parent Blueprints' nodes, nearest first
	TArray<const USimpleConstructionScript*> ConstructionScripts;
	ConstructionScripts.Add(Blueprint->SimpleConstructionScript.Get());
	for (const UBlueprintGeneratedClass* ParentClass : Private::GetParentBlueprintClasses(Blueprint))
	{
		ConstructionScripts.Add(ParentClass->SimpleConstructionScript.Get());
	}

	for (const USimpleConstructionScript* SimpleConstructionScript : ConstructionScripts)
	{
		USCS_Node* Node = SimpleConstructionScript ? SimpleConstructionScript->FindSCSNode(Name) : nullptr;
		if (Node != nullptr)
		{
			if (OutNode != nullptr)
			{
				*OutNode = Node;
			}
			return Private::GetNodeTemplate(Node, GeneratedClass);
		}
	}

	if (const AActor* DefaultActor = Private::GetDefaultActor(Blueprint))
	{
		for (UActorComponent* Component : DefaultActor->GetComponents())
		{
			if (Component != nullptr && Component->GetFName() == Name)
			{
				return Component;
			}
		}
	}

	return nullptr;
}

TArray<FString> UE::DisplayClusterConfiguratorComponentUtils::GetComponentNames(const UDisplayClusterBlueprint* Blueprint, const UClass* ComponentClass)
{
	TArray<FString> Names;
	if (Blueprint == nullptr)
	{
		return Names;
	}

	auto IsListed = [ComponentClass](const UActorComponent* Component)
	{
		return Component != nullptr && !Component->HasAnyFlags(RF_Transient) && (ComponentClass == nullptr || Component->IsA(ComponentClass));
	};

	if (const AActor* DefaultActor = Private::GetDefaultActor(Blueprint))
	{
		for (const UActorComponent* Component : DefaultActor->GetComponents())
		{
			if (IsListed(Component))
			{
				Names.Add(Component->GetName());
			}
		}
	}

	// Parent Blueprints' components first, root-most first, then the asset's own
	TArray<const USimpleConstructionScript*> ConstructionScripts;
	for (const UBlueprintGeneratedClass* ParentClass : Private::GetParentBlueprintClasses(Blueprint))
	{
		ConstructionScripts.Insert(ParentClass->SimpleConstructionScript.Get(), 0);
	}
	ConstructionScripts.Add(Blueprint->SimpleConstructionScript.Get());

	UBlueprintGeneratedClass* GeneratedClass = Blueprint->GetGeneratedClass();
	for (const USimpleConstructionScript* SimpleConstructionScript : ConstructionScripts)
	{
		if (SimpleConstructionScript == nullptr)
		{
			continue;
		}

		for (const USCS_Node* Node : SimpleConstructionScript->GetAllNodes())
		{
			if (Node != nullptr && IsListed(Private::GetNodeTemplate(Node, GeneratedClass)))
			{
				Names.AddUnique(Node->GetVariableName().ToString());
			}
		}
	}

	return Names;
}

TArray<FString> UE::DisplayClusterConfiguratorComponentUtils::FindComponentReferences(const UDisplayClusterConfigurationData* Config, const FString& Name)
{
	TArray<FString> Paths;
	if (Config == nullptr || Config->Cluster == nullptr || Name.IsEmpty())
	{
		return Paths;
	}

	// FString == is case-insensitive, as component names (FNames) are
	for (const TPair<FString, TObjectPtr<UDisplayClusterConfigurationClusterNode>>& NodePair : Config->Cluster->Nodes)
	{
		const UDisplayClusterConfigurationClusterNode* Node = NodePair.Value;
		if (Node == nullptr)
		{
			continue;
		}

		const FString NodePath = FString::Printf(TEXT("Cluster.Nodes.%s"), *NodePair.Key);
		if (Node->OutputRemap.MeshComponentName == Name)
		{
			Paths.Add(NodePath + TEXT(".OutputRemap.MeshComponentName"));
		}

		for (const TPair<FString, TObjectPtr<UDisplayClusterConfigurationViewport>>& ViewportPair : Node->Viewports)
		{
			const UDisplayClusterConfigurationViewport* Viewport = ViewportPair.Value;
			if (Viewport == nullptr)
			{
				continue;
			}

			const FString ViewportPath = FString::Printf(TEXT("%s.Viewports.%s"), *NodePath, *ViewportPair.Key);

			// Custom policies are left to the user, as the Config Editor's rename does
			const FDisplayClusterConfigurationProjection& Policy = Viewport->ProjectionPolicy;
			if (!Policy.bIsCustom)
			{
				for (const TCHAR* Key : GetComponentKeys(Policy.Type))
				{
					const FString* Value = Policy.Parameters.Find(Key);
					if (Value != nullptr && *Value == Name)
					{
						Paths.Add(FString::Printf(TEXT("%s.ProjectionPolicy.Parameters.%s"), *ViewportPath, Key));
					}
				}
			}

			if (Viewport->Camera == Name)
			{
				Paths.Add(ViewportPath + TEXT(".Camera"));
			}

			if (Viewport->DisplayDeviceName == Name)
			{
				Paths.Add(ViewportPath + TEXT(".DisplayDeviceName"));
			}
		}
	}

	return Paths;
}
