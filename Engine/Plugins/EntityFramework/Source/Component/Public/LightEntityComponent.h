// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Colors/VerseColor.h"
#include "Component.h"
#include "Engine/EngineTypes.h"
#include "Engine/Scene.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Optional.h"
#include "SpatialMath/Vector3.h"
#include "Templates/Casts.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtr.h"
#include "UpdateConnector.h"

#include "SceneGraph.light_component.gen.h"

#define UE_API COMPONENT_API

class AActor;
class ALightProxyActor;
class ULightComponent;
class ULightComponentBase;
class UMaterialInterface;
class UTextureLightProfile;
struct FMassEditorSpriteVisualizationFragment;
struct FMassLightAssetsFragment;
struct FMassLightFragment;
struct FMassLightInfluenceFragment;
struct FMassLightRadianceFragment;

/** The light shapes SceneGraph exposes, one per native light component class. */
enum class ESceneGraphLightType : uint8
{
	Directional,
	Sphere,
	Capsule,
	Spot,
	Rect,
	// Iteration sentinel, never a light.
	Num,
};

/** The Mass light fragments a change of the authored state feeds, see verse::light_component::FillLightFragments. */
enum class ELightFragmentFlags : uint8
{
	None = 0,
	/** FMassLightFragment. */
	Light = 1 << 0,
	/** FMassLightRadianceFragment. */
	Radiance = 1 << 1,
	/** FMassLightInfluenceFragment. */
	Influence = 1 << 2,
	/** FMassLightAssetsFragment. */
	Assets = 1 << 3,
	All = Light | Radiance | Influence | Assets,
};
ENUM_CLASS_FLAGS(ELightFragmentFlags);

#if WITH_EDITOR
namespace UE::SceneGraphLights
{
	/** True when the editor draws its own light icon instead of LightComponent's sprite. */
	UE_API bool UsesEditorLightIcon(const ULightComponentBase& LightComponent);

	/** UsesEditorLightIcon applied to the light component class presenting LightType. */
	UE_API bool UsesEditorLightIcon(ESceneGraphLightType LightType);
}
#endif // WITH_EDITOR

namespace verse
{
class entity;
class transform_component;

/**
 * Base class for light components in the scene graph.
 * A light presents either through a transient proxy actor carrying a ULightComponent,
 * or through MassEngine's light fragments on the owning entity when SceneGraph.Mass.Rendering.Lights.Enabled is set.
 * The path is chosen once, at initialization.
 * On the Mass path in an editor build the light also publishes an editor sprite, which is what a viewport click hits,
 * since the light itself rasterizes no primitive.
 */
class light_component : public component
{
	LIGHT_COMPONENT_DEF();

public:

	UE_API light_component();
	UE_API virtual ~light_component();

	//~Begin component interface
	UE_API virtual void OnInitializedInternal() override;
	UE_API virtual void OnUninitializingInternal() override;
	UE_API virtual void OnAddedToSceneInternal() override;
	UE_API virtual void OnRemovingFromSceneInternal() override;
	//~End component interface

#if WITH_EDITOR
	UE_API virtual void SetHiddenInEditor(bool bInHidden) override;
	UE_API virtual void SetRenderAsSelected(bool bInSelected) override;
#endif

	/**
	 * The light shape this component presents, fixed per native light class.
	 * Not pure: the Verse class registration default-constructs this base, so it answers with the sentinel instead.
	 */
	virtual ESceneGraphLightType GetLightType() const
	{
		return ESceneGraphLightType::Num;
	}

	/**
	 * Map the authored state onto MassEngine's light fragments.
	 * Overrides call Super first, then set the fragment light type and the values their class owns.
	 * Directional lights never present through Mass, so they leave this alone.
	 * OutAssets is the const shared fragment carrying the IES profile and light function material, the only per-entity storage the Mass garbage collector reaches.
	 */
	virtual void FillLightFragments(FMassLightFragment& OutLight
		, FMassLightRadianceFragment& OutRadiance
		, FMassLightInfluenceFragment& OutInfluence
		, FMassLightAssetsFragment& OutAssets) const;

	/**
	 * Push every authored value this class owns onto the proxy actor's light component.
	 * Called by OnAddedToSceneInternal on the proxy actor path only, right after the actor is spawned.
	 * The Mass path published everything at initialization.
	 */
	virtual void PushValuesToLightComponent()
	{
	}

