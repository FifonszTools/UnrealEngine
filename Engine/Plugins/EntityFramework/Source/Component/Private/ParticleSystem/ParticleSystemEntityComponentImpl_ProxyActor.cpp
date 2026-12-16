// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ParticleSystem/ParticleSystemEntityComponentImpl_ProxyActor.h"

#include "Entity.h"
#include "ParticleSystemEntityComponent.h"
#include "ParticleSystem/ParticleSystemEntityComponentImpl.h"
#include "ParticleSystem/ParticleSystemEntitySceneComponentUtils.h"

#include "AutoRTFM.h"
#include "Engine/World.h"
#include "NiagaraComponent.h"
#include "NiagaraDataInterfaceArrayFloat.h"
#include "NiagaraDataInterfaceArrayFunctionLibrary.h"
#include "NiagaraFunctionLibrary.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemInstanceController.h"

void FParticleSystemEntityComponentImpl_ProxyActor::Initialize()
{
	FActorSpawnParameters SpawnParameters;
	SpawnParameters.ObjectFlags = RF_Transient; // Make sure this actor is not part of the undo redo (default value is RF_Transitional)
#if WITH_EDITOR
	SpawnParameters.bHideFromSceneOutliner = true;
#endif // WITH_EDITOR

	UWorld* World = Owner->GetWorldChecked();
	ProxyActor = Cast<AParticleSystemProxyActor>(World->SpawnActor(AParticleSystemProxyActor::StaticClass(), nullptr, SpawnParameters));
	if (ProxyActor)
	{
		if (TOptional<FTransform> OwnerTransform = GetOwnerGlobalTransform())
		{
			ProxyActor->SetActorTransform(*OwnerTransform);
		}
	#if WITH_EDITOR
		ProxyActor->SelectionEntity = Owner->GetEntity();
	#endif
	}

	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		NiagaraComponent->SetCreateSceneComponentUtilsFunction([OwnerComponent = Owner]() { return new verse::FNiagaraEntitySceneComponentUtils(OwnerComponent); });
		PRAGMA_ENABLE_DEPRECATION_WARNINGS
		NiagaraComponent->SetAsset(GetOwnerNiagaraSystem());
		verse::particle_system_component_private::SetParametersFromVerseProperties(*this, Owner);

		if (GetOwnerTickPostPhysics())
		{
			NiagaraComponent->SetTickGroup(ETickingGroup::TG_PostPhysics);
			NiagaraComponent->SetTickBehavior(ENiagaraTickBehavior::UseComponentTickGroup);
		}
	}

#if WITH_EDITOR
	if (UNiagaraSystem* System = GetOwnerNiagaraSystem())
	{
		SubscribedSystem = System;
		OnRuntimeRequirementsChangedHandle = System->OnRuntimeRequirementsChanged().AddRaw(this, &FParticleSystemEntityComponentImpl_ProxyActor::OnAssetRuntimeRequirementsChanged);
	}
#endif // WITH_EDITOR
}

FParticleSystemEntityComponentImpl_ProxyActor::~FParticleSystemEntityComponentImpl_ProxyActor()
{
#if WITH_EDITOR
	UnsubscribeFromAssetChanges();
#endif // WITH_EDITOR
}

#if WITH_EDITOR
void FParticleSystemEntityComponentImpl_ProxyActor::OnOwnerBeginDestroy()
{
	// The subscription is a raw binding, and an owner destroyed without Shutdown keeps this alive until FinishDestroy.
	UnsubscribeFromAssetChanges();
}
#endif // WITH_EDITOR

void FParticleSystemEntityComponentImpl_ProxyActor::Shutdown()
{
#if WITH_EDITOR
	UnsubscribeFromAssetChanges();
#endif // WITH_EDITOR

	if (ProxyActor)
	{
		// Removal can run closed inside a Verse transaction, and destroying an actor notifies editor listeners that cannot run there.
		// The destroy then waits for the commit, and runs right away from open code.
		TWeakObjectPtr<AParticleSystemProxyActor> WeakProxy = ProxyActor.Get();
		UE_AUTORTFM_ONCOMMIT(WeakProxy)
		{
			if (AParticleSystemProxyActor* Proxy = WeakProxy.Get())
			{
				Proxy->Destroy();
			}
		};
		ProxyActor = nullptr;
	}
}

