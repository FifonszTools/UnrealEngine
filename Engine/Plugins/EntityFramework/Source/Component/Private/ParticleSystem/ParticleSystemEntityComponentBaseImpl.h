// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Components/ComponentInterfaces.h"
#include "Logging/LogMacros.h"
#include "Math/MathFwd.h"
#include "Misc/Optional.h"
#include "NiagaraSystemRuntimeRequirement.h"
#include "ProfilingDebugging/ResourceSize.h"
#include "UObject/NameTypes.h"

class FNiagaraSystemInstanceController;
class FPrimitiveSceneProxy;
class FProperty;
class FReferenceCollector;
class UMaterialInterface;
class UNiagaraComponent;
class UNiagaraSystem;
class UTexture;
struct FNiagaraUserRedirectionParameterStore;
enum class EParticleSystemHostActivity : uint8;

namespace verse
{
class particle_system_component;
}

// Defined in ParticleSystemEntityComponent.cpp.
DECLARE_LOG_CATEGORY_EXTERN(LogParticleSystemEntity, Log, All);

namespace ParticleSystemEntityComponentCVars
{
	/** Whether SceneGraph.ParticleSystem.DirectSimulation lets an asset that requires nothing select the direct implementation. */
	bool IsDirectSimulationEnabled();
}

/**
 * How a particle_system_component hosts its Niagara simulation: directly, or delegated to a proxy actor,
 * depending on what the assigned asset needs. See UNiagaraSystem::GetRuntimeRequirements.
 */
struct FParticleSystemEntityComponentBaseImpl
{
	explicit FParticleSystemEntityComponentBaseImpl(verse::particle_system_component& InOwner);
	virtual ~FParticleSystemEntityComponentBaseImpl();

	/** Creates whatever backs the simulation and binds it to the owning component's asset and parameters. */
	virtual void Initialize() = 0;

	/** Tears down everything Initialize created. Safe to call when Initialize never ran. */
	virtual void Shutdown() = 0;

	/** Not "is a simulation running": the owner tests this before its first Activate. */
	virtual bool IsInitialized() const = 0;

	/** What this host can provide a system. The owner replaces a host whose capabilities stop covering the requirements. */
	virtual ENiagaraSystemRuntimeRequirement GetCapabilities() const = 0;

	virtual void SetWorldTransform(const FTransform& InTransform) = 0;

	/** False while nothing reads where the host is placed. The owner then stops pushing the transform, and Activate places the host again. */
	virtual bool WantsWorldTransform() const = 0;

	//~ Begin activation
	virtual void Activate(bool bReset) = 0;
	virtual void Deactivate() = 0;
	virtual void DeactivateImmediate() = 0;
	//~ End activation

	//~ Begin scalar and object parameters
	// Implemented once here against GetOverrideParameters/GetSystemInstanceController. An implementation only
	// overrides these if it has a component that must see the write as well.
	virtual void SetVariableBool(FName InName, bool InValue);
	virtual void SetVariableInt(FName InName, int32 InValue);
	virtual void SetVariableFloat(FName InName, float InValue);
	virtual void SetVariableVec2(FName InName, FVector2D InValue);
	virtual void SetVariableVec3(FName InName, FVector InValue);
	virtual void SetVariablePosition(FName InName, FVector InValue);
	virtual void SetVariableLinearColor(FName InName, const FLinearColor& InValue);
	virtual void SetVariableMaterial(FName InName, UMaterialInterface* InValue);
	virtual void SetVariableTexture(FName InName, UTexture* InValue);
	virtual void SetVariableObject(FName InName, UObject* InValue);
	//~ End scalar and object parameters

	//~ Begin array parameters
	virtual void SetVariableArrayBool(FName InName, TConstArrayView<bool> InValues) = 0;
	virtual void SetVariableArrayInt32(FName InName, TConstArrayView<int64> InValues) = 0;
	virtual void SetVariableArrayFloat(FName InName, TConstArrayView<double> InValues) = 0;
	virtual void SetVariableArrayVec2(FName InName, TConstArrayView<FVector2f> InValues) = 0;
	virtual void SetVariableArrayVec3(FName InName, TConstArrayView<FVector3f> InValues) = 0;
	virtual void SetVariableArrayPosition(FName InName, TConstArrayView<FVector> InValues) = 0;
	virtual void SetVariableArrayColor(FName InName, TConstArrayView<FLinearColor> InValues) = 0;

	/** A Verse []vector3 maps to either a position or a vector array, and only the asset can say which. */
	virtual bool HasPositionArrayParameter(FName InName) const = 0;
	//~ End array parameters

	/** Only for the deprecated test hook on the owner. Null for a componentless implementation, which still simulates. */
	virtual UNiagaraComponent* GetNiagaraComponent() const = 0;

