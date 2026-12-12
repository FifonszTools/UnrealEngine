// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraDecalRendererProperties.h"
#include "NiagaraConstants.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraRenderer.h"
#include "NiagaraRendererDecals.h"
#include "Components/DecalComponent.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Modules/ModuleManager.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraDecalRendererProperties)

#if WITH_EDITOR
#include "AssetThumbnail.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionDynamicParameter.h"
#include "Materials/MaterialExpressionParticleColor.h"
#include "Materials/MaterialExpressionParticleDirection.h"
#include "Materials/MaterialExpressionParticleMacroUV.h"
#include "Materials/MaterialExpressionParticleMotionBlurFade.h"
#include "Materials/MaterialExpressionParticlePositionWS.h"
#include "Materials/MaterialExpressionParticleRadius.h"
#include "Materials/MaterialExpressionParticleRandom.h"
#include "Materials/MaterialExpressionParticleRelativeTime.h"
#include "Materials/MaterialExpressionParticleSize.h"
#include "Materials/MaterialExpressionParticleSpeed.h"
#include "Materials/MaterialExpressionParticleSpriteRotation.h"
#include "Materials/MaterialExpressionParticleSubUV.h"
#include "Styling/SlateIconFinder.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/SWidget.h"
#include "Widgets/Text/STextBlock.h"
#endif

#if WITH_EDITORONLY_DATA
#include "Materials/Material.h"
#if WITH_EDITORONLY_DATA
#include "Materials/MaterialBuildData.h"
#endif
#endif // WITH_EDITORONLY_DATA

#define LOCTEXT_NAMESPACE "UNiagaraDecalRendererProperties"

namespace NiagaraDecalRendererPropertiesLocal
{
	TArray<TWeakObjectPtr<UNiagaraDecalRendererProperties>> RendererPropertiesToDeferredInit;

	template<typename TValueType>
	static FNiagaraVariable MakeNiagaraVariableWithValue(const FNiagaraTypeDefinition& TypeDef, const FName& Name, const TValueType& Value)
	{
		FNiagaraVariable Variable(TypeDef, Name);
		Variable.SetValue(Value);
		return Variable;
	}

