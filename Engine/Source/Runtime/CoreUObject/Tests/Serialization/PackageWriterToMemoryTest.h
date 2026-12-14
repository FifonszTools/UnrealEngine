// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Serialization/BulkData.h"
#include "Serialization/EditorBulkData.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "PackageWriterToMemoryTest.generated.h"

#if WITH_EDITORONLY_DATA

UCLASS()
class UPackageWriterToMemoryTestObject : public UObject
{
	GENERATED_BODY()

public:
	virtual void Serialize(FArchive& Ar) override;

	UPROPERTY()
	int32 Value = 0;

	FByteBulkData BulkData;

	UE::Serialization::FEditorBulkData EditorBulkData;

	int32 LinkerAdditionalDataSize = 0;
	int32 LinkerAdditionalDataSpotNum = 0;
};

#endif // WITH_EDITORONLY_DATA
