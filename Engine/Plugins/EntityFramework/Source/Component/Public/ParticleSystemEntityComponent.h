// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Assets/AssetTypes.h"
#include "Component.h"
#include "Containers/Array.h"
#include "Math/Transform.h"
#include "Misc/Optional.h"
#include "PlaybackPresentation.h"
// Not needed by this header: the proxy actor used to be declared here, and game code that spawns its own still reaches it through this include
#include "ParticleSystemProxyActor.h"
#include "Templates/UniquePtr.h"
#include "UpdateConnector.h"
#include "VersePredicts.h"

#include "Colors/VerseColor.h"
#include "SpatialMath/Vector2_Deprecated.h"
#include "SpatialMath/Vector3_Deprecated.h"
#include "SpatialMath/Vector3.h"

#include "SceneGraph.particle_system_component.gen.h"

class AActor;
class FNiagaraSceneComponentSocketUtils;
class FPrimitiveSceneProxy;
class UNiagaraComponent;
class UNiagaraSystem;
struct FParticleSystemEntityComponentBaseImpl;
enum class ENiagaraSystemRuntimeRequirement : uint8;

/** For tests: what a particle_system_component's host is doing with its effect, on either host. */
enum class EParticleSystemHostActivity : uint8
{
	/** The component has no host. */
	NoHost,
	Stopped,
	Playing,
	/** Stopped emitting, with particles left to finish. */
	Finishing,
};

namespace verse
{
class transform_component;
class particle_system;

class material;
class texture;

/**
 * When the server runs Cadence, Play and Stop go through PredictedPlayback using PlayingInternal and StartCountInternal;
 * otherwise bPlaying and StartCounter drive OnPlayStop.
 */
class particle_system_component : public component
{
	PARTICLE_SYSTEM_COMPONENT_DEF();

	friend struct ::FParticleSystemEntityComponentBaseImpl;

public:
	COMPONENT_API virtual ~particle_system_component();

	COMPONENT_API virtual void GetLifetimeReplicatedProps(TArray<class FLifetimeProperty>& OutLifetimeProps) const override;

	// Begin: component interface
	COMPONENT_API virtual void OnInitializedInternal() override;
	COMPONENT_API virtual void OnUninitializingInternal() override;
	COMPONENT_API virtual void OnAddedToSceneInternal() override;
	COMPONENT_API virtual void OnRemovingFromSceneInternal() override;
	COMPONENT_API virtual void OnBeginSimulation() override;
	COMPONENT_API virtual void OnEndSimulation() override;
	COMPONENT_API virtual void OnBeginSimulationInternal() override;
#if WITH_EDITOR
	COMPONENT_API virtual void SetRenderAsSelected(bool bSelected) override;
#endif
	// End: component interface

	// Begin: enabled interface
	COMPONENT_API void Enable();
	COMPONENT_API void Disable();
	COMPONENT_API TOptional<EVerseTrue> IsEnabled() const;
	// End: enabled interface

	// Begin: playable interface
	COMPONENT_API void Play();
	COMPONENT_API void Stop();
	// End: playable interface

	/** Sets whether this component hosts its effect at all (with either implementation) when it is added to the scene */
	COMPONENT_API void SetWantsImplementation(bool bWants);

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnIsEnabledChanged, bool)
	FOnIsEnabledChanged& OnIsEnabledChanged() { return IsEnabledChangedEvent; }

	COMPONENT_API static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
	COMPONENT_API virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;

	// The implementation is not a UObject, so its render resources have to be drained through the owner's
	// destruction protocol rather than its own.
	COMPONENT_API virtual void BeginDestroy() override;
	COMPONENT_API virtual bool IsReadyForFinishDestroy() override;
	COMPONENT_API virtual void FinishDestroy() override;

	verse::particle_system* GetParticleSystem() const { return ParticleSystem.Get(); }

#if WITH_EDITOR
public:
	COMPONENT_API virtual void SetHiddenInEditor(bool bHidden) override;

