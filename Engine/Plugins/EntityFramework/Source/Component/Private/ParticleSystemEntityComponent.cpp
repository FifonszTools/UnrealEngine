// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ParticleSystemEntityComponent.h"

#include "Entity.h"
#include "EntityReplicationUtil.h"
#include "EntityTypedElementSupport.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "ParticleSystem/ParticleSystemEntityComponentBaseImpl.h"
#include "ParticleSystem/ParticleSystemEntityComponentImpl.h"
#include "ParticleSystem/ParticleSystemEntityComponentImpl_ProxyActor.h"
#include "ParticleSystem/ParticleSystemEntitySceneComponentUtils.h"
#include "PlaybackPresentation.h"
#include "TransformEntityComponent.h"

#include "Assets/AssetTypes.h"
#include "Engine/Texture.h"
#include "GameFramework/Actor.h"
#include "Kismet/GameplayStatics.h"
#include "Net/Core/PushModel/PushModel.h"
#include "Net/DataBunch.h"
#include "Net/UnrealNetwork.h"
#include "ReplicationEntityComponent.h"
#include "TimerManager.h"
#include "VersePredicts.h"
#include "VerseVM/VVMNames.h"

#include "AutoRTFM.h"
#include "HAL/IConsoleManager.h"
#include "ProfilingDebugging/ResourceSize.h"

#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemEmitterState.h"
#include "NiagaraSystemRuntimeRequirement.h"
#include "SceneGraph.particle_system_component.gen.ipp"

namespace ParticleSystemEntityComponentCVars
{
	int32 GDirectSimulation = 2;
	FAutoConsoleVariableRef CVarDirectSimulation(
		TEXT("SceneGraph.ParticleSystem.DirectSimulation"),
		GDirectSimulation,
		TEXT("How particle_system_component decides to host its Niagara simulation.\n")
		TEXT("  0: Always use the proxy actor, without reading what the asset requires.\n")
		TEXT("  1: Always use the proxy actor, and log at Log verbosity the assets the direct implementation could not host.\n")
		TEXT("  2 or more: Host the simulation directly when the asset requires nothing of it, otherwise use the proxy actor and log what it requires at Verbose. (default)"),
		ECVF_Default);

	bool IsDirectSimulationEnabled()
	{
		return GDirectSimulation >= 2;
	}

	int32 GSkipIdleTransformUpdates = 2;
	FAutoConsoleVariableRef CVarSkipIdleTransformUpdates(
		TEXT("SceneGraph.ParticleSystem.Rollback.SkipIdleTransformUpdates"),
		GSkipIdleTransformUpdates,
		TEXT("Rollback switch, to be removed. What a particle_system_component whose effect is not playing does when its entity moves. The effect is placed again when it next plays. A change applies to each effect the next time it plays.\n")
		TEXT("  0: Follows the entity.\n")
		TEXT("  1: Does not follow the entity, and keeps listening for its moves.\n")
		TEXT("  2 or more: Does not follow the entity, and stops listening for its moves until the effect next plays. (default)"),
		ECVF_Default);
}

namespace ParticleSystemEntityComponentPrivate
{
	/** What the implementation CreateImplementation would pick for these requirements can provide. */
	static ENiagaraSystemRuntimeRequirement GetPreferredHostCapabilities(ENiagaraSystemRuntimeRequirement InRequirements)
	{
		const bool bCanHostDirectly = EnumHasAllFlags(FParticleSystemEntityComponentImpl::OwnerCapabilities, InRequirements);
		return bCanHostDirectly && ParticleSystemEntityComponentCVars::IsDirectSimulationEnabled()
			? FParticleSystemEntityComponentImpl::OwnerCapabilities
			: FParticleSystemEntityComponentImpl_ProxyActor::OwnerCapabilities;
	}

	/** The material a set optional material property holds, nullptr for any other property. */
	static verse::material* GetMaterialFromProperty(const UObject* ObjectSource, const FProperty* InProperty)
	{
		const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(InProperty);
		const FObjectProperty* OptionalObjectProperty = OptionalProperty ? CastField<FObjectProperty>(OptionalProperty->GetValueProperty()) : nullptr;
		if (!OptionalObjectProperty || OptionalObjectProperty->PropertyClass != verse::material::StaticClass())
		{
			return nullptr;
		}

		const void* OptionalObjectSource = OptionalProperty->ContainerPtrToValuePtr<void>(ObjectSource);
		if (!OptionalProperty->IsSet(OptionalObjectSource))
		{
			return nullptr;
		}
		return Cast<verse::material>(OptionalObjectProperty->GetObjectPropertyValue_InContainer(OptionalObjectSource));
	}

