// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "Containers/Utf8String.h"

namespace uLang {
class CDiagnostics;
class CSemanticProgram;
}

namespace Verse::Marketplace {
struct FMessage
{
	FUtf8String Key;
	FUtf8String Text;
};

struct FEntitlement
{
	FUtf8String Path;
	FUtf8String Icon;
	FMessage Name;
	FMessage Description;
	FMessage ShortDescription;
	int64 MaxCount;
	bool bConsumable;
	bool bPaidRandomItem;
	bool bPaidArea;
	bool bConsequentialToGameplay;
};
}

struct FVerseMarketplace
{
	AUTORTFM_DISABLE void operator()(const uLang::CSemanticProgram&, uLang::CDiagnostics&) const;
};
