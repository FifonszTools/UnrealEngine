// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshPartitionMaterialExpressionChannelSwitch.h"

#include "MaterialCompiler.h"
#include "Materials/Material.h"
#if WITH_EDITOR
#include "Materials/MaterialBuildData.h"
#endif
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialParameters.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/Translation/MaterialEmitter.h"
#include "MaterialShared.h" // FMaterialUpdateContext
#include "StaticParameterSet.h"

#include "MeshPartitionChannel.h"
#include "MeshPartitionDefinition.h"
#include "MeshPartitionEditorModule.h" // LogMegaMeshEditor

#include UE_INLINE_GENERATED_CPP_BY_NAME(MeshPartitionMaterialExpressionChannelSwitch)

#define LOCTEXT_NAMESPACE "MeshPartitionMaterialExpressionChannelSwitch"

namespace UE::MeshPartition
{

#if WITH_EDITOR

namespace ChannelSwitchLocals
{
	// Prefix of the static switch parameters registered by the channel switch expressions, followed by the channel name
	static const FString ParameterNamePrefix = TEXT("MeshPartitionChannelUsed.");

	// Group of the parameters in the material instance editor
	static const FName ParameterGroup = TEXT("MeshPartition Channel Switches");
}

FName MakeChannelSwitchParameterName(FName InChannel)
{
	if (InChannel.IsNone())
	{
		return NAME_None;
	}

	return FName(FString(ChannelSwitchLocals::ParameterNamePrefix) + InChannel.ToString());
}

FName GetChannelFromChannelSwitchParameterName(FName InParameterName)
{
	const FString ParameterName = InParameterName.ToString();
	if (!ParameterName.StartsWith(ChannelSwitchLocals::ParameterNamePrefix, ESearchCase::CaseSensitive))
	{
		return NAME_None;
	}

	return FName(ParameterName.RightChop(ChannelSwitchLocals::ParameterNamePrefix.Len()));
}

bool IsChannelUsedInSection(int32 InChannelIndex, TConstArrayView<uint8> InChannelTable)
{
	if (InChannelIndex == INDEX_NONE || InChannelIndex >= InChannelTable.Num())
	{
		return false;
	}

	// Same test as the shader after unpacking: a slot is valid when strictly below SlotInvalid
	const uint8 SlotMask = (uint8)((1u << FChannelPacking::SlotNumBits) - 1);
	const uint8 Slot = InChannelTable[InChannelIndex] & SlotMask;
	return Slot < FChannelPacking::SlotInvalid;
}

void ApplyChannelSwitchStaticParameters(UMaterialInstanceConstant* InMaterialInstance, const FChannelMap& InChannels, TConstArrayView<uint8> InChannelTable)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(MeshPartition::ApplyChannelSwitchStaticParameters);
	check(IsInGameThread());

	if (!InMaterialInstance || !InMaterialInstance->Parent)
	{
		return;
	}

	// Full static parameter set of the instance: every static parameter reachable from the parent, with this instance's overrides
	FStaticParameterSet StaticParameters;
	InMaterialInstance->GetStaticParameterValues(StaticParameters);

	bool bChanged = false;
	int32 NumNotUsed = 0;
	for (FStaticSwitchParameter& Parameter : StaticParameters.StaticSwitchParameters)
	{
		const FName ChannelName = GetChannelFromChannelSwitchParameterName(Parameter.ParameterInfo.Name);
		if (ChannelName.IsNone())
		{
			continue;
		}

		const bool bIsChannelUsed = IsChannelUsedInSection(InChannels.FindChannel(ChannelName), InChannelTable);

		// Only override when it differs from what the parent produces: sections using every switched channel keep no static permutation
		bool bParentValue = true;
		FGuid ParentExpressionGuid;
		InMaterialInstance->Parent->GetStaticSwitchParameterValue(Parameter.ParameterInfo, bParentValue, ParentExpressionGuid);
		const bool bOverride = (bIsChannelUsed != bParentValue);

		bChanged |= (Parameter.bOverride != bOverride) || (Parameter.Value != bIsChannelUsed);
		Parameter.bOverride = bOverride;
		Parameter.Value = bIsChannelUsed;
		NumNotUsed += bIsChannelUsed ? 0 : 1;

		UE_LOGF(LogMegaMeshEditor, VeryVerbose, "%ls: channel switch '%ls' (%ls) => %ls%ls",
			*InMaterialInstance->GetPathName(), *ChannelName.ToString(), *Parameter.ParameterInfo.ToString(),
			bIsChannelUsed ? TEXT("Used") : TEXT("NotUsed"), bOverride ? TEXT(" [override]") : TEXT(""));
	}

	if (!bChanged)
	{
		return;
	}

	UE_LOGF(LogMegaMeshEditor, Verbose, "%ls: compiling channel switch static permutation (%d channel switch(es) not used)", *InMaterialInstance->GetPathName(), NumNotUsed);

