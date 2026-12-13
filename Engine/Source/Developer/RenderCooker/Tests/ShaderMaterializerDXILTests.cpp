// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The DXIL shader materializer: the runtime half in ShaderRuntime, found through the shader runtime registry, and the
// build half in ShaderLibraryBuild that cook staging drives. ShaderLibraryBuild has no tests of its own, and RenderCooker
// is the cook module that links it, so the tests live here. They link the two modules together, so a symbol that moves
// between them and fails to resolve shows up as a failing build of this file.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "IShaderRuntime.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "ShaderLibrary/DXIL/ShaderMaterializerBuilderDXIL.h"
#include "ShaderRuntimeRegistry.h"
#include "TestHarness.h"

namespace UE::Cook::Tests
{
namespace
{

// Loads the ShaderRuntime module, which registers the D3D shader runtime for SM6, and returns the materializer of that
// runtime. Null if the module registers none, as when it is built without D3D.
IShaderRuntimeMaterializer* LoadAndFindMaterializer()
{
	FModuleManager::Get().LoadModule(TEXT("ShaderRuntime"));
	IShaderRuntime* Runtime = FShaderRuntimeRegistry::Get().GetRuntime(SP_PCD3D_SM6);
	return Runtime ? Runtime->GetMaterializer() : nullptr;
}

// Saves a table as the runtime half writes it.
TArray<uint8> SaveTable(IShaderRuntimeMaterializer& Materializer, FShaderRuntimeCanonicalTable* Table)
{
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Materializer.Serialize(Table, Writer);
	REQUIRE(!Writer.IsError());
	return Bytes;
}

} // namespace

TEST_CASE("RenderCooker::ShaderMaterializerDXIL::The build half is created for the runtime half and runs a table through its lifecycle", "[RenderCooker]")
{
	IShaderRuntimeMaterializer* Materializer = LoadAndFindMaterializer();
	if (!Materializer)
	{
		SKIP("The ShaderRuntime module registered no D3D shader runtime");
	}
	TUniquePtr<IShaderMaterializerBuilderDXIL> Builder = IShaderMaterializerBuilderDXIL::Create(*Materializer);
	REQUIRE(Builder.IsValid());

	FShaderRuntimeCanonicalTable* Table = Materializer->CreateCanonicalTable();
	REQUIRE(Table != nullptr);
	ON_SCOPE_EXIT
	{
		Builder->Discard(Table);
	};

	// A table with nothing surveyed carries no shape section, before and after it is committed
	CHECK(!Builder->HasShapeTable(Table));
	Builder->Commit(Table);
	CHECK(!Builder->HasShapeTable(Table));

	// Saving a committed table is repeatable: two saves give the same bytes
	CHECK(SaveTable(*Materializer, Table) == SaveTable(*Materializer, Table));
}

TEST_CASE("RenderCooker::ShaderMaterializerDXIL::A committed empty table keeps its bytes through a save and a load", "[RenderCooker]")
{
	IShaderRuntimeMaterializer* Materializer = LoadAndFindMaterializer();
	if (!Materializer)
	{
		SKIP("The ShaderRuntime module registered no D3D shader runtime");
	}
	TUniquePtr<IShaderMaterializerBuilderDXIL> Builder = IShaderMaterializerBuilderDXIL::Create(*Materializer);
	REQUIRE(Builder.IsValid());

	FShaderRuntimeCanonicalTable* Table = Materializer->CreateCanonicalTable();
	REQUIRE(Table != nullptr);
	ON_SCOPE_EXIT
	{
		Builder->Discard(Table);
	};
	Builder->Commit(Table);

	const TArray<uint8> Saved = SaveTable(*Materializer, Table);
	CHECK(!Saved.IsEmpty());

	FShaderRuntimeCanonicalTable* Loaded = Materializer->CreateCanonicalTable();
	REQUIRE(Loaded != nullptr);
	ON_SCOPE_EXIT
	{
		Builder->Discard(Loaded);
	};
	{
		FMemoryReader Reader(Saved);
		Materializer->Serialize(Loaded, Reader);
		CHECK(!Reader.IsError());
		// The whole archive is read
		CHECK(Reader.AtEnd());
	}
	Builder->BuildDematerializationTree(Loaded);

	// Saving the loaded table gives the bytes the first save gave
	CHECK(SaveTable(*Materializer, Loaded) == Saved);
}

TEST_CASE("RenderCooker::ShaderMaterializerDXIL::A truncated table archive is an error", "[RenderCooker]")
{
	IShaderRuntimeMaterializer* Materializer = LoadAndFindMaterializer();
	if (!Materializer)
	{
		SKIP("The ShaderRuntime module registered no D3D shader runtime");
	}
	TUniquePtr<IShaderMaterializerBuilderDXIL> Builder = IShaderMaterializerBuilderDXIL::Create(*Materializer);
	REQUIRE(Builder.IsValid());

	FShaderRuntimeCanonicalTable* Table = Materializer->CreateCanonicalTable();
	REQUIRE(Table != nullptr);
	ON_SCOPE_EXIT
	{
		Builder->Discard(Table);
	};
	Builder->Commit(Table);
	const TArray<uint8> Saved = SaveTable(*Materializer, Table);
	// The archive starts with the decompressed size and the compressed bytes, so it is longer than any header alone
	REQUIRE(Saved.Num() > int32(sizeof(uint64)));

	// Cut in half, and cut one byte short of the end
	for (const int32 Length : { Saved.Num() / 2, Saved.Num() - 1 })
	{
		INFO("Archive cut to " << Length << " of " << Saved.Num() << " bytes");
		FShaderRuntimeCanonicalTable* Loaded = Materializer->CreateCanonicalTable();
		REQUIRE(Loaded != nullptr);
		ON_SCOPE_EXIT
		{
			Builder->Discard(Loaded);
		};

		const TArray<uint8> Cut(Saved.GetData(), Length);
		FMemoryReader Reader(Cut);
		Materializer->Serialize(Loaded, Reader);
		CHECK(Reader.IsError());
	}
}

} // namespace UE::Cook::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
