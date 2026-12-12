// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "Compiler/Legacy/CompilerPasses/CompilerTypes.h"
#include "Compiler/Legacy/Toolchain/ModularFeature.h"

namespace VerseLegacy
{

class IPostVstFilter : public TModularFeature<IPostVstFilter>
{
    ULANG_FEATURE_ID_DECL(IPostVstFilter);

public:
    AUTORTFM_DISABLE virtual void Filter(VerseLegacy::Verse::Vst::TNodeRef<VerseLegacy::Verse::Vst::Snippet>& InOutSnippet, const SBuildContext& BuildContext) = 0;
};

}