	/** The renderer has no notion of an unbounded local light, so an unset authored attenuation radius presents as this one. */
	static constexpr float UnsetAttenuationRadius = 10000.0f;

	/** Verse authors local light intensity in candelas; both presentation paths hand the renderer that unit. */
	static constexpr ELightUnits LocalLightIntensityUnits = ELightUnits::Candelas;

	UE_API bool GetCastShadows(Eaccessor);
	UE_API void SetCastShadows(Eaccessor, bool bInCastShadows);

	UE_API void GetColorFilter(Eaccessor, verse::color&);
	UE_API void SetColorFilter(Eaccessor, verse::color const& InColorFilter);

	UE_API double GetSpecularScale(Eaccessor);
	UE_API void SetSpecularScale(Eaccessor, double InSpecularScale);

	UE_API double GetDiffuseScale(Eaccessor);
	UE_API void SetDiffuseScale(Eaccessor, double InDiffuseScale);

	UE_API void Enable();
	UE_API void Disable();
	UE_API TOptional<EVerseTrue> IsEnabled();

	/**
	 * The engine light component behind this light, null on the Mass path.
	 * Temporary for LightEntityComponentVisualizer.
	 */
	UE_API const ULightComponent* GetProxyLightComponent() const;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(struct FPropertyChangedEvent& PropertyChangedEvent) override;
#endif // WITH_EDITOR

	/////////////////////////////////////////////////////////////////////////////////
	// FN1 Internal Extensions BEGIN

#if WITH_EDITOR
	UE_API FLightingChannels GetLightingChannelsNative() const;
	bool GetAffectGlobalIllumination() const { return AffectGlobalIllumination.Get(); }
	double GetIndirectLightingIntensity() const { return IndirectLightingIntensity.Get(); }
	double GetVolumetricScatteringIntensity() const { return VolumetricScatteringIntensity.Get(); }
	bool GetCastVolumetricShadow() const { return CastVolumetricShadow.Get(); }
	bool GetEnableLightShaftBloom() const { return EnableLightShaftBloom.Get(); }
	double GetBloomScale() const { return BloomScale.Get(); }
	double GetBloomThreshold() const { return BloomThreshold.Get(); }
	double GetBloomMaxBrightness() const { return BloomMaxBrightness.Get(); }
	UE_API FColor GetBloomTintNative() const;
	UE_API UMaterialInterface* GetLightFunctionMaterialNative() const;
	UE_API FVector GetLightFunctionScaleNative() const;
	double GetLightFunctionFadeDistance() const { return LightFunctionFadeDistance.Get(); }
	double GetLightFunctionDisabledBrightness() const { return LightFunctionDisabledBrightness.Get(); }
	UE_API UTextureLightProfile* GetIESProfileTextureNative() const;
	bool GetUseIESIntensity() const { return UseIESIntensity.Get(); }
	double GetIESIntensityScale() const { return IESIntensityScale.Get(); }
	bool GetUseTemperature() const { return UseTemperature.Get(); }
	double GetTemperature() const { return Temperature.Get(); }
	UE_API bool IsEnabledNativeEditor() const;
	UE_API void SetEnableLightingChannel0(bool bInEnableLightingChannel0);
	UE_API void SetEnableLightingChannel1(bool bInEnableLightingChannel1);
	UE_API void SetEnableLightingChannel2(bool bInEnableLightingChannel2);
	UE_API void SetAffectGlobalIllumination(bool bInAffectGlobalIllumination);
	UE_API void SetIndirectLightingIntensity(double InIndirectLightingIntensity);
	UE_API void SetVolumetricScatteringIntensity(double InVolumetricScatteringIntensity);
	UE_API void SetCastVolumetricShadow(bool bInCastVolumetricShadow);
	UE_API void SetEnableLightShaftBloom(bool bInEnableLightShaftBloom);
	UE_API void SetBloomScale(double InBloomScale);
	UE_API void SetBloomThreshold(double InBloomThreshold);
	UE_API void SetBloomMaxBrightness(double InBloomMaxBrightness);
	UE_API void SetBloomTintFromFColor(FColor InBloomTint);
	UE_API void SetLightFunctionMaterialFromMaterialInterface(const UMaterialInterface* InLightFunctionMaterial);
	UE_API void SetLightFunctionScaleFromFVector(const FVector& InLightFunctionScale);
	UE_API void SetLightFunctionFadeDistance(double InLightFunctionFadeDistance);
	UE_API void SetLightFunctionDisabledBrightness(double InLightFunctionDisabledBrightness);
	UE_API void SetIESProfileTextureFromProfileTexture(const UTextureLightProfile* InIESProfileTexture);
	UE_API void SetUseIESIntensity(bool bInUseIESIntensity);
	UE_API void SetIESIntensityScale(double InIESIntensityScale);
	UE_API void SetUseTemperature(bool bInUseTemperature);
	UE_API void SetTemperature(double InTemperature);
#endif // WITH_EDITOR