	static void SetupBindings(UNiagaraDecalRendererProperties* Props)
	{
		if (Props->PositionBinding.IsValid())
		{
			return;
		}
		Props->InitRendererBaseBindings();
		Props->PositionBinding = FNiagaraConstants::GetAttributeDefaultBinding(SYS_PARAM_PARTICLES_POSITION);
		Props->DecalOrientationBinding.Setup(UNiagaraDecalRendererProperties::GetDecalOrientationVariable(), UNiagaraDecalRendererProperties::GetDecalOrientationVariable());
		Props->DecalSizeBinding.Setup(UNiagaraDecalRendererProperties::GetDecalSizeVariable(), UNiagaraDecalRendererProperties::GetDecalSizeVariable());
		Props->DecalFadeBinding.Setup(UNiagaraDecalRendererProperties::GetDecalFadeVariable(), UNiagaraDecalRendererProperties::GetDecalFadeVariable());
		Props->DecalSortOrderBinding = FNiagaraConstants::GetAttributeDefaultBinding(SYS_PARAM_PARTICLES_UNIQUE_ID);
		Props->DecalColorBinding = FNiagaraConstants::GetAttributeDefaultBinding(SYS_PARAM_PARTICLES_COLOR);
		Props->DecalVisibleBinding.Setup(UNiagaraDecalRendererProperties::GetDecalVisibleVariable(), UNiagaraDecalRendererProperties::GetDecalVisibleVariable());
		Props->RendererVisibilityTagBinding = FNiagaraConstants::GetAttributeDefaultBinding(SYS_PARAM_PARTICLES_VISIBILITY_TAG);

	#if WITH_EDITORONLY_DATA
		Props->MaterialParameterBinding.SetUsage(ENiagaraParameterBindingUsage::NotParticle);
		Props->MaterialParameterBinding.SetAllowedObjects({ UMaterialInterface::StaticClass() });
	#endif
	}

#if WITH_EDITOR
	// Particle-based material expressions have no data source in the deferred decal pass, so they resolve to
	// defaults rather than per-particle data. Paired with the node name shown to the user in the stack warning.
	static const TArray<TPair<const UClass*, FText>>& GetUnsupportedDecalMaterialExpressions()
	{
		static const TArray<TPair<const UClass*, FText>> UnsupportedExpressions =
		{
			{ UMaterialExpressionParticleColor::StaticClass(),          LOCTEXT("DecalNodeParticleColor", "Particle Color") },
			{ UMaterialExpressionParticlePositionWS::StaticClass(),     LOCTEXT("DecalNodeParticlePosition", "Particle Position") },
			{ UMaterialExpressionDynamicParameter::StaticClass(),       LOCTEXT("DecalNodeDynamicParameter", "Dynamic Parameter") },
			{ UMaterialExpressionParticleRadius::StaticClass(),         LOCTEXT("DecalNodeParticleRadius", "Particle Radius") },
			{ UMaterialExpressionParticleSize::StaticClass(),           LOCTEXT("DecalNodeParticleSize", "Particle Size") },
			{ UMaterialExpressionParticleDirection::StaticClass(),      LOCTEXT("DecalNodeParticleDirection", "Particle Direction") },
			{ UMaterialExpressionParticleSpeed::StaticClass(),          LOCTEXT("DecalNodeParticleSpeed", "Particle Speed") },
			{ UMaterialExpressionParticleRandom::StaticClass(),         LOCTEXT("DecalNodeParticleRandom", "Particle Random Value") },
			{ UMaterialExpressionParticleRelativeTime::StaticClass(),   LOCTEXT("DecalNodeParticleRelativeTime", "Particle Relative Time") },
			{ UMaterialExpressionParticleMotionBlurFade::StaticClass(), LOCTEXT("DecalNodeParticleMotionBlur", "Particle Motion Blur Fade") },
			{ UMaterialExpressionParticleMacroUV::StaticClass(),        LOCTEXT("DecalNodeParticleMacroUV", "Particle MacroUV") },
			{ UMaterialExpressionParticleSubUV::StaticClass(),          LOCTEXT("DecalNodeParticleSubUV", "Particle SubUV") },
			{ UMaterialExpressionParticleSpriteRotation::StaticClass(), LOCTEXT("DecalNodeParticleSpriteRotation", "Particle Sprite Rotation") },
		};
		return UnsupportedExpressions;
	}
#endif // WITH_EDITOR
}

UNiagaraDecalRendererProperties::UNiagaraDecalRendererProperties()
{
	AttributeBindings =
	{
		&PositionBinding,
		&DecalOrientationBinding,
		&DecalSizeBinding,
		&DecalFadeBinding,
		&DecalSortOrderBinding,
		&DecalColorBinding,
		&DecalVisibleBinding,
		&RendererVisibilityTagBinding,
	};
}

void UNiagaraDecalRendererProperties::PostLoad()
{
	Super::PostLoad();
	
#if WITH_EDITORONLY_DATA
	SourceMode = ValidateSourceMode(SourceMode);
	ChangeToPositionBinding(PositionBinding);
#endif
	PostLoadBindings(ENiagaraRendererSourceDataMode::Particles);
	MaterialParameters.ConditionalPostLoad(this);
}

void UNiagaraDecalRendererProperties::PostInitProperties()
{
	using namespace NiagaraDecalRendererPropertiesLocal;

	Super::PostInitProperties();

	if (HasAnyFlags(RF_ClassDefaultObject) == false)
	{
		// We can end up hitting PostInitProperties before the Niagara Module has initialized bindings this needs, mark this object for deferred init and early out.
		if (FModuleManager::Get().IsModuleLoaded("Niagara") == false)
		{
			NiagaraDecalRendererPropertiesLocal::RendererPropertiesToDeferredInit.Add(this);
			return;
		}
		SetupBindings(this);
	}
}

void UNiagaraDecalRendererProperties::Serialize(FArchive& Ar)
{
	// MIC will replace the main material during serialize
	// Be careful if adding code that looks at the material to make sure you get the correct one
	{
#if WITH_EDITORONLY_DATA
		TOptional<TGuardValue<TObjectPtr<UMaterialInterface>>> MICGuard;
		if (Ar.IsSaving() && Ar.IsCooking() && MICMaterial)
		{
			MICGuard.Emplace(Material, MICMaterial);
		}
#endif

		Super::Serialize(Ar);
	}
}

