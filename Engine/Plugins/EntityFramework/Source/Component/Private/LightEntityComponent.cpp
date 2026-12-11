// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LightEntityComponent.h"

#include "Assets/AssetTypes.h"
#include "AutoRTFM.h"
#include "Colors/VerseColor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/LightComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SpotLightComponent.h"
#include "Engine/Texture.h"
#include "Engine/TextureLightProfile.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "EntityWorldHelpers.h"
#include "ExecutionEngine.h"
#include "ExecutionManager.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Light/MassEngineLightFragments.h"
#include "LightProxyActor.h"
#include "Logging/MessageLog.h"
#include "Materials/MaterialInterface.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Misc/NotNull.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphMassEditorPresentation.h"
#include "SceneGraphMassWorldSupport.h"
#include "Sprite/MassEngineSpriteFragments.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/StructView.h"
#include "TransformEntityComponent.h"
#include "UObject/Class.h"
#include "VerseVM/VVMNames.h"

#include "SceneGraph.light_component.gen.ipp"

#define LOCTEXT_NAMESPACE "light_component"

DEFINE_LOG_CATEGORY_STATIC(LogLightEntity, Log, All);

namespace UE::SceneGraphConfig
{
	static bool bMassLightsRenderingEnabled = true;

	static FAutoConsoleVariableRef CVarMassLightsRenderingEnabled(
		MassLightsRenderingEnabledCVarName, bMassLightsRenderingEnabled,
		TEXT("Present SceneGraph local lights (sphere, capsule, spot, rect) through Mass light entities instead of proxy actors. ")
		TEXT("Applies to lights initialized after the change, in game and editor worlds."));
} // UE::SceneGraphConfig

namespace UE::SceneGraphLights
{

#if WITH_EDITOR

	// Read only: lights read it on creation.
	static bool bUseEditorLightIcon = true;
	static FAutoConsoleVariableRef CVarUseEditorLightIcon(
		TEXT("Editor.ITFVisualizer.EnableLightPersistentVisualizers"),
		bUseEditorLightIcon,
		TEXT("If true, verse light components show an editor icon instead of a sprite.\n"),
		ECVF_ReadOnly);

	bool UsesEditorLightIcon(const ULightComponentBase& LightComponent)
	{
		if (!bUseEditorLightIcon || LightComponent.GetEditorSprite() == nullptr)
		{
			return false;
		}

		// Defined in UnrealEd, which this runtime module cannot link.
		const IConsoleVariable* EnableITFVisualizerCVar = IConsoleManager::Get().FindConsoleVariable(UE::SceneGraphConfig::EnableITFVisualizerCVarName);
		return EnableITFVisualizerCVar != nullptr && EnableITFVisualizerCVar->GetBool();
	}

	/**
	 * The category the editor's per-view sprite visibility toggles use for lights,
	 * matching ULightComponentBase::OnRegister.
	 */
	static const FName SpriteCategory(TEXT("Lighting"));

	/**
	 * The light component class presenting one SceneGraph light type,
	 * whose class default object owns that type's editor icon.
	 */
	static const ULightComponentBase* GetLightComponentClassDefaults(const ESceneGraphLightType LightType)
	{
		switch (LightType)
		{
		case ESceneGraphLightType::Sphere:
		case ESceneGraphLightType::Capsule:
			return GetDefault<UPointLightComponent>();
		case ESceneGraphLightType::Spot:
			return GetDefault<USpotLightComponent>();
		case ESceneGraphLightType::Rect:
			return GetDefault<URectLightComponent>();
		case ESceneGraphLightType::Directional:
			return GetDefault<UDirectionalLightComponent>();
		default:
			return nullptr;
		}
	}

	bool UsesEditorLightIcon(const ESceneGraphLightType LightType)
	{
		const ULightComponentBase* LightComponentDefaults = GetLightComponentClassDefaults(LightType);
		return LightComponentDefaults != nullptr && UsesEditorLightIcon(*LightComponentDefaults);
	}

#endif // WITH_EDITOR

} // UE::SceneGraphLights


namespace verse
{
	LIGHT_COMPONENT_IMPL();

	light_component::light_component() = default;
	light_component::~light_component() = default;

	bool light_component::ShouldPresentThroughMass() const
	{
		// EMassLightType has no directional entry: a directional light is a single-instance scene feature, not a per-entity one.
		if (!UE::SceneGraphConfig::bMassLightsRenderingEnabled || GetLightType() == ESceneGraphLightType::Directional || !UE::SceneGraphAPI::Mass::IsMassEnabled())
		{
			return false;
		}

		// The level editor world does present through Mass:
		// the light publishes an editor sprite carrying its entity hit proxy, so it stays selectable without a proxy actor.
		if (!UE::SceneGraphMass::DoesWorldHostMassEntities(this))
		{
			return false;
		}

		// A dedicated server has no scene to light.
		const UWorld* World = UE::EntityWorldHelpers::GetWorldFromEntity(GetEntity());
		return World == nullptr || World->GetNetMode() != NM_DedicatedServer;
	}

