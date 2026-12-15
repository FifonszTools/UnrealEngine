// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Install/UnrealCanvasChildEnvironment.h"

#include "HAL/PlatformMisc.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "UnrealCanvasExternalNames.h"

namespace UE::UnrealCanvasBridge
{
	TArray<TPair<FString, FString>> MakeServerLanguageEnvironment()
	{
		FInternationalization& I18N = FInternationalization::Get();
		const FString Language = I18N.GetCurrentLanguage()->GetName().TrimStartAndEnd();
		const FString Locale = I18N.GetCurrentLocale()->GetName().TrimStartAndEnd();

		TArray<TPair<FString, FString>> Variables;
		if (!Language.IsEmpty())
		{
			Variables.Emplace(UE::UnrealCanvas::ExternalNames::LanguageEnvVar, Language);
		}
		if (!Locale.IsEmpty())
		{
			Variables.Emplace(UE::UnrealCanvas::ExternalNames::LocaleEnvVar, Locale);
		}
		return Variables;
	}

	FUnrealCanvasScopedChildEnvironment::FUnrealCanvasScopedChildEnvironment(const TArray<TPair<FString, FString>>& Variables)
	{
		Previous.Reserve(Variables.Num());
		for (const TPair<FString, FString>& Variable : Variables)
		{
			Previous.Emplace(Variable.Key, FPlatformMisc::GetEnvironmentVariable(*Variable.Key));
			FPlatformMisc::SetEnvironmentVar(*Variable.Key, *Variable.Value);
		}
	}

	FUnrealCanvasScopedChildEnvironment::~FUnrealCanvasScopedChildEnvironment()
	{
		// In reverse, so a variable named twice ends up as it was before the first.
		for (int32 Index = Previous.Num() - 1; Index >= 0; --Index)
		{
			FPlatformMisc::SetEnvironmentVar(*Previous[Index].Key, *Previous[Index].Value);
		}
	}
}