#if WITH_EDITORONLY_DATA
void UNiagaraDecalRendererProperties::PostEditChangeProperty(struct FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	const FName PropertyName = PropertyChangedEvent.GetPropertyName();
	const FName MemberPropertyName = PropertyChangedEvent.GetMemberPropertyName();

	if (PropertyName == GET_MEMBER_NAME_CHECKED(UNiagaraDecalRendererProperties, SourceMode))
	{
		UpdateSourceModeDerivates(SourceMode, true);
	}

	// Update our MICs if we change material / material bindings
	//-OPT: Could narrow down further to only static materials
	if ((PropertyName == GET_MEMBER_NAME_CHECKED(UNiagaraDecalRendererProperties, Material)) ||
		(MemberPropertyName == GET_MEMBER_NAME_CHECKED(UNiagaraDecalRendererProperties, MaterialParameters)))
	{
		UpdateMICs();
	}
}
#endif// WITH_EDITORONLY_DATA

void UNiagaraDecalRendererProperties::InitCDOPropertiesAfterModuleStartup()
{
	using namespace NiagaraDecalRendererPropertiesLocal;

	UNiagaraDecalRendererProperties* CDO = CastChecked<UNiagaraDecalRendererProperties>(UNiagaraDecalRendererProperties::StaticClass()->GetDefaultObject());
	SetupBindings(CDO);

	for (TWeakObjectPtr<UNiagaraDecalRendererProperties>& WeakProps : NiagaraDecalRendererPropertiesLocal::RendererPropertiesToDeferredInit)
	{
		if (UNiagaraDecalRendererProperties* Props = WeakProps.Get())
		{
			SetupBindings(Props);
		}
	}
}

FNiagaraRenderer* UNiagaraDecalRendererProperties::CreateEmitterRenderer(ERHIFeatureLevel::Type FeatureLevel, const FNiagaraEmitterInstance* Emitter, const FNiagaraSystemInstanceController& InController)
{
	FNiagaraRenderer* NewRenderer = new FNiagaraRendererDecals(FeatureLevel, this, Emitter);
	NewRenderer->Initialize(this, Emitter, InController);
	return NewRenderer;
}

class FNiagaraBoundsCalculatorDecals : public FNiagaraBoundsCalculator
{
public:
	FNiagaraBoundsCalculatorDecals(const FNiagaraDataSetAccessor<FNiagaraPosition>& InPositionAccessor, const FNiagaraDataSetAccessor<FVector3f>& InDecalSizeAccessor)
		: PositionAccessor(InPositionAccessor)
		, DecalSizeAccessor(InDecalSizeAccessor)
	{}

	FNiagaraBoundsCalculatorDecals() = delete;
	virtual ~FNiagaraBoundsCalculatorDecals() = default;

	virtual void InitAccessors(const FNiagaraDataSetCompiledData* CompiledData) override {}
	virtual FBox CalculateBounds(const FTransform& SystemTransform, const FNiagaraDataSet& DataSet, const int32 NumInstances) const override
	{
		if (!NumInstances || !PositionAccessor.IsValid())
		{
			return FBox(ForceInit);
		}

		FNiagaraPosition BoundsMin(ForceInitToZero);
		FNiagaraPosition BoundsMax(ForceInitToZero);
		PositionAccessor.GetReader(DataSet).GetMinMax(BoundsMin, BoundsMax);
		FBox Bounds(BoundsMin, BoundsMax);

		if (DecalSizeAccessor.IsValid())
		{
			Bounds = Bounds.ExpandBy(DecalSizeAccessor.GetReader(DataSet).GetMax().GetAbsMax());
		}
		return Bounds;
	}

protected:
	const FNiagaraDataSetAccessor<FNiagaraPosition>& PositionAccessor;
	const FNiagaraDataSetAccessor<FVector3f>& DecalSizeAccessor;
};

FNiagaraBoundsCalculator* UNiagaraDecalRendererProperties::CreateBoundsCalculator()
{
	if (GetCurrentSourceMode() == ENiagaraRendererSourceDataMode::Emitter)
	{
		return nullptr;
	}

	return new FNiagaraBoundsCalculatorDecals(PositionDataSetAccessor, DecalSizeDataSetAccessor);
}