	void light_component::OnInitializedInternal()
	{
		Super::OnInitializedInternal();

		TransformComponent = UE::SceneGraphAPI::GetOrCreateComponentByType<transform_component>(Entity);
		checkf(TransformComponent.IsValid(), TEXT("This light component is expecting a transform component"));

		bPresentsThroughMass = ShouldPresentThroughMass();
		if (bPresentsThroughMass)
		{
			// Publishing before the entity is built folds the fragments into its creation instead of a later archetype move.
			// The assets are resolved now, ahead of scene entry, so this first publish already carries them.
			LoadPresentationAssets();
			FMassLightFragment Light;
			FMassLightRadianceFragment Radiance;
			FMassLightInfluenceFragment Influence;
			FMassLightAssetsFragment Assets;
			FillLightFragments(Light, Radiance, Influence, Assets);
			UE::SceneGraphAPI::Mass::AddFragmentInstances(GetEntityChecked(), Light, Radiance, Influence);
			UE::SceneGraphAPI::Mass::AddConstFragmentToShare(GetEntityChecked(), FInstancedStruct::Make(Assets));
			bLightFragmentsPublished = true;
#if WITH_EDITOR
			PublishEditorFragments();
#endif // WITH_EDITOR
		}
	}

	void light_component::OnUninitializingInternal()
	{
		bLightFragmentsPublished = false;
		bPresentsThroughMass = false;
		TransformComponent.Reset();

		Super::OnUninitializingInternal();
	}

	void light_component::OnAddedToSceneInternal()
	{
		Super::OnAddedToSceneInternal();

		if (bPresentsThroughMass)
		{
			// The fragments were published at initialization, and the SceneGraph transform flush writes FTransformFragment.
			// Disabling SceneGraph.CreateMassEntity in between leaves the light with neither fragments nor a proxy actor.
			ensureMsgf(UE::SceneGraphAPI::Mass::IsMassEnabled()
				, TEXT("SceneGraph.CreateMassEntity was disabled after light '%s' chose its Mass presentation")
				, *GetPathName());
			return;
		}

		// Consumes the finalized entity transform in the EndFrame window, as the mesh render proxy does, so a transform change
		// signaled at any point of the frame reaches the light in the same frame. An entity attached to an animated socket is
		// moved late in the frame; consumed in the pre-physics window instead, the light trailed the mesh it is attached to by a
		// frame and sat inside that mesh's shadow while its owner moved.
		FUpdateDependencies Deps;
		Deps.SignaledBy.Add(TransformComponent->GetTransformChangedConnector());
		UpdateTransformConnector = UWorldExecutionSubsystem::GetEndFrameOrGlobal(GetWorld()).RegisterObject(this, &ThisClass::UpdateTransform, Deps);

		LoadPresentationAssets();
		SpawnLightProxy();
		PushValuesToLightComponent();
	}

	void light_component::OnRemovingFromSceneInternal()
	{
		if (UpdateTransformConnector.IsConnected())
		{
			FExecutionManager::Get().Unregister(UpdateTransformConnector);
		}

		if (bPresentsThroughMass)
		{
			// Serves the component-only removal, where the entity stays.
			// Stripping the authored fragments dispatches the strip observer, and the destroy observer releases the proxy when the render-state fragment removal flushes.
			// When the whole entity leaves, entity::RemovingFromScene has already marked its Mass entity pending destroy, so this call is a no-op.
			// DestroyMassEntity then releases the proxy.
			if (entity* OwningEntity = GetEntity())
			{
				// Only what this component owns.
				// The typed element fragment is the entity's and stays: a mesh on the same entity carries its hit proxy through it too.
				UE::SceneGraphAPI::Mass::RemoveElements(OwningEntity,
					{ FMassLightFragment::StaticStruct()
					, FMassLightRadianceFragment::StaticStruct()
					, FMassLightInfluenceFragment::StaticStruct()
					, FMassLightAssetsFragment::StaticStruct()
#if WITH_EDITOR
					, FMassEditorSpriteFragment::StaticStruct()
					, FMassEditorSpriteVisualizationFragment::StaticStruct()
#endif // WITH_EDITOR
					});
			}
			// A setter arriving before the entity leaves the scene must not republish onto the stripped entity.
			bLightFragmentsPublished = false;
		}
		else if (IsValid(LightProxy))
		{
			// Removal can run closed inside a Verse transaction, and destroying an actor notifies editor listeners that cannot run there.
			// The destroy then waits for the commit, and runs right away from open code.
			TWeakObjectPtr<ALightProxyActor> WeakProxy = LightProxy.Get();
			UE_AUTORTFM_ONCOMMIT(WeakProxy)
			{
				if (ALightProxyActor* Proxy = WeakProxy.Get())
				{
					Proxy->Destroy();
				}
			};
		}
		LightProxy = nullptr;

#if WITH_EDITOR
		if (SelectedCorrespondingActor && SelectedCorrespondingActor->IsUnreachable())
		{
			SelectedCorrespondingActor = nullptr;
		}
#endif	// WITH_EDITOR

		Super::OnRemovingFromSceneInternal();
	}