	// FN1 Internal Extensions END
	/////////////////////////////////////////////////////////////////////////////////

	/**
	 * World-space box of a sphere given in the entity's own space, under the entity's global transform, scale included, so it is the local box
	 * under that transform. Tight under any rotation and non-uniform scale: the transformed sphere is an ellipsoid, whose extent along a world axis
	 * is the radius times the length of that axis' column in the transform's linear part.
	 */
	UE_API static FBox ComputeGlobalSphereBox(const FSphere& LocalSphere, const FTransform& GlobalTransform);

	/** Whether this light publishes Mass light fragments instead of driving a proxy actor, decided at initialization. */
	bool PresentsThroughMass() const
	{
		return bPresentsThroughMass;
	}

protected:

	UE_API static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	/**
	 * Present a change of the authored state.
	 * The Mass path republishes the fragments named by ChangedFragments from the current authored values.
	 * A fragment the change does not feed is left as Mass holds it.
	 * A light that never presents through Mass, the directional light, passes ELightFragmentFlags::None.
	 * The actor path hands the proxy's light component, cast to TProxyLightComponent, to ApplyToProxy once the proxy exists.
	 */
	template <typename TProxyLightComponent = ULightComponent, typename TApplyToProxy>
	void PushLightChange(ELightFragmentFlags ChangedFragments, TApplyToProxy&& ApplyToProxy)
	{
		if (bPresentsThroughMass)
		{
			PublishLightFragments(ChangedFragments);
		}
		else if (ULightComponent* ProxyLightComponent = GetProxyLightComponent_Mutable())
		{
			ApplyToProxy(CastChecked<TProxyLightComponent>(ProxyLightComponent));
		}
	}

	/**
	 * Resolve the light function material and the IES profile once, loading them if needed.
	 * FillLightFragments and the proxy pushes then read them without a load attempt,
	 * so a broken reference does not retry a synchronous load on every change.
	 */
	UE_API void LoadPresentationAssets() const;

	UE_API ULightComponent* GetProxyLightComponent_Mutable() const;

	UE_API void OnRep__CastShadows();
	UE_API void OnRep__ColorFilter();
	UE_API void OnRep__SpecularScale();
	UE_API void OnRep__DiffuseScale();

	UE_API void OnRep_Enabled();

	/** Cache pointer of this entity transform component */
	TWeakObjectPtr<transform_component> TransformComponent;

private:

	/**
	 * Whether the light should present through Mass, from the console variable, the light type
	 * and whether the world it initializes in hosts Mass entities (see UE::SceneGraphMass::DoesWorldHostMassEntities).
	 */
	bool ShouldPresentThroughMass() const;

#if WITH_EDITOR
	/**
	 * Publish the editor-only fragments a Mass light needs to be picked in a viewport: the entity's typed element handle,
	 * the sprite carrying the light class's icon and the sprite's own visualization state.
	 * The icon is the light's only primitive, so it is also the only thing a viewport click can hit.
	 * Only the typed element handle is published when UE::SceneGraphLights::UsesEditorLightIcon is true.
	 * Routed through UE::SceneGraphMass::EditorPresentation, the same helper the Mass mesh path publishes through.
	 */
	void PublishEditorFragments();

	/**
	 * Republish the sprite's visualization state and raise SignalName once the entity is in the scene.
	 * The Mass path's answer to dirtying the proxy actor's render state.
	 * A no-op when the editor draws the light icon, since no sprite was published.
	 */
	void PublishEditorVisualizationFragment(FName SignalName);

	/** The sprite's visualization state, from the editor's hidden and selected state as last set. */
	FMassEditorSpriteVisualizationFragment MakeEditorVisualizationFragment() const;
#endif // WITH_EDITOR