void UNiagaraDecalRendererProperties::GetUsedMaterials(const FNiagaraEmitterInstance* InEmitter, TArray<UMaterialInterface*>& OutMaterials) const
{
	if ( UMaterialInterface* MaterialInterface = GetMaterial(InEmitter) )
	{
		OutMaterials.Add(MaterialInterface);
	}
}

void UNiagaraDecalRendererProperties::CacheFromCompiledData(const FNiagaraDataSetCompiledData* CompiledData)
{
	UpdateSourceModeDerivates(SourceMode);
	UpdateMICs();

	InitParticleDataSetAccessor(PositionDataSetAccessor, CompiledData, PositionBinding);
	InitParticleDataSetAccessor(DecalOrientationDataSetAccessor, CompiledData, DecalOrientationBinding);
	InitParticleDataSetAccessor(DecalSizeDataSetAccessor, CompiledData, DecalSizeBinding);
	InitParticleDataSetAccessor(DecalFadeDataSetAccessor, CompiledData, DecalFadeBinding);
	InitParticleDataSetAccessor(DecalSortOrderDataSetAccessor, CompiledData, DecalSortOrderBinding);
	// The data set names its variables without the Particles namespace.
	const FName UniqueIDName = FNiagaraConstants::GetAttributeDefaultBinding(SYS_PARAM_PARTICLES_UNIQUE_ID).GetDataSetBindableVariable().GetName();
	InitParticleDataSetAccessor(DecalColorDataSetAccessor, CompiledData, DecalColorBinding);
	InitParticleDataSetAccessor(DecalVisibleAccessor, CompiledData, DecalVisibleBinding);
	InitParticleDataSetAccessor(RendererVisibilityTagAccessor, CompiledData, RendererVisibilityTagBinding);

	bSortOrderPerParticle = DecalSortOrderBinding.IsParticleBinding() && DecalSortOrderBinding.GetDataSetBindableVariable().GetName() != UniqueIDName;


	RendererLayout.Initialize(ENiagaraDecalVFLayout::Num);
	RendererLayout.SetVariableFromBinding(CompiledData, PositionBinding, ENiagaraDecalVFLayout::Position);
	RendererLayout.SetVariableFromBinding(CompiledData, DecalOrientationBinding, ENiagaraDecalVFLayout::Orientation);
	RendererLayout.SetVariableFromBinding(CompiledData, DecalSizeBinding, ENiagaraDecalVFLayout::Size);
	RendererLayout.SetVariableFromBinding(CompiledData, DecalColorBinding, ENiagaraDecalVFLayout::Color);
	RendererLayout.SetVariableFromBinding(CompiledData, DecalFadeBinding, ENiagaraDecalVFLayout::Fade);
	RendererLayout.Finalize();
}

bool UNiagaraDecalRendererProperties::PopulateRequiredBindings(FNiagaraParameterStore& InParameterStore)
{
	bool bAnyAdded = Super::PopulateRequiredBindings(InParameterStore);

	for (const FNiagaraVariableAttributeBinding* Binding : AttributeBindings)
	{
		if (Binding && Binding->CanBindToHostParameterMap())
		{
			InParameterStore.AddParameter(Binding->GetParamMapBindableVariable(), false);
			bAnyAdded = true;
		}
	}

	bAnyAdded |= MaterialParameters.PopulateRequiredBindings(InParameterStore);

	return bAnyAdded;
}

#if WITH_EDITORONLY_DATA
const TArray<FNiagaraVariable>& UNiagaraDecalRendererProperties::GetOptionalAttributes()
{
	using namespace NiagaraDecalRendererPropertiesLocal;

	static TArray<FNiagaraVariable> Attrs;
	if (Attrs.Num() == 0)
	{
		Attrs.Add(SYS_PARAM_PARTICLES_POSITION);
		Attrs.Add(SYS_PARAM_PARTICLES_COLOR);
		Attrs.Add(GetDecalSizeVariable());
		Attrs.Add(GetDecalOrientationVariable());
		Attrs.Add(GetDecalFadeVariable());
		Attrs.Add(SYS_PARAM_PARTICLES_UNIQUE_ID);
		Attrs.Add(SYS_PARAM_PARTICLES_VISIBILITY_TAG);
	}
	return Attrs;
}