	/** Visits every property of the Verse classes of an object, from its class up to the first native-bound one. */
	static void ForEachVerseClassProperty(const UObject* Object, TFunctionRef<void(const FProperty*)> Visitor)
	{
		for (UVerseClass* CurrentClass = Cast<UVerseClass>(Object->GetClass());
			CurrentClass && !CurrentClass->IsNativeBound();
			CurrentClass = Cast<UVerseClass>(CurrentClass->GetSuperClass()))
		{
			for (TFieldIterator<FProperty> It(CurrentClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
			{
				Visitor(*It);
			}
		}
	}
}

namespace verse
{

PARTICLE_SYSTEM_COMPONENT_IMPL();

particle_system_component::~particle_system_component() = default;

void particle_system_component::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	UE::Net::EntityReplicationUtil::MakeLifetimePropertiesPushBased(*this, *StaticClass(), OutLifetimeProps);
}

void particle_system_component::OnInitializedInternal()
{
	Super::OnInitializedInternal();

	TransformComponent = UE::SceneGraphAPI::GetOrCreateComponentByType<transform_component>(Entity);
	checkf(TransformComponent.IsValid(), TEXT("This particle system component is expecting a transform component"));
}

void particle_system_component::OnUninitializingInternal()
{
	PredictedPlayback.Reset();
	TransformComponent.Reset();

	Super::OnUninitializingInternal();
}

void particle_system_component::OnAddedToSceneInternal()
{
	Super::OnAddedToSceneInternal();

	PredictedPlayback.OnEnteredScene();

	bool bIsDedicatedServer = GetWorldChecked()->GetNetMode() == NM_DedicatedServer;
	if (bWantsImplementation.Get() && !bIsDedicatedServer)
	{
		// Registered before the host is created, since a recreate or SetExternalRuntimeRequirements can replace it later; UpdateTransform tolerates none.
		RegisterTransformUpdates();

		if (CreateAndInitializeImplementation())
		{
		#if WITH_EDITOR
			// When in the editor OnBeginSimulationInternal will not be called so we need to manually activate if required
			const bool bIsInEditor = !GetWorldChecked()->IsGameWorld();
			if (bIsInEditor && Enabled.Get() && AutoPlayInEditor.Get())
			{
				Implementation->Activate(true);
			}
		#endif
		}

		// Outside the success branch: the prediction state and the Play/Stop events have to resync even with no host, and
		// both OnReps already tolerate a null Implementation. Under Cadence, PredictedPlayback resyncs on entering the scene instead.
		if (GetWorldChecked()->IsGameWorld() && !PredictedPlayback.IsActive())
		{
			// When switching from relevant, to not relevant, to relevant again, OnRep are not called if their values didn't change, unless
			// replicated properties are set to REPNOTIFY_Always. Our replicated properties are defined in verse. So instead we manually call
			// the OnRep to make sure the client state matches the server state.
			OnRep_Enabled();
			OnRep_StartCounter();
		}
	}
}

void particle_system_component::OnRemovingFromSceneInternal()
{
	PredictedPlayback.OnLeftScene();

	UnregisterTransformUpdates();

	DestroyImplementationSafely();

	// Off the scene there is no host to bind to; CreateAndInitializeImplementation binds again on the next add.
	MaterialPathBindings.Reset(this);

#if WITH_EDITOR
	// A recreate still pending belongs to the host that just left. The next scene entry decides its replacement's state.
	bRecreateShouldActivate = false;

	if (SelectedCorrespondingActor && SelectedCorrespondingActor->IsUnreachable())
	{
		SelectedCorrespondingActor = nullptr;
	}
#endif	// WITH_EDITOR

	Super::OnRemovingFromSceneInternal();
}

void particle_system_component::UpdateMaterialReplicationLink(const FProperty* Property)
{
	replication_component* RepComp = Entity->GetComponentByType<replication_component>();
	if (!RepComp || !RepComp->IsReplicationEnabled())
	{
		return;
	}

	const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property);
	const FObjectProperty* OptionalObjectProperty = OptionalProperty ? CastField<FObjectProperty>(OptionalProperty->GetValueProperty()) : nullptr;
	if (OptionalProperty && OptionalObjectProperty && OptionalObjectProperty->PropertyClass == material::StaticClass())
	{
		FName PropertyName = Property->GetFName();
		TWeakObjectPtr<material>* OldMaterial = ReplicatedMaterialRefs.Find(PropertyName);
		if (OldMaterial && OldMaterial->IsValid())
		{
			// Find any previous links established between this property and a material and remove them
			OldMaterial->Get()->RemoveReplicationLink(Entity);
		}
		ReplicatedMaterialRefs.Remove(PropertyName);

		const void* OptionalObjectSource = OptionalProperty->ContainerPtrToValuePtr<void>(this);
		if (OptionalObjectSource && OptionalProperty->IsSet(OptionalObjectSource))
		{
			if (material* NewMaterial = Cast<material>(OptionalObjectProperty->GetObjectPropertyValue_InContainer(OptionalObjectSource)))
			{
				// Get the new value assigned to the property and create a replication link to that
				NewMaterial->CreateReplicationLink(Entity);
				ReplicatedMaterialRefs.Add(PropertyName, NewMaterial);
			}
		}
	}
}

void particle_system_component::OnBeginSimulation()
{
	Super::OnBeginSimulation();

	if (material::IsRootObjectReplicationEnabled())
	{
		if (GetClass() != particle_system_component::StaticClass())
		{
			for (TFieldIterator<FProperty> It(GetClass(), EFieldIteratorFlags::ExcludeSuper); It; ++It)
			{
				UpdateMaterialReplicationLink(*It);
			}
		}
	}
}

void particle_system_component::OnEndSimulation()
{
	Super::OnEndSimulation();

	if (material::IsRootObjectReplicationEnabled())
	{
		for (auto& Pair : ReplicatedMaterialRefs)
		{
			TWeakObjectPtr<material>& ReplicatedMaterialRef = Pair.Value;
			if (ensure(ReplicatedMaterialRef.IsValid()))
			{
				ReplicatedMaterialRef->RemoveReplicationLink(Entity);
			}
		}
		ReplicatedMaterialRefs.Empty();
	}
}

void particle_system_component::OnBeginSimulationInternal()
{
	Super::OnBeginSimulationInternal();

	if (PredictedPlayback.IsActive())
	{
		if (!UE::Net::EntityReplicationUtil::IsClientWorld(GetWorld()) && PredictedPlayback.IsInDefaultState() && Enabled.Get() && AutoPlay.Get())
		{
			Play();
		}
		return;
	}

	// If the StartCounter is in the default state make sure to set the Play state accordinly
	// If the StartCounter is not in the default state then the component contains replicated data so we don't want to accidentally Play()
	if (StartCounter.Get() == -1)
	{
		if (Enabled.Get() && AutoPlay.Get())
		{
			Play();
		}
	}
}

#if WITH_EDITOR
void particle_system_component::SetRenderAsSelected(bool bSelected)
{
	bRenderAsSelected = bSelected;

	if (Implementation)
	{
		Implementation->SetRenderAsSelected(bSelected);
	}
}
#endif

void particle_system_component::Enable()
{
	if (Enabled.Get() == true)
	{
		return;
	}

	Enabled.Set(true, this);
	UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &Enabled);