	FMaterialUpdateContext UpdateContext(FMaterialUpdateContext::EOptions::SyncWithRenderingThread);
	InMaterialInstance->UpdateStaticPermutation(StaticParameters, &UpdateContext);
}

#endif // WITH_EDITOR

UMaterialExpressionMeshPartitionChannelSwitch::UMaterialExpressionMeshPartitionChannelSwitch(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bIsParameterExpression = true;

#if WITH_EDITORONLY_DATA
	MenuCategories.Add(LOCTEXT("MeshPartitionCategory", "MeshPartition"));
	bCollapsed = false;
#endif
}

TArray<FName> UMaterialExpressionMeshPartitionChannelSwitch::GetDefinitionChannels() const
{
	if (const UMeshPartitionDefinition* Definition = MeshPartitionDefinition.Get())
	{
		return Definition->GetChannelMap().GetChannels();
	}

	return TArray<FName>();
}

#if WITH_EDITOR

void UMaterialExpressionMeshPartitionChannelSwitch::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	// The parameter name is derived from the channel: keep the material's parameter name lookup in sync
	if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UMaterialExpressionMeshPartitionChannelSwitch, Channel) && Material)
	{
		Material->GetPartial<FMaterialBuildEngineData>().UpdateExpressionParameterName(this);
	}

	Super::PostEditChangeProperty(PropertyChangedEvent);
}

FName UMaterialExpressionMeshPartitionChannelSwitch::GetParameterName() const
{
	return MakeChannelSwitchParameterName(Channel);
}

bool UMaterialExpressionMeshPartitionChannelSwitch::GetParameterValue(FMaterialParameterMetadata& OutMeta) const
{
	if (Channel.IsNone())
	{
		return false;
	}

	OutMeta.Value = bDefaultUsed;
	OutMeta.Description = Desc;
	OutMeta.ExpressionGuid = ExpressionGUID;
	OutMeta.Group = ChannelSwitchLocals::ParameterGroup;
	return true;
}

const TCHAR* UMaterialExpressionMeshPartitionChannelSwitch::GetValidationError() const
{
	if (Channel.IsNone())
	{
		return TEXT("No channel selected.");
	}

	if (MeshPartitionDefinition && (MeshPartitionDefinition->GetChannelMap().FindChannel(Channel) == INDEX_NONE))
	{
		return TEXT("Invalid channel, not found in the definition.");
	}

	// Both inputs are required, otherwise a material compiling with the default value could fail in some section permutations only (e.g. at cook)
	if (!ChannelUsed.GetTracedInput().Expression)
	{
		return TEXT("Missing ChannelUsed input.");
	}

	if (!ChannelNotUsed.GetTracedInput().Expression)
	{
		return TEXT("Missing ChannelNotUsed input.");
	}

	return nullptr;
}

TOptional<bool> UMaterialExpressionMeshPartitionChannelSwitch::ResolveIsChannelUsed(FMaterialCompiler* Compiler) const
{
	bool bSucceeded = false;
	const bool bValue = Compiler->GetStaticBoolValue(Compiler->StaticBoolParameter(GetParameterName(), bDefaultUsed), bSucceeded);
	return bSucceeded ? TOptional<bool>(bValue) : TOptional<bool>();
}

bool UMaterialExpressionMeshPartitionChannelSwitch::ResolveIsChannelUsed(const FMaterialEmitter& Em) const
{
	const FName ParameterName = GetParameterName();
	if (const FStaticParameterSet* StaticParameters = Em.GetStaticParameterSet())
	{
		for (const FStaticSwitchParameter& Parameter : StaticParameters->GetRuntime().StaticSwitchParameters)
		{
			if (Parameter.ParameterInfo.Name == ParameterName)
			{
				return Parameter.Value;
			}
		}
	}

	return bDefaultUsed;
}

int32 UMaterialExpressionMeshPartitionChannelSwitch::Compile(FMaterialCompiler* Compiler, int32 OutputIndex)
{
	if (const TCHAR* Error = GetValidationError())
	{
		return Compiler->Errorf(TEXT("%s"), Error);
	}

	const TOptional<bool> bIsChannelUsed = ResolveIsChannelUsed(Compiler);
	if (!bIsChannelUsed.IsSet())
	{
		return INDEX_NONE;
	}

	const int32 Result = GetSelectedInput(*bIsChannelUsed).Compile(Compiler);

	if (Result != INDEX_NONE &&
		ChannelUsed.Expression->IsResultMaterialAttributes(ChannelUsed.OutputIndex, {}) != ChannelNotUsed.Expression->IsResultMaterialAttributes(ChannelNotUsed.OutputIndex, {}))
	{
		return Compiler->Errorf(TEXT("Cannot mix MaterialAttributes and non MaterialAttributes nodes"));
	}

	return Result;
}