const FSlateBrush* UNiagaraDecalRendererProperties::GetStackIcon() const
{
	return FSlateIconFinder::FindIconBrushForClass(UDecalComponent::StaticClass());
}

void UNiagaraDecalRendererProperties::GetRendererTooltipWidgets(const FNiagaraEmitterInstance* InEmitter, TArray<TSharedPtr<SWidget>>& OutWidgets, TSharedPtr<FAssetThumbnailPool> InThumbnailPool) const
{
	OutWidgets.Add(SNew(STextBlock).Text(LOCTEXT("DecalRenderer", "Decal Renderer")));
}

void UNiagaraDecalRendererProperties::GetRendererFeedback(const FVersionedNiagaraEmitter& InEmitter, TArray<FNiagaraRendererFeedback>& OutErrors, TArray<FNiagaraRendererFeedback>& OutWarnings, TArray<FNiagaraRendererFeedback>& OutInfo) const
{
	Super::GetRendererFeedback(InEmitter, OutErrors, OutWarnings, OutInfo);

	OutInfo.Emplace(LOCTEXT("DecalRenderingPreviewSceneInfo", "Decal Rendering does not show in the default preview scene, please modify the Preview Scene Settings to add ground geometry to visualize in preview."));

#if WITH_EDITOR
	// Decals draw through the deferred decal pass, which has no particle vertex factory, so warn if the material samples particle data it cannot provide.
	if (const UMaterialInterface* MaterialInterface = GetMaterial(nullptr))
	{
		if (const UMaterial* BaseMaterial = MaterialInterface->GetMaterial())
		{
			TArray<UMaterialExpression*> Expressions;
			BaseMaterial->GetPartial<FMaterialBuildEngineData>().GetAllExpressionsInMaterialAndFunctionsOfType<UMaterialExpression>(Expressions);

			TArray<FText> UnsupportedNodeNames;
			for (const TPair<const UClass*, FText>& UnsupportedExpression : NiagaraDecalRendererPropertiesLocal::GetUnsupportedDecalMaterialExpressions())
			{
				const bool bIsUsed = Expressions.ContainsByPredicate(
					[&UnsupportedExpression](const UMaterialExpression* Expression)
					{
						return Expression && Expression->IsA(UnsupportedExpression.Key);
					}
				);
				if (bIsUsed)
				{
					UnsupportedNodeNames.Add(UnsupportedExpression.Value);
				}
			}

			if (UnsupportedNodeNames.Num() > 0)
			{
				const FText NodeList = FText::Join(LOCTEXT("DecalNodeListDelimiter", ", "), UnsupportedNodeNames);
				OutWarnings.Emplace(
					FText::Format(LOCTEXT("DecalUnsupportedNodesDesc", "The decal material uses particle-based material nodes ({0}) that the Decal Renderer cannot drive. Decals render through the deferred decal pass, which has no access to Niagara particle data, so these nodes evaluate to their defaults. Use the 'Decal Color' node (driven by the Decal Color binding) and the 'Decal Lifetime Opacity' node (driven by the Decal Fade binding) instead."), NodeList),
					LOCTEXT("DecalUnsupportedNodesSummary", "Decal material uses unsupported particle-based nodes.")
				);
			}
		}
	}
#endif // WITH_EDITOR

	if (MaterialParameters.Parameters.Num() > 0)
	{
		TArray<UMaterialInterface*> Materials;
		GetUsedMaterials(nullptr, Materials);
		MaterialParameters.GetFeedback(Materials, OutWarnings);
	}

	// Without persistent IDs the instance slots follow the GPU particle buffer, which reorders as particles die.
	const FVersionedNiagaraEmitterData* EmitterData = InEmitter.GetEmitterData();
	if (EmitterData && EmitterData->SimTarget == ENiagaraSimTarget::GPUComputeSim && SourceMode == ENiagaraRendererSourceDataMode::Particles && !EmitterData->RequiresPersistentIDs())
	{
		OutWarnings.Emplace(
			LOCTEXT("DecalGPUPersistentIDsDesc", "Decals of a GPU emitter draw in particle buffer order unless the emitter has persistent IDs. Overlapping decals can then change their draw order from frame to frame as particles die. Enable 'Requires Persistent IDs' on the emitter to keep the order stable."),
			LOCTEXT("DecalGPUPersistentIDsSummary", "Overlapping decals of a GPU emitter can flicker without persistent IDs."),
			LOCTEXT("DecalGPUPersistentIDsFix", "Enable Requires Persistent IDs"),
			FNiagaraRendererFeedbackFix::CreateLambda([WeakEmitter = InEmitter.ToWeakPtr()]()
			{
				FVersionedNiagaraEmitter VersionedEmitter = WeakEmitter.ResolveWeakPtr();
				FVersionedNiagaraEmitterData* VersionedEmitterData = VersionedEmitter.GetEmitterData();
				if (VersionedEmitterData == nullptr)
				{
					return;
				}

				VersionedEmitter.Emitter->Modify();
				VersionedEmitterData->bRequiresPersistentIDs = true;

				// The property change recompiles the emitter.
				FProperty* Property = FindFProperty<FProperty>(FVersionedNiagaraEmitterData::StaticStruct(), GET_MEMBER_NAME_CHECKED(FVersionedNiagaraEmitterData, bRequiresPersistentIDs));
				FPropertyChangedEvent PropertyChangedEvent(Property);
				VersionedEmitter.Emitter->PostEditChangeVersionedProperty(PropertyChangedEvent, VersionedEmitter.Version);
			}));
	}
}

