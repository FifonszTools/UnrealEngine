// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraDynamicMaterialParameterUtils.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionDynamicParameter.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraEmitter.h"
#include "Algo/Count.h"
#include "NiagaraEmitterEditorData.h"
#include "NiagaraStackEditorData.h"

#define LOCTEXT_NAMESPACE "NiagaraDynamicMaterialParameterUtils"

NiagaraDynamicMaterialParameterUtils::FRendererMaterials NiagaraDynamicMaterialParameterUtils::GetMaterialsFromRenderers(TArrayView<UNiagaraRendererProperties* const> Renderers, const FNiagaraEmitterInstance* EmitterInstance)
{
	FRendererMaterials Result;
	for (int32 RendererIndex = 0; RendererIndex < Renderers.Num(); ++RendererIndex)
	{
		UNiagaraRendererProperties* RenderProperties = Renderers[RendererIndex];
		if (RenderProperties == nullptr || !RenderProperties->GetIsEnabled())
		{
			continue;
		}

		TArray<UMaterialInterface*> UsedMaterialInterfaces;
		RenderProperties->GetUsedMaterials(EmitterInstance, UsedMaterialInterfaces);
		for (UMaterialInterface* UsedMaterialInterface : UsedMaterialInterfaces)
		{
			if (UsedMaterialInterface != nullptr)
			{
				UMaterial* UsedMaterial = UsedMaterialInterface->GetBaseMaterial();
				if (UsedMaterial != nullptr)
				{
					Result.BaseMaterials.AddUnique(UsedMaterial);
					Result.Sources.Add({RenderProperties, RendererIndex, UsedMaterialInterface, UsedMaterial});
					break;
				}
			}
		}
	}
	return Result;
}

TArray<FString> NiagaraDynamicMaterialParameterUtils::GetMaterialSourceLabels(TConstArrayView<FMaterialSource> Sources)
{
	TArray<FString> RendererLabels;
	for (const FMaterialSource& Source : Sources)
	{
		FText RendererLabel = Source.Renderer->GetWidgetDisplayName();
		if (const FVersionedNiagaraEmitterData* EmitterData = Source.Renderer->GetEmitterData())
		{
			if (const UNiagaraEmitterEditorData* EditorData = Cast<UNiagaraEmitterEditorData>(EmitterData->GetEditorData()))
			{
				const FString RendererKey = FString::Printf(TEXT("Renderer-%s"), *Source.Renderer->GetName());
				if (const FText* CustomName = EditorData->GetStackEditorData().GetStackEntryDisplayName(RendererKey))
				{
					RendererLabel = *CustomName;
				}
			}
		}
		RendererLabels.Add(RendererLabel.ToString());
	}

	auto GetMaterialLabel = [&Sources](const UMaterialInterface* Material)
	{
		const FString Name = Material->GetName();
		for (const FMaterialSource& Source : Sources)
		{
			if ((Source.MaterialInterface != Material && Source.MaterialInterface->GetName() == Name)
				|| (Source.BaseMaterial != Material && Source.BaseMaterial->GetName() == Name))
			{
				return Material->GetPathName();
			}
		}
		return Name;
	};

	TArray<FString> Labels;
	for (int32 SourceIndex = 0; SourceIndex < Sources.Num(); ++SourceIndex)
	{
		const FMaterialSource& Source = Sources[SourceIndex];
		FString RendererLabel = RendererLabels[SourceIndex];
		if (Algo::Count(RendererLabels, RendererLabel) > 1)
		{
			RendererLabel = FText::FormatOrdered(LOCTEXT("RendererPosition", "{0} (renderer {1})"), FText::FromString(RendererLabel), FText::AsNumber(Source.RendererIndex + 1)).ToString();
		}
		FString MaterialLabel = GetMaterialLabel(Source.MaterialInterface);
		if (Source.MaterialInterface != Source.BaseMaterial)
		{
			MaterialLabel = FText::FormatOrdered(LOCTEXT("MaterialInstanceSource", "{0} (base: {1})"), FText::FromString(MaterialLabel), FText::FromString(GetMaterialLabel(Source.BaseMaterial))).ToString();
		}
		Labels.Add(FText::FormatOrdered(LOCTEXT("RendererMaterialSource", "{0} — {1}"), FText::FromString(RendererLabel), FText::FromString(MaterialLabel)).ToString());
	}
	return Labels;
}

FText NiagaraDynamicMaterialParameterUtils::GetDynamicParameterAliasTooltip(int32 ParameterIndex, int32 ParameterChannel, const FAliasMaterials& AliasMaterials, TConstArrayView<FMaterialSource> Sources, TConstArrayView<FString> SourceLabels)
{
	check(ParameterChannel >= 0 && ParameterChannel < 4);
	check(Sources.Num() == SourceLabels.Num());
	FText Tooltip = FText::FormatOrdered(LOCTEXT("DynamicMaterialParameterIdentity", "Dynamic material parameter: Index {0}, channel {1}"), FText::AsNumber(ParameterIndex), FText::FromString(FString::Chr(TEXT("RGBA")[ParameterChannel])));
	TArray<FName> Aliases;
	AliasMaterials.GetKeys(Aliases);
	Aliases.Sort(FNameLexicalLess());
	FString AliasLines;
	for (FName Alias : Aliases)
	{
		AliasLines += TEXT("\n  ") + Alias.ToString();
		const TArray<UMaterial*>& Materials = AliasMaterials[Alias];
		for (int32 SourceIndex = 0; SourceIndex < Sources.Num(); ++SourceIndex)
		{
			if (Materials.Contains(Sources[SourceIndex].BaseMaterial))
			{
				AliasLines += TEXT("\n    ") + SourceLabels[SourceIndex];
			}
		}
	}
	if (Aliases.Num() > 0)
	{
		Tooltip = FText::FormatOrdered(LOCTEXT("DynamicMaterialParameterAliases", "{0}\nMaterial aliases:{1}"), Tooltip, FText::FromString(AliasLines));
	}
	return Tooltip;
}

TOptional<float> NiagaraDynamicMaterialParameterUtils::GetDynamicParameterDefaultValue(TArrayView<UMaterial* const> Materials, int32 InParameterIndex, int32 InParameterChannel)
{
	check(InParameterChannel >= 0 && InParameterChannel < 4);

	for (UMaterial* Material : Materials)
	{
		if (Material == nullptr)
		{
			continue;
		}

		TArray<UMaterialExpression*> Expressions;
		Material->GetPartial<FMaterialBuildEngineData>().GetAllExpressionsInMaterialAndFunctionsOfType<UMaterialExpression>(Expressions);
		for (UMaterialExpression* Expression : Expressions)
		{
			const UMaterialExpressionDynamicParameter* DynamicParameterExpression = Cast<UMaterialExpressionDynamicParameter>(Expression);
			if (DynamicParameterExpression == nullptr || DynamicParameterExpression->ParameterIndex != static_cast<uint32>(InParameterIndex))
			{
				continue;
			}

			return DynamicParameterExpression->DefaultValue.Component(InParameterChannel);
		}
	}

	return TOptional<float>();
}

#undef LOCTEXT_NAMESPACE
