// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SolBuildDiagnostic.h"

namespace uLang { struct SGlitch; }

namespace SolBuildDiagnosticUtils
{
	AUTORTFM_DISABLE FSolDiagnostic MakeSolDiagnosticFromGlitch(const uLang::SGlitch& Glitch);
}