TArray<FNiagaraVariable> UNiagaraDecalRendererProperties::GetBoundAttributes() const
{
	TArray<FNiagaraVariable> BoundAttributes = Super::GetBoundAttributes();
	MaterialParameters.AppendBoundAttributes(BoundAttributes);

	if (MaterialParameterBinding.IsSetToDefault() == false)
	{
		BoundAttributes.AddUnique(MaterialParameterBinding.AliasedParameter);
	}

	return BoundAttributes;
}
#endif // WITH_EDITORONLY_DATA

void UNiagaraDecalRendererProperties::UpdateMICs()
{
#if WITH_EDITORONLY_DATA
	UpdateMaterialParametersMIC(MaterialParameters, Material, MICMaterial);
#endif
}

UMaterialInterface* UNiagaraDecalRendererProperties::GetMaterial(const FNiagaraEmitterInstance* InEmitter) const
{
	UMaterialInterface* MaterialInterface = nullptr;
	if (InEmitter != nullptr)
	{
		MaterialInterface = Cast<UMaterialInterface>(InEmitter->FindBinding(MaterialParameterBinding.ResolvedParameter));
	}

#if WITH_EDITORONLY_DATA
	MaterialInterface = MaterialInterface ? MaterialInterface : ToRawPtr(MICMaterial);
#endif

	return MaterialInterface ? MaterialInterface : ToRawPtr(Material);
}

FNiagaraVariable UNiagaraDecalRendererProperties::GetDecalOrientationVariable()
{
	using namespace NiagaraDecalRendererPropertiesLocal;
	static FNiagaraVariable Variable = MakeNiagaraVariableWithValue(FNiagaraTypeDefinition::GetQuatDef(), TEXT("Particles.DecalOrientation"), UNiagaraDecalRendererProperties::GetDefaultOrientation());
	return Variable;
}

FNiagaraVariable UNiagaraDecalRendererProperties::GetDecalSizeVariable()
{
	using namespace NiagaraDecalRendererPropertiesLocal;
	static FNiagaraVariable Variable = MakeNiagaraVariableWithValue(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Particles.DecalSize"), UNiagaraDecalRendererProperties::GetDefaultDecalSize());
	return Variable;
}

FNiagaraVariable UNiagaraDecalRendererProperties::GetDecalFadeVariable()
{
	using namespace NiagaraDecalRendererPropertiesLocal;
	static FNiagaraVariable Variable = MakeNiagaraVariableWithValue(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Particles.DecalFade"), UNiagaraDecalRendererProperties::GetDefaultDecalFade());
	return Variable;
}

FNiagaraVariable UNiagaraDecalRendererProperties::GetDecalVisibleVariable()
{
	using namespace NiagaraDecalRendererPropertiesLocal;
	static FNiagaraVariable Variable = MakeNiagaraVariableWithValue(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Particles.DecalVisible"), UNiagaraDecalRendererProperties::GetDefaultDecalVisible());
	return Variable;
}


#undef LOCTEXT_NAMESPACE
