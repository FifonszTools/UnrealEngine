// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "CoreMinimal.h" // To define DLLIMPORT/DLLEXPORT before uLang Common is included

#include "uLang/CompilerPasses/ApiLayerInjections.h"

struct AUTORTFM_DISABLE FVerseMarketplaceInjection : uLang::IPostLinkInjection
{
	virtual bool Ingest(const uLang::SProgramContext&, const uLang::SBuildContext&) override;
};