	OnRep_Enabled();

	if (AutoPlay.Get())
	{
		Play();
	}
}

void particle_system_component::Disable()
{
	if (Enabled.Get() == false)
	{
		return;
	}

	Enabled.Set(false, this);
	UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &Enabled);
	Stop();

	OnRep_Enabled();
}

TOptional<EVerseTrue> particle_system_component::IsEnabled() const
{
	return Enabled.Get() ? TOptional<EVerseTrue>(EVerseTrue::Value) : TOptional<EVerseTrue>();
}

void particle_system_component::Play()
{
	if (!Enabled.Get())
	{
		return;
	}

	if (PredictedPlayback.IsActive())
	{
		PredictedPlayback.Play();
		return;
	}

	if (bPlaying.Set(true))
	{
		OnPlayStop();
	}
}

void particle_system_component::Stop()
{
	if (PredictedPlayback.IsActive())
	{
		PredictedPlayback.Stop();
		return;
	}

	// Already stopped
	if (!bPlaying)
	{
		return;
	}

	if (bPlaying.Set(false))
	{
		OnPlayStop();
	}
}

void particle_system_component::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	particle_system_component* ParticleSystemComponent = (particle_system_component*)InThis;
	if (ParticleSystemComponent->Implementation)
	{
		ParticleSystemComponent->Implementation->AddReferencedObjects(Collector);
	}
	for (const TUniquePtr<FParticleSystemEntityComponentBaseImpl>& RetiredImplementation : ParticleSystemComponent->RetiredImplementations)
	{
		RetiredImplementation->AddReferencedObjects(Collector);
	}
#if WITH_EDITOR
	Collector.AddReferencedObject(ParticleSystemComponent->SelectedCorrespondingActor, ParticleSystemComponent);
#endif //WITH_EDITOR
}

void particle_system_component::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);

	if (Implementation)
	{
		Implementation->GetResourceSizeEx(CumulativeResourceSize);
	}
}

void particle_system_component::BeginDestroy()
{
	if (Implementation)
	{
		Implementation->OnOwnerBeginDestroy();
	}

	Super::BeginDestroy();
}

bool particle_system_component::IsReadyForFinishDestroy()
{
	const bool bSuperReady = Super::IsReadyForFinishDestroy();
	const bool bImplementationReady = !Implementation || Implementation->IsReadyForOwnerFinishDestroy();
	const bool bRetiredImplementationsReady = !RetiredImplementations.ContainsByPredicate(
		[](const TUniquePtr<FParticleSystemEntityComponentBaseImpl>& RetiredImplementation)
		{
			return !RetiredImplementation->IsReadyForOwnerFinishDestroy();
		});
	return bSuperReady && bImplementationReady && bRetiredImplementationsReady;
}

void particle_system_component::FinishDestroy()
{
	if (Implementation)
	{
		Implementation->OnOwnerFinishDestroy();

		// Freed here rather than by the destructor, so a teardown the implementation has to finish itself still sees
		// a whole owner.
		Implementation.Reset();
	}

	RetiredImplementations.Reset();

	Super::FinishDestroy();
}

void particle_system_component::DestroyImplementationSafely()
{
	if (!Implementation)
	{
		return;
	}

#if WITH_EDITOR
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->OnSynchronizedWithAssetParameters().RemoveAll(this);
	}