	/** For tests: the scene proxy currently rendering this effect, on whichever host. */
	virtual FPrimitiveSceneProxy* GetDebugSceneProxy() const = 0;

	/** For tests: the world transform this host was last placed at, unset when it has nothing to place. Needs no renderer. */
	virtual TOptional<FTransform> GetDebugWorldTransform() const = 0;

	/** For tests: see particle_system_component::GetDebugHostActivity. */
	virtual EParticleSystemHostActivity GetDebugActivity() const = 0;

#if WITH_DEV_AUTOMATION_TESTS
	/** For tests: see particle_system_component::SetDebugHostFinishing. */
	virtual void SetDebugFinishing() = 0;
#endif

	/** Non-null only for an implementation that registers its own primitive with the scene. */
	virtual IPrimitiveComponent* GetPrimitiveComponentInterface() { return nullptr; }

	/** Rebuilds after FNiagaraSystemUpdateContext destroyed the simulation. Componentless implementations only. */
	virtual void RebuildAfterUpdateContextReset() {}

	/** Drops the simulation and stays stopped; rebuilding would bind to data that is mid-edit. */
	virtual void DestroyInstanceOnRequest() {}

#if WITH_EDITOR
	virtual void SetHiddenInEditor(bool bInHidden) = 0;
	virtual void SetRenderAsSelected(bool bInSelected) = 0;
	virtual void ResetInLevel() = 0;
#endif // WITH_EDITOR

	//~ Begin owner lifetime
	// The implementation is not a UObject, so the owner forwards its own GC lifecycle in.
	virtual void AddReferencedObjects(FReferenceCollector& Collector) {}
	virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) {}

	virtual void OnOwnerBeginDestroy() {}

	/** Also what the owner polls before freeing an implementation it retired with BeginDeferredDelete. */
	virtual bool IsReadyForOwnerFinishDestroy() const { return true; }
	virtual void OnOwnerFinishDestroy() {}

	/**
	 * Called after Shutdown on an implementation the owner is about to retire rather than free. Starts draining whatever
	 * the render thread may still read, so the owner can free it once IsReadyForOwnerFinishDestroy returns true.
	 */
	virtual void BeginDeferredDelete() {}
	//~ End owner lifetime

protected:
	/** Where a parameter write lands while no simulation is live. Null when the implementation has no store yet. */
	virtual FNiagaraUserRedirectionParameterStore* GetOverrideParameters() = 0;

	/** The live controller, or null before the simulation has been created. */
	virtual FNiagaraSystemInstanceController* GetSystemInstanceController() = 0;

	//~ Begin owner access
	// Friendship is not inherited, so derived implementations reach the owner's private state through these.
	UNiagaraSystem* GetOwnerNiagaraSystem() const;

	/** Unset when the owner has no live transform component. */
	TOptional<FTransform> GetOwnerGlobalTransform() const;

	bool GetOwnerTickPostPhysics() const;

	/** What the asset requires of the host, plus whatever the owner's user requires. See SetExternalRuntimeRequirements. */
	ENiagaraSystemRuntimeRequirement GetOwnerHostRuntimeRequirements(const UNiagaraSystem& InSystem) const;

	/**
	 * The implementation the owner holds right now, which may no longer be the caller. For callbacks that fire after
	 * the owner has replaced or freed the implementation that registered them.
	 */
	static FParticleSystemEntityComponentBaseImpl* GetCurrentImplementation(const verse::particle_system_component& InOwner);

#if WITH_EDITOR
	/**
	 * Asks the owner to replace this implementation on its next tick, for an asset whose requirements changed after it was
	 * chosen. Deferred because the caller is usually this implementation, which the replacement frees.
	 */
	void RequestOwnerRecreateImplementation(bool bActivate) const;

	/** Whether the owner would start a replacement implementation playing. See particle_system_component::ShouldReplacementPlay. */
	bool GetOwnerShouldReplacementPlay() const;
#endif // WITH_EDITOR
	//~ End owner access

	// Outlives the impl; the component owns it through a TUniquePtr.
	verse::particle_system_component* Owner = nullptr;
};

namespace verse
{
namespace particle_system_component_private
{
	/** Pushes one replicated Verse property at the implementation, picking the setter from the property's type. */
	bool SetParameterFromProperty(FParticleSystemEntityComponentBaseImpl& Implementation, const UObject* ObjectSource, const FProperty* InProperty);

	/** Seeds the implementation with every replicated Verse property the component declares. */
	bool SetParametersFromVerseProperties(FParticleSystemEntityComponentBaseImpl& Implementation, const UObject* ObjectSource);

	/**
	 * The LWC tile origin an instance of System initialized at WorldLocation resolves, as FNiagaraSystemInstance::Reset picks it.
	 * For rebasing position arrays written before the instance exists.
	 */
	FVector GetLWCTileOriginForLocation(const UNiagaraSystem* System, const FVector& WorldLocation);
}
}