	void light_component::SpawnLightProxy()
	{
		check(!LightProxy);

		FActorSpawnParameters SpawnParameters;
		// Keeps the proxy out of undo/redo.
		SpawnParameters.ObjectFlags = RF_Transient;
#if WITH_EDITOR
		SpawnParameters.bHideFromSceneOutliner = true;
		SpawnParameters.bTemporaryEditorActor = true;
#endif // WITH_EDITOR

		LightProxy = GetWorldChecked()->SpawnActor<ALightProxyActor>(ALightProxyActor::GetProxyActorClass(GetLightType()), SpawnParameters);
		ULightComponent* ProxyLightComponent = GetProxyLightComponent_Mutable();
		if (!ProxyLightComponent)
		{
			UE_LOGF(LogLightEntity, Error, "Light proxy actor for %ls failed to spawn", *GetFName().ToString());
			return;
		}

		ProxyLightComponent->SetCastShadows(_CastShadows.Get());
		ProxyLightComponent->SetLightColor(Colors::ToFColor(_ColorFilter.Get()));
		ProxyLightComponent->SetSpecularScale(static_cast<float>(_SpecularScale.Get()));
		ProxyLightComponent->SetDiffuseScale(static_cast<float>(_DiffuseScale.Get()));
		ProxyLightComponent->SetVisibility(Enabled.Get());

		ProxyLightComponent->SetLightingChannels(EnableLightingChannel0.Get(), EnableLightingChannel1.Get(), EnableLightingChannel2.Get());
		ProxyLightComponent->SetAffectGlobalIllumination(AffectGlobalIllumination.Get());
		ProxyLightComponent->SetIndirectLightingIntensity(static_cast<float>(IndirectLightingIntensity.Get()));
		ProxyLightComponent->SetVolumetricScatteringIntensity(static_cast<float>(VolumetricScatteringIntensity.Get()));
		ProxyLightComponent->SetCastVolumetricShadow(CastVolumetricShadow.Get());
		ProxyLightComponent->SetEnableLightShaftBloom(EnableLightShaftBloom.Get());
		ProxyLightComponent->SetBloomScale(static_cast<float>(BloomScale.Get()));
		ProxyLightComponent->SetBloomThreshold(static_cast<float>(BloomThreshold.Get()));
		ProxyLightComponent->SetBloomMaxBrightness(static_cast<float>(BloomMaxBrightness.Get()));
		ProxyLightComponent->SetBloomTint(Colors::ToFColor(BloomTint.Get()));

		ProxyLightComponent->SetLightFunctionMaterial(GetLoadedLightFunctionMaterial());
		ProxyLightComponent->SetLightFunctionScale(VerseSpatialMath::ToScalarFVector(LightFunctionScale.Get()));
		ProxyLightComponent->SetLightFunctionFadeDistance(static_cast<float>(LightFunctionFadeDistance.Get()));
		ProxyLightComponent->SetLightFunctionDisabledBrightness(static_cast<float>(LightFunctionDisabledBrightness.Get()));

		ProxyLightComponent->SetIESTexture(GetLoadedIESProfileTexture());
		ProxyLightComponent->SetUseIESBrightness(UseIESIntensity.Get());
		ProxyLightComponent->SetIESBrightnessScale(static_cast<float>(IESIntensityScale.Get()));

		ProxyLightComponent->SetUseTemperature(UseTemperature.Get());
		ProxyLightComponent->SetTemperature(static_cast<float>(Temperature.Get()));

		LightProxy->SetActorTransform(UE::SceneGraphAPI::GetRenderGlobalFTransform(GetEntityChecked()));
#if WITH_EDITOR
		LightProxy->SetSelectionEntity(GetEntity());
		// A re-added light spawns a fresh proxy, which must come back as the light left.
		LightProxy->SetIsTemporarilyHiddenInEditor(bHiddenInEditor);
		LightProxy->SetRenderSelected(bRenderAsSelected);
#endif // WITH_EDITOR
	}

	void light_component::FillLightFragments(FMassLightFragment& OutLight, FMassLightRadianceFragment& OutRadiance, FMassLightInfluenceFragment& OutInfluence
		, FMassLightAssetsFragment& OutAssets) const
	{
		// Enabled folds into bAffectsWorld: a disabled light keeps its fragments and never reaches the scene.
		// So does the editor's hidden state, which on the actor path hides the proxy actor's light component.
		OutLight.bAffectsWorld = Enabled.Get();
#if WITH_EDITORONLY_DATA
		OutLight.bAffectsWorld &= !bHiddenInEditor;
#endif // WITH_EDITORONLY_DATA
		OutLight.bCastDynamicShadow = _CastShadows.Get();
		OutLight.bCastVolumetricShadow = CastVolumetricShadow.Get();
		OutLight.bAffectGlobalIllumination = AffectGlobalIllumination.Get();
		OutLight.LightingChannels.bChannel0 = EnableLightingChannel0.Get();
		OutLight.LightingChannels.bChannel1 = EnableLightingChannel1.Get();
		OutLight.LightingChannels.bChannel2 = EnableLightingChannel2.Get();
		OutLight.bUseIESBrightness = UseIESIntensity.Get();
		OutLight.IESBrightnessScale = static_cast<float>(IESIntensityScale.Get());
		OutLight.LightFunctionScale = VerseSpatialMath::ToScalarFVector(LightFunctionScale.Get());
		OutLight.LightFunctionFadeDistance = static_cast<float>(LightFunctionFadeDistance.Get());
		OutLight.LightFunctionDisabledBrightness = static_cast<float>(LightFunctionDisabledBrightness.Get());
		OutLight.bEnableLightShaftBloom = EnableLightShaftBloom.Get();
		OutLight.BloomScale = static_cast<float>(BloomScale.Get());
		OutLight.BloomThreshold = static_cast<float>(BloomThreshold.Get());
		OutLight.BloomMaxBrightness = static_cast<float>(BloomMaxBrightness.Get());
		OutLight.BloomTint = Colors::ToFColor(BloomTint.Get());

		// The same sRGB to linear conversion ULightComponent::SetLightColor applies on the actor path.
		OutRadiance.LightColor = FLinearColor(Colors::ToFColor(_ColorFilter.Get()));
		OutRadiance.IntensityUnits = LocalLightIntensityUnits;
		OutRadiance.bUseTemperature = UseTemperature.Get();
		OutRadiance.Temperature = static_cast<float>(Temperature.Get());
		OutRadiance.IndirectLightingScale = static_cast<float>(IndirectLightingIntensity.Get());
		OutRadiance.VolumetricScatteringIntensity = static_cast<float>(VolumetricScatteringIntensity.Get());
		OutRadiance.SpecularScale = static_cast<float>(_SpecularScale.Get());
		OutRadiance.DiffuseScale = static_cast<float>(_DiffuseScale.Get());

		OutAssets.IESTexture = GetLoadedIESProfileTexture();
		OutAssets.LightFunctionMaterial = GetLoadedLightFunctionMaterial();
	}