#endif

	// Shutdown removes the primitive, but the render thread may still be reading the scene data that lives inside the
	// implementation.
	const bool bHasPrimitive = Implementation->GetPrimitiveComponentInterface() != nullptr;
	Implementation->Shutdown();
	if (bHasPrimitive)
	{
		Implementation->BeginDeferredDelete();
		RetiredImplementations.Add(MoveTemp(Implementation));
	}

	Implementation.Reset();
	FreeRetiredImplementations();
}

void particle_system_component::FreeRetiredImplementations()
{
	// Polled when the implementation changes and by the destroy protocol rather than ticked, so a retired implementation
	// can outlive its fence until the next of those.
	RetiredImplementations.RemoveAll(
		[](const TUniquePtr<FParticleSystemEntityComponentBaseImpl>& RetiredImplementation)
		{
			return RetiredImplementation->IsReadyForOwnerFinishDestroy();
		});
}

bool particle_system_component::CreateAndInitializeImplementation()
{
	FreeRetiredImplementations();

	Implementation = CreateImplementation();
	if (!Implementation)
	{
		return false;
	}

	Implementation->Initialize();
	if (!Implementation->IsInitialized())
	{
		return false;
	}

#if WITH_EDITOR
	// Only a component backed implementation has a UNiagaraComponent to synchronize against. The
	// componentless implementation has no equivalent notification, so it does not get this recovery.
	if (UNiagaraComponent* NiagaraComponent = GetNiagaraComponent())
	{
		NiagaraComponent->OnSynchronizedWithAssetParameters().AddWeakLambda(this, [this, WeakNiagaraComponent = TWeakObjectPtr<UNiagaraComponent>(NiagaraComponent)]
		{
			// During undo/redo the Niagara component skips reactivation and the transaction does not restore the transient implementation, so reinitialize it once the transaction has completed
			if (!GIsTransacting || !Implementation || GetWorldChecked()->IsGameWorld() || !Enabled.Get() || !AutoPlayInEditor.Get())
			{
				return;
			}

			GetWorldChecked()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this, WeakNiagaraComponent]
			{
				// Only the proxy that asked: a replacement since then was set up by its own scene entry.
				UNiagaraComponent* ProxyNiagaraComponent = GetNiagaraComponent();
				if (ProxyNiagaraComponent && ProxyNiagaraComponent == WeakNiagaraComponent.Get() && !ProxyNiagaraComponent->IsActive())
				{
					// Through the host, which places an idle effect at the entity before it plays.
					RegisterTransformUpdates();
					Implementation->ResetInLevel();
				}
			}));
		});
	}

	// Need to forward on these settings for replacement implementations or when re-adding to the scene
	if (bRenderAsSelected)
	{
		Implementation->SetRenderAsSelected(true);
	}
	if (bHiddenInEditor)
	{
		Implementation->SetHiddenInEditor(true);
	}
#endif

	// Initialize pushed the material parameters; listen for any material path that replicates after them. Runs here so host
	// swaps and relevancy re-adds bind too.
	RebindMaterialPaths();

	return true;
}

void particle_system_component::RebindMaterialPaths()
{
	TArray<UVerseAssetPtr*, TInlineAllocator<8>> Materials;
	ParticleSystemEntityComponentPrivate::ForEachVerseClassProperty(this, [this, &Materials](const FProperty* Property)
	{
		if (material* Material = ParticleSystemEntityComponentPrivate::GetMaterialFromProperty(this, Property))
		{
			Materials.AddUnique(Material);
		}
	});

	MaterialPathBindings.Rebind(this, Materials, [this](UVerseAssetPtr& Asset)
	{
		Asset.GetOnAssetPathNameReplicated().AddUObject(this, &particle_system_component::OnMaterialPathReplicated);
	});
}

void particle_system_component::OnMaterialPathReplicated()
{
	// Both hosts take material parameters through the implementation.
	if (!Implementation)
	{
		return;
	}

	ParticleSystemEntityComponentPrivate::ForEachVerseClassProperty(this, [this](const FProperty* Property)
	{
		if (ParticleSystemEntityComponentPrivate::GetMaterialFromProperty(this, Property))
		{
			particle_system_component_private::SetParameterFromProperty(*Implementation, this, Property);
		}
	});
}

#if WITH_EDITOR
void particle_system_component::RequestRecreateImplementation(bool bActivate)
{
	// Written even when a recreate is already pending, so it runs with the latest intent. OnPlayStop and OnRep_Enabled
	// keep it current if the effect is played or stopped in between.
	bRecreateShouldActivate = bActivate;

	if (bRecreateImplementationPending)
	{
		return;
	}
	bRecreateImplementationPending = true;

	GetWorldChecked()->GetTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this]
	{
		bRecreateImplementationPending = false;

		const bool bActivate = bRecreateShouldActivate;
		bRecreateShouldActivate = false;

		// Removed from the scene since, which already let the implementation go, or there is no asset to host.
		if (!Implementation)
		{
			return;
		}

		// Already on the host CreateImplementation would pick: SetExternalRuntimeRequirements can have put it in place since,
		// or the requirements can have changed back. Compared exactly rather than by coverage, so that a proxy host whose
		// asset no longer needs it is replaced too. Not activated: nothing was torn down, so the host's own state is
		// current, and activating would replay a one-shot that already finished. A direct host that gave up an
		// activation to ask for this keeps it pending itself.
		UNiagaraSystem* NiagaraSystem = GetNiagaraSystemFromAsset();
		if (NiagaraSystem && Implementation->GetCapabilities() == ParticleSystemEntityComponentPrivate::GetPreferredHostCapabilities(GetHostRuntimeRequirements(*NiagaraSystem)))
		{
			return;
		}

		DestroyImplementationSafely();

		// Nothing to reset on an implementation that has only just been created.
		if (CreateAndInitializeImplementation() && bActivate)
		{
			RegisterTransformUpdates();
			Implementation->Activate(/*bReset*/ true);
		}
	}));
}
#endif // WITH_EDITOR