	COMPONENT_API void ResetInLevel();
#endif

	UE_DEPRECATED(5.6, "This function is only there for testing purposes and will be removed in the future.")
	COMPONENT_API UNiagaraComponent* GetDebugNiagaraComponent() const;

	/** For tests: the scene proxy the current host renders with, the UNiagaraComponent's on the proxy actor host. */
	COMPONENT_API FPrimitiveSceneProxy* GetDebugSceneProxy() const;

	/** For tests: where the current host was last placed, on either host and without a renderer. Unset with no host. */
	COMPONENT_API TOptional<FTransform> GetDebugHostTransform() const;

	/** For tests: what the current host is doing with the effect. */
	COMPONENT_API EParticleSystemHostActivity GetDebugHostActivity() const;

#if WITH_DEV_AUTOMATION_TESTS
	/**
	 * For tests: puts the host in the state Stop leaves it in while particles finish, until it is next activated or stopped
	 * immediately. Without a renderer neither host ever simulates, so this is the only way such a test reaches that state.
	 */
	COMPONENT_API void SetDebugHostFinishing();
#endif

	/** Socket utils that resolve against Scene Graph entities instead of the actor component hierarchy */
	COMPONENT_API static TUniquePtr<FNiagaraSceneComponentSocketUtils> CreateSocketUtils(component* OwnerComponent);

	/**
	 * What this component's user requires of the host, on top of what the asset requires: ComponentTick, say, for a caller
	 * that ticks the instance itself through GetDebugNiagaraComponent. A host that cannot meet them is replaced straight
	 * away, and restarted if it was playing; otherwise they apply the next time a host is chosen.
	 */
	COMPONENT_API void SetExternalRuntimeRequirements(ENiagaraSystemRuntimeRequirement InRequirements);
	ENiagaraSystemRuntimeRequirement GetExternalRuntimeRequirements() const { return ExternalRuntimeRequirements; }

#if WITH_EDITOR
	bool GetAutoPlay() const { return AutoPlay.Get(); }
	bool GetAutoPlayInEditor() const { return AutoPlayInEditor.Get(); }
	COMPONENT_API void SetEnabled(bool bEnabled);
	COMPONENT_API void SetAutoPlay(bool bAutoPlay);
	COMPONENT_API void SetAutoPlayInEditor(bool bAutoPlayInEditor);
#endif // WITH_EDITOR

public:
	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnParticleSystemComponentVariableChanged, particle_system_component*, const verse::string&);
	FOnParticleSystemComponentVariableChanged& OnVariableChanged() { return VariableChangedEvent; }

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnParticleSystemComponentPlay, particle_system_component*);
	FOnParticleSystemComponentPlay& OnPlay() { return PlayEvent; }

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnParticleSystemComponentStop, particle_system_component*);
	FOnParticleSystemComponentStop& OnStop() { return StopEvent; }

	UE::SceneGraphPlayback::FPredictedPlayback& GetPredictedPlayback() { return PredictedPlayback; }
	