bool FParticleSystemEntityComponentImpl_ProxyActor::IsInitialized() const
{
	return GetNiagaraComponent() != nullptr;
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetWorldTransform(const FTransform& InTransform)
{
	if (ProxyActor)
	{
		ProxyActor->SetActorTransform(InTransform);
	}
}

bool FParticleSystemEntityComponentImpl_ProxyActor::WantsWorldTransform() const
{
	// Registered covers an effect the scalability manager culled: it reads as inactive, and the manager wakes it by where it is.
	const UNiagaraComponent* NiagaraComponent = GetNiagaraComponent();
	return NiagaraComponent && (NiagaraComponent->IsActive() || NiagaraComponent->IsAwaitingActivation() || NiagaraComponent->IsRegisteredWithScalabilityManager());
}

void FParticleSystemEntityComponentImpl_ProxyActor::Activate(bool bReset)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		// Niagara playback can take locks that are unsafe in closed transactions.
		// Commit callbacks preserve the order of playback and proxy destruction.
		// UNiagaraComponent::IsActive() reflects committed playback, not pending changes.
		TWeakObjectPtr<UNiagaraComponent> WeakNiagaraComponent(NiagaraComponent);
		const TOptional<FTransform> OwnerTransform = GetOwnerGlobalTransform();
		UE_AUTORTFM_ONCOMMIT(WeakNiagaraComponent, OwnerTransform, bReset)
		{
			if (UNiagaraComponent* Component = WeakNiagaraComponent.Get())
			{
				// The entity could have moved while the effect was idle. See WantsWorldTransform.
				if (OwnerTransform.IsSet())
				{
					Component->SetWorldTransform(*OwnerTransform);
				}
				Component->Activate(bReset);
			}
		};
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::Deactivate()
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		TWeakObjectPtr<UNiagaraComponent> WeakNiagaraComponent(NiagaraComponent);
		UE_AUTORTFM_ONCOMMIT(WeakNiagaraComponent)
		{
			if (UNiagaraComponent* Component = WeakNiagaraComponent.Get())
			{
				Component->Deactivate();
			}
		};
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::DeactivateImmediate()
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		TWeakObjectPtr<UNiagaraComponent> WeakNiagaraComponent(NiagaraComponent);
		UE_AUTORTFM_ONCOMMIT(WeakNiagaraComponent)
		{
			if (UNiagaraComponent* Component = WeakNiagaraComponent.Get())
			{
				Component->DeactivateImmediate();
			}
		};
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableBool(FName InName, bool InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariableBool(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableInt(FName InName, int32 InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariableInt(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableFloat(FName InName, float InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariableFloat(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableVec2(FName InName, FVector2D InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariableVec2(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableVec3(FName InName, FVector InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariableVec3(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariablePosition(FName InName, FVector InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariablePosition(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableLinearColor(FName InName, const FLinearColor& InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariableLinearColor(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableMaterial(FName InName, UMaterialInterface* InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariableMaterial(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableTexture(FName InName, UTexture* InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariableTexture(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableObject(FName InName, UObject* InValue)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetVariableObject(InName, InValue);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableArrayBool(FName InName, TConstArrayView<bool> InValues)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayBool(NiagaraComponent, InName, TArray<bool>(InValues));
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableArrayInt32(FName InName, TConstArrayView<int64> InValues)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayInt32(NiagaraComponent, InName, InValues);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableArrayFloat(FName InName, TConstArrayView<double> InValues)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayFloat(NiagaraComponent, InName, InValues);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableArrayVec2(FName InName, TConstArrayView<FVector2f> InValues)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayVector2D(NiagaraComponent, InName, InValues);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableArrayVec3(FName InName, TConstArrayView<FVector3f> InValues)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayVector(NiagaraComponent, InName, InValues);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableArrayPosition(FName InName, TConstArrayView<FVector> InValues)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		TArray<FVector> Values(InValues);

		// Without a controller (Initialize seeds before activation) the component rebases against the origin, not the tile its
		// instance will pick. Shifted here rather than written to the store directly, so the editor variant is still kept.
		if (!NiagaraComponent->GetSystemInstanceController().IsValid())
		{
			// From the entity rather than the component, which an idle host does not keep up. See WantsWorldTransform.
			const TOptional<FTransform> OwnerTransform = GetOwnerGlobalTransform();
			const FVector TileOrigin = verse::particle_system_component_private::GetLWCTileOriginForLocation(NiagaraComponent->GetAsset(), OwnerTransform.IsSet() ? OwnerTransform->GetLocation() : NiagaraComponent->GetComponentLocation());
			for (FVector& Value : Values)
			{
				Value -= TileOrigin;
			}
		}

		UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayPosition(NiagaraComponent, InName, Values);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetVariableArrayColor(FName InName, TConstArrayView<FLinearColor> InValues)
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		UNiagaraDataInterfaceArrayFunctionLibrary::SetNiagaraArrayColor(NiagaraComponent, InName, TArray<FLinearColor>(InValues));
	}
}

bool FParticleSystemEntityComponentImpl_ProxyActor::HasPositionArrayParameter(FName InName) const
{
	UNiagaraComponent* NiagaraComponent = GetNiagaraComponent();
	return NiagaraComponent && UNiagaraFunctionLibrary::GetDataInterface<UNiagaraDataInterfaceArrayPosition>(NiagaraComponent, InName) != nullptr;
}

UNiagaraComponent* FParticleSystemEntityComponentImpl_ProxyActor::GetNiagaraComponent() const
{
	return ProxyActor ? ProxyActor->GetNiagaraComponent() : nullptr;
}

FPrimitiveSceneProxy* FParticleSystemEntityComponentImpl_ProxyActor::GetDebugSceneProxy() const
{
	UNiagaraComponent* NiagaraComponent = GetNiagaraComponent();
	return NiagaraComponent ? NiagaraComponent->GetSceneProxy() : nullptr;
}

TOptional<FTransform> FParticleSystemEntityComponentImpl_ProxyActor::GetDebugWorldTransform() const
{
	return ProxyActor ? TOptional<FTransform>(ProxyActor->GetActorTransform()) : NullOpt;
}

EParticleSystemHostActivity FParticleSystemEntityComponentImpl_ProxyActor::GetDebugActivity() const
{
	UNiagaraComponent* NiagaraComponent = GetNiagaraComponent();
	if (NiagaraComponent == nullptr)
	{
		return EParticleSystemHostActivity::NoHost;
	}
	if (!NiagaraComponent->IsActive())
	{
		return EParticleSystemHostActivity::Stopped;
	}

	// UNiagaraComponent stays active after Deactivate until its particles finish; only the requested state tells them apart.
	const FNiagaraSystemInstanceControllerConstPtr Controller = NiagaraComponent->GetSystemInstanceController();
	const bool bRequestedActive = Controller.IsValid() && Controller->GetRequestedExecutionState() == ENiagaraExecutionState::Active;
	return bRequestedActive ? EParticleSystemHostActivity::Playing : EParticleSystemHostActivity::Finishing;
}

#if WITH_DEV_AUTOMATION_TESTS
void FParticleSystemEntityComponentImpl_ProxyActor::SetDebugFinishing()
{
	// The active flag DeactivateInternal leaves while particles finish; without an instance, GetDebugActivity reads that as finishing.
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->SetActiveFlag(true);
	}
}
#endif

FNiagaraUserRedirectionParameterStore* FParticleSystemEntityComponentImpl_ProxyActor::GetOverrideParameters()
{
	UNiagaraComponent* NiagaraComponent = GetNiagaraComponent();
	return NiagaraComponent ? &NiagaraComponent->GetOverrideParameters() : nullptr;
}

FNiagaraSystemInstanceController* FParticleSystemEntityComponentImpl_ProxyActor::GetSystemInstanceController()
{
	UNiagaraComponent* NiagaraComponent = GetNiagaraComponent();
	return NiagaraComponent ? NiagaraComponent->GetSystemInstanceController().Get() : nullptr;
}

void FParticleSystemEntityComponentImpl_ProxyActor::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(ProxyActor, Owner);
}

void FParticleSystemEntityComponentImpl_ProxyActor::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(sizeof(FParticleSystemEntityComponentImpl_ProxyActor));
}

#if WITH_EDITOR

void FParticleSystemEntityComponentImpl_ProxyActor::SetHiddenInEditor(bool bInHidden)
{
	if (ProxyActor)
	{
		ProxyActor->SetIsTemporarilyHiddenInEditor(bInHidden);
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::SetRenderAsSelected(bool bInSelected)
{
	if (ProxyActor)
	{
		ProxyActor->bRenderSelected = bInSelected;
		ProxyActor->PushSelectionToProxies();
		ProxyActor->MarkComponentsRenderStateDirty();
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::ResetInLevel()
{
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		TWeakObjectPtr<UNiagaraComponent> WeakNiagaraComponent(NiagaraComponent);
		const TOptional<FTransform> OwnerTransform = GetOwnerGlobalTransform();
		UE_AUTORTFM_ONCOMMIT(WeakNiagaraComponent, OwnerTransform)
		{
			if (UNiagaraComponent* Component = WeakNiagaraComponent.Get())
			{
				// Plays the effect, so an idle host is placed first as Activate places it.
				if (OwnerTransform.IsSet())
				{
					Component->SetWorldTransform(*OwnerTransform);
				}
				Component->ReinitializeSystem();
			}
		};
	}
}

void FParticleSystemEntityComponentImpl_ProxyActor::OnAssetRuntimeRequirementsChanged(UNiagaraSystem* ChangedSystem)
{
	// Only worth asking once the direct implementation would be chosen. Checked before the requirements so that with direct
	// simulation off they are never read, and a finished effect is not restarted by a recreate that keeps this host.
	if (!ParticleSystemEntityComponentCVars::IsDirectSimulationEnabled()
		|| ChangedSystem == nullptr || ChangedSystem != SubscribedSystem.Get()
		|| !EnumHasAllFlags(FParticleSystemEntityComponentImpl::OwnerCapabilities, GetOwnerHostRuntimeRequirements(*ChangedSystem)))
	{
		return;
	}

	// Deferred to the owner's next tick, after the update context following this change has committed: replacing the
	// host here would free the UNiagaraComponent that context still holds. A pending request is not duplicated.
	RequestOwnerRecreateImplementation(GetOwnerShouldReplacementPlay());
}

void FParticleSystemEntityComponentImpl_ProxyActor::UnsubscribeFromAssetChanges()
{
	if (UNiagaraSystem* System = SubscribedSystem.Get())
	{
		System->OnRuntimeRequirementsChanged().Remove(OnRuntimeRequirementsChangedHandle);
	}
	OnRuntimeRequirementsChangedHandle.Reset();
	SubscribedSystem.Reset();
}

#endif // WITH_EDITOR