// Runs before physics and again in the EndFrame window, for transforms written after physics (CORO-23685). Both hosts
// apply it the same frame: the proxy actor moves at once, the direct host pushes its primitive if it already ticked.
void particle_system_component::UpdateTransform(/*const*/ float DeltaTime)
{
	if (!Implementation)
	{
		return;
	}

	if (Implementation->WantsWorldTransform() || ParticleSystemEntityComponentCVars::GSkipIdleTransformUpdates <= 0)
	{
		// Where the entity is drawn, so a Cadence correction fades on the effect in step with the entity's meshes.
		Implementation->SetWorldTransform(UE::SceneGraphAPI::GetRenderGlobalFTransform(GetEntityChecked()));
	}
	else if (ParticleSystemEntityComponentCVars::GSkipIdleTransformUpdates >= 2 && !AutoRTFM::IsTransactional())
	{
		// Idle, so the effect stops listening until it is next activated. Not inside a transaction: the proxy actor host
		// activates at the commit, and until then an effect about to play still reads as idle.
		UnregisterTransformUpdates();
	}
}

void particle_system_component::RegisterTransformUpdates()
{
	if (UpdateTransformConnector.IsConnected() || !TransformComponent.IsValid())
	{
		return;
	}

	// Consumes the finalized entity transform right after the TransformComputation graph.
	FUpdateDependencies Deps;
	Deps.SignaledBy.Add(TransformComponent->GetTransformChangedConnector());
	UpdateTransformConnector = UWorldExecutionSubsystem::GetPrePhysicsTransformUpdatedOrGlobal(GetWorld()).RegisterObject(this, &particle_system_component::UpdateTransform, Deps);

	// Re-consumes transforms written after physics so the effect doesn't render a frame behind the entity's meshes
	UpdateTransformEndFrameConnector = UWorldExecutionSubsystem::GetEndFrameOrGlobal(GetWorld()).RegisterObject(this, &particle_system_component::UpdateTransform, Deps);
}

void particle_system_component::UnregisterTransformUpdates()
{
	if (UpdateTransformConnector.IsConnected())
	{
		FExecutionManager::Get().Unregister(UpdateTransformConnector);
	}
	if (UpdateTransformEndFrameConnector.IsConnected())
	{
		FExecutionManager::Get().Unregister(UpdateTransformEndFrameConnector);
	}
}

UNiagaraSystem* particle_system_component::GetNiagaraSystemFromAsset() const
{
	return ParticleSystem.Get().IsInitialized() ? ParticleSystem.Get()->Get<UNiagaraSystem>() : nullptr;
}

UNiagaraComponent* particle_system_component::GetNiagaraComponent() const
{
	return Implementation ? Implementation->GetNiagaraComponent() : nullptr;
}

TUniquePtr<FParticleSystemEntityComponentBaseImpl> particle_system_component::CreateImplementation()
{
	UNiagaraSystem* NiagaraSystem = GetNiagaraSystemFromAsset();
	if (NiagaraSystem == nullptr)
	{
		// Nothing to simulate.
		return nullptr;
	}

	// Opted out of the direct implementation entirely, so the asset is neither loaded further nor asked what it needs.
	if (ParticleSystemEntityComponentCVars::GDirectSimulation <= 0)
	{
		return MakeUnique<FParticleSystemEntityComponentImpl_ProxyActor>(*this);
	}

	NiagaraSystem->EnsureFullyLoaded();

	const bool bCanHostDirectly = EnumHasAllFlags(FParticleSystemEntityComponentImpl::OwnerCapabilities, GetHostRuntimeRequirements(*NiagaraSystem));
	const bool bDirectSimulationEnabled = ParticleSystemEntityComponentCVars::IsDirectSimulationEnabled();

	if (bCanHostDirectly && bDirectSimulationEnabled)
	{
		return MakeUnique<FParticleSystemEntityComponentImpl>(*this);
	}

	if (!bCanHostDirectly)
	{
		// Verbose by default, where it fires on every spawn of such an asset, relevancy re-entries included. 1 is the
		// diagnostic mode.
		if (bDirectSimulationEnabled)
		{
			UE_LOGF(LogParticleSystemEntity, Verbose, "Niagara owner requirements for %ls (%ls): %ls (external: %ls)",
				*GetNameSafe(NiagaraSystem),
				*GetPathName(),
				*LexToString(NiagaraSystem->GetRuntimeRequirements()),
				*LexToString(ExternalRuntimeRequirements));
		}
		else
		{
			UE_LOGF(LogParticleSystemEntity, Log, "Niagara owner requirements for %ls (%ls): %ls (external: %ls)",
				*GetNameSafe(NiagaraSystem),
				*GetPathName(),
				*LexToString(NiagaraSystem->GetRuntimeRequirements()),
				*LexToString(ExternalRuntimeRequirements));
		}
	}

	return MakeUnique<FParticleSystemEntityComponentImpl_ProxyActor>(*this);
}

