// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CascadeToNiagaraConverterV2.h"

#include "CascadeNiagaraConverterV2Module.h"
#include "Converters/FFXConverterRegistry.h"
#include "Conversion/CascadeNiagaraConverterPaths.h"
#include "Conversion/CascadeNiagaraDistributions.h"
#include "Conversion/CascadeNiagaraUtils.h"
#include "Converters/IFXConverters.h"
#include "Core/CascadeNiagaraConversionContexts.h"
#include "Core/CascadeConvMaterialConversion.h"
#include "Stateless/CascadeConvStatelessEmitterBuilder.h"
#include "Tools/CascadeConvConversionReport.h"
#include "Tools/CascadeConvLWEClassifier.h"

#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/Parse.h"
#include "ScopedTransactionProvider.h"
#include "ScopedTransaction.h"
#include "UObject/UObjectGlobals.h"

#include "NiagaraSystem.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraRibbonRendererProperties.h"
#include "NiagaraSpriteRendererProperties.h"
#include "NiagaraSystemFactoryNew.h"
#include "Stateless/NiagaraStatelessEmitter.h"

#include "Materials/MaterialInterface.h"
#include "Particles/Location/ParticleModuleLocationEmitter.h"
#include "Particles/ParticleEmitter.h"
#include "Particles/ParticleLODLevel.h"
#include "Particles/ParticleModule.h"
#include "Particles/ParticleModuleRequired.h"
#include "Particles/ParticleSystem.h"
#include "Particles/Spawn/ParticleModuleSpawn.h"
#include "Particles/TypeData/ParticleModuleTypeDataBase.h"
#include "Particles/TypeData/ParticleModuleTypeDataGpu.h"

namespace CascadeToNiagaraConverterV2Private
{
	void WarnIfRendererHasNoMaterial(const UNiagaraRendererProperties* Renderer, const UMaterialInterface* CascadeMaterial, const TFunction<void(const FString&, ENiagaraMessageSeverity)>& Log)
	{
		bool bHasMaterial = true;
		if (const UNiagaraSpriteRendererProperties* Sprite = Cast<UNiagaraSpriteRendererProperties>(Renderer))
		{
			bHasMaterial = Sprite->Material != nullptr || Sprite->MaterialUserParamBinding.Parameter.IsValid();
		}
		else if (const UNiagaraRibbonRendererProperties* Ribbon = Cast<UNiagaraRibbonRendererProperties>(Renderer))
		{
			bHasMaterial = Ribbon->Material != nullptr || Ribbon->MaterialUserParamBinding.Parameter.IsValid();
		}
		if (!bHasMaterial)
		{
			const FString Message = CascadeMaterial != nullptr ? FString::Printf(TEXT("Renderer has no material, but the Cascade emitter draws %s."), *CascadeMaterial->GetPathName()) : FString(TEXT("Renderer has no material: the Cascade emitter's material is unset or did not load."));
			Log(Message, ENiagaraMessageSeverity::Warning);
		}
	}
}

namespace
{
	// Cascade emitters at this render mode and above do not render sprites (lights/none); skip renderer conversion.
	constexpr int32 EmitterRenderModeLight = 3;

	// True when another emitter's Location Emitter reads CascadeEmitter's particles. Cascade takes the first emitter with
	// the module's name, and only stateful emitters' particles can be read, so such a source can't go Lightweight.
	bool IsLocationEmitterSource(const UParticleEmitter* CascadeEmitter)
	{
		const UParticleSystem* System = CascadeEmitter->GetTypedOuter<UParticleSystem>();
		if (System == nullptr || CascadeEmitter->EmitterName.IsNone())
		{
			return false;
		}
		const TObjectPtr<UParticleEmitter>* FirstWithName = System->Emitters.FindByPredicate([CascadeEmitter](const UParticleEmitter* Emitter) { return Emitter != nullptr && Emitter->EmitterName == CascadeEmitter->EmitterName; });
		if (FirstWithName == nullptr || FirstWithName->Get() != CascadeEmitter)
		{
			return false;
		}
		for (UParticleEmitter* Emitter : System->Emitters)
		{
			const UParticleLODLevel* Lod = Emitter != nullptr && Emitter != CascadeEmitter ? Emitter->GetLODLevel(0) : nullptr;
			if (Lod == nullptr)
			{
				continue;
			}
			for (const UParticleModule* Module : Lod->Modules)
			{
				const UParticleModuleLocationEmitter* LocationEmitter = Cast<UParticleModuleLocationEmitter>(Module);
				if (LocationEmitter != nullptr && LocationEmitter->bEnabled && LocationEmitter->EmitterName == CascadeEmitter->EmitterName)
				{
					return true;
				}
			}
		}
		return false;
	}