	void light_component::PublishLightFragments(const ELightFragmentFlags ChangedFragments)
	{
		if (!bLightFragmentsPublished)
		{
			return;
		}

		FMassLightFragment Light;
		FMassLightRadianceFragment Radiance;
		FMassLightInfluenceFragment Influence;
		FMassLightAssetsFragment Assets;
		FillLightFragments(Light, Radiance, Influence, Assets);

		// A radiance-only change updates the live render state in place, like ULightComponent::SetIntensity does.
		// Anything else rebuilds it.
		// Before scene entry the entity has no Mass state to signal, and its creation consumes the fragments as just published.
		const bool bSignalChanges = IsInScene().IsSet();
		const FName NoSignal = UE::SceneGraphAPI::Mass::NoSignalOnChange;
		const FName InvalidatedSignal = bSignalChanges ? UE::Mass::Signals::LightRenderStateInvalidated : NoSignal;
		const FName RadianceSignal = bSignalChanges ? UE::Mass::Signals::LightDynamicPropertyChanged : NoSignal;

		// Only the fragments the change feeds travel, so a value written on the Mass side into another fragment stays.
		// A fragment that travels is written whole, so a Mass-side write to any of its fields is replaced.
		// Of those, unchanged values stop in the bridge, as the setters of ULightComponent stop them on the actor path.
		// It compares against what Mass holds where each write runs.
		entity* const OwningEntity = GetEntityChecked();
		TArray<UE::SceneGraphAPI::Mass::FFragmentPublication, TInlineAllocator<3>> Publications;
		if (EnumHasAnyFlags(ChangedFragments, ELightFragmentFlags::Light))
		{
			Publications.Add({ FConstStructView::Make(Light), InvalidatedSignal });
		}
		if (EnumHasAnyFlags(ChangedFragments, ELightFragmentFlags::Radiance))
		{
			Publications.Add({ FConstStructView::Make(Radiance), RadianceSignal });
		}
		if (EnumHasAnyFlags(ChangedFragments, ELightFragmentFlags::Influence))
		{
			Publications.Add({ FConstStructView::Make(Influence), InvalidatedSignal });
		}
		if (!Publications.IsEmpty())
		{
			UE::SceneGraphAPI::Mass::SetFragmentsIfChanged(OwningEntity, Publications);
		}

		if (EnumHasAnyFlags(ChangedFragments, ELightFragmentFlags::Assets))
		{
			// A const shared fragment is swapped for the interned value of the new set rather than written in place.
			UE::SceneGraphAPI::Mass::SwapConstFragmentToShare(OwningEntity, FInstancedStruct::Make(Assets)
				, UE::SceneGraphAPI::Mass::IgnoreChangedResult, EMassSharedFragmentSwapNotification::NotifyObservers, InvalidatedSignal);
		}
	}

	void light_component::LoadPresentationAssets() const
	{
		if (const TOptional<TNonNullPtr<verse::material>>& LightFunctionMaterialValue = LightFunctionMaterial.Get(); LightFunctionMaterialValue.IsSet())
		{
			LightFunctionMaterialValue.GetValue().Get()->Get(/*bLoadIfNotFound*/ true);
		}
		if (const TOptional<TNonNullPtr<verse::texture>>& IESProfileTextureValue = IESProfileTexture.Get(); IESProfileTextureValue.IsSet())
		{
			IESProfileTextureValue.GetValue().Get()->Get(/*bLoadIfNotFound*/ true);
		}
	}

	UMaterialInterface* light_component::GetLoadedLightFunctionMaterial() const
	{
		const TOptional<TNonNullPtr<verse::material>>& LightFunctionMaterialValue = LightFunctionMaterial.Get();
		if (LightFunctionMaterialValue.IsSet() && LightFunctionMaterialValue.GetValue().Get()->Get(/*bLoadIfNotFound*/ false) != nullptr)
		{
			return LightFunctionMaterialValue.GetValue().Get()->GetMaterialInterface();
		}
		return nullptr;
	}

