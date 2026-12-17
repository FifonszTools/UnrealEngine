// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "DNA3LegacyDNAConverter.h"
#include "DNA3ProjectConversion.h"
#include "DNA3ScriptResult.h"
#include "EditorSubsystem.h"
#include "UObject/ObjectMacros.h"

#include "DNA3LegacyConversionSubsystem.generated.h"

// The legacy DNA's conversion for scripts: unreal.get_editor_subsystem(unreal.DNA3LegacyConversionSubsystem), on Win64
// alone, as the module is. Every call runs on the game thread alone: off it a preflight says NotOnGameThread, a
// conversion returns null, and nothing is done. Misuse (a null object, a value out of range, a path outside the
// permitted folders) raises, its message the status name first. Holds no member.
UCLASS(MinimalAPI)
class UDNA3LegacyConversionSubsystem : public UEditorSubsystem
{
	GENERATED_BODY()

public:
	// What ConvertLegacyDNA under the default config would make and refuse: a refused subject is the result's status
	// (ConversionRefused, ValidationRefused, NotPermitted for a write outside the writable folders), never raised.
	// Changes nothing. Its validation is the load and structural gates': the semantic one judges the image the
	// conversion imports, its report ConvertLegacyDNA's. A preflight under another config is ConvertProject's dry run.
	UFUNCTION(meta = (PythonCallable), Category = "RigLogic 5")
	DNA3CONVERTER_API FDNA3ScriptResult PreflightLegacyDNA(UObject* LegacyObject);

	// The Content Browser entry's conversion of a legacy DNA asset or of a mesh carrying one: converted, saved, and
	// attached to the meshes the preflight names. Value.Assets: the DNA3 asset, then each mesh attached. Completed
	// inside the call; a refusal completes with its error, the report still in Value.
	UFUNCTION(meta = (PythonCallable), Category = "RigLogic 5")
	DNA3CONVERTER_API UDNA3AsyncResult* ConvertLegacyDNA(UObject* LegacyObject, const FDNA3LegacyConversionConfig& Config);

	// -run=ConvertDNA2ToDNA3's body; under Config.bDryRun it changes nothing. Completed inside the call.
	UFUNCTION(meta = (PythonCallable), Category = "RigLogic 5")
	DNA3CONVERTER_API UDNA3ProjectConversionResult* ConvertProject(const FDNA3ProjectConversionConfig& Config);
};