ENiagaraSystemRuntimeRequirement particle_system_component::GetHostRuntimeRequirements(const UNiagaraSystem& NiagaraSystem) const
{
	return NiagaraSystem.GetRuntimeRequirements() | ExternalRuntimeRequirements;
}

bool particle_system_component::ShouldReplacementPlay() const
{
	// Read the way OnAddedToSceneInternal decides to activate.
#if WITH_EDITOR
	if (!GetWorldChecked()->IsGameWorld())
	{
		return Enabled.Get() && AutoPlayInEditor.Get();
	}
#endif
	// Under Cadence bPlaying is not driven; what PredictedPlayback presents is.
	return Enabled.Get() && (PredictedPlayback.IsActive() ? PredictedPlayback.IsPresenting() : static_cast<bool>(bPlaying));
}

void particle_system_component::SetExternalRuntimeRequirements(ENiagaraSystemRuntimeRequirement InRequirements)
{
	ExternalRuntimeRequirements = InRequirements;

	// Not in the scene yet, nothing to host, or the current host already covers them: they apply the next time a host is
	// chosen. Only ever moves to a more capable host; one that could now be cheaper is left alone.
	if (!Implementation || EnumHasAllFlags(Implementation->GetCapabilities(), InRequirements))
	{
		return;
	}

	// Replaced now rather than through RequestRecreateImplementation's next tick, so the caller can use the new host as
	// soon as this returns. A replacement restarts.
	const bool bWasPlaying = ShouldReplacementPlay();

	DestroyImplementationSafely();
	if (CreateAndInitializeImplementation() && bWasPlaying)
	{
		RegisterTransformUpdates();
		Implementation->Activate(true);
	}
}

void particle_system_component::SetWantsImplementation(bool bWants)
{
	bWantsImplementation = bWants;
	UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &bWantsImplementation);
}

#if WITH_EDITOR
void particle_system_component::SetHiddenInEditor(bool bHidden)
{
	bHiddenInEditor = bHidden;

	if (Implementation)
	{
		Implementation->SetHiddenInEditor(bHidden);
	}
}

void particle_system_component::ResetInLevel()
{
	if (Implementation)
	{
		RegisterTransformUpdates();
		Implementation->ResetInLevel();
	}
}
#endif

UNiagaraComponent* particle_system_component::GetDebugNiagaraComponent() const
{
	return GetNiagaraComponent();
}

FPrimitiveSceneProxy* particle_system_component::GetDebugSceneProxy() const
{
	return Implementation ? Implementation->GetDebugSceneProxy() : nullptr;
}

TOptional<FTransform> particle_system_component::GetDebugHostTransform() const
{
	return Implementation ? Implementation->GetDebugWorldTransform() : NullOpt;
}

EParticleSystemHostActivity particle_system_component::GetDebugHostActivity() const
{
	return Implementation ? Implementation->GetDebugActivity() : EParticleSystemHostActivity::NoHost;
}

#if WITH_DEV_AUTOMATION_TESTS
void particle_system_component::SetDebugHostFinishing()
{
	if (Implementation)
	{
		Implementation->SetDebugFinishing();
	}
}
#endif

TUniquePtr<FNiagaraSceneComponentSocketUtils> particle_system_component::CreateSocketUtils(component* OwnerComponent)
{
	return MakeUnique<FNiagaraEntitySceneComponentSocketUtils>(TWeakObjectPtr<UObject>(OwnerComponent));
}

#if WITH_EDITOR
void particle_system_component::SetEnabled(const bool bEnabled)
{
	if (bEnabled)
	{
		Enable();
	}
	else
	{
		Disable();
	}
}

void particle_system_component::SetAutoPlay(const bool bAutoPlay)
{
	AutoPlay.Set(bAutoPlay, this);
	UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &AutoPlay);
}

void particle_system_component::SetAutoPlayInEditor(const bool bAutoPlayInEditor)
{
	AutoPlayInEditor.Init(bAutoPlayInEditor, this);
}
#endif // WITH_EDITOR

void particle_system_component::ConditionallyMarkPropertyDirty(FName PropertyName, bool bMarkDirty)
{
	if (bMarkDirty)
	{
		if (const FProperty* Property = GetClass()->FindPropertyByName(PropertyName))
		{
			MARK_PROPERTY_DIRTY(this, Property);
		}
	}
}

