// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DisplayClusterConfiguratorEditorSubsystem.h"
#include "DisplayClusterConfiguratorEditorSubsystemScript.h"

#include "Blueprints/DisplayClusterBlueprintGeneratedClass.h"
#include "ClusterConfiguration/DisplayClusterConfiguratorComponentUtils.h"

#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/ComponentEditorUtils.h"
#include "Kismet2/Kismet2NameValidators.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "SubobjectData.h"
#include "SubobjectDataHandle.h"
#include "SubobjectDataSubsystem.h"

#define LOCTEXT_NAMESPACE "DisplayClusterConfiguratorEditorSubsystem_Components"

namespace UE::DisplayClusterConfiguratorComponentsScript
{
	using namespace UE::DisplayClusterConfiguratorTopologyScript;
	namespace ComponentUtils = UE::DisplayClusterConfiguratorComponentUtils;

	/** Raises and returns false if a Blueprint can't add ComponentClass, as the Blueprint editor's Add Component list filters it. */
	bool ValidateComponentClass(const TCHAR* FunctionName, const UClass* ComponentClass)
	{
		if (ComponentClass == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: ComponentClass is null"), FunctionName));
			return false;
		}

		const FString ClassName = ComponentClass->GetName();
		if (FKismetEditorUtilities::IsClassABlueprintSkeleton(ComponentClass))
		{
			RaiseError(FString::Printf(TEXT("%s: %s is a Blueprint skeleton class; pass its generated class"), FunctionName, *ClassName));
			return false;
		}

		if (ComponentClass->HasAnyClassFlags(CLASS_Abstract))
		{
			RaiseError(FString::Printf(TEXT("%s: %s is abstract"), FunctionName, *ClassName));
			return false;
		}

		if (!FKismetEditorUtilities::IsClassABlueprintSpawnableComponent(ComponentClass))
		{
			RaiseError(FString::Printf(TEXT("%s: %s isn't a BlueprintSpawnableComponent, so Blueprints can't add it"), FunctionName, *ClassName));
			return false;
		}

		if (ComponentClass->HasAnyClassFlags(CLASS_Deprecated | CLASS_NewerVersionExists))
		{
			RaiseError(FString::Printf(TEXT("%s: %s is deprecated"), FunctionName, *ClassName));
			return false;
		}

		if (ComponentClass->HasAnyClassFlags(CLASS_Transient))
		{
			RaiseError(FString::Printf(TEXT("%s: %s is transient, so the asset can't save it"), FunctionName, *ClassName));
			return false;
		}

		return true;
	}

	/**
	 * Checks a new component name as the Blueprint editor's rename does. ExistingName is the renamed component's name, so a
	 * case-only rename passes. Raises and returns false if the name is invalid or used.
	 */
	bool ValidateNewComponentName(const TCHAR* FunctionName, const FAssetContext& Context, const FString& Name, const UActorComponent* Template, FName ExistingName = NAME_None)
	{
		if (!ValidateIdFormat(FunctionName, TEXT("component name"), Name))
		{
			return false;
		}

		if (!FComponentEditorUtils::IsValidVariableNameString(Template, Name))
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' is reserved for engine use"), FunctionName, *Name));
			return false;
		}

		EValidatorResult Result = FKismetNameValidator(Context.Blueprint, ExistingName).IsValid(Name);

		// Native components aren't Blueprint variables, so the validator doesn't know all their names
		const bool bIsExistingName = !ExistingName.IsNone() && Name.Equals(ExistingName.ToString(), ESearchCase::IgnoreCase);
		if (Result == EValidatorResult::Ok && !bIsExistingName && ComponentUtils::FindComponentTemplate(Context.Blueprint, FName(*Name, FNAME_Find)) != nullptr)
		{
			Result = EValidatorResult::AlreadyInUse;
		}