	UTextureLightProfile* light_component::GetLoadedIESProfileTexture() const
	{
		const TOptional<TNonNullPtr<verse::texture>>& IESProfileTextureValue = IESProfileTexture.Get();
		return IESProfileTextureValue.IsSet() ? Cast<UTextureLightProfile>(IESProfileTextureValue.GetValue().Get()->Get(/*bLoadIfNotFound*/ false)) : nullptr;
	}

	//------------------------------------------------------------------------------------------------
	// CastShadows
	bool light_component::GetCastShadows(Eaccessor)
	{
		return _CastShadows.Get();
	}

	void light_component::SetCastShadows(Eaccessor, bool bInCastShadows)
	{
		_CastShadows.Set(bInCastShadows, this);
		UpdateCastShadows();
	}

	void light_component::OnRep__CastShadows()
	{
		UpdateCastShadows();
	}

	void light_component::UpdateCastShadows()
	{
		PushLightChange(ELightFragmentFlags::Light, [this](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetCastShadows(_CastShadows.Get());
		});
	}

	//------------------------------------------------------------------------------------------------
	// SpecularScale
	double light_component::GetSpecularScale(Eaccessor)
	{
		return _SpecularScale.Get();
	}

	void light_component::SetSpecularScale(Eaccessor, double InSpecularScale)
	{
		_SpecularScale.Set(InSpecularScale, this);
		UpdateSpecularScale();
	}

	void light_component::OnRep__SpecularScale()
	{
		UpdateSpecularScale();
	}

	void light_component::UpdateSpecularScale()
	{
		PushLightChange(ELightFragmentFlags::Radiance, [this](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetSpecularScale(static_cast<float>(_SpecularScale.Get()));
		});
	}

	//------------------------------------------------------------------------------------------------
	// DiffuseScale
	double light_component::GetDiffuseScale(Eaccessor)
	{
		return _DiffuseScale.Get();
	}

	void light_component::SetDiffuseScale(Eaccessor, double InDiffuseScale)
	{
		_DiffuseScale.Set(InDiffuseScale, this);
		UpdateDiffuseScale();
	}

	void light_component::OnRep__DiffuseScale()
	{
		UpdateDiffuseScale();
	}

	void light_component::UpdateDiffuseScale()
	{
		PushLightChange(ELightFragmentFlags::Radiance, [this](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetDiffuseScale(static_cast<float>(_DiffuseScale.Get()));
		});
	}

	//------------------------------------------------------------------------------------------------
	// ColorFilter
	void light_component::GetColorFilter(Eaccessor, verse::color& ColorFilterOut)
	{
		ColorFilterOut = _ColorFilter.Get();
	}

	void light_component::SetColorFilter(Eaccessor, verse::color const& InColorFilter)
	{
		_ColorFilter.Set(InColorFilter, this);
		UpdateColorFilter();
	}

	void light_component::OnRep__ColorFilter()
	{
		UpdateColorFilter();
	}

	void light_component::UpdateColorFilter()
	{
		PushLightChange(ELightFragmentFlags::Radiance, [this](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetLightColor(Colors::ToFColor(_ColorFilter.Get()));
		});
	}

	//------------------------------------------------------------------------------------------------
	// Enabled
	void light_component::Enable()
	{
		if (!Enabled.Get())
		{
			Enabled.Set(true, this);
			UpdateEnabled();
		}
	}

	void light_component::Disable()
	{
		if (Enabled.Get())
		{
			Enabled.Set(false, this);
			UpdateEnabled();
		}
	}

	TOptional<EVerseTrue> light_component::IsEnabled()
	{
		return (Enabled.Get() && IsInScene()) ? TOptional<EVerseTrue>{EVerseTrue::Value} : TOptional<EVerseTrue>{};
	}

	void light_component::OnRep_Enabled()
	{
		UpdateEnabled();
	}

	void light_component::UpdateEnabled()
	{
		PushLightChange(ELightFragmentFlags::Light, [this](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetVisibility(Enabled.Get());
		});
	}

	const ULightComponent* light_component::GetProxyLightComponent() const
	{
		return GetProxyLightComponent_Mutable();
	}

	ULightComponent* light_component::GetProxyLightComponent_Mutable() const
	{
		return LightProxy ? LightProxy->GetLightComponent() : nullptr;
	}

#if WITH_EDITOR

	void light_component::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
	{
		Super::PostEditChangeProperty(PropertyChangedEvent);

		const FString PropertyName = Verse::Names::Private::UnmangleCasedName(PropertyChangedEvent.GetPropertyName());
		if (PropertyName == GET_MEMBER_NAME_STRING_VIEW_CHECKED(light_component, IESProfileTexture))
		{
			if (IESProfileTexture.Get().IsSet())
			{
				// IESProfileTexture only accepts UTextureLightProfile assets
				UTexture* UnrealIESProfileTexture = IESProfileTexture.Get().GetValue().Get()->Get<UTexture>();
				if (IsValid(UnrealIESProfileTexture) && UnrealIESProfileTexture->IsA<UTextureLightProfile>() == false)
				{
					FMessageLog("MapCheck")
						.Message(EMessageSeverity::Error, LOCTEXT("Texture_MustBeLightProfile", "Only light profile textures may be used with IES light settings"))
						->SetIdentifier(*GetPathName());
					FMessageLog("MapCheck").Open(EMessageSeverity::Error);

					const TOptional<TNonNullPtr<verse::texture>> NullTexture;
					IESProfileTexture.Init(NullTexture, this);
				}
			}
			LoadPresentationAssets();
			UpdateIESProfileTexture();
		}
		else if (PropertyName == GET_MEMBER_NAME_STRING_VIEW_CHECKED(light_component, LightFunctionMaterial))
		{
			LoadPresentationAssets();
			UpdateLightFunctionMaterial();
		}
	}