void particle_system_component::SetVariableBool(const verse::string& PropertyNameString, bool Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariableBool(PropertyName, Value);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableInt32(const verse::string& PropertyNameString, int64 Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariableInt(PropertyName, int32(Value));		//-TODO: LWC-Trunc
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableFloat(const verse::string& PropertyNameString, double Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariableFloat(PropertyName, float(Value));		//-TODO: LWC-Trunc
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableVec2(const verse::string& PropertyNameString, const verse::vector2& Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariableVec2(PropertyName, verse::SpatialMath::ToFVector2D(Value));		//-TODO: LWC-Trunc
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableVec3(const verse::string& PropertyNameString, const FVVector3& Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariableVec3(PropertyName, VerseSpatialMath::ToFVector(Value));		//-TODO: LWC-Trunc
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariablePosition(const verse::string& PropertyNameString, const FVVector3& Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariablePosition(PropertyName, VerseSpatialMath::ToFVector(Value));		//-TODO: LWC-Trunc
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableColor(const verse::string& PropertyNameString, const verse::color& Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariableLinearColor(PropertyName, verse::Colors::ToFLinearColor(Value));
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableMaterial(const verse::string& PropertyNameString, const TOptional<TNonNullPtr<material>>& Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		material* VerseMaterial = Value.IsSet() ? Value.GetValue().Get() : nullptr;
		Implementation->SetVariableMaterial(PropertyName, VerseMaterial ? VerseMaterial->GetMaterialInterface() : nullptr);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableTexture(const verse::string& PropertyNameString, const TOptional<TNonNullPtr<texture>>& Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		texture* VerseTexture = Value.IsSet() ? Value.GetValue().Get() : nullptr;
		Implementation->SetVariableTexture(PropertyName, VerseTexture ? VerseTexture->Get<UTexture>() : nullptr);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableEntity(const verse::string& PropertyNameString, const TOptional<TNonNullPtr<entity>>& Value, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		entity* VerseEntity = Value.IsSet() ? Value.GetValue().Get() : nullptr;
		Implementation->SetVariableObject(PropertyName, VerseEntity);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableArrayBool(const verse::string& PropertyNameString, const TArray<bool>& ValueArray, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariableArrayBool(PropertyName, ValueArray);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableArrayInt32(const verse::string& PropertyNameString, const TArray<int64>& ValueArray, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariableArrayInt32(PropertyName, ValueArray);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableArrayFloat(const verse::string& PropertyNameString, const TArray<double>& ValueArray, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		Implementation->SetVariableArrayFloat(PropertyName, ValueArray);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableArrayVec2(const verse::string& PropertyNameString, const TArray<verse::vector2>& ValueArray, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		TArray<FVector2f> TempArray;
		TempArray.SetNumUninitialized(ValueArray.Num());
		for (int32 i = 0; i < TempArray.Num(); ++i)
		{
			TempArray[i] = FVector2f(verse::SpatialMath::ToFVector2D(ValueArray[i]));
		}
		Implementation->SetVariableArrayVec2(PropertyName, TempArray);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableArrayVec3(const verse::string& PropertyNameString, const TArray<FVVector3>& ValueArray, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		TArray<FVector3f> TempArray;
		TempArray.SetNumUninitialized(ValueArray.Num());
		for (int32 i = 0; i < TempArray.Num(); ++i)
		{
			TempArray[i] = FVector3f(VerseSpatialMath::ToFVector(ValueArray[i]));
		}
		Implementation->SetVariableArrayVec3(PropertyName, TempArray);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableArrayPosition(const verse::string& PropertyNameString, const TArray<FVVector3>& ValueArray, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		TArray<FVector> TempArray;
		TempArray.SetNumUninitialized(ValueArray.Num());
		for (int32 i = 0; i < TempArray.Num(); ++i)
		{
			TempArray[i] = VerseSpatialMath::ToFVector(ValueArray[i]);
		}
		Implementation->SetVariableArrayPosition(PropertyName, TempArray);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::SetVariableArrayColor(const verse::string& PropertyNameString, const TArray<verse::color>& ValueArray, bool bMarkDirty)
{
	const FName PropertyName(PropertyNameString);
	ConditionallyMarkPropertyDirty(PropertyName, bMarkDirty);
	if (Implementation)
	{
		TArray<FLinearColor> TempArray;
		TempArray.SetNumUninitialized(ValueArray.Num());
		for (int32 i = 0; i < TempArray.Num(); ++i)
		{
			TempArray[i] = verse::Colors::ToFLinearColor(ValueArray[i]);
		}
		Implementation->SetVariableArrayColor(PropertyName, TempArray);
	}
	
	VariableChangedEvent.Broadcast(this, PropertyNameString);
}

void particle_system_component::OnPropertyChangedFromVerse(verse::string const& PropertyName)
{
	if (const FProperty* Property = GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(FString(PropertyName))))
	{
		MARK_PROPERTY_DIRTY(this, Property);
		OnPropertyChanged(Property);
		
		VariableChangedEvent.Broadcast(this, PropertyName);
	}
}

void particle_system_component::OnPropertyChanged(const FProperty* Property)
{
	if (Implementation)
	{
		particle_system_component_private::SetParameterFromProperty(*Implementation, this, Property);
	}
	RebindMaterialPaths();

	if (material::IsRootObjectReplicationEnabled() && UE::Net::EntityReplicationUtil::IsServerWorld(Entity) && IsSimulating())
	{
		UpdateMaterialReplicationLink(Property);
	}
}

void particle_system_component::OnRep_Enabled()
{
	if (PredictedPlayback.IsActive())
	{
		PredictedPlayback.MarkDirty();
		return;
	}

	if (Implementation)
	{
		if (Enabled.Get() == false)
		{
		#if WITH_EDITOR
			// A recreate still pending must not bring the disabled effect back.
			bRecreateShouldActivate = false;
		#endif
			Implementation->DeactivateImmediate();
		}
		else if (bPlaying)
		{
		#if WITH_EDITOR
			// A recreate still pending must carry the enable over to the replacement.
			bRecreateShouldActivate = true;
		#endif
			RegisterTransformUpdates();
			Implementation->Activate(true);
		}
	}
}

void particle_system_component::OnRep_StartCounter()
{
	if (!IsInScene().IsSet())
	{
		return;
	}
	if (PredictedPlayback.IsActive())
	{
		PredictedPlayback.OnStartCounterReplicated();
		return;
	}

	const FPredictedBool::EPredictionState Prediction = bPlaying.OnServerValueChanged(StartCounter.Get());
	if (VersePredicts().IsClientObject(this) && FPredictedBool::IsCorrect(Prediction))
	{
		return;
	}

	OnPlayStop();
}

void particle_system_component::OnPlayStop()
{
	if (!VersePredicts().IsClientObject(this))
	{
		StartCounter = bPlaying.GetEpoch();
		UE::Net::EntityReplicationUtil::MarkPropertyDirty(*this, &StartCounter);
	}

	if (bPlaying)
	{
	#if WITH_EDITOR
		// A recreate still pending must carry the play over to the replacement.
		bRecreateShouldActivate = true;
	#endif
		if (Implementation)
		{
			RegisterTransformUpdates();
			Implementation->Activate(true);
		}
		UE::SceneGraphPlayback::OnPlaybackDecision().Broadcast(*this, UE::SceneGraphPlayback::EPlaybackDecision::Start);
		PlayEvent.Broadcast(this);
	}
	else
	{
	#if WITH_EDITOR
		// A recreate still pending must not bring the stopped effect back.
		bRecreateShouldActivate = false;
	#endif
		if (Implementation)
		{
			Implementation->Deactivate();
		}
		UE::SceneGraphPlayback::OnPlaybackDecision().Broadcast(*this, UE::SceneGraphPlayback::EPlaybackDecision::Stop);
		StopEvent.Broadcast(this);
	}

	OnIsEnabledChanged().Broadcast(Enabled.Get() && bPlaying);
}

void particle_system_component::PresentPlayback(const UE::SceneGraphPlayback::EPlaybackDecision Decision)
{
	using UE::SceneGraphPlayback::EPlaybackDecision;

	if (Decision == EPlaybackDecision::Silent)
	{
		return;
	}
	const bool bStart = Decision == EPlaybackDecision::Start;

#if WITH_EDITOR
	// A recreate still pending must follow what was presented, as OnPlayStop does.
	bRecreateShouldActivate = bStart;
#endif

	// Through the implementation, so the direct host presents too and not only the proxy actor.
	if (Implementation)
	{
		if (bStart)
		{
			RegisterTransformUpdates();
			Implementation->Activate(true);
		}
		else
		{
			// A stop and a fade both let the particles already emitted finish.
			Implementation->Deactivate();
		}
	}

	(bStart ? PlayEvent : StopEvent).Broadcast(this);
	OnIsEnabledChanged().Broadcast(bStart);
}

bool particle_system_component::IsPlaybackLooping() const
{
	if (LoopsInternal.Get())
	{
		return true;
	}
	if (GetWorld() != nullptr && GetWorld()->GetNetMode() == NM_DedicatedServer)
	{
		return false;
	}
	// A published class may lack LoopsInternal even though its loaded Niagara system has no known end.
	const UNiagaraSystem* System = GetNiagaraSystemFromAsset();
	return System != nullptr && System->GetPlaybackType() != ENiagaraSystemPlaybackType::OneShot;
}

void particle_system_component::PresentDisabled()
{
#if WITH_EDITOR
	// A recreate still pending must not bring the disabled effect back.
	bRecreateShouldActivate = false;
#endif
	if (Implementation)
	{
		Implementation->DeactivateImmediate();
	}
}

double particle_system_component::EstimateOneShotDuration()
{
	constexpr double DefaultDurationSeconds = 1.0;
	if (GetWorld() != nullptr && GetWorld()->GetNetMode() == NM_DedicatedServer)
	{
		return DefaultDurationSeconds;
	}
	const UNiagaraSystem* System = GetNiagaraSystemFromAsset();
	if (System == nullptr)
	{
		return DefaultDurationSeconds;
	}

	const FNiagaraSystemStateData& StateData = System->GetSystemStateData();
	const int32 NumLoops = StateData.LoopBehavior == ENiagaraLoopBehavior::Multiple ? FMath::Max(StateData.LoopCount, 1) : 1;
	const double Length = static_cast<double>(StateData.LoopDuration.Max) * NumLoops;
	return Length > 0.0 ? Length : DefaultDurationSeconds;
}
}