private:
	friend class UE::SceneGraphPlayback::FPredictedPlayback;

	/** Called when transform is modified, to push it to the implementation */
	void UpdateTransform(/*const*/ float DeltaTime);

	/** UpdateTransform unregisters itself once the effect is idle, so this is called again before anything that plays it. Does nothing while registered. */
	void RegisterTransformUpdates();
	void UnregisterTransformUpdates();

	/** Get niagara system from ParticleSystemAsset */
	UNiagaraSystem* GetNiagaraSystemFromAsset() const;

	/** Gets the niagara component driving the simulation, if the current implementation uses one */
	UNiagaraComponent* GetNiagaraComponent() const;

	/**
	 * Picks how to host the simulation, from what the assigned asset and the external requirements need, and the direct
	 * simulation CVar. Null when the asset has no Niagara system, as there is nothing to host.
	 */
	TUniquePtr<FParticleSystemEntityComponentBaseImpl> CreateImplementation();

	/** Everything the host has to provide for this system: what the asset requires, plus the external requirements. */
	ENiagaraSystemRuntimeRequirement GetHostRuntimeRequirements(const UNiagaraSystem& NiagaraSystem) const;

	/** Whether a replacement implementation should start playing: Enabled and playing, or auto playing in an editor world. */
	bool ShouldReplacementPlay() const;

	/** Creates and initializes the implementation, and hooks up what the owner needs from it. Returns whether it initialized. */
	bool CreateAndInitializeImplementation();

	/**
	 * Shuts the implementation down. One that can register a primitive is retired rather than freed, even if it has none
	 * now, since the render thread may still be reading it, and is freed once it reports it is safe to.
	 */
	void DestroyImplementationSafely();

	/** Frees the retired implementations the render thread is done with. */
	void FreeRetiredImplementations();

#if WITH_EDITOR
	/** Replaces the implementation on the next tick, for an asset whose requirements changed after it was chosen. */
	void RequestRecreateImplementation(bool bActivate);
#endif // WITH_EDITOR

	void ConditionallyMarkPropertyDirty(FName PropertyName, bool bMarkDirty);

	COMPONENT_API void SetVariableBool(const verse::string& PropertyName, bool Value, bool bMarkDirty);
	COMPONENT_API void SetVariableInt32(const verse::string& PropertyName, int64 Value, bool bMarkDirty);
	COMPONENT_API void SetVariableFloat(const verse::string& PropertyName, double Value, bool bMarkDirty);
	COMPONENT_API void SetVariableVec2(const verse::string& PropertyName, const verse::vector2& Value, bool bMarkDirty);
	COMPONENT_API void SetVariableVec3(const verse::string& PropertyName, const FVVector3& Value, bool bMarkDirty);
	COMPONENT_API void SetVariablePosition(const verse::string& PropertyName, const FVVector3& Value, bool bMarkDirty);
	COMPONENT_API void SetVariableColor(const verse::string& PropertyName, const verse::color& Value, bool bMarkDirty);

	COMPONENT_API void SetVariableMaterial(const verse::string& PropertyName, const TOptional<TNonNullPtr<material>>& Value, bool bMarkDirty);
	COMPONENT_API void SetVariableTexture(const verse::string& PropertyName, const TOptional<TNonNullPtr<texture>>& Value, bool bMarkDirty);
	COMPONENT_API void SetVariableEntity(const verse::string& PropertyName, const TOptional<TNonNullPtr<entity>>& Value, bool bMarkDirty);

	COMPONENT_API void SetVariableArrayBool(const verse::string& PropertyName, const TArray<bool>& ValueArray, bool bMarkDirty);
	COMPONENT_API void SetVariableArrayInt32(const verse::string& PropertyName, const TArray<int64>& ValueArray, bool bMarkDirty);
	COMPONENT_API void SetVariableArrayFloat(const verse::string& PropertyName, const TArray<double>& ValueArray, bool bMarkDirty);
	COMPONENT_API void SetVariableArrayVec2(const verse::string& PropertyName, const TArray<verse::vector2>& ValueArray, bool bMarkDirty);
	COMPONENT_API void SetVariableArrayVec3(const verse::string& PropertyName, const TArray<FVVector3>& ValueArray, bool bMarkDirty);
	COMPONENT_API void SetVariableArrayPosition(const verse::string& PropertyName, const TArray<FVVector3>& ValueArray, bool bMarkDirty);
	COMPONENT_API void SetVariableArrayColor(const verse::string& PropertyName, const TArray<verse::color>& ValueArray, bool bMarkDirty);

	COMPONENT_API void OnPropertyChangedFromVerse(verse::string const& PropertyName);
	void OnPropertyChanged(const FProperty* Property);
	void UpdateMaterialReplicationLink(const FProperty* Property);

	// A client can apply a material reference before the replicated path of that material, which binds the parameter without the path.
	// The component listens for the path of each material its properties hold and binds its material parameters again when one arrives.
	void RebindMaterialPaths();
	void OnMaterialPathReplicated();
	FVerseAssetFirstPathBindings MaterialPathBindings;

	COMPONENT_API void OnRep_Enabled();
	COMPONENT_API void OnRep_StartCounter();

	COMPONENT_API void OnPlayStop();

	void PresentPlayback(UE::SceneGraphPlayback::EPlaybackDecision Decision);
	/** Whether the Niagara system has no proven finite end: compiled LoopsInternal first, falling back to the loaded client asset for unrecooked classes. */
	bool IsPlaybackLooping() const;
	/** Cuts the effect off at once, for PredictedPlayback when Enabled turns false. */
	void PresentDisabled();
	double EstimateOneShotDuration();
	
