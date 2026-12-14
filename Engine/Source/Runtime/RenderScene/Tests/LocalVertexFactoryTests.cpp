// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "LocalVertexFactory.h"
#include "VertexFactory.h"

#include "TestHarness.h"

// The local vertex factory's registration keys every cached shader map that uses it: its type name, its shader file,
// its per-stage parameter types and its uniform buffer's shader name. Catches a module move or edit that drops the
// registration, registers it twice (the type map only rejects duplicates when late registration is on), or renames
// any of these keys, which breaks shader lookups or invalidates shader maps.
TEST_CASE("RenderScene::LocalVertexFactory::Registration", "[RenderScene][LocalVertexFactory]")
{
	const FHashedName LocalVertexFactoryName(TEXT("FLocalVertexFactory"));
	CHECK(FVertexFactoryType::GetVFByName(LocalVertexFactoryName) == &FLocalVertexFactory::StaticType);

	// Counted by name, so a second type object registered under the same name (a leftover copy in another module) is caught.
	int32 NumRegistered = 0;
	for (TLinkedList<FVertexFactoryType*>::TIterator It(FVertexFactoryType::GetTypeList()); It; It.Next())
	{
		NumRegistered += ((*It)->GetHashedName() == LocalVertexFactoryName) ? 1 : 0;
	}
	CHECK(NumRegistered == 1);

	CHECK(FCString::Strcmp(FLocalVertexFactory::StaticType.GetShaderFilename(), TEXT("/Engine/Private/LocalVertexFactory.ush")) == 0);

	TArray<EShaderFrequency, TInlineAllocator<3>> BoundFrequencies = { SF_Vertex };
#if RHI_RAYTRACING
	BoundFrequencies.Append({ SF_RayHitGroup, SF_Compute });
#endif
	for (EShaderFrequency Frequency : BoundFrequencies)
	{
		const FTypeLayoutDesc* Layout = FLocalVertexFactory::StaticType.GetShaderParameterLayout(Frequency);
		REQUIRE(Layout != nullptr);
		CHECK(FCString::Strcmp(Layout->Name, TEXT("FLocalVertexFactoryShaderParameters")) == 0);
	}

	const FShaderParametersMetadata* Metadata = FLocalVertexFactoryUniformShaderParameters::FTypeInfo::GetStructMetadata();
	REQUIRE(Metadata != nullptr);
	CHECK(FCString::Strcmp(Metadata->GetShaderVariableName(), TEXT("LocalVF")) == 0);
}

#endif // WITH_LOW_LEVEL_TESTS
