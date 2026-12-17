// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "DNA3Asset.h"
#include "DNA3ImportReport.h"
#include "EditorReimportHandler.h"
#include "Factories/Factory.h"
#include "Templates/Function.h"
#include "UObject/ObjectMacros.h"
#include "UObject/SoftObjectPath.h"

#include "DNA3AssetFactory.generated.h"

class FDNA3Image;
class FDNA3ImportDialogModel;
struct FDNA3ImportDialogImport;
class FFeedbackContext;
class UDNA3ImportOptions;

// A source as read, through the load and structural gates.
struct FDNA3ImportSource
{
	// The .dna3 file, or the name a converted legacy DNA goes by: its object's path name, or its file's.
	FString Filename;
	// Null where the file, the legacy conversion or a gate of FDNA3Image::Import refused.
	TSharedPtr<FDNA3Image> Image;
	FDNA3ImportReport Report;
	// The refusing step's line as logged; empty where the image was made.
	FString Refusal;
	// What the import data records of a conversion. A converted source is no file an asset reimports from.
	FSoftObjectPath ConvertedFrom;
	FString DNA3ToolsRevision;
	// The legacy conversion's report counted by type, as DNA3Tools names the types ("LOSS x1, REWRITE x29").
	FString Conversion;
	// What the read took, and of it the validation.
	double ReadSeconds = 0.0;
	double ValidationSeconds = 0.0;
};

// What an import made: its first asset, null where it made none, and whether that is new.
struct FDNA3ImportResult
{
	UDNA3Asset* Asset = nullptr;
	// The validation of the first asset's image as stored; empty where the import stopped ahead of it.
	FDNA3ImportReport Report;
	// The person closed the dialog over a source that passed; a source that did not pass has failed.
	bool bOperationCanceled = false;
	bool bCreated = false;
};

// Imports a .dna3 image into a UDNA3Asset per DNA3 asset or composition taken from it, and reimports an
// asset from the .dna3 file it records; a legacy .dna file is none of its formats. Every Error and Warning
// line reaches the feedback context, GWarn where none is given, and the AssetTools message log.
UCLASS(MinimalAPI, hidecategories = Object)
class UDNA3AssetFactory : public UFactory, public FReimportHandler
{
	GENERATED_BODY()

public:
	UDNA3AssetFactory();

	virtual bool FactoryCanImport(const FString& Filename) override;
	// ImportInteractive of ReadSource under the task's options, or the defaults; options of another class are refused.
	virtual UObject* FactoryCreateFile(UClass* InClass, UObject* InParent, FName InName, EObjectFlags InFlags, const FString& Filename, const TCHAR* Parms, FFeedbackContext* Warn, bool& bOutOperationCanceled) override;

	virtual bool CanReimport(UObject* Obj, TArray<FString>& OutFilenames) override;
	virtual void SetReimportPaths(UObject* Obj, const TArray<FString>& NewReimportPaths) override;
	virtual EReimportResult::Type Reimport(UObject* Obj) override;

	// Whether an import shows the dialog. Through DialogPresenter: unless the task is automated or automated
	// import data is set. Through the dialog's own window: unless IsAutomatedImport, and only where a person
	// attends and a modal window can open.
	DNA3EDITOR_API bool IsInteractiveImport() const;

	// Shows the dialog over the model and answers whether the person confirmed; unset, the dialog's own window.
	TFunction<bool(FDNA3ImportDialogModel&)> DialogPresenter;

	// ReadSource, then ImportSource. False, Asset untouched, on a refusal; a refusal's lines and the steps'
	// progress go through Warn, GWarn where null.
	DNA3EDITOR_API static bool ImportFile(const FString& Filename, const UDNA3ImportOptions& Options, UDNA3Asset* Asset, FFeedbackContext* Warn = nullptr);

	// The .dna3 image as it is, through the load gates and DNA::validate(All): what it holds is listed, and
	// dna3algo::validate judges only what ImportSource takes of it.
	DNA3EDITOR_API static FDNA3ImportSource ReadSource(const FString& Filename, FFeedbackContext* Warn = nullptr);
	// The fragments Options take of a source that passed (one asset's, or a composition's assets'), converted to
	// their coordinate system, then that image as stored through FDNA3Image::Import's every tier, dna3algo::validate
	// among them, into Asset with its import data but for the source file: an Error in an asset not taken refuses
	// nothing. False, Asset untouched, on a refusal. Report, where not null, is emptied, then gets the validation as
	// stored, or the conversion's refusal.
	DNA3EDITOR_API static bool ImportSource(const FDNA3ImportSource& Source, const UDNA3ImportOptions& Options, UDNA3Asset* Asset, FFeedbackContext* Warn = nullptr, FDNA3ImportReport* Report = nullptr);

	// Asks a person (IsInteractiveImport) over the dialog, then ImportTicked of what was ticked; asking nobody,
	// ImportTicked of none.
	DNA3EDITOR_API FDNA3ImportResult ImportInteractive(const FDNA3ImportSource& Source, const UDNA3ImportOptions& Options, UClass* InClass, TFunctionRef<UObject*()> MakeParent, FName InName, EObjectFlags InFlags, const TCHAR* Parms, FFeedbackContext* Warn);
	// Makes one UDNA3Asset per import Ticked holds, the first as InName in the parent MakeParent makes, the others beside
	// it as InName_<name> or InName_<id>; with none ticked, the one asset Options name, as InName. Opens no window.
	DNA3EDITOR_API FDNA3ImportResult ImportTicked(const FDNA3ImportSource& Source, TConstArrayView<FDNA3ImportDialogImport> Ticked, const UDNA3ImportOptions& Options, UClass* InClass, TFunctionRef<UObject*()> MakeParent, FName InName, EObjectFlags InFlags, const TCHAR* Parms, FFeedbackContext* Warn);
};