private:
	TPtr<bool>	Enabled;
	TPtr<bool>	AutoPlay;
	TVal<bool>	AutoPlayInEditor;

	TPtr<int64>	StartCounter;
	FPredictedBool bPlaying{MakeWeakObjectPtr(this), [this]{ OnPlayStop(); }};

	TPtr<bool>	PlayingInternal;
	TPtr<int64>	StartCountInternal;
	TPtr<double>	LastPlayServerTimeInternal;
	/** Whether the Niagara system loops forever, as asset reflection wrote it into the generated class: a dedicated server never loads the system. */
	TVal<bool>	LoopsInternal;
	UE::SceneGraphPlayback::FPredictedPlayback PredictedPlayback{*this};

	/** Particle system asset */
	TVal<TNonNullPtr<verse::particle_system>> ParticleSystem { EDefaultConstructNonNullPtr::UnsafeDoNotUse };

	/** Hosts the Niagara simulation; chosen from what the assigned asset needs */
	TUniquePtr<FParticleSystemEntityComponentBaseImpl> Implementation;

	/** Shut down, but kept alive until the render thread has finished detaching their primitives. */
	TArray<TUniquePtr<FParticleSystemEntityComponentBaseImpl>> RetiredImplementations;

	/** See SetExternalRuntimeRequirements. */
	ENiagaraSystemRuntimeRequirement ExternalRuntimeRequirements{};

#if WITH_EDITOR
	bool bRecreateImplementationPending = false;

	/**
	 * Whether the pending recreate activates the implementation it creates. A member rather than a capture so the latest
	 * intent wins: a stop or disable before the recreate runs must not be undone by the activate that requested it.
	 */
	bool bRecreateShouldActivate = false;

	/** Editor state the implementation renders, kept here so a new implementation starts from it rather than from defaults. */
	bool bRenderAsSelected = false;
	bool bHiddenInEditor = false;
#endif // WITH_EDITOR

	/** Cached pointer to this entity's transform component */
	TWeakObjectPtr<transform_component> TransformComponent;
	FUpdateConnector UpdateTransformConnector;
	FUpdateConnector UpdateTransformEndFrameConnector;

	/** Should this component host its effect (with either implementation) when it is added to the scene */
	TPtr<bool> bWantsImplementation;

	/** Should the niagara component tick pre (default) or post physics? */
	TVal<bool> TickPostPhysicsInternal;

	FOnIsEnabledChanged IsEnabledChangedEvent;
#if WITH_EDITOR
	TObjectPtr<AActor> SelectedCorrespondingActor;
#endif // WITH_EDITOR

	TMap<FName, TWeakObjectPtr<material>> ReplicatedMaterialRefs;
	
	FOnParticleSystemComponentVariableChanged VariableChangedEvent;
	FOnParticleSystemComponentPlay PlayEvent;
	FOnParticleSystemComponentStop StopEvent;
};

}