		if (Result != EValidatorResult::Ok)
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' can't name a component of %s: %s"),
				FunctionName, *Name, *Context.Blueprint->GetName(), *INameValidatorInterface::GetErrorText(Name, Result).ToString()));
			return false;
		}

		return true;
	}

	/** The SCS node of a component added in the asset itself. Raises and returns null for a native, inherited or missing one. */
	USCS_Node* FindOwnComponentNode(const TCHAR* FunctionName, const FAssetContext& Context, const FString& ComponentName)
	{
		USCS_Node* Node = nullptr;
		const UActorComponent* Component = ComponentUtils::FindComponentTemplate(Context.Blueprint, FName(*ComponentName, FNAME_Find), &Node);
		if (Component == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: %s has no component '%s' (list them with get_component_names)"), FunctionName, *Context.Blueprint->GetName(), *ComponentName));
			return nullptr;
		}

		if (Node == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' is a native component of the root actor class; only components added in %s can be changed"),
				FunctionName, *ComponentName, *Context.Blueprint->GetName()));
			return nullptr;
		}

		if (Node->GetSCS() != Context.Blueprint->SimpleConstructionScript)
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' is inherited from a parent Blueprint; change it in the asset that adds it"), FunctionName, *ComponentName));
			return nullptr;
		}

		return Node;
	}

	/**
	 * The scene component a new component attaches to: ParentName's, or the root when ParentName is empty. OutParentNode
	 * receives its SCS node, or null for a native one. Raises and returns null if it is missing or not a scene component.
	 */
	USceneComponent* FindParentComponent(const TCHAR* FunctionName, const FAssetContext& Context, const FString& ParentName, USCS_Node*& OutParentNode)
	{
		OutParentNode = nullptr;

		if (ParentName.IsEmpty())
		{
			USceneComponent* RootComponent = Context.Blueprint->SimpleConstructionScript->GetSceneRootComponentTemplate(false, &OutParentNode);
			if (RootComponent == nullptr)
			{
				RaiseError(FString::Printf(TEXT("%s: %s has no root component; compile the asset first"), FunctionName, *Context.Blueprint->GetName()));
			}
			return RootComponent;
		}

		UActorComponent* Component = ComponentUtils::FindComponentTemplate(Context.Blueprint, FName(*ParentName, FNAME_Find), &OutParentNode);
		USceneComponent* SceneComponent = Cast<USceneComponent>(Component);
		if (Component == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: %s has no component '%s' (list them with get_component_names)"), FunctionName, *Context.Blueprint->GetName(), *ParentName));
		}
		else if (SceneComponent == nullptr)
		{
			RaiseError(FString::Printf(TEXT("%s: '%s' is a %s, which has no transform, so it can't be a parent"), FunctionName, *ParentName, *Component->GetClass()->GetName()));
		}

		return SceneComponent;
	}

	/** References to ComponentName that removing it would break: the asset's, and placed stages' overrides of them. */
	TArray<FString> FindBlockingReferences(const FAssetContext& Context, const FString& ComponentName)
	{
		TArray<FString> References = ComponentUtils::FindComponentReferences(Context.Config, ComponentName);
		const TArray<FString> AssetReferences = References;

		for (ADisplayClusterRootActor* Stage : FindPlacedStages(Context.Blueprint))
		{
			for (const FString& Path : ComponentUtils::FindComponentReferences(Stage->GetConfigData(), ComponentName))
			{
				// A stage that follows the asset repeats the asset's references
				if (!AssetReferences.Contains(Path))
				{
					References.Add(FString::Printf(TEXT("%s on stage %s"), *Path, *Stage->GetActorNameOrLabel()));
				}
			}
		}

		return References;
	}

	/** The subobject handles of the asset's class default object (OutContextHandle) and of Node. False if either is missing. */
	bool FindSubobjectHandles(USubobjectDataSubsystem* Subsystem, const FAssetContext& Context, const USCS_Node* Node, FSubobjectDataHandle& OutContextHandle, FSubobjectDataHandle& OutNodeHandle)
	{
		UClass* GeneratedClass = Context.Blueprint->GeneratedClass;

		// FSubobjectData::GetSCSNode is private; an SCS node's entry holds the node's template
		const UActorComponent* NodeTemplate = Node ? Node->ComponentTemplate.Get() : nullptr;
		if (Subsystem == nullptr || GeneratedClass == nullptr || NodeTemplate == nullptr)
		{
			return false;
		}

		TArray<FSubobjectDataHandle> Handles;
		Subsystem->GatherSubobjectData(GeneratedClass->GetDefaultObject(), Handles);

		for (const FSubobjectDataHandle& Handle : Handles)
		{
			const FSubobjectData* Data = Handle.GetData();
			if (Data == nullptr)
			{
				continue;
			}

			if (Data->IsActor())
			{
				OutContextHandle = Handle;
			}
			else if (Data->GetComponentTemplate() == NodeTemplate)
			{
				OutNodeHandle = Handle;
			}
		}

		return OutContextHandle.IsValid() && OutNodeHandle.IsValid();
	}
}

