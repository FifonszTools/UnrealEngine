// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Logging/LogVerbosity.h"
#include "Misc/FeedbackContext.h"

#include "DNA3AssetFactory.h"

class UDNA3Asset;
class UPackage;
class USkeletalMesh;

// The steps UDNA3AssetFactory, FDNA3LegacyDNAConverter and the script subsystems share.
namespace UE::DNA3Editor::Private
{
	// A UDNA3AssetUserData naming Asset on Mesh behind Mesh's Modify, in place of the one Mesh carries; the legacy
	// user data is not touched.
	DNA3EDITOR_API void AttachUserData(UDNA3Asset& Asset, USkeletalMesh& Mesh);
	// One more name with how often it occurred, on a list that reads "A x2, B x1".
	DNA3EDITOR_API void ListCounted(FString& List, const FString& Name, int32 Num);
	// The package Name names beside Beside, transient where Beside is; one an abandoned conversion left
	// as garbage is taken up again.
	DNA3EDITOR_API UPackage* PackageBeside(const UPackage& Beside, const FString& Name);
	// An import's Error or Warning line where a person sees it: Warn (GWarn where null), which logs it under
	// LogDNA3Editor, and the AssetTools message log, behind a token of Asset where one is named.
	DNA3EDITOR_API void LogImportLine(FFeedbackContext* Warn, ELogVerbosity::Type Verbosity, const FString& Line, const UObject* Asset = nullptr);
	DNA3EDITOR_API void Refuse(FDNA3ImportSource& Source, double ReadStart, const FString& Line, FFeedbackContext* Warn);
	// FDNA3Image::Import of the bytes a source was read or converted to, under the load and structural gates alone.
	DNA3EDITOR_API void ImportAsRead(FDNA3ImportSource& Source, TArray<uint8>&& ImageBytes, double ReadStart, FFeedbackContext* Warn);

	// Every Error and Warning line an entry says through its feedback context, passed on to GWarn as said.
	class FCapturedLines : public FFeedbackContext
	{
	public:
		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			GWarn->Serialize(V, Verbosity, Category);
			if ((Verbosity & ELogVerbosity::VerbosityMask) <= ELogVerbosity::Warning)
			{
				Lines += FString(Lines.IsEmpty() ? TEXT("") : TEXT("\n")) + V;
			}
		}

		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category, double Time) override
		{
			Serialize(V, Verbosity, Category);
		}

		FString Lines;
	};
}
