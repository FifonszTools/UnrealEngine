// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM
#include "CoreMinimal.h"
#include "AutoRTFM/Defines.h"
#include "IVerseNativeModule.h"
#include "Templates/SharedPointer.h"
#include "Containers/Map.h"

class UFunction;
namespace uLang { class CSemanticProgram; class CFunction; class CTypeBase; }

namespace SolarisIntrinsicMappings
{
	struct AUTORTFM_DISABLE FSemanticFunctionMap
	{
		TMap<const uLang::CFunction*, UFunction*> DefaultFunctionMap;
		TMap<const uLang::CFunction*, UFunction*> ArrayFunctionMap;
		TMap<const uLang::CFunction*, UFunction*> StringFunctionMap;
		IVerseNativeModule::FExtraIntrinsicMap ExtraFunctionMap;

		UFunction* LookupSemanticUnrealFunction(const uLang::CFunction* SemanticFunction, const uLang::CTypeBase* ContextType) const;
	};

	AUTORTFM_DISABLE FSemanticFunctionMap MakeSemanticToUnrealFunctionMap(const uLang::CSemanticProgram& Program);
}
#endif // WITH_VERSE_COMPILER && WITH_VERSE_BPVM