UActorComponent* UDisplayClusterConfiguratorEditorSubsystem::AddComponent(UDisplayClusterBlueprint* Blueprint, TSubclassOf<UActorComponent> ComponentClass,
	const FString& ComponentName, const FString& ParentComponentName)
{
	using namespace UE::DisplayClusterConfiguratorComponentsScript;

	const TCHAR* FunctionName = TEXT("AddComponent");

	FAssetContext Context;
	if (!GetAssetContext(FunctionName, Blueprint, Context))
	{
		return nullptr;
	}

	USimpleConstructionScript* ConstructionScript = Context.Blueprint->SimpleConstructionScript;
	UBlueprintGeneratedClass* GeneratedClass = Context.Blueprint->GetGeneratedClass();
	if (ConstructionScript == nullptr || GeneratedClass == nullptr)
	{
		RaiseError(FString::Printf(TEXT("%s: %s has no construction script; compile the asset first"), FunctionName, *Context.Blueprint->GetName()));
		return nullptr;
	}

	UClass* Class = ComponentClass.Get();
	if (!ValidateComponentClass(FunctionName, Class)
		|| !ValidateNewComponentName(FunctionName, Context, ComponentName, Class->GetDefaultObject<UActorComponent>()))
	{
		return nullptr;
	}

	const bool bIsSceneComponent = Class->IsChildOf<USceneComponent>();
	USCS_Node* ParentNode = nullptr;
	USceneComponent* ParentComponent = nullptr;
	if (bIsSceneComponent)
	{
		ParentComponent = FindParentComponent(FunctionName, Context, ParentComponentName, ParentNode);
		if (ParentComponent == nullptr)
		{
			return nullptr;
		}
	}
	else if (!ParentComponentName.IsEmpty())
	{
		RaiseError(FString::Printf(TEXT("%s: %s has no transform, so it can't be attached to '%s'; leave ParentComponentName empty"),
			FunctionName, *Class->GetName(), *ParentComponentName));
		return nullptr;
	}

	FScopedTransaction Transaction(LOCTEXT("AddComponent", "Add Component"), !GIsTransacting);
	FStageSync StageSync(Context);
	ModifyAsset(Context);

	// Records the new template's initial state, so undo removes it
	USCS_Node* Node = ConstructionScript->CreateNode(Class, FName(*ComponentName));
	UActorComponent* Template = Node ? Node->GetActualComponentTemplate(GeneratedClass) : nullptr;
	if (Template == nullptr || !Node->GetVariableName().ToString().Equals(ComponentName, ESearchCase::CaseSensitive))
	{
		FailInternal(FunctionName, Transaction, FString::Printf(TEXT("creating the component '%s'"), *ComponentName));
		return nullptr;
	}

	// Parented as the MPCDI importer parents its screens; a component without a transform is a top-level node
	if (!bIsSceneComponent)
	{
		ConstructionScript->AddNode(Node);
	}
	else if (ParentNode != nullptr && ParentNode->GetSCS() == ConstructionScript)
	{
		ParentNode->AddChildNode(Node);
	}
	else
	{
		if (ParentNode != nullptr)
		{
			Node->SetParent(ParentNode);
		}
		else
		{
			Node->SetParent(ParentComponent);
		}

		ConstructionScript->AddNode(Node);
	}

	MarkAssetModified(Context, true);
	StageSync.Finish();

	return Template;
}

