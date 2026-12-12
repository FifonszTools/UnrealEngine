// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Conversion/CascadeNiagaraUtils.h"

#include "Core/CascadeNiagaraConversionContexts.h"
#include "Conversion/CascadeNiagaraConverterPaths.h"
#include "Conversion/CascadeNiagaraScriptInputs.h"
#include "Engine/StaticMesh.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionDynamicParameter.h"
#include "NiagaraEmitterScalabilitySettings.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraRibbonRendererProperties.h"
#include "NiagaraSettings.h"
#include "NiagaraSpriteRendererProperties.h"
#include "Particles/Parameter/ParticleModuleParameterDynamic.h"
#include "Particles/ParticleModuleRequired.h"
#include "Particles/ParticleSystem.h"
#include "Particles/TypeData/ParticleModuleTypeDataRibbon.h"

namespace CascadeNiagaraUtilsPrivate
{
	enum class EDrawnAttribute : uint8
	{
		SpriteSize,
		SquareSpriteSize,
		MeshScale,
		RibbonWidth,
	};

	UCascadeConvScriptInput* MakeOwnerScaleChannel(const TCHAR* Channel, bool bAbsolute)
	{
		using namespace CascadeConv;

		UCascadeConvScriptContext* ChannelScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_FloatFromVector)));
		ChannelScript->SetParameter(TEXT("Vector"), CreateScriptInputLinkedParameter(TEXT("Engine.Owner.Scale"), ECascadeConvScriptInputType::Vec3));
		ChannelScript->SetParameter(TEXT("Channel"), CreateScriptInputEnum(CascadeConvPaths::Enum_Vector3Channels, Channel));
		UCascadeConvScriptInput* Value = CreateScriptInputDynamic(ChannelScript, ECascadeConvScriptInputType::Float);
		if (!bAbsolute)
		{
			return Value;
		}

		UCascadeConvScriptContext* AbsScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_AbsFloat)));
		AbsScript->SetParameter(TEXT("Float"), Value);
		return CreateScriptInputDynamic(AbsScript, ECascadeConvScriptInputType::Float);
	}

	bool DrawsMeshWithOwnerScale(const UCascadeConvEmitterContext* Emitter)
	{
		// Local-space meshes already draw through the scaled owner transform, as Cascade's do.
		return CascadeConv::Utils::EmulatesCascadeOwnerScale() && !Emitter->GetLocalSpace();
	}

	UCascadeConvScriptInput* MakeMeshScale(const FString& SourceName, bool bOwnerScale)
	{
		using namespace CascadeConv;

		UCascadeConvScriptInput* Scale = CreateScriptInputLinkedParameter(SourceName, ECascadeConvScriptInputType::Vec3);
		if (!bOwnerScale)
		{
			return Scale;
		}
		UCascadeConvScriptContext* MultiplyScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_MultiplyVector)));
		MultiplyScript->SetParameter(TEXT("A"), Scale);
		MultiplyScript->SetParameter(TEXT("B"), CreateScriptInputLinkedParameter(TEXT("Engine.Owner.Scale"), ECascadeConvScriptInputType::Vec3));
		return CreateScriptInputDynamic(MultiplyScript, ECascadeConvScriptInputType::Vec3);
	}

	// Cascade draws sprites at |size x scale| per axis (square alignments take X for both), meshes at size x scale, its
	// axes taken in the emitter's mesh scale axes order, and ribbons at width x scale X.
	UCascadeConvScriptInput* MakeDrawnValue(const UCascadeConvEmitterContext* Emitter, EDrawnAttribute Attribute, const FString& SourceName)
	{
		using namespace CascadeConv;

		switch (Attribute)
		{
		case EDrawnAttribute::SpriteSize:
		case EDrawnAttribute::SquareSpriteSize:
		{
			UCascadeConvScriptContext* ScaleScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_MakeVector2D)));
			ScaleScript->SetParameter(TEXT("X"), MakeOwnerScaleChannel(TEXT("X"), true));
			ScaleScript->SetParameter(TEXT("Y"), MakeOwnerScaleChannel(Attribute == EDrawnAttribute::SquareSpriteSize ? TEXT("X") : TEXT("Y"), true));
			UCascadeConvScriptContext* MultiplyScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_MultiplyVec2)));
			MultiplyScript->SetParameter(TEXT("A"), CreateScriptInputLinkedParameter(SourceName, ECascadeConvScriptInputType::Vec2));
			MultiplyScript->SetParameter(TEXT("B"), CreateScriptInputDynamic(ScaleScript, ECascadeConvScriptInputType::Vec2));
			return CreateScriptInputDynamic(MultiplyScript, ECascadeConvScriptInputType::Vec2);
		}
		case EDrawnAttribute::MeshScale:
		{
			const bool bOwnerScale = DrawsMeshWithOwnerScale(Emitter);
			const FIntVector& Axes = Emitter->GetMeshScaleAxes();
			if (Axes == FIntVector(0, 1, 2))
			{
				return MakeMeshScale(SourceName, bOwnerScale);
			}
			static const TCHAR* const ChannelNames[] = { TEXT("X"), TEXT("Y"), TEXT("Z") };
			UCascadeConvScriptContext* SwizzleScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_MakeVector)));
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				UCascadeConvScriptContext* ChannelScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_FloatFromVector)));
				ChannelScript->SetParameter(TEXT("Vector"), MakeMeshScale(SourceName, bOwnerScale));
				ChannelScript->SetParameter(TEXT("Channel"), CreateScriptInputEnum(CascadeConvPaths::Enum_Vector3Channels, ChannelNames[Axes[Axis]]));
				SwizzleScript->SetParameter(ChannelNames[Axis], CreateScriptInputDynamic(ChannelScript, ECascadeConvScriptInputType::Float));
			}
			return CreateScriptInputDynamic(SwizzleScript, ECascadeConvScriptInputType::Vec3);
		}
		case EDrawnAttribute::RibbonWidth:
		default:
		{
			UCascadeConvScriptContext* MultiplyScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_MultiplyFloat)));
			MultiplyScript->SetParameter(TEXT("A"), CreateScriptInputLinkedParameter(SourceName, ECascadeConvScriptInputType::Float));
			MultiplyScript->SetParameter(TEXT("B"), MakeOwnerScaleChannel(TEXT("X"), false));
			return CreateScriptInputDynamic(MultiplyScript, ECascadeConvScriptInputType::Float);
		}
		}
	}

	// Writes Particles.CascadeDrawn<Source> last in every particle script, so it sees the final value, and binds the renderer to it.
	void BindDrawnAttribute(UCascadeConvEmitterContext* Emitter, UNiagaraRendererProperties* Renderer, FName BindingName, const FNiagaraVariableAttributeBinding& Binding, EDrawnAttribute Attribute, TSet<FName>& WrittenAttributes)
	{
		const FString SourceName = Binding.GetParamMapBindableVariable().GetName().ToString();
		FString SourceAttribute = SourceName;
		if (!SourceAttribute.RemoveFromStart(TEXT("Particles.")))
		{
			return;
		}

		const FString DrawnName = TEXT("Particles.CascadeDrawn") + SourceAttribute;
		bool bAlreadyWritten = false;
		WrittenAttributes.Add(FName(DrawnName), &bAlreadyWritten);
		if (!bAlreadyWritten)
		{
			Emitter->SetParameterAtEnd(DrawnName, MakeDrawnValue(Emitter, Attribute, SourceName), ECascadeConvScriptExecutionCategory::ParticleUpdate);

			// Initialize Particle writes the renderers' default attributes at spawn; others (e.g. one only set in update) can't
			// be read there, and keep their zero default until update, as the drawn attribute then does.
			static const FName InitializedAttributes[] = { FName("Particles.SpriteSize"), FName("Particles.Scale"), FName("Particles.RibbonWidth") };
			const FName SourceFName(SourceName);
			const bool bSetAtSpawn = MakeArrayView(InitializedAttributes).Contains(SourceFName) || Emitter->HasSetParameter(SourceFName, ECascadeConvScriptExecutionCategory::ParticleSpawn);
			if (bSetAtSpawn)
			{
				Emitter->SetParameterAtEnd(DrawnName, MakeDrawnValue(Emitter, Attribute, SourceName), ECascadeConvScriptExecutionCategory::ParticleSpawn);

				// Handlers are found by event name, so one set per name.
				TSet<FName> HandledEvents;
				for (const FCascadeConvEventHandlerAddAction& EventHandler : Emitter->GetEventHandlers())
				{
					bool bAlreadyHandled = false;
					HandledEvents.Add(EventHandler.SourceEventName, &bAlreadyHandled);
					if (!bAlreadyHandled)
					{
						Emitter->SetParameterAtEnd(DrawnName, MakeDrawnValue(Emitter, Attribute, SourceName), EventHandler);
					}
				}
			}
		}
		Emitter->SetRendererBinding(Renderer, BindingName, FName(DrawnName), ENiagaraRendererSourceDataMode::Particles);
	}

	// Cascade's null dynamic parameter buffer is FVector4f(1.0f), which leaves Y and Z at 0.
	const FLinearColor CascadeMissingDynamicParameter(1.0f, 0.0f, 0.0f, 1.0f);
	// Cascade's GPU sprite factory never writes the dynamic parameter, so materials read the zeroed default.
	const FLinearColor CascadeGpuDynamicParameter(0.0f, 0.0f, 0.0f, 0.0f);

	bool HasNonCascadeDynamicParameterDefault(const UNiagaraRendererProperties* Renderer, const FLinearColor& CascadeValue)
	{
		// A mesh renderer's GetUsedMaterials reads the mesh's render data, which a mesh can be missing at conversion time.
		TArray<UMaterialInterface*> Materials;
		if (const UNiagaraMeshRendererProperties* MeshRenderer = Cast<UNiagaraMeshRendererProperties>(Renderer))
		{
			if (MeshRenderer->bOverrideMaterials)
			{
				for (const FNiagaraMeshMaterialOverride& Override : MeshRenderer->OverrideMaterials)
				{
					Materials.Add(Override.ExplicitMat);
				}
			}
			for (const FNiagaraMeshRendererMeshProperties& Mesh : MeshRenderer->Meshes)
			{
				if (const UStaticMesh* StaticMesh = Mesh.Mesh.Get())
				{
					for (const FStaticMaterial& StaticMaterial : StaticMesh->GetStaticMaterials())
					{
						Materials.Add(StaticMaterial.MaterialInterface);
					}
				}
			}
		}
		else
		{
			Renderer->GetUsedMaterials(nullptr, Materials);
		}
		for (UMaterialInterface* Material : Materials)
		{
			const UMaterial* BaseMaterial = Material != nullptr ? Material->GetBaseMaterial() : nullptr;
			if (BaseMaterial == nullptr)
			{
				continue;
			}
			TArray<UMaterialExpressionDynamicParameter*> Expressions;
			BaseMaterial->GetPartial<FMaterialBuildEngineData>().GetAllExpressionsInMaterialAndFunctionsOfType<UMaterialExpressionDynamicParameter>(Expressions);
			for (const UMaterialExpressionDynamicParameter* Expression : Expressions)
			{
				if (Expression->ParameterIndex == 0 && Expression->DefaultValue != CascadeValue)
				{
					return true;
				}
			}
		}
		return false;
	}
}