	void ConvertEmitter(UParticleEmitter* CascadeEmitter, UCascadeConvSystemContext* SystemCtx, const FFXConverterRegistry& Registry, FCascadeConvConversionReport* OutReport, const FCascadeConvOptions& Options, int32 EmitterIndex)
	{
		// Check LOD 0 before adding the emitter, so a Cascade emitter with no LOD 0 doesn't leave an empty,
		// unconfigured emitter in the converted Niagara system.
		UParticleLODLevel* Lod = CascadeEmitter->GetLODLevel(0);
		if (Lod == nullptr)
		{
			return;
		}

		// Lightweight (stateless) routing decision. An eligible emitter is built directly as a stateless emitter and does
		// not go through the stateful stack below; ineligible emitters fall back to the stateful path. Stateless emitters
		// are always local space, so a world-space Cascade emitter falls back to the stateful stack unless the user opted
		// in to world-space Lightweight conversion.
		bool bLightweightBlockedByWorldSpace = false;
		if (Options.bConvertToLightweightEmitters && CascadeConvLWE::ClassifyEmitter(CascadeEmitter).Verdict == CascadeConvLWE::EVerdict::Eligible && !IsLocationEmitterSource(CascadeEmitter))
		{
			const bool bWorldSpace = Lod->RequiredModule == nullptr || !Lod->RequiredModule->bUseLocalSpace;
			if (!bWorldSpace || Options.bConvertWorldSpaceToLightweight)
			{
				TArray<FCascadeConvMessage> LWEMessages;
				auto Log = [&LWEMessages](const FString& Message, ENiagaraMessageSeverity Severity) { LWEMessages.Add(FCascadeConvMessage(Message, Severity, false)); };

				UNiagaraStatelessEmitter* StatelessEmitter = SystemCtx->AddStatelessEmitter(CascadeEmitter->GetEmitterName().ToString(), Lod->bEnabled, CascadeEmitter);
				if (StatelessEmitter != nullptr)
				{
					Log(TEXT("Converted as a Lightweight (Stateless) emitter."), ENiagaraMessageSeverity::Info);
					CascadeConvStateless::BuildStatelessEmitter(StatelessEmitter, CascadeEmitter, Lod, EmitterIndex, Log);
				}
				else
				{
					Log(TEXT("Failed to add a stateless emitter to the system; skipping this emitter."), ENiagaraMessageSeverity::Error);
				}

				if (OutReport != nullptr)
				{
					FCascadeConvEmitterReport& EmitterReport = OutReport->Emitters.AddDefaulted_GetRef();
					EmitterReport.EmitterName = CascadeEmitter->GetEmitterName().ToString();
					EmitterReport.bCascadeLocalSpace = !bWorldSpace;
					EmitterReport.bNiagaraLocalSpace = true;
					EmitterReport.Messages = MoveTemp(LWEMessages);
				}
				return;
			}

			bLightweightBlockedByWorldSpace = true;
		}

		UCascadeConvEmitterContext* EmitterCtx = SystemCtx->AddEmptyEmitter(CascadeEmitter->GetEmitterName().ToString(), CascadeEmitter);
		EmitterCtx->SetSortOrderHint(EmitterIndex);

		if (bLightweightBlockedByWorldSpace)
		{
			EmitterCtx->Log(TEXT("Lightweight-eligible, but the emitter is world space; converted to the stateful stack. Enable \"Also convert world-space emitters\" to force a Lightweight conversion."), ENiagaraMessageSeverity::Info);
		}

		// -SoloEmitter=<substr> (debug/isolation): convert only emitters whose name contains the substring; disable the rest.
		FString SoloEmitter;
		if (FParse::Value(FCommandLine::Get(), TEXT("SoloEmitter="), SoloEmitter) && !SoloEmitter.IsEmpty()
			&& !CascadeEmitter->GetEmitterName().ToString().Contains(SoloEmitter))
		{
			EmitterCtx->SetEnabled(false);
			return;
		}

		EmitterCtx->SetEnabled(Lod->bEnabled);

		UParticleModuleTypeDataBase* TypeData = Lod->TypeDataModule;
		UParticleModuleRequired* Required = Lod->RequiredModule;
		if (Required == nullptr)
		{
			EmitterCtx->Log(TEXT("Cascade emitter LOD has no Required module; skipping."), ENiagaraMessageSeverity::Error);
			return;
		}

		// Emitter properties.
		if (IFXEmitterPropertiesConverter* PropsConverter = Registry.GetEmitterPropertiesConverter())
		{
			PropsConverter->Convert(CascadeEmitter, Required, EmitterCtx);
		}

		// Renderer (skip for light/none render modes).
		if (static_cast<int32>(CascadeEmitter->EmitterRenderMode.GetValue()) < EmitterRenderModeLight)
		{
			UClass* TypeDataClass = TypeData ? TypeData->GetClass() : nullptr;
			if (IFXRendererConverter* RendererConverter = Registry.FindRendererConverter(TypeDataClass))
			{
				RendererConverter->Convert(TypeData, Required, EmitterCtx);
			}
			else
			{
				const FString TypeDataName = TypeData ? TypeData->GetName() : TEXT("None (Sprite)");
				EmitterCtx->Log(FString::Printf(TEXT("Skipped converting typedata \"%s\": no renderer converter (AnimTrail/Beam not yet supported)."), *TypeDataName), ENiagaraMessageSeverity::Warning);
			}
		}
		else
		{
			EmitterCtx->Log(TEXT("Emitter render mode set to lights or none, skipping renderer conversion."), ENiagaraMessageSeverity::Info);
		}

		// Modules (LOD modules plus the spawn module).
		TArray<UParticleModule*> Modules = Lod->Modules;
		if (Lod->SpawnModule != nullptr)
		{
			Modules.Add(Lod->SpawnModule);
		}

		// Log the emitter's type-data + module set (useful when diagnosing conversions).
		UE_LOGF(LogFXConverterV2, Display, "[EmitterDbg] '%ls' typedata=%ls screenAlign=%d", *CascadeEmitter->GetEmitterName().ToString(), TypeData ? *TypeData->GetClass()->GetName() : TEXT("Sprite"), Required ? (int32)Required->ScreenAlignment.GetValue() : -1);
		for (UParticleModule* DbgMod : Modules)
		{
			if (DbgMod != nullptr && DbgMod->bEnabled)
			{
				UE_LOGF(LogFXConverterV2, Display, "[EmitterDbg]   module: %ls", *DbgMod->GetClass()->GetName());
			}
		}

		for (int32 ModuleIndex = 0; ModuleIndex < Modules.Num(); ++ModuleIndex)
		{
			UParticleModule* Module = Modules[ModuleIndex];
			if (Module == nullptr || !Module->bEnabled)
			{
				continue;
			}

			IFXModuleConverter* ModuleConverter = Registry.FindModuleConverter(Module->GetClass());
			if (ModuleConverter == nullptr)
			{
				EmitterCtx->Log(FString::Printf(TEXT("Skipped converting module \"%s\": no converter script for module."), *Module->GetClass()->GetName()), ENiagaraMessageSeverity::Warning);
				continue;
			}

			FFXModuleConverterArgs Args;
			Args.CascadeModule = Module;
			Args.RequiredModule = Required;
			Args.TypeDataModule = TypeData;
			Args.AllModules = Modules;
			Args.ModuleIndex = ModuleIndex;
			Args.EmitterContext = EmitterCtx;

			ModuleConverter->Convert(Args);
		}
		CascadeConv::Utils::ApplyCascadeOwnerScaleToRenderers(EmitterCtx, Required);
		CascadeConv::Utils::BindCascadeDefaultDynamicParameter(EmitterCtx, Modules, TypeData != nullptr && TypeData->IsA<UParticleModuleTypeDataGpu>());
		SystemCtx->LogRandomParameterUsage(*EmitterCtx);
		SystemCtx->ApplyEmitterTimeCurve(*EmitterCtx);

		if (OutReport != nullptr)
		{
			FCascadeConvEmitterReport& EmitterReport = OutReport->Emitters.AddDefaulted_GetRef();
			EmitterReport.EmitterName = CascadeEmitter->GetEmitterName().ToString();
			EmitterReport.bCascadeLocalSpace = Required != nullptr && Required->bUseLocalSpace;
			EmitterReport.bNiagaraLocalSpace = EmitterCtx->GetLocalSpace();
			EmitterReport.Messages = EmitterCtx->GetEmitterMessages();
		}
	}
}