	void light_component::PublishEditorFragments()
	{
		checkf(bLightFragmentsPublished, TEXT("The Mass initialization publish runs before this"));

		// The handle the sprite's hit proxy carries, so clicking the icon selects this entity.
		// Published even without the sprite, since a mesh on the same entity carries its hit proxy through it.
		UE::SceneGraphMass::EditorPresentation::PublishTypedElement(GetEntityChecked());

		// The editor draws its own light icon, so the Mass sprite would be a second one.
		if (UE::SceneGraphLights::UsesEditorLightIcon(GetLightType()))
		{
			return;
		}

		// The icon itself: fixed per light class, so it is published once and never republished.
		UTexture2D* Sprite = nullptr;
		float SpriteScale = 1.0f;
		if (const ULightComponentBase* LightComponentDefaults = UE::SceneGraphLights::GetLightComponentClassDefaults(GetLightType()))
		{
			Sprite = LightComponentDefaults->GetEditorSprite();
			SpriteScale = LightComponentDefaults->GetEditorSpriteScale();
		}
		UE::SceneGraphMass::EditorPresentation::PublishSprite(GetEntityChecked(), Sprite, SpriteScale, UE::SceneGraphLights::SpriteCategory);

		// The sprite's visualization state,
		// which the selection and hidden setters then republish through PublishEditorVisualizationFragment.
		UE::SceneGraphMass::EditorPresentation::PublishVisualizationState(GetEntityChecked(), FInstancedStruct::Make(MakeEditorVisualizationFragment()));
	}

	FMassEditorSpriteVisualizationFragment light_component::MakeEditorVisualizationFragment() const
	{
		FMassEditorSpriteVisualizationFragment Visualization;
		Visualization.bHiddenInEditor = bHiddenInEditor;
		Visualization.bShouldRenderSelected = bRenderAsSelected;
		return Visualization;
	}

	void light_component::PublishEditorVisualizationFragment(const FName SignalName)
	{
		checkf(bLightFragmentsPublished, TEXT("The callers check this: a setter arriving outside the published window has nothing to republish onto"));

		// No sprite was published, so there is no visualization state to republish onto.
		if (UE::SceneGraphLights::UsesEditorLightIcon(GetLightType()))
		{
			return;
		}

		UE::SceneGraphMass::EditorPresentation::RepublishVisualizationState(GetEntityChecked(), FInstancedStruct::Make(MakeEditorVisualizationFragment()), SignalName);
	}

	void light_component::SetHiddenInEditor(bool bInHidden)
	{
		if (bHiddenInEditor == bInHidden)
		{
			return;
		}
		bHiddenInEditor = bInHidden;

		if (bPresentsThroughMass)
		{
			if (bLightFragmentsPublished)
			{
				// The light itself: bAffectsWorld follows the hidden state, so the light proxy goes with the icon.
				PublishLightFragments(ELightFragmentFlags::Light);

				// The icon: the sprite proxy takes its editor visibility at construction, so this is a rebuild rather than an in-place update.
				PublishEditorVisualizationFragment(UE::Mass::Signals::EditorSpriteVisualizationChanged);
			}
		}
		else if (LightProxy)
		{
			LightProxy->SetIsTemporarilyHiddenInEditor(bInHidden);
		}
	}

	void light_component::SetRenderAsSelected(bool bInSelected)
	{
		if (bRenderAsSelected == bInSelected)
		{
			return;
		}
		bRenderAsSelected = bInSelected;

		if (bPresentsThroughMass)
		{
			if (bLightFragmentsPublished)
			{
				PublishEditorVisualizationFragment(UE::Mass::Signals::SelectionChanged);
			}
		}
		else if (LightProxy)
		{
			LightProxy->SetRenderSelected(bInSelected);
		}
	}

#endif // WITH_EDITOR

	FBox light_component::ComputeGlobalSphereBox(const FSphere& LocalSphere, const FTransform& GlobalTransform)
	{
		// Row-vector convention: world axis I of a transformed direction D is Sum(D[J] * M[J][I]), at most |D| times the length of column I
		const FMatrix Matrix = GlobalTransform.ToMatrixWithScale();
		const FVector Extent(
			LocalSphere.W * FVector(Matrix.M[0][0], Matrix.M[1][0], Matrix.M[2][0]).Size(),
			LocalSphere.W * FVector(Matrix.M[0][1], Matrix.M[1][1], Matrix.M[2][1]).Size(),
			LocalSphere.W * FVector(Matrix.M[0][2], Matrix.M[1][2], Matrix.M[2][2]).Size());
		return FBox::BuildAABB(GlobalTransform.TransformPosition(LocalSphere.Center), Extent);
	}

	void light_component::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		Super::AddReferencedObjects(InThis, Collector);

		light_component* LightComponent = (light_component*)InThis;
		check(LightComponent);

