// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessCtti.h"
#include "QueryEngine/NessCoreBindings.h"
#include "QueryEngine/OffsetPtr.h"

#include "HAL/Platform.h"

#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"

// A VerseLegacy::SGlitch in a form that can be saved. The Vst node the glitch was raised on is not kept.
struct FGlitchRecord
{
	static constexpr bool bUsesPackedSerializer = true;

	// A VerseLegacy::EDiagnostic
	uint16 Id = 0;

	// Empty for the diagnostic's own text
	FOffsetString Message;
	FOffsetString SnippetPath;

	// A uLang::STextRange
	uint32 BeginRow = 0;
	uint32 BeginColumn = 0;
	uint32 EndRow = 0;
	uint32 EndColumn = 0;
};
NESS_REFLECT_STRUCT(, FGlitchRecord, void, Id, Message, SnippetPath, BeginRow, BeginColumn, EndRow, EndColumn);

FGlitchRecord MakeGlitchRecord(const VerseLegacy::SGlitch& Glitch);

uLang::TSRef<VerseLegacy::SGlitch> MakeGlitch(const FGlitchRecord& Record);
