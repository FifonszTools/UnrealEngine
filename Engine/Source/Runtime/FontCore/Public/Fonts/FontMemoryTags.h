// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/LowLevelMemStats.h"
#include "HAL/LowLevelMemTracker.h"

#define UE_API FONTCORE_API

// LLM tags of the font code, subcategories of the UI tag: UI_Text for fonts, shaping and glyphs, UI_Texture for texture
// atlases.
#if ENABLE_LOW_LEVEL_MEM_TRACKER

LLM_DECLARE_TAG_API(UI_Text, UE_API);
LLM_DECLARE_TAG_API(UI_Texture, UE_API);

DECLARE_LLM_MEMORY_STAT_EXTERN(TEXT("UI_Text"), STAT_UI_TextLLM, STATGROUP_LLMFULL, UE_API);
DECLARE_LLM_MEMORY_STAT_EXTERN(TEXT("UI_Texture"), STAT_UI_TextureLLM, STATGROUP_LLMFULL, UE_API);

#endif // ENABLE_LOW_LEVEL_MEM_TRACKER

#undef UE_API