		Collector.AddReferencedObject(LightComponent->LightProxy, LightComponent);
#if WITH_EDITOR
		Collector.AddReferencedObject(LightComponent->SelectedCorrespondingActor, LightComponent);
#endif //WITH_EDITOR
	}

	void light_component::UpdateTransform(/*const*/ float DeltaTime)
	{
		if (LightProxy)
		{
			LightProxy->SetActorTransform(UE::SceneGraphAPI::GetRenderGlobalFTransform(GetEntityChecked()));
		}
	}

	void light_component::UpdateLightingChannels()
	{
		PushLightChange(ELightFragmentFlags::Light, [this](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetLightingChannels(EnableLightingChannel0.Get(), EnableLightingChannel1.Get(), EnableLightingChannel2.Get());
		});
	}

	void light_component::UpdateLightFunctionMaterial()
	{
		PushLightChange(ELightFragmentFlags::Assets, [this](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetLightFunctionMaterial(GetLoadedLightFunctionMaterial());
		});
	}

	void light_component::UpdateIESProfileTexture()
	{
		PushLightChange(ELightFragmentFlags::Assets, [this](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetIESTexture(GetLoadedIESProfileTexture());
		});
	}

	/////////////////////////////////////////////////////////////////////////////////
	// FN1 Internal Extensions BEGIN

