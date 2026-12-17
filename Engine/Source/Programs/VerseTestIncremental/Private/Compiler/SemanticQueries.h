// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuildQueries.h"
#include "Compiler/GlitchRecord.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

struct FSemanticRecord
{
	static constexpr bool bUsesPackedSerializer = true;

	/** Whether semantic analysis ran without failing */
	bool bSucceeded = false;

	/** Diagnostics of semantic analysis */
	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FSemanticRecord, void, bSucceeded, Glitches);

/** Semantic analysis of the project at ProjectPath, which needs GCurrentBuildHost */
void SemanticBuildQuery(IQueryContext& Context, TOutputHandle<FSemanticRecord> OutHandle, uLang::CUTF8String ProjectPath);