namespace CascadeConv::Utils
{
	int32 GetQualityLevelSpawnRateScaleReferenceLevel()
	{
		const IConsoleVariable* ReferenceLevelCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("fx.QualityLevelSpawnRateScaleReferenceLevel"));
		return ReferenceLevelCVar != nullptr ? ReferenceLevelCVar->GetInt() : 2;
	}

	int32 AddQualityLevelSpawnCountScale(FNiagaraEmitterScalabilityOverrides& Overrides, float QualityLevelSpawnRateScale)
	{
		// Cascade clamps the authored scale to [0, 1] on load.
		const float Scale = FMath::Clamp(QualityLevelSpawnRateScale, 0.0f, 1.0f);
		if (Scale == 1.0f)
		{
			return 0;
		}

		// Mirrors UParticleEmitter::GetQualityLevelSpawnRateMult: min(1, Scale^(ReferenceLevel - EffectsQuality)); a zero scale disables spawning entirely.
		const int32 ReferenceLevel = GetQualityLevelSpawnRateScaleReferenceLevel();

		int32 NumAdded = 0;
		const int32 NumQualityLevels = GetDefault<UNiagaraSettings>()->QualityLevels.Num();
		for (int32 QualityLevel = 0; QualityLevel < NumQualityLevels; ++QualityLevel)
		{
			const float SpawnCountScale = Scale > 0.0f ? FMath::Min(1.0f, FMath::Pow(Scale, float(ReferenceLevel - QualityLevel))) : 0.0f;
			if (SpawnCountScale >= 1.0f)
			{
				continue;
			}

			FNiagaraEmitterScalabilityOverride& Override = Overrides.Overrides.AddDefaulted_GetRef();
			Override.Platforms = FNiagaraPlatformSet(FNiagaraPlatformSet::CreateQualityLevelMask(QualityLevel));
			Override.bOverrideSpawnCountScale = true;
			Override.bScaleSpawnCount = true;
			Override.SpawnCountScale = SpawnCountScale;
			++NumAdded;
		}
		return NumAdded;
	}

	bool EmulatesCascadeOwnerScale()
	{
		const UCascadeConvSystemContext* Conversion = GetActiveConversion();
		return Conversion == nullptr || Conversion->GetOwnerScaleMode() == ECascadeConvOwnerScaleMode::EmulateCascade;
	}

	void ApplyCascadeOwnerScaleToRenderers(UCascadeConvEmitterContext* Emitter, const UParticleModuleRequired* Required)
	{
		using namespace CascadeNiagaraUtilsPrivate;

		const bool bOwnerScale = EmulatesCascadeOwnerScale();
		const EParticleScreenAlignment Alignment = Required != nullptr ? Required->ScreenAlignment.GetValue() : PSA_Square;
		const bool bSquare = Alignment == PSA_Square || Alignment == PSA_FacingCameraPosition || Alignment == PSA_FacingCameraDistanceBlend;
		TSet<FName> WrittenAttributes;
		for (UNiagaraRendererProperties* Renderer : Emitter->GetAllRenderers())
		{
			if (UNiagaraSpriteRendererProperties* Sprite = Cast<UNiagaraSpriteRendererProperties>(Renderer))
			{
				if (bOwnerScale)
				{
					BindDrawnAttribute(Emitter, Sprite, TEXT("SpriteSizeBinding"), Sprite->SpriteSizeBinding, bSquare ? EDrawnAttribute::SquareSpriteSize : EDrawnAttribute::SpriteSize, WrittenAttributes);
				}
			}
			else if (UNiagaraMeshRendererProperties* Mesh = Cast<UNiagaraMeshRendererProperties>(Renderer))
			{
				if (DrawsMeshWithOwnerScale(Emitter) || Emitter->GetMeshScaleAxes() != FIntVector(0, 1, 2))
				{
					BindDrawnAttribute(Emitter, Mesh, TEXT("ScaleBinding"), Mesh->ScaleBinding, EDrawnAttribute::MeshScale, WrittenAttributes);
				}
			}
			else if (UNiagaraRibbonRendererProperties* Ribbon = Cast<UNiagaraRibbonRendererProperties>(Renderer))
			{
				if (bOwnerScale)
				{
					BindDrawnAttribute(Emitter, Ribbon, TEXT("RibbonWidthBinding"), Ribbon->RibbonWidthBinding, EDrawnAttribute::RibbonWidth, WrittenAttributes);
				}
			}
		}
	}

	void BindCascadeDefaultDynamicParameter(UCascadeConvEmitterContext* Emitter, TConstArrayView<UParticleModule*> Modules, bool bGpuEmitter)
	{
		using namespace CascadeNiagaraUtilsPrivate;

		const FLinearColor& CascadeValue = bGpuEmitter ? CascadeGpuDynamicParameter : CascadeMissingDynamicParameter;
		const bool bHasDynamicParameter = Modules.ContainsByPredicate([](const UParticleModule* Module) { return Module != nullptr && Module->bEnabled && Module->IsA<UParticleModuleParameterDynamic>(); });
		if (bHasDynamicParameter)
		{
			return;
		}

		// Sprite and mesh renderers draw a bound emitter parameter for every particle; ribbons only read particle attributes.
		const TCHAR* const EmitterDefault = TEXT("Emitter.CascadeDynamicMaterialParameter");
		const TCHAR* const ParticleDefault = TEXT("Particles.CascadeDynamicMaterialParameter");
		bool bEmitterDefaultSet = false;
		bool bParticleDefaultSet = false;
		for (UNiagaraRendererProperties* Renderer : Emitter->GetAllRenderers())
		{
			const bool bRibbon = Renderer->IsA<UNiagaraRibbonRendererProperties>();
			if (!(bRibbon || Renderer->IsA<UNiagaraSpriteRendererProperties>() || Renderer->IsA<UNiagaraMeshRendererProperties>()) || !HasNonCascadeDynamicParameterDefault(Renderer, CascadeValue))
			{
				continue;
			}
			bool& bDefaultSet = bRibbon ? bParticleDefaultSet : bEmitterDefaultSet;
			if (!bDefaultSet)
			{
				Emitter->SetParameterDirectly(bRibbon ? ParticleDefault : EmitterDefault, CreateScriptInputVec4(FVector4f(CascadeValue)), bRibbon ? ECascadeConvScriptExecutionCategory::ParticleSpawn : ECascadeConvScriptExecutionCategory::EmitterSpawn);
				bDefaultSet = true;
			}
			Emitter->SetRendererBinding(Renderer, TEXT("DynamicMaterialBinding"), FName(bRibbon ? ParticleDefault : EmitterDefault), ENiagaraRendererSourceDataMode::Particles);
		}
	}

	void MakeParticlesImmortal(UCascadeConvEmitterContext* Emitter, UCascadeConvScriptContext* ParticleStateScript, bool bKillOnDeactivate, bool bGpuEmitter)
	{
		// A billion seconds keeps Age / Lifetime below float precision of zero for any run, without dividing by zero. Cascade's GPU
		// simulation ages them at its minimum time scale of 0.001 a second instead (ParticleGpuSimulation's TimeScale clamp).
		const float ImmortalLifetime = bGpuEmitter ? 1000.0f : 1.0e9f;

		ParticleStateScript->SetParameter(TEXT("Kill Particles When Lifetime Has Elapsed"), CreateScriptInputBool(false));
		ParticleStateScript->SetParameter(TEXT("Let Infinitely Lived Particles Die When Emitter Deactivates"), CreateScriptInputBool(bKillOnDeactivate));

		UCascadeConvScriptContext* InitializeScript = Emitter->FindOrAddModuleScript(
			TEXT("InitializeParticle"),
			FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::Script_InitializeParticle), FCascadeConvScriptVersion(1, 0)),
			ECascadeConvScriptExecutionCategory::ParticleSpawn);
		InitializeScript->SetParameter(TEXT("Lifetime"), CreateScriptInputFloat(ImmortalLifetime));
	}

	bool SharesCascadeTrailLifetimeAndSize(const UParticleModuleTypeDataBase* TypeData)
	{
		const UParticleModuleTypeDataRibbon* Ribbon = Cast<UParticleModuleTypeDataRibbon>(TypeData);
		return Ribbon != nullptr && Ribbon->MaxTrailCount == 1;
	}

	UCascadeConvScriptContext* FindOrAddCascadeTrailShared(UCascadeConvEmitterContext* Emitter)
	{
		const TCHAR* const LifetimeAttribute = TEXT("Emitter.CascadeTrailLifetime");
		if (!Emitter->HasSetParameter(LifetimeAttribute, ECascadeConvScriptExecutionCategory::EmitterSpawn))
		{
			// The module reads both before it first writes them; a trail without a Lifetime module lives 1 second.
			Emitter->SetParameterDirectly(LifetimeAttribute, CreateScriptInputFloat(1.0f), ECascadeConvScriptExecutionCategory::EmitterSpawn);
			Emitter->SetParameterDirectly(TEXT("Emitter.CascadeTrailWidth"), CreateScriptInputFloat(0.0f), ECascadeConvScriptExecutionCategory::EmitterSpawn);
		}
		return Emitter->FindOrAddModuleScript(
			TEXT("CascadeTrailShared"),
			FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::Script_CascadeTrailShared)),
			ECascadeConvScriptExecutionCategory::EmitterUpdate);
	}

	// Cascade's emitter-to-simulation transform drops the component scale.
	UCascadeConvScriptInput* TransformLocalToSimulation(UCascadeConvScriptInput* Input)
	{
		UCascadeConvScriptContext* TransformScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_TransformVector)));
		TransformScript->SetParameter(TEXT("Vector"), Input);
		TransformScript->SetParameter(TEXT("Source Space"), CreateScriptInputEnum(CascadeConvPaths::Enum_CoordinateSpace, TEXT("Local")));
		TransformScript->SetParameter(TEXT("Destination Space"), CreateScriptInputEnum(CascadeConvPaths::Enum_CoordinateSpace, TEXT("Simulation")));
		if (EmulatesCascadeOwnerScale())
		{
			TransformScript->SetParameter(TEXT("Apply Scale"), CreateScriptInputBool(false));
		}
		return CreateScriptInputDynamic(TransformScript, ECascadeConvScriptInputType::Vec3);
	}

	UCascadeConvScriptInput* TransformSimulationToLocal(UCascadeConvScriptInput* Input)
	{
		UCascadeConvScriptContext* TransformScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_TransformVector)));
		TransformScript->SetParameter(TEXT("Vector"), Input);
		TransformScript->SetParameter(TEXT("Source Space"), CreateScriptInputEnum(CascadeConvPaths::Enum_CoordinateSpace, TEXT("Simulation")));
		TransformScript->SetParameter(TEXT("Destination Space"), CreateScriptInputEnum(CascadeConvPaths::Enum_CoordinateSpace, TEXT("Local")));
		if (EmulatesCascadeOwnerScale())
		{
			TransformScript->SetParameter(TEXT("Apply Scale"), CreateScriptInputBool(false));
		}
		return CreateScriptInputDynamic(TransformScript, ECascadeConvScriptInputType::Vec3);
	}

	bool HasRandomSystemDelay(const UParticleSystem* System)
	{
		return System != nullptr && System->bUseDelayRange && System->Delay != System->DelayLow;
	}

	bool HasEmitterRotation(const UParticleModuleRequired* Required)
	{
		return Required != nullptr && !Required->EmitterRotation.IsZero();
	}

	UCascadeConvScriptInput* RotateByEmitterRotation(UCascadeConvScriptInput* Input, const UParticleModuleRequired* Required)
	{
		// Explicit null check works around a PVS V595 false positive
		if (Required == nullptr || !HasEmitterRotation(Required))
		{
			return Input;
		}

		// Axis-angle from FQuat avoids any Euler convention mismatch between FRotator and Niagara.
		FVector Axis;
		double Angle;
		FQuat(Required->EmitterRotation).ToAxisAndAngle(Axis, Angle);

		UCascadeConvScriptContext* QuatScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_MakeQuaternion)));
		QuatScript->SetParameter(TEXT("Quaternion From"), CreateScriptInputInt(CascadeConvPaths::MakeQuaternionFromAxisAngle));
		QuatScript->SetParameter(TEXT("Angle Type"), CreateScriptInputEnum(CascadeConvPaths::Enum_AngleInput, TEXT("Radians")));
		QuatScript->SetParameter(TEXT("Axis"), CreateScriptInputVector(Axis));
		QuatScript->SetParameter(TEXT("Angle"), CreateScriptInputFloat(float(Angle)));

		UCascadeConvScriptContext* RotateScript = CreateScriptContext(FCascadeConvCreateScriptContextArgs(CreateAssetData(CascadeConvPaths::DI_RotateVectorByQuaternion)));
		RotateScript->SetParameter(TEXT("Vector To Rotate"), Input);
		RotateScript->SetParameter(TEXT("Quaternion"), CreateScriptInputDynamic(QuatScript, ECascadeConvScriptInputType::Quaternion));
		return CreateScriptInputDynamic(RotateScript, ECascadeConvScriptInputType::Vec3);
	}
}