#if WITH_EDITOR
	FLightingChannels light_component::GetLightingChannelsNative() const
	{
		FLightingChannels LightingChannels;
		LightingChannels.bChannel0 = EnableLightingChannel0.Get();
		LightingChannels.bChannel1 = EnableLightingChannel1.Get();
		LightingChannels.bChannel2 = EnableLightingChannel2.Get();
		return LightingChannels;
	}

	FColor light_component::GetBloomTintNative() const
	{
		return Colors::ToFColor(BloomTint.Get());
	}

	UMaterialInterface* light_component::GetLightFunctionMaterialNative() const
	{
		if (LightFunctionMaterial.Get().IsSet())
		{
			return LightFunctionMaterial.Get().GetValue()->Get<UMaterialInterface>();
		}
		return nullptr;
	}

	FVector light_component::GetLightFunctionScaleNative() const
	{
		return VerseSpatialMath::ToFVector(LightFunctionScale.Get());
	}

	UTextureLightProfile* light_component::GetIESProfileTextureNative() const
	{
		if (IESProfileTexture.Get().IsSet())
		{
			return Cast<UTextureLightProfile>(IESProfileTexture.Get().GetValue()->Get<UTexture>());
		}
		return nullptr;
	}

	bool light_component::IsEnabledNativeEditor() const
	{
		// We explicitly do NOT want to check IsInScene() here because that will always return false in the editor
		// when checking entities from the default object for an entity prefab
		return Enabled.Get();
	}

	void light_component::SetEnableLightingChannel0(const bool bInEnableLightingChannel0)
	{
		EnableLightingChannel0.Init(bInEnableLightingChannel0, this);
		UpdateLightingChannels();
	}

	void light_component::SetEnableLightingChannel1(const bool bInEnableLightingChannel1)
	{
		EnableLightingChannel1.Init(bInEnableLightingChannel1, this);
		UpdateLightingChannels();
	}

	void light_component::SetEnableLightingChannel2(const bool bInEnableLightingChannel2)
	{
		EnableLightingChannel2.Init(bInEnableLightingChannel2, this);
		UpdateLightingChannels();
	}

	void light_component::SetAffectGlobalIllumination(const bool bInAffectGlobalIllumination)
	{
		AffectGlobalIllumination.Init(bInAffectGlobalIllumination, this);
		PushLightChange(ELightFragmentFlags::Light, [bInAffectGlobalIllumination](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetAffectGlobalIllumination(bInAffectGlobalIllumination);
		});
	}

	void light_component::SetIndirectLightingIntensity(const double InIndirectLightingIntensity)
	{
		IndirectLightingIntensity.Init(InIndirectLightingIntensity, this);
		PushLightChange(ELightFragmentFlags::Radiance, [InIndirectLightingIntensity](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetIndirectLightingIntensity(static_cast<float>(InIndirectLightingIntensity));
		});
	}

	void light_component::SetVolumetricScatteringIntensity(const double InVolumetricScatteringIntensity)
	{
		VolumetricScatteringIntensity.Init(InVolumetricScatteringIntensity, this);
		PushLightChange(ELightFragmentFlags::Radiance, [InVolumetricScatteringIntensity](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetVolumetricScatteringIntensity(static_cast<float>(InVolumetricScatteringIntensity));
		});
	}

	void light_component::SetCastVolumetricShadow(const bool bInCastVolumetricShadow)
	{
		CastVolumetricShadow.Init(bInCastVolumetricShadow, this);
		PushLightChange(ELightFragmentFlags::Light, [bInCastVolumetricShadow](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetCastVolumetricShadow(bInCastVolumetricShadow);
		});
	}

	void light_component::SetEnableLightShaftBloom(const bool bInEnableLightShaftBloom)
	{
		EnableLightShaftBloom.Init(bInEnableLightShaftBloom, this);
		PushLightChange(ELightFragmentFlags::Light, [bInEnableLightShaftBloom](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetEnableLightShaftBloom(bInEnableLightShaftBloom);
		});
	}

	void light_component::SetBloomScale(const double InBloomScale)
	{
		BloomScale.Init(InBloomScale, this);
		PushLightChange(ELightFragmentFlags::Light, [InBloomScale](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetBloomScale(static_cast<float>(InBloomScale));
		});
	}

	void light_component::SetBloomThreshold(const double InBloomThreshold)
	{
		BloomThreshold.Init(InBloomThreshold, this);
		PushLightChange(ELightFragmentFlags::Light, [InBloomThreshold](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetBloomThreshold(static_cast<float>(InBloomThreshold));
		});
	}

	void light_component::SetBloomMaxBrightness(const double InBloomMaxBrightness)
	{
		BloomMaxBrightness.Init(InBloomMaxBrightness, this);
		PushLightChange(ELightFragmentFlags::Light, [InBloomMaxBrightness](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetBloomMaxBrightness(static_cast<float>(InBloomMaxBrightness));
		});
	}

	void light_component::SetBloomTintFromFColor(const FColor InBloomTint)
	{
		BloomTint.Init(verse::Colors::ToColor(InBloomTint), this);
		PushLightChange(ELightFragmentFlags::Light, [InBloomTint](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetBloomTint(InBloomTint);
		});
	}

	void light_component::SetLightFunctionMaterialFromMaterialInterface(const UMaterialInterface* InLightFunctionMaterial)
	{
		if (IsValid(InLightFunctionMaterial))
		{
			TNonNullPtr<verse::material> NewLightFunctionMaterial = NewObject<verse::material>(this);
			NewLightFunctionMaterial->SetAssetPath(InLightFunctionMaterial->GetPathName());

			LightFunctionMaterial.Init(TOptional<TNonNullPtr<verse::material>> { NewLightFunctionMaterial }, this);
		}
		else
		{
			TOptional<TNonNullPtr<verse::material>> EmptyMaterial;
			LightFunctionMaterial.Init(EmptyMaterial, this);
		}

		LoadPresentationAssets();
		UpdateLightFunctionMaterial();
	}

	void light_component::SetLightFunctionScaleFromFVector(const FVector& InLightFunctionScale)
	{
		LightFunctionScale.Init(VerseSpatialMath::FromFVector(InLightFunctionScale), this);
		PushLightChange(ELightFragmentFlags::Light, [InLightFunctionScale](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetLightFunctionScale(InLightFunctionScale);
		});
	}

	void light_component::SetLightFunctionFadeDistance(const double InLightFunctionFadeDistance)
	{
		LightFunctionFadeDistance.Init(InLightFunctionFadeDistance, this);
		PushLightChange(ELightFragmentFlags::Light, [InLightFunctionFadeDistance](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetLightFunctionFadeDistance(static_cast<float>(InLightFunctionFadeDistance));
		});
	}

	void light_component::SetLightFunctionDisabledBrightness(const double InLightFunctionDisabledBrightness)
	{
		LightFunctionDisabledBrightness.Init(InLightFunctionDisabledBrightness, this);
		PushLightChange(ELightFragmentFlags::Light, [InLightFunctionDisabledBrightness](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetLightFunctionDisabledBrightness(static_cast<float>(InLightFunctionDisabledBrightness));
		});
	}

	void light_component::SetIESProfileTextureFromProfileTexture(const UTextureLightProfile* InIESProfileTexture)
	{
		if (IsValid(InIESProfileTexture))
		{
			TNonNullPtr<verse::texture> NewProfileTexture = NewObject<verse::texture>(this);
			NewProfileTexture->SetAssetPath(InIESProfileTexture->GetPathName());

			IESProfileTexture.Init(TOptional<TNonNullPtr<verse::texture>> { NewProfileTexture }, this);
		}
		else
		{
			TOptional<TNonNullPtr<verse::texture>> EmptyTexture;
			IESProfileTexture.Init(EmptyTexture, this);
		}

		LoadPresentationAssets();
		UpdateIESProfileTexture();
	}

	void light_component::SetUseIESIntensity(const bool bInUseIESIntensity)
	{
		UseIESIntensity.Init(bInUseIESIntensity, this);
		PushLightChange(ELightFragmentFlags::Light, [bInUseIESIntensity](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetUseIESBrightness(bInUseIESIntensity);
		});
	}

	void light_component::SetIESIntensityScale(const double InIESIntensityScale)
	{
		IESIntensityScale.Init(InIESIntensityScale, this);
		PushLightChange(ELightFragmentFlags::Light, [InIESIntensityScale](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetIESBrightnessScale(static_cast<float>(InIESIntensityScale));
		});
	}

	void light_component::SetUseTemperature(const bool bInUseTemperature)
	{
		UseTemperature.Init(bInUseTemperature, this);
		PushLightChange(ELightFragmentFlags::Radiance, [bInUseTemperature](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetUseTemperature(bInUseTemperature);
		});
	}

	void light_component::SetTemperature(const double InTemperature)
	{
		Temperature.Init(InTemperature, this);
		PushLightChange(ELightFragmentFlags::Radiance, [InTemperature](TNotNull<ULightComponent*> ProxyLight)
		{
			ProxyLight->SetTemperature(static_cast<float>(InTemperature));
		});
	}

#endif // WITH_EDITOR

	// FN1 Internal Extensions END
	/////////////////////////////////////////////////////////////////////////////////
} // namespace verse

#undef LOCTEXT_NAMESPACE
