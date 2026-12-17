// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Factories/Factory.h"
#include "EditorReimportHandler.h"

#include "GaussianSplatFactory.generated.h"

class UGaussianSplatImportOptions;
namespace GaussianSplatAnalytics
{
	struct FImportEvent;
}

UCLASS(hidecategories=Object, MinimalAPI)
class UGaussianSplatFactory : public UFactory, public FReimportHandler
{
	GENERATED_UCLASS_BODY()

	// Begin: UFactory Impl
	virtual UObject* FactoryCreateBinary(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags,
		UObject* Context, const TCHAR* Type, const uint8*& Buffer, const uint8* BufferEnd, FFeedbackContext* Warn) override;
	virtual void CleanUp() override;
	virtual bool FactoryCanImportFiles(TConstArrayView<FString> Filenames) const override;
	virtual bool ConfigurePropertiesForFiles(TConstArrayView<FString> Filenames) override;
	// End: UFactory Impl

	// Begin: FReimportHandler Impl
	virtual bool CanReimport(UObject* InObject, TArray<FString>& OutFilenames) override;
	virtual void SetReimportPaths(UObject* InObject, const TArray<FString>& NewReimportPaths) override;
	virtual EReimportResult::Type Reimport(UObject* InObject) override;
	virtual int32 GetPriority() const override;
	// End: FReimportHandler Impl

	/** Options for files without an entry in FileImportOptions. The class defaults are used when null. */
	UPROPERTY()
	TObjectPtr<UGaussianSplatImportOptions> ImportOptions;

	/** Options for each file of the import batch, keyed by source file path. */
	UPROPERTY()
	TMap<FString, TObjectPtr<UGaussianSplatImportOptions>> FileImportOptions;

private:
	/** Returns whether the import or reimport runs without a user to answer prompts */
	bool IsNonInteractive() const;

	/** Returns the options for the supplied file, falling back to ImportOptions, then the class defaults. Never null. */
	const UGaussianSplatImportOptions* GetImportOptions(const FString& Filename) const;

	UObject* ImportBuffer(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags,
		const FString& Filename, const FString& Extension, TConstArrayView64<uint8> Buffer, FFeedbackContext* Warn, GaussianSplatAnalytics::FImportEvent& Event);

	/** Asset whose source file SetReimportPaths changed to a different file, until its next Reimport */
	TWeakObjectPtr<UObject> NewSourceFileObject;
};
