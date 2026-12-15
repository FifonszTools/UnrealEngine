// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "UObject/NameTypes.h"

class UNiagaraRendererProperties;
struct FNiagaraRendererMaterialParameters;
enum class EMaterialParameterType : uint8;

namespace UE::Niagara::AssetOperations
{
	/** A parameter of a renderer's materials that a material parameter entry can set. */
	struct FRendererMaterialParameterInfo
	{
		FName Name;
		EMaterialParameterType Type;
		FString Description;
	};

	/** Null for a renderer class without material parameters. */
	FNiagaraRendererMaterialParameters* FindRendererMaterialParameters(UNiagaraRendererProperties& Renderer);

	/** The index of the name's entry, the last when there are several, as the renderer applies the last. INDEX_NONE when it has none. */
	int32 FindRendererMaterialParameterEntry(const FNiagaraRendererMaterialParameters& MaterialParameters, FName MaterialParameterName);

	/**
	 * The parameters of the renderer's materials, sorted by name and listed once per name and type: global parameters, which a MID sets by
	 * name, and static switches in any association, which are baked into a MIC. A name can be listed with two types by different materials.
	 */
	TArray<FRendererMaterialParameterInfo> GatherRendererMaterialParameters(const UNiagaraRendererProperties& Renderer);

	/**
	 * Adds an entry for a parameter GatherRendererMaterialParameters lists, unbound with the material's default, as the details panel's add
	 * menu does. The renderer is modified and notified as for a details panel edit.
	 * @return	The index of the entry in the renderer's material parameters: the existing one, unchanged, when the name already has one.
	 *			INDEX_NONE, with nothing changed, for a renderer without material parameters, a class default or a name its materials lack.
	 */
	int32 AddRendererMaterialParameter(UNiagaraRendererProperties& Renderer, FName MaterialParameterName, bool bShouldTransact = true);

	/** Removes every entry for the name. False, with nothing changed, when there is none. */
	bool RemoveRendererMaterialParameter(UNiagaraRendererProperties& Renderer, FName MaterialParameterName, bool bShouldTransact = true);
}