UNiagaraSystem* FCascadeToNiagaraConverterV2::ConvertSystem(UParticleSystem* CascadeSystem, const FString& AssetSuffix, FCascadeConvConversionReport* OutReport, const FCascadeConvOptions& Options)
{
	if (CascadeSystem == nullptr)
	{
		return nullptr;
	}

#if WITH_EDITOR
	// Suppress undo/redo for generated output; shared-material edits restore recording below.
	// This avoids filling the history with all the converter operations, and can save several seconds of time in the converter
	IScopedTransactionProvider* PreviousTransactionProvider = GetScopedTransactionProvider();
	SetScopedTransactionProvider(nullptr);
	ON_SCOPE_EXIT{ SetScopedTransactionProvider(PreviousTransactionProvider); };
#endif

	if (OutReport != nullptr)
	{
		OutReport->SourceAssetPath = CascadeSystem->GetPathName();
	}

	IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();

	const FString LongPackagePath = FPackageName::GetLongPackagePath(CascadeSystem->GetPathName());
	const FString DesiredName = CascadeSystem->GetName() + AssetSuffix;

	FString OutPackageName;
	FString OutAssetName;
	AssetTools.CreateUniqueAssetName(LongPackagePath / DesiredName, FString(), OutPackageName, OutAssetName);

	UNiagaraSystemFactoryNew* Factory = NewObject<UNiagaraSystemFactoryNew>();
	UNiagaraSystem* NewSystem = Cast<UNiagaraSystem>(AssetTools.CreateAsset(OutAssetName, FPackageName::GetLongPackagePath(OutPackageName), UNiagaraSystem::StaticClass(), Factory));
	if (NewSystem == nullptr)
	{
		UE_LOGF(LogFXConverterV2, Error, "Failed to create Niagara system asset for \"%ls\".", *CascadeSystem->GetPathName());
		return nullptr;
	}

	UCascadeConvSystemContext* SystemCtx = CascadeConv::CreateSystemConversionContext(NewSystem);
	SystemCtx->SetRandomParameterMode(Options.RandomParameterMode);
	SystemCtx->SetOwnerScaleMode(Options.OwnerScaleMode);

	// Cascade emitters advance by the full frame delta on their first tick.
	NewSystem->SetUseFullDeltaTimeOnSpawn(true);

	// Cascade ticks its warmup in fixed steps until the elapsed time reaches it; Niagara rounds its warmup down to whole ticks.
	const float WarmupTime = CascadeSystem->WarmupTime;
	if (WarmupTime > 0.0f)
	{
		const float TickDelta = CascadeSystem->WarmupTickRate > 0.0f ? FMath::Min(CascadeSystem->WarmupTickRate, WarmupTime) : 0.032f;
		int32 NumTicks = 0;
		for (float Elapsed = 0.0f; Elapsed < WarmupTime; Elapsed += TickDelta)
		{
			++NumTicks;
		}
		SystemCtx->SetWarmupTickDelta(TickDelta);
		SystemCtx->SetWarmupTime(TickDelta * (float(NumTicks) + 0.001f));
	}

	// The component draws one ranged delay per activation for all its emitters, so the draw cannot live in each emitter.
	if (CascadeConv::Utils::HasRandomSystemDelay(CascadeSystem))
	{
		SystemCtx->SetSystemSpawnParameter(CascadeConvPaths::Attr_CascadeSystemDelay, CascadeConv::CreateScriptInputRandomRangeFloat(CascadeSystem->DelayLow, CascadeSystem->Delay));
	}

	// Both are relative to the component, so the box carries over as is.
	if (CascadeSystem->bUseFixedRelativeBoundingBox)
	{
		NewSystem->bFixedBounds = true;
		NewSystem->SetFixedBounds(CascadeSystem->FixedRelativeBoundingBox);
	}

	const FFXConverterRegistry& Registry = FFXConverterRegistry::Get();

	int32 NumEmitters = 0;
	for (const UParticleEmitter* CascadeEmitter : CascadeSystem->Emitters)
	{
		NumEmitters += (CascadeEmitter != nullptr) ? 1 : 0;
	}

	// Per-emitter progress; nests under the per-asset frame when driven from the content-browser action, and is a
	// harmless no-op in headless/commandlet runs.
	// +1 frame for the Finalize step so it gets its own progress rather than appearing to be part of the last emitter.
	FScopedSlowTask EmitterTask(static_cast<float>(NumEmitters + 1), FText::Format(NSLOCTEXT("CascadeConvV2", "ConvertingEmittersFmt", "Converting \"{0}\"..."), FText::FromString(CascadeSystem->GetName())));
	EmitterTask.MakeDialog();

	// Make this the active conversion so distribution helpers can register User.* parameters (parameter distributions).
	CascadeConv::FScopedActiveConversion ActiveConversion(SystemCtx);

	bool bKillEmittersOnDeactivate = false;
	bool bCompleteEmittersOnDeactivate = false;
	TMap<FName, int32> ReportIndexByHandleName;
	TMap<FName, const UMaterialInterface*> CascadeMaterialByHandleName;
	// Iterate by array index so the SortOrderHint reflects the raw Cascade emitter position (draw order); a skipped or
	// null emitter then leaves a harmless gap rather than shifting every later emitter's hint.
	for (int32 EmitterIndex = 0; EmitterIndex < CascadeSystem->Emitters.Num(); ++EmitterIndex)
	{
		UParticleEmitter* CascadeEmitter = CascadeSystem->Emitters[EmitterIndex];
		if (CascadeEmitter == nullptr)
		{
			continue;
		}

		EmitterTask.EnterProgressFrame(1.0f, FText::Format(NSLOCTEXT("CascadeConvV2", "ConvertingEmitterFmt", "Converting emitter \"{0}\"..."), FText::FromName(CascadeEmitter->GetEmitterName())));
		const int32 PreviousHandleCount = NewSystem->GetEmitterHandles().Num();
		const int32 PreviousReportCount = OutReport != nullptr ? OutReport->Emitters.Num() : 0;
		ConvertEmitter(CascadeEmitter, SystemCtx, Registry, OutReport, Options, EmitterIndex);
		if (OutReport != nullptr && NewSystem->GetEmitterHandles().Num() == PreviousHandleCount + 1 && OutReport->Emitters.Num() == PreviousReportCount + 1)
		{
			ReportIndexByHandleName.Add(NewSystem->GetEmitterHandles().Last().GetName(), PreviousReportCount);
		}

		UParticleLODLevel* Lod = CascadeEmitter->GetLODLevel(0);
		if (NewSystem->GetEmitterHandles().Num() == PreviousHandleCount + 1 && Lod && Lod->RequiredModule)
		{
			CascadeMaterialByHandleName.Add(NewSystem->GetEmitterHandles().Last().GetName(), Lod->RequiredModule->Material);
		}
		if (Lod && Lod->RequiredModule)
		{
			bKillEmittersOnDeactivate |= Lod->RequiredModule->bKillOnDeactivate;
			bCompleteEmittersOnDeactivate |= !Lod->RequiredModule->bKillOnDeactivate;
		}
	}

	// Cascade bKillOnDeactivate -> Niagara System State "Inactive Response" (Kill vs the default Complete). Niagara has one
	// system-wide reaction, so if emitters disagree (some kill, some complete) we pick Kill and warn on the system stack.
	if (bKillEmittersOnDeactivate)
	{
		SystemCtx->SetKillOnDeactivate(true, /*bMixed*/ bCompleteEmittersOnDeactivate);
	}

	TArray<CascadeConvMaterials::FRendererInput> MaterialRenderers;
	auto GetReportIndex = [&ReportIndexByHandleName](FName HandleName)
	{
		const int32* Index = ReportIndexByHandleName.Find(HandleName);
		return Index != nullptr ? *Index : INDEX_NONE;
	};
	auto MakeMaterialLog = [OutReport, SystemCtx](const FString& EmitterName, UCascadeConvEmitterContext* EmitterCtx, const UNiagaraStatelessEmitter* StatelessEmitter, int32 ReportIndex)
	{
		return [OutReport, SystemCtx, EmitterName, EmitterCtx, StatelessEmitter, ReportIndex](const FString& Message, ENiagaraMessageSeverity Severity)
		{
			if (Severity == ENiagaraMessageSeverity::Error)
			{
				UE_LOGF(LogFXConverterV2, Error, "Material in emitter '%ls': %ls", *EmitterName, *Message);
			}
			else
			{
				UE_LOGF(LogFXConverterV2, Warning, "Material in emitter '%ls': %ls", *EmitterName, *Message);
			}
			if (EmitterCtx != nullptr)
			{
				EmitterCtx->Log(Message, Severity);
			}
			else if (StatelessEmitter != nullptr)
			{
				SystemCtx->LogStatelessEmitterMessage(StatelessEmitter, EmitterName, Message, Severity);
			}
			if (OutReport != nullptr && OutReport->Emitters.IsValidIndex(ReportIndex))
			{
				OutReport->Emitters[ReportIndex].Messages.Add(FCascadeConvMessage(Message, Severity, false));
			}
		};
	};
	for (const TPair<FName, TObjectPtr<UCascadeConvEmitterContext>>& Pair : SystemCtx->GetEmitterContexts())
	{
		if (!Pair.Value->GetEnabled())
		{
			continue;
		}
		for (UNiagaraRendererProperties* Renderer : Pair.Value->GetAllRenderers())
		{
			MaterialRenderers.Add({ Renderer, MakeMaterialLog(Pair.Key.ToString(), Pair.Value, nullptr, GetReportIndex(Pair.Key)) });
			CascadeToNiagaraConverterV2Private::WarnIfRendererHasNoMaterial(Renderer, CascadeMaterialByHandleName.FindRef(Pair.Key), MaterialRenderers.Last().Log);
		}
	}
	for (const FNiagaraEmitterHandle& Handle : NewSystem->GetEmitterHandles())
	{
		if (!Handle.GetIsEnabled())
		{
			continue;
		}
		if (const UNiagaraStatelessEmitter* Stateless = Handle.GetStatelessEmitter())
		{
			for (UNiagaraRendererProperties* Renderer : Stateless->GetRenderers())
			{
				MaterialRenderers.Add({ Renderer, MakeMaterialLog(Handle.GetName().ToString(), nullptr, Stateless, GetReportIndex(Handle.GetName())) });
				CascadeToNiagaraConverterV2Private::WarnIfRendererHasNoMaterial(Renderer, CascadeMaterialByHandleName.FindRef(Handle.GetName()), MaterialRenderers.Last().Log);
			}
		}
	}
	CascadeConvMaterials::FResult MaterialResult;
	{
		const bool bUpdateExisting = Options.MaterialUsagePolicy == ECascadeConvMaterialUsagePolicy::UpdateExisting;
		if (bUpdateExisting)
		{
			SetScopedTransactionProvider(PreviousTransactionProvider);
		}
		ON_SCOPE_EXIT { SetScopedTransactionProvider(nullptr); };
		const FScopedTransaction MaterialTransaction(NSLOCTEXT("CascadeConvV2", "UpdateMaterialUsage", "Update Niagara material usage"), bUpdateExisting);
		MaterialResult = CascadeConvMaterials::Resolve(MaterialRenderers, Options.MaterialUsagePolicy, FPackageName::GetLongPackagePath(OutPackageName));
	}
	if (OutReport != nullptr)
	{
		OutReport->ModifiedMaterialPackages = MaterialResult.ModifiedMaterialPackages;
		OutReport->MaterialChanges = MaterialResult.MaterialChanges;
	}

	EmitterTask.EnterProgressFrame(1.0f, NSLOCTEXT("CascadeConvV2", "FinalizingSystem", "Finalizing (building stacks, compiling)..."));
	SystemCtx->Finalize();
	SystemCtx->Cleanup();

	if (OutReport != nullptr)
	{
		OutReport->ConvertedAssetPath = NewSystem->GetPathName();
		OutReport->bSuccess = MaterialResult.bSuccess;
	}

	// Force a GC so dangling Niagara view models are released.
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	UE_LOGF(LogFXConverterV2, Log, "Converted Cascade system \"%ls\" -> \"%ls\".", *CascadeSystem->GetName(), *NewSystem->GetPathName());
	return NewSystem;
}
