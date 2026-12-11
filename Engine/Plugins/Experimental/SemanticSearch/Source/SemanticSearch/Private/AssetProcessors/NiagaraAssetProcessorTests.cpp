// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetProcessors/NiagaraEmitterAssetProcessor.h"
#include "AssetProcessors/NiagaraScriptAssetProcessor.h"
#include "AssetProcessors/NiagaraSystemAssetProcessor.h"

#include "AssetRegistry/AssetData.h"
#include "Dom/JsonObject.h"
#include "Misc/AutomationTest.h"
#include "UObject/TopLevelAssetPath.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::SemanticSearch::Private::Tests
{
	// Synthetic asset carrying the given registry tags, for exercising the metadata path without a
	// real on-disk asset.
	static FAssetData MakeTaggedAsset(const TCHAR* ClassName, FAssetDataTagMap Tags)
	{
		return FAssetData(
			FName(TEXT("/Game/Test/SemanticSearchFixture")),
			FName(TEXT("/Game/Test")),
			FName(TEXT("SemanticSearchFixture")),
			FTopLevelAssetPath(FName(TEXT("/Script/Niagara")), FName(ClassName)),
			MoveTemp(Tags));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNiagaraProcessorsSupportedClassTest,
	"System.SemanticSearch.NiagaraProcessors.SupportedClass",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FNiagaraProcessorsSupportedClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch::Private;

	TestEqual(TEXT("Script processor resolves NiagaraScript"), FNiagaraScriptProcessor().GetSupportedClass().GetName(), FString(TEXT("NiagaraScript")));
	TestFalse(TEXT("Script processor excludes derived classes"), FNiagaraScriptProcessor().SupportDerivedClasses());

	TestEqual(TEXT("System processor resolves NiagaraSystem"), FNiagaraSystemProcessor().GetSupportedClass().GetName(), FString(TEXT("NiagaraSystem")));
	TestFalse(TEXT("System processor excludes derived classes"), FNiagaraSystemProcessor().SupportDerivedClasses());

	TestEqual(TEXT("Emitter processor resolves NiagaraEmitter"), FNiagaraEmitterProcessor().GetSupportedClass().GetName(), FString(TEXT("NiagaraEmitter")));
	TestFalse(TEXT("Emitter processor excludes derived classes"), FNiagaraEmitterProcessor().SupportDerivedClasses());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNiagaraScriptProcessorMetadataTest,
	"System.SemanticSearch.NiagaraProcessors.ScriptMetadata",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FNiagaraScriptProcessorMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch::Private;

	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("Description")), TEXT("A fiery ember burst"));
	Tags.Add(FName(TEXT("Category")), TEXT("Combat"));
	Tags.Add(FName(TEXT("Keywords")), TEXT("fire spark"));

	const FAssetData Asset = Tests::MakeTaggedAsset(TEXT("NiagaraScript"), MoveTemp(Tags));
	const TSharedPtr<FJsonObject> Metadata = FNiagaraScriptProcessor().GetMetadata(MakeShared<FAssetData>(Asset));
	if (!TestNotNull(TEXT("Metadata object is valid"), Metadata.Get()))
	{
		return false;
	}

	FString Description;
	TestTrue(TEXT("Description harvested from registry tag"), Metadata->TryGetStringField(TEXT("Description"), Description));
	TestEqual(TEXT("Description value matches the tag"), Description, FString(TEXT("A fiery ember burst")));

	FString Category;
	TestTrue(TEXT("Category harvested from registry tag"), Metadata->TryGetStringField(TEXT("Category"), Category));
	TestEqual(TEXT("Category value matches the tag"), Category, FString(TEXT("Combat")));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
