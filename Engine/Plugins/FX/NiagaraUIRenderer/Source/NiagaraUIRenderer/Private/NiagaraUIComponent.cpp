// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraUIComponent.h"
#include "NiagaraUIRendererProperties.h"

#include "NiagaraDataSet.h"
#include "NiagaraSystemInstanceController.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraEmitterInstance.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraUIComponent)

UNiagaraUIComponent::UNiagaraUIComponent()
{
	SetAllowScalability(false);
	SetForceSolo(true);
	SetAgeUpdateMode(ENiagaraAgeUpdateMode::TickDeltaTime);
	SetCanRenderWhileSeeking(true);
	SetMaxSimTime(0.0f);
	SetAutoDestroy(false);
	SetAutoActivate(false);
	PrimaryComponentTick.bStartWithTickEnabled = false;
}

FPrimitiveSceneProxy* UNiagaraUIComponent::CreateSceneProxy()
{
	return nullptr;
}

const FNiagaraUIRenderData* UNiagaraUIComponent::GetRenderData() const
{
	return RenderData.Get();
}

void UNiagaraUIComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	CreateRenderData();
}

void UNiagaraUIComponent::CreateRenderData()
{
	FNiagaraSystemInstanceControllerPtr Controller = GetSystemInstanceController();
	FNiagaraSystemInstance* Instance = Controller && Controller->IsValid() ? Controller->GetSystemInstance_Unsafe() : nullptr;
	if (!Instance)
	{
		RenderData.Reset();
		return;
	}

	TUniquePtr<FNiagaraUIRenderData> NewRenderData(new FNiagaraUIRenderData());
	for (const FNiagaraEmitterInstanceRef& EmitterRef : Instance->GetEmitters())
	{
		FNiagaraEmitterInstance& EmitterInstance = *EmitterRef;

		EmitterInstance.ForEachEnabledRenderer(
			[&](const UNiagaraRendererProperties* Props)
			{
				const UNiagaraUIRendererProperties* UIProperties = Cast<const UNiagaraUIRendererProperties>(Props);
				FNiagaraUIRendererRenderData* RendererRenderData = UIProperties ? UIProperties->CreateRenderData(EmitterInstance) : nullptr;
				if (RendererRenderData)
				{
					check(RendererRenderData->WeakProperties.Get() != nullptr);

					NewRenderData->RendererRenderDatas.Emplace(RendererRenderData);
				}
			}
		);
	}

	if (NewRenderData->RendererRenderDatas.Num() > 0)
	{
		NewRenderData->RendererRenderDatas.StableSort([](const TUniquePtr<FNiagaraUIRendererRenderData>& DataA, const TUniquePtr<FNiagaraUIRendererRenderData>& DataB) { return DataA->SortOrder < DataB->SortOrder; });
	}

	Swap(RenderData, NewRenderData);
}