void UMaterialExpressionMeshPartitionChannelSwitch::Build(FMaterialEmitter& Em)
{
	if (const TCHAR* Error = GetValidationError())
	{
		UE_MIR_ERROR(Em, TEXT("%s"), Error);
	}

	const MIR::FValueRef SelectedValue = Em.Input(&GetSelectedInput(ResolveIsChannelUsed(Em)));
	UE_MIR_CHECK(Em, SelectedValue);

	Em.Output(0, SelectedValue);
}

void UMaterialExpressionMeshPartitionChannelSwitch::GetCaption(TArray<FString>& OutCaptions) const
{
	OutCaptions.Add(TEXT("MeshPartition Channel Switch"));
	OutCaptions.Add(FString::Printf(TEXT("'%s'"), *Channel.ToString()));
}

bool UMaterialExpressionMeshPartitionChannelSwitch::MatchesSearchQuery(const TCHAR* SearchQuery)
{
	TArray<FString> Captions;
	GetCaption(Captions);
	for (const FString& Caption : Captions)
	{
		if (Caption.Contains(SearchQuery))
		{
			return true;
		}
	}

	return Super::MatchesSearchQuery(SearchQuery);
}

bool UMaterialExpressionMeshPartitionChannelSwitch::IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard)
{
	if (RecursionGuard.Contains(this))
	{
		return false;
	}
	RecursionGuard.Set(this);

	const bool bChannelUsedIsMaterialAttributes = ChannelUsed.Expression != nullptr && ChannelUsed.Expression->IsResultMaterialAttributes(ChannelUsed.OutputIndex, RecursionGuard);
	const bool bChannelNotUsedIsMaterialAttributes = ChannelNotUsed.Expression != nullptr && ChannelNotUsed.Expression->IsResultMaterialAttributes(ChannelNotUsed.OutputIndex, RecursionGuard);
	return bChannelUsedIsMaterialAttributes || bChannelNotUsedIsMaterialAttributes;
}

bool UMaterialExpressionMeshPartitionChannelSwitch::IsResultSubstrateMaterial(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard)
{
	if (RecursionGuard.Contains(this))
	{
		return false;
	}
	RecursionGuard.Set(this);

	UMaterialExpression* ChannelUsedExpression = ChannelUsed.GetTracedInput().Expression;
	UMaterialExpression* ChannelNotUsedExpression = ChannelNotUsed.GetTracedInput().Expression;
	if (ChannelUsedExpression && ChannelNotUsedExpression)
	{
		return ChannelUsedExpression->IsResultSubstrateMaterial(ChannelUsed.OutputIndex, RecursionGuard) && ChannelNotUsedExpression->IsResultSubstrateMaterial(ChannelNotUsed.OutputIndex, RecursionGuard);
	}
	return false;
}

void UMaterialExpressionMeshPartitionChannelSwitch::GatherSubstrateMaterialInfo(FSubstrateMaterialInfo& SubstrateMaterialInfo, int32 OutputIndex)
{
	// No compiler at this stage to resolve the static value: gather both inputs (same as UMaterialExpressionStaticSwitchParameter)
	if (UMaterialExpression* ChannelUsedExpression = ChannelUsed.GetTracedInput().Expression)
	{
		ChannelUsedExpression->GatherSubstrateMaterialInfo(SubstrateMaterialInfo, ChannelUsed.OutputIndex);
	}
	if (UMaterialExpression* ChannelNotUsedExpression = ChannelNotUsed.GetTracedInput().Expression)
	{
		ChannelNotUsedExpression->GatherSubstrateMaterialInfo(SubstrateMaterialInfo, ChannelNotUsed.OutputIndex);
	}
}

FSubstrateOperator* UMaterialExpressionMeshPartitionChannelSwitch::SubstrateGenerateMaterialTopologyTree(FSubstrateTranslatorDataInterface& SubstrateTranslatorData, UMaterialExpression* Parent, int32 OutputIndex)
{
	TOptional<bool> bIsChannelUsed;
	if (FMaterialCompiler* Compiler = SubstrateTranslatorData.GetCompilerLegacy())
	{
		bIsChannelUsed = ResolveIsChannelUsed(Compiler);
	}

	if (!bIsChannelUsed.IsSet())
	{
		return nullptr;
	}

	const FExpressionInput& SelectedInput = GetSelectedInput(*bIsChannelUsed);
	if (!SelectedInput.Expression)
	{
		return nullptr;
	}
	return SelectedInput.Expression->SubstrateGenerateMaterialTopologyTree(SubstrateTranslatorData, Parent, SelectedInput.OutputIndex);
}

#endif // WITH_EDITOR

} // namespace UE::MeshPartition

#undef LOCTEXT_NAMESPACE