	/**
	 * Hand the fragments named by ChangedFragments, built from the authored state, to the Mass bridge.
	 * The bridge writes the ones whose value differs from what Mass holds.
	 * A fragment left out keeps the value Mass holds, including one written on the Mass side.
	 * Once the entity is in the scene a changed radiance fragment raises LightDynamicPropertyChanged.
	 * Any other changed fragment raises LightRenderStateInvalidated.
	 * Only the radiance fragment holds values the proxy takes in place.
	 * No-op before the initialization publish and after the scene removal.
	 */
	void PublishLightFragments(ELightFragmentFlags ChangedFragments);

	/** Spawn the proxy actor for this light type and push every authored value this class owns onto its light component. */
	void SpawnLightProxy();

	/** The light function material as resolved by LoadPresentationAssets, null when unset or not loaded. */
	UMaterialInterface* GetLoadedLightFunctionMaterial() const;

	/** The IES profile as resolved by LoadPresentationAssets, null when unset, not loaded or not a light profile. */
	UTextureLightProfile* GetLoadedIESProfileTexture() const;

	void UpdateTransform(/*const*/ float DeltaTime);

	/** Push property modifications to the presentation */
	void UpdateCastShadows();
	void UpdateColorFilter();
	void UpdateSpecularScale();
	void UpdateDiffuseScale();
	void UpdateEnabled();
	void UpdateLightingChannels();
	void UpdateLightFunctionMaterial();
	void UpdateIESProfileTexture();

	/** Verse properties */
	verse::TPtr<bool> _CastShadows;
	verse::TPtr<verse::color> _ColorFilter;
	verse::TPtr<double> _SpecularScale;
	verse::TPtr<double> _DiffuseScale;
	verse::TPtr<bool> Enabled;

	/** Set at initialization, read by every lifecycle point and setter. */
	bool bPresentsThroughMass = false;

#if WITH_EDITORONLY_DATA
	/**
	 * The editor's hidden and selected state as last set, kept across scene removals so a re-added light comes back as it left.
	 * Hidden also folds into FMassLightFragment::bAffectsWorld on the Mass path, as hiding the proxy actor stops its light component rendering.
	 */
	bool bHiddenInEditor = false;
	bool bRenderAsSelected = false;
#endif // WITH_EDITORONLY_DATA

	/**
	 * Set by the initialization publish, cleared at scene removal and at uninitialization.
	 * A built entity being removed keeps the fragments until its deferred destroy.
	 * Any other removal strips them.
	 * The component keeps no copy of what it published: the Mass bridge compares a publish against the value Mass holds.
	 */
	bool bLightFragmentsPublished = false;

	TObjectPtr<ALightProxyActor> LightProxy;

	FUpdateConnector UpdateTransformConnector;

#if WITH_EDITOR
	TObjectPtr<AActor> SelectedCorrespondingActor;
#endif // WITH_EDITOR

	/////////////////////////////////////////////////////////////////////////////////
	// FN1 Internal Extensions BEGIN

	TVal<bool> EnableLightingChannel0;
	TVal<bool> EnableLightingChannel1;
	TVal<bool> EnableLightingChannel2;
	TVal<bool> AffectGlobalIllumination;
	TVal<double> IndirectLightingIntensity;
	TVal<double> VolumetricScatteringIntensity;
	TVal<bool> CastVolumetricShadow;
	TVal<bool> EnableLightShaftBloom;
	TVal<double> BloomScale;
	TVal<double> BloomThreshold;
	TVal<double> BloomMaxBrightness;
	TVal<verse::color> BloomTint;
	TVal<TOptional<TNonNullPtr<verse::material>>> LightFunctionMaterial;
	TVal<FVVector3> LightFunctionScale;
	TVal<double> LightFunctionFadeDistance;
	TVal<double> LightFunctionDisabledBrightness;
	TVal<TOptional<TNonNullPtr<verse::texture>>> IESProfileTexture;
	TVal<bool> UseIESIntensity;
	TVal<double> IESIntensityScale;
	TVal<bool> UseTemperature;
	TVal<double> Temperature;

	// FN1 Internal Extensions END
	/////////////////////////////////////////////////////////////////////////////////
};

} // verse

#undef UE_API
