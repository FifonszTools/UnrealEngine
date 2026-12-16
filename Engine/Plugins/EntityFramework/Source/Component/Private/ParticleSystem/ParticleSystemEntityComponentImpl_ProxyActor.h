// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ParticleSystem/ParticleSystemEntityComponentBaseImpl.h"
#include "ParticleSystemProxyActor.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UNiagaraComponent;
class UNiagaraSystem;

/** Hosts the simulation on a UNiagaraComponent owned by a dedicated proxy actor. */
struct FParticleSystemEntityComponentImpl_ProxyActor : public FParticleSystemEntityComponentBaseImpl
{
	using FParticleSystemEntityComponentBaseImpl::FParticleSystemEntityComponentBaseImpl;

	virtual ~FParticleSystemEntityComponentImpl_ProxyActor() override;

	/** A UNiagaraComponent provides everything a system can require of its owner. */
	static constexpr ENiagaraSystemRuntimeRequirement OwnerCapabilities = ENiagaraSystemRuntimeRequirement::All;

	virtual void Initialize() override;
	virtual void Shutdown() override;
	virtual bool IsInitialized() const override;

	virtual ENiagaraSystemRuntimeRequirement GetCapabilities() const override { return OwnerCapabilities; }

	virtual void SetWorldTransform(const FTransform& InTransform) override;
	virtual bool WantsWorldTransform() const override;

	virtual void Activate(bool bReset) override;
	virtual void Deactivate() override;
	virtual void DeactivateImmediate() override;

	// Routed through the component rather than the shared base implementation so that its editor parameter
	// override bookkeeping and PSO recache flag still run.
	virtual void SetVariableBool(FName InName, bool InValue) override;
	virtual void SetVariableInt(FName InName, int32 InValue) override;
	virtual void SetVariableFloat(FName InName, float InValue) override;
	virtual void SetVariableVec2(FName InName, FVector2D InValue) override;
	virtual void SetVariableVec3(FName InName, FVector InValue) override;
	virtual void SetVariablePosition(FName InName, FVector InValue) override;
	virtual void SetVariableLinearColor(FName InName, const FLinearColor& InValue) override;
	virtual void SetVariableMaterial(FName InName, UMaterialInterface* InValue) override;
	virtual void SetVariableTexture(FName InName, UTexture* InValue) override;
	virtual void SetVariableObject(FName InName, UObject* InValue) override;

	virtual void SetVariableArrayBool(FName InName, TConstArrayView<bool> InValues) override;
	virtual void SetVariableArrayInt32(FName InName, TConstArrayView<int64> InValues) override;
	virtual void SetVariableArrayFloat(FName InName, TConstArrayView<double> InValues) override;
	virtual void SetVariableArrayVec2(FName InName, TConstArrayView<FVector2f> InValues) override;
	virtual void SetVariableArrayVec3(FName InName, TConstArrayView<FVector3f> InValues) override;
	virtual void SetVariableArrayPosition(FName InName, TConstArrayView<FVector> InValues) override;
	virtual void SetVariableArrayColor(FName InName, TConstArrayView<FLinearColor> InValues) override;

	virtual bool HasPositionArrayParameter(FName InName) const override;

	virtual UNiagaraComponent* GetNiagaraComponent() const override;
	virtual FPrimitiveSceneProxy* GetDebugSceneProxy() const override;
	virtual TOptional<FTransform> GetDebugWorldTransform() const override;
	virtual EParticleSystemHostActivity GetDebugActivity() const override;
#if WITH_DEV_AUTOMATION_TESTS
	virtual void SetDebugFinishing() override;
#endif

#if WITH_EDITOR
	virtual void SetHiddenInEditor(bool bInHidden) override;
	virtual void SetRenderAsSelected(bool bInSelected) override;
	virtual void ResetInLevel() override;
#endif // WITH_EDITOR

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;

#if WITH_EDITOR
	virtual void OnOwnerBeginDestroy() override;
#endif // WITH_EDITOR

protected:
	virtual FNiagaraUserRedirectionParameterStore* GetOverrideParameters() override;
	virtual FNiagaraSystemInstanceController* GetSystemInstanceController() override;

private:
#if WITH_EDITOR
	/**
	 * The direct implementation moves itself here when its asset gains a requirement, but nothing on this side notices the
	 * requirement going away again. Asks the owner to pick a host afresh once the direct implementation could host it.
	 */
	void OnAssetRuntimeRequirementsChanged(UNiagaraSystem* ChangedSystem);

	void UnsubscribeFromAssetChanges();

	FDelegateHandle OnRuntimeRequirementsChangedHandle;
	TWeakObjectPtr<UNiagaraSystem> SubscribedSystem;
#endif // WITH_EDITOR

	TObjectPtr<AParticleSystemProxyActor> ProxyActor;
};
