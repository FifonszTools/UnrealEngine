// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

/**
 * The slot table of a dynamic layers material: which layer each slot of the stack runs, and with which layer buffer.
 * It is SlotTableNumVectors vectors of four words in the uniform buffer of the material, two words per slot and two slots per vector:
 *   vector Slot / 2      { LayerWord, BlendWord } of the even slot, then of the odd slot
 *   LayerWord            LayerCase in the high SlotCaseBits bits, LayerBuffer in the low SlotBufferIndexBits bits
 *   BlendWord            BlendCase and BlendBuffer, packed the same way
 * LayerCase and BlendCase index the layers and the blends of the material layer palette of the material.
 * LayerBuffer and BlendBuffer are the bindless indices of the layer buffers the selected layer and blend read their uniforms from.
 * Slot 0 runs its layer over the input of the stack. Each later slot runs its layer over the running value, then its
 * blend over the running value and the result of the layer. A slot whose LayerCase is not a layer of the palette is
 * skipped, and one whose BlendCase is not a blend of the palette replaces the running value with the result of its layer.
 * The table has no count: the slots that stack nothing hold InvalidCase.
 * The shader side is Engine/Shaders/Private/MaterialLayer.ush.
 */
namespace UE::MaterialLayers
{
	/** Number of slots of the slot table. */
	inline constexpr int32 MaxSlots = 8;

	/** Size of the slot table in vectors, two slots per vector. */
	inline constexpr int32 SlotTableNumVectors = MaxSlots / 2;

	/** Number of bits of a word of the slot table holding the bindless index of a layer buffer, the low ones. */
	inline constexpr int32 SlotBufferIndexBits = 24;

	/** Number of bits of a word of the slot table holding a case, the high ones. */
	inline constexpr int32 SlotCaseBits = 32 - SlotBufferIndexBits;

	/** Value of LayerCase or BlendCase selecting nothing. */
	inline constexpr uint32 InvalidCase = (1u << SlotCaseBits) - 1;

	/** Largest number of layers, and of blends, a palette can hold: every case below InvalidCase. */
	inline constexpr int32 MaxPaletteCases = static_cast<int32>(InvalidCase);

	/** Returns the word of the slot table selecting the case InCase with the layer buffer of bindless index InBufferIndex. */
	inline constexpr uint32 PackSlotWord(uint32 InCase, uint32 InBufferIndex)
	{
		return (InCase << SlotBufferIndexBits) | (InBufferIndex & ((1u << SlotBufferIndexBits) - 1));
	}

	/**
	 * Virtual path of the shader file declaring the accessors the layers read their layer buffer with. The generated code
	 * of a material with layers includes it, so it is one of the expression include files of such a material.
	 */
	inline constexpr TCHAR const* AccessorShaderFilePath = TEXT("/Engine/Private/MaterialLayer.ush");

	/** The word of a slot that selects nothing. */
	inline constexpr uint32 EmptySlotWord = PackSlotWord(InvalidCase, 0);
}