TArray<FString> UDisplayClusterConfiguratorEditorSubsystem::RenameComponent(UDisplayClusterBlueprint* Blueprint, const FString& ComponentName, const FString& NewName)
{
	using namespace UE::DisplayClusterConfiguratorComponentsScript;

	const TCHAR* FunctionName = TEXT("RenameComponent");

	FAssetContext Context;
	if (!GetAssetContext(FunctionName, Blueprint, Context))
	{
		return {};
	}

	USCS_Node* Node = FindOwnComponentNode(FunctionName, Context, ComponentName);
	if (Node == nullptr)
	{
		return {};
	}

	const FName OldName = Node->GetVariableName();
	const FString OldNameString = OldName.ToString();

	// Already named so: nothing to change, so no transaction
	if (NewName.Equals(OldNameString, ESearchCase::CaseSensitive))
	{
		return {};
	}

	if (!ValidateNewComponentName(FunctionName, Context, NewName, Node->ComponentTemplate, OldName))
	{
		return {};
	}

	TArray<FString> ChangedPaths = ComponentUtils::FindComponentReferences(Context.Config, OldNameString);

	FScopedTransaction Transaction(LOCTEXT("RenameComponent", "Rename Component"), !GIsTransacting);
	FStageSync StageSync(Context);
	ModifyAsset(Context);

	// Before the rename, so an open Config Editor's rename handler finds nothing left to change
	UE::DisplayClusterConfiguratorReferenceFixup::FixupBlueprint(Context.Blueprint, EItemType::Component, OldNameString, NewName);

	FBlueprintEditorUtils::RenameComponentMemberVariable(Context.Blueprint, Node, FName(*NewName));
	if (!Node->GetVariableName().ToString().Equals(NewName, ESearchCase::CaseSensitive))
	{
		FailInternal(FunctionName, Transaction, FString::Printf(TEXT("renaming the component '%s' to '%s'"), *OldNameString, *NewName));
		return {};
	}

	// RenameComponentMemberVariable already marked the asset structurally modified
	StageSync.AddReferenceFixup(EItemType::Component, OldNameString, NewName);
	StageSync.Finish();

	return ChangedPaths;
}

void UDisplayClusterConfiguratorEditorSubsystem::RemoveComponent(UDisplayClusterBlueprint* Blueprint, const FString& ComponentName)
{
	using namespace UE::DisplayClusterConfiguratorComponentsScript;

	const TCHAR* FunctionName = TEXT("RemoveComponent");

	FAssetContext Context;
	if (!GetAssetContext(FunctionName, Blueprint, Context))
	{
		return;
	}

	USCS_Node* Node = FindOwnComponentNode(FunctionName, Context, ComponentName);
	if (Node == nullptr)
	{
		return;
	}

	const FString Name = Node->GetVariableName().ToString();

	const TArray<FString> References = FindBlockingReferences(Context, Name);
	if (!References.IsEmpty())
	{
		RaiseError(FString::Printf(TEXT("%s: '%s' is still referenced by %s; point them at another component (set_viewport_property, set_node_property) first"),
			FunctionName, *Name, *FString::Join(References, TEXT(", "))));
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("RemoveComponent", "Remove Component"), !GIsTransacting);
	FStageSync StageSync(Context);
	ModifyAsset(Context);

	// The Blueprint editor's delete: it promotes the children and renames the template out of the way, so the name can be
	// reused before a compile
	USubobjectDataSubsystem* Subsystem = USubobjectDataSubsystem::Get();
	FSubobjectDataHandle ContextHandle;
	FSubobjectDataHandle NodeHandle;
	if (!FindSubobjectHandles(Subsystem, Context, Node, ContextHandle, NodeHandle))
	{
		FailInternal(FunctionName, Transaction, FString::Printf(TEXT("finding the component '%s' in the asset's components"), *Name));
		return;
	}

	// Removes it from the asset's visibility lists
	UE::DisplayClusterConfiguratorReferenceFixup::FixupBlueprint(Context.Blueprint, EItemType::Component, Name, {});

	if (Subsystem->DeleteSubobjects(ContextHandle, { NodeHandle }, Context.Blueprint) != 1)
	{
		FailInternal(FunctionName, Transaction, FString::Printf(TEXT("removing the component '%s'"), *Name));
		return;
	}

	// DeleteSubobjects already marked the asset structurally modified
	StageSync.AddReferenceFixup(EItemType::Component, Name);
	StageSync.Finish();
}

TArray<FString> UDisplayClusterConfiguratorEditorSubsystem::GetComponentNames(UDisplayClusterBlueprint* Blueprint, TSubclassOf<UActorComponent> ComponentClass)
{
	using namespace UE::DisplayClusterConfiguratorComponentsScript;

	FAssetContext Context;
	if (!GetAssetContext(TEXT("GetComponentNames"), Blueprint, Context))
	{
		return {};
	}

	return ComponentUtils::GetComponentNames(Context.Blueprint, ComponentClass.Get());
}

#undef LOCTEXT_NAMESPACE
