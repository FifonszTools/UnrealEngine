// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetProcessorManager.h"
#include "AssetProcessors/MetaHumanWardrobeItemProcessor.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetData.h"
#include "Blueprint/BlueprintSupport.h"
#include "BodySetupEnums.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Dom/JsonObject.h"
#include "Engine/CompositeDataTable.h"
#include "Engine/DataTable.h"
#include "Engine/EngineTypes.h"
#include "Engine/TextureDefines.h"
#include "Interfaces/IAssetProcessor.h"
#include "Internationalization/Text.h"
#include "ISemanticSearchModule.h"
#include "MaterialDomain.h"
#include "Misc/CString.h"
#include "Misc/ScopeExit.h"
#include "Sound/SoundWave.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/ReflectedTypeAccessors.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UObjectGlobals.h"

namespace UE::SemanticSearch::Private::Tests
{
	static const TCHAR* const BuiltInProcessorsStaticMeshPath = TEXT("/Script/Engine.StaticMesh");
	static const TCHAR* const BuiltInProcessorsSkeletalMeshPath = TEXT("/Script/Engine.SkeletalMesh");
	static const TCHAR* const BuiltInProcessorsTexturePath = TEXT("/Script/Engine.Texture");
	static const TCHAR* const BuiltInProcessorsMaterialPath = TEXT("/Script/Engine.Material");
	static const TCHAR* const BuiltInProcessorsMaterialInstancePath = TEXT("/Script/Engine.MaterialInstance");
	static const TCHAR* const BuiltInProcessorsBlueprintPath = TEXT("/Script/Engine.Blueprint");
	static const TCHAR* const BuiltInProcessorsDataAssetPath = TEXT("/Script/Engine.DataAsset");
	static const TCHAR* const BuiltInProcessorsSoundWavePath = TEXT("/Script/Engine.SoundWave");
	static const TCHAR* const BuiltInProcessorsPCGGraphPath = TEXT("/Script/PCG.PCGGraph");
	static const TCHAR* const BuiltInProcessorsWardrobeItemPath = TEXT("/Script/MetaHumanCharacterPalette.MetaHumanWardrobeItem");

	/** A built-in processor's root class and whether the module expects it to also handle subclasses. */
	struct FBuiltInProcessorsExpectation
	{
		const TCHAR* ClassPath;
		bool bSupportsDerivedClasses;
	};

	static const FBuiltInProcessorsExpectation BuiltInProcessorsExpectations[] =
	{
		{ BuiltInProcessorsStaticMeshPath, false },
		{ BuiltInProcessorsSkeletalMeshPath, false },
		{ BuiltInProcessorsTexturePath, true },
		{ BuiltInProcessorsMaterialPath, false },
		{ BuiltInProcessorsMaterialInstancePath, true },
		{ BuiltInProcessorsBlueprintPath, true },
		{ BuiltInProcessorsDataAssetPath, true },
		{ BuiltInProcessorsSoundWavePath, false },
		{ BuiltInProcessorsPCGGraphPath, false },
		{ BuiltInProcessorsWardrobeItemPath, false },
	};

	/** Synthetic asset of the given class carrying the given registry tags; never loaded or registered. */
	static FAssetData BuiltInProcessorsMakeAsset(const FTopLevelAssetPath& ClassPath, FAssetDataTagMap Tags = FAssetDataTagMap())
	{
		return FAssetData(
			FName(TEXT("/Game/SemanticSearchTests/BuiltInProcessorsFixture")),
			FName(TEXT("/Game/SemanticSearchTests")),
			FName(TEXT("BuiltInProcessorsFixture")),
			ClassPath,
			MoveTemp(Tags));
	}

	/**
	 * The processor the public manager resolves for the class, or null. Skips (with an info message) classes that are not
	 * loaded in this editor and the optional wardrobe item processor; a missing processor for any other loaded class is
	 * an error while the feature is enabled, since the enabled module registers the built-in processors.
	 */
	static TSharedPtr<IAssetProcessor> BuiltInProcessorsRequire(FAutomationTestBase& Test, const TCHAR* ClassPath)
	{
		if (!FindObject<UClass>(nullptr, ClassPath))
		{
			Test.AddInfo(FString::Printf(TEXT("Skipped %s: the class is not loaded in this editor."), ClassPath));
			return nullptr;
		}

		TSharedPtr<IAssetProcessor> Processor = FAssetProcessorManager::Get().GetProcessorForAsset(BuiltInProcessorsMakeAsset(FTopLevelAssetPath(ClassPath)));
		if (!Processor)
		{
			const bool bOptional = FCString::Strcmp(ClassPath, BuiltInProcessorsWardrobeItemPath) == 0;
			if (ISemanticSearchModule::IsEnabled() && !bOptional)
			{
				Test.AddError(FString::Printf(TEXT("The enabled module registers a built-in processor for %s."), ClassPath));
			}
			else
			{
				Test.AddInfo(FString::Printf(TEXT("Skipped %s: no processor is registered for it in this session."), ClassPath));
			}
		}
		return Processor;
	}

	/** Runs the processor's GetMetadata on a synthetic asset of AssetClassPath with the given tags. */
	static TSharedPtr<FJsonObject> BuiltInProcessorsGetMetadata(FAutomationTestBase& Test, const IAssetProcessor& Processor, const TCHAR* AssetClassPath, FAssetDataTagMap Tags)
	{
		const TSharedPtr<FJsonObject> Metadata = Processor.GetMetadata(MakeShared<FAssetData>(BuiltInProcessorsMakeAsset(FTopLevelAssetPath(AssetClassPath), MoveTemp(Tags))));
		Test.TestNotNull(TEXT("The processor returns a metadata object"), Metadata.Get());
		return Metadata;
	}

	static void BuiltInProcessorsTestField(FAutomationTestBase& Test, const FJsonObject& Metadata, const TCHAR* Key, const FString& Expected)
	{
		FString Value;
		if (Test.TestTrue(FString::Printf(TEXT("Metadata has the '%s' field"), Key), Metadata.TryGetStringField(Key, Value)))
		{
			Test.TestEqual(*FString::Printf(TEXT("The '%s' field holds the expected value"), Key), Value, Expected);
		}
	}

	static void BuiltInProcessorsTestNoField(FAutomationTestBase& Test, const FJsonObject& Metadata, const TCHAR* Key)
	{
		Test.TestFalse(FString::Printf(TEXT("Metadata has no '%s' field"), Key), Metadata.HasField(Key));
	}

	/** The raw registry value of an enumerator, as the asset registry stores enum properties. */
	static FString BuiltInProcessorsEnumName(const UEnum* Enum, int64 Value)
	{
		return Enum->GetNameStringByValue(Value);
	}

	/** The unlocalized display name of an enumerator, which processors write instead of the raw value. */
	static FString BuiltInProcessorsEnumDisplay(const UEnum* Enum, int64 Value)
	{
		return Enum->GetDisplayNameTextByValue(Value).BuildSourceString();
	}

	/** Handles TClass and its subclasses. Registered only for the duration of a test and never asked for a caption. */
	template<typename TClass>
	class TBuiltInProcessorsDerivedTestProcessor : public IAssetProcessor
	{
	public:
		constexpr virtual FStringView GetProcessSubBucketName() const override
		{
			return TEXT("BuiltInProcessorsDerivedTest");
		}

		virtual UClass& GetSupportedClass() const override
		{
			return *TClass::StaticClass();
		}

		virtual bool SupportDerivedClasses() const override
		{
			return true;
		}

		virtual TSharedPtr<FJsonObject> GetMetadata(const TSharedRef<const FAssetData>& InAsset) const override
		{
			return nullptr;
		}

		virtual void GenerateCaptionRequest(
			const TSharedRef<const FAssetData>& InAsset,
			bool bUseSlowPath,
			DerivedData::FRequestOwner& RequestOwner,
			FOnRequestComplete OnRequestComplete) const override
		{
		}
	};

	/**
	 * Stands in for a class that loads after the processors registered, such as a class of a module loaded on demand.
	 * Never linked or instantiated; the caller reparents it to UObject and marks it as garbage once done.
	 */
	static UClass* BuiltInProcessorsNewLateClass(UClass* SuperClass)
	{
		UPackage* Package = GetTransientPackage();
		UClass* Class = NewObject<UClass>(Package, MakeUniqueObjectName(Package, UClass::StaticClass(), FName("BuiltInProcessorsLateClass")), RF_Transient);
		Class->SetSuperStruct(SuperClass);
		return Class;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsSupportedClassTest,
	"System.SemanticSearch.BuiltInProcessors.SupportedClass",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsSupportedClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
	const TArray<TPair<UClass*, bool>> Roots = Manager.GetSupportedRootClasses();
	const TSet<FName> ClassNames = Manager.GetSupportedClassNames();
	const FARFilter Filter = Manager.MakeSupportedAssetFilter();

	for (const FBuiltInProcessorsExpectation& Expectation : BuiltInProcessorsExpectations)
	{
		const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, Expectation.ClassPath);
		if (!Processor)
		{
			continue;
		}

		UClass* Class = FindObject<UClass>(nullptr, Expectation.ClassPath);
		TestTrue(FString::Printf(TEXT("The processor resolved for %s reports that class as its supported class"), Expectation.ClassPath),
			&Processor->GetSupportedClass() == Class);
		TestTrue(FString::Printf(TEXT("The processor for %s handles subclasses exactly when the module expects it"), Expectation.ClassPath),
			Processor->SupportDerivedClasses() == Expectation.bSupportsDerivedClasses);
		TestTrue(FString::Printf(TEXT("%s is listed as a root class with the same subclass flag"), Expectation.ClassPath),
			Roots.Contains(TPair<UClass*, bool>(Class, Expectation.bSupportsDerivedClasses)));
		TestTrue(FString::Printf(TEXT("%s is listed among the supported class names"), Expectation.ClassPath),
			ClassNames.Contains(Class->GetFName()));
		TestTrue(FString::Printf(TEXT("The supported asset filter includes %s"), Expectation.ClassPath),
			Filter.ClassPaths.Contains(Class->GetClassPathName()));
	}

	if (!Filter.ClassPaths.IsEmpty())
	{
		TestTrue(TEXT("The supported asset filter only enumerates on-disk assets"), Filter.bIncludeOnlyOnDiskAssets);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsDerivedClassesTest,
	"System.SemanticSearch.BuiltInProcessors.DerivedClasses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsDerivedClassesTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	struct FDerivedCase
	{
		const TCHAR* RootPath;
		const TCHAR* DerivedPath;
		bool bExpectHandled;
	};
	const FDerivedCase Cases[] =
	{
		{ BuiltInProcessorsTexturePath, TEXT("/Script/Engine.Texture2D"), true },
		{ BuiltInProcessorsMaterialInstancePath, TEXT("/Script/Engine.MaterialInstanceConstant"), true },
		{ BuiltInProcessorsBlueprintPath, TEXT("/Script/Engine.AnimBlueprint"), true },
		{ BuiltInProcessorsDataAssetPath, TEXT("/Script/Engine.PrimaryDataAsset"), true },
		{ BuiltInProcessorsSoundWavePath, TEXT("/Script/Engine.SoundWaveProcedural"), false },
	};

	FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
	for (const FDerivedCase& Case : Cases)
	{
		const TSharedPtr<IAssetProcessor> RootProcessor = BuiltInProcessorsRequire(*this, Case.RootPath);
		if (!RootProcessor)
		{
			continue;
		}
		if (!FindObject<UClass>(nullptr, Case.DerivedPath))
		{
			AddInfo(FString::Printf(TEXT("Skipped %s: the class is not loaded in this editor."), Case.DerivedPath));
			continue;
		}

		const TSharedPtr<IAssetProcessor> DerivedProcessor = Manager.GetProcessorForAsset(BuiltInProcessorsMakeAsset(FTopLevelAssetPath(Case.DerivedPath)));
		if (Case.bExpectHandled)
		{
			TestTrue(FString::Printf(TEXT("%s resolves to the processor of its parent %s"), Case.DerivedPath, Case.RootPath),
				DerivedProcessor == RootProcessor);
		}
		else
		{
			TestFalse(FString::Printf(TEXT("%s has no processor, because the processor of %s excludes subclasses"), Case.DerivedPath, Case.RootPath),
				DerivedProcessor.IsValid());
		}
	}

	TestFalse(TEXT("A class without a registered processor resolves to no processor"),
		Manager.GetProcessorForAsset(BuiltInProcessorsMakeAsset(FTopLevelAssetPath(TEXT("/Script/SemanticSearchTests.BuiltInProcessorsMissingClass")))).IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsLateDerivedClassesTest,
	"System.SemanticSearch.BuiltInProcessors.LateDerivedClasses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsLateDerivedClassesTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;
	using FRootProcessor = TBuiltInProcessorsDerivedTestProcessor<UDataTable>;
	using FNestedRootProcessor = TBuiltInProcessorsDerivedTestProcessor<UCompositeDataTable>;

	FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
	for (const TPair<UClass*, bool>& Root : Manager.GetSupportedRootClasses())
	{
		if (Root.Key->IsChildOf(UDataTable::StaticClass()) || UDataTable::StaticClass()->IsChildOf(Root.Key))
		{
			AddInfo(FString::Printf(TEXT("Skipped: the processor of %s would handle the test classes."), *Root.Key->GetName()));
			return true;
		}
	}

	TArray<UClass*> TestClasses;
	ON_SCOPE_EXIT
	{
		// Unregistering while the test classes are still subclasses also drops the entries cached for them.
		Manager.UnregisterAssetProcessor<FNestedRootProcessor>();
		Manager.UnregisterAssetProcessor<FRootProcessor>();
		for (UClass* TestClass : TestClasses)
		{
			TestClass->SetSuperStruct(UObject::StaticClass());
			TestClass->MarkAsGarbage();
		}
	};

	const FAssetData EarlyAsset = BuiltInProcessorsMakeAsset(TestClasses.Add_GetRef(BuiltInProcessorsNewLateClass(UCompositeDataTable::StaticClass()))->GetClassPathName());
	TestFalse(TEXT("A class with no processor in its ancestry resolves to no processor"), Manager.GetProcessorForAsset(EarlyAsset).IsValid());

	Manager.RegisterAssetProcessor<FRootProcessor>();
	const TSharedPtr<IAssetProcessor> RootProcessor = Manager.GetProcessorForAsset(BuiltInProcessorsMakeAsset(UDataTable::StaticClass()->GetClassPathName()));
	if (!TestTrue(TEXT("The test root class resolves to its processor"), RootProcessor.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Registering a root replaces the cached miss of a subclass"), Manager.GetProcessorForAsset(EarlyAsset) == RootProcessor);

	const FAssetData LateAsset = BuiltInProcessorsMakeAsset(TestClasses.Add_GetRef(BuiltInProcessorsNewLateClass(UCompositeDataTable::StaticClass()))->GetClassPathName());
	TestTrue(TEXT("A subclass that loads after its root registered resolves to the root's processor"), Manager.GetProcessorForAsset(LateAsset) == RootProcessor);

	Manager.RegisterAssetProcessor<FNestedRootProcessor>();
	const TSharedPtr<IAssetProcessor> NestedRootProcessor =
		Manager.GetProcessorForAsset(BuiltInProcessorsMakeAsset(UCompositeDataTable::StaticClass()->GetClassPathName()));
	TestTrue(TEXT("The nested root class resolves to its own processor"), NestedRootProcessor.IsValid() && NestedRootProcessor != RootProcessor);

	const FAssetData LaterAsset = BuiltInProcessorsMakeAsset(TestClasses.Add_GetRef(BuiltInProcessorsNewLateClass(UCompositeDataTable::StaticClass()))->GetClassPathName());
	TestTrue(TEXT("A subclass that loads later resolves to its nearest root rather than a farther one"),
		Manager.GetProcessorForAsset(LaterAsset) == NestedRootProcessor);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsSubBucketNamesTest,
	"System.SemanticSearch.BuiltInProcessors.SubBucketNames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsSubBucketNamesTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
	const TArray<TPair<UClass*, bool>> Roots = Manager.GetSupportedRootClasses();
	if (Roots.IsEmpty())
	{
		if (ISemanticSearchModule::IsEnabled())
		{
			AddError(TEXT("The enabled module registers its built-in processors."));
		}
		else
		{
			AddInfo(TEXT("Skipped: no processor is registered in this session."));
		}
		return true;
	}

	TMap<FString, FString> BucketToClass;
	TSet<const IAssetProcessor*> SeenProcessors;
	for (const TPair<UClass*, bool>& Root : Roots)
	{
		const TSharedPtr<IAssetProcessor> Processor = Manager.GetProcessorForAsset(BuiltInProcessorsMakeAsset(Root.Key->GetClassPathName()));
		if (!TestTrue(FString::Printf(TEXT("Root class %s resolves to its processor"), *Root.Key->GetName()), Processor.IsValid()))
		{
			continue;
		}
		if (SeenProcessors.Contains(Processor.Get()))
		{
			continue;
		}
		SeenProcessors.Add(Processor.Get());

		const FString Bucket(Processor->GetProcessSubBucketName());
		TestFalse(FString::Printf(TEXT("The processor for %s has a sub-bucket name"), *Root.Key->GetName()), Bucket.IsEmpty());
		if (const FString* OtherClass = BucketToClass.Find(Bucket))
		{
			AddError(FString::Printf(TEXT("Every processor has its own sub-bucket name, but %s and %s share '%s'."), **OtherClass, *Root.Key->GetName(), *Bucket));
		}
		else
		{
			BucketToClass.Add(Bucket, Root.Key->GetName());
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsStaticMeshMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.StaticMeshMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsStaticMeshMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsStaticMeshPath);
	if (!Processor)
	{
		return true;
	}

	const UEnum* CollisionEnum = StaticEnum<ECollisionTraceFlag>();
	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("CollisionComplexity")), BuiltInProcessorsEnumName(CollisionEnum, CTF_UseComplexAsSimple));
	Tags.Add(FName(TEXT("CollisionPrims")), TEXT("3"));
	Tags.Add(FName(TEXT("DefaultCollision")), TEXT("BlockAll"));
	Tags.Add(FName(TEXT("NaniteEnabled")), TEXT("True"));
	Tags.Add(FName(TEXT("NaniteTriangles")), TEXT("1200"));
	Tags.Add(FName(TEXT("NaniteVertices")), TEXT("640"));
	Tags.Add(FName(TEXT("Triangles")), TEXT("12"));
	Tags.Add(FName(TEXT("Vertices")), TEXT("24"));
	Tags.Add(FName(TEXT("Bones")), TEXT("7"));

	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsStaticMeshPath, MoveTemp(Tags));
	if (!Metadata)
	{
		return true;
	}
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Collision Complexity"), BuiltInProcessorsEnumDisplay(CollisionEnum, CTF_UseComplexAsSimple));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Collision Primitives"), TEXT("3"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Default Collision"), TEXT("BlockAll"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Nanite Enabled"), TEXT("True"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Nanite Triangles"), TEXT("1200"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Nanite Vertices"), TEXT("640"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Triangles"), TEXT("12"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Vertices"), TEXT("24"));
	TestEqual(TEXT("Tags the static mesh processor does not describe are left out"), Metadata->Values.Num(), 8);

	FAssetDataTagMap UnknownTags;
	UnknownTags.Add(FName(TEXT("CollisionComplexity")), TEXT("BuiltInProcessorsUnknownValue"));
	const TSharedPtr<FJsonObject> UnknownMetadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsStaticMeshPath, MoveTemp(UnknownTags));
	if (UnknownMetadata)
	{
		BuiltInProcessorsTestField(*this, *UnknownMetadata, TEXT("Collision Complexity"), TEXT("BuiltInProcessorsUnknownValue"));
		BuiltInProcessorsTestNoField(*this, *UnknownMetadata, TEXT("Triangles"));
		TestEqual(TEXT("Only tags present on the asset become fields"), UnknownMetadata->Values.Num(), 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsSkeletalMeshMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.SkeletalMeshMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsSkeletalMeshMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsSkeletalMeshPath);
	if (!Processor)
	{
		return true;
	}

	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("Bones")), TEXT("65"));
	Tags.Add(FName(TEXT("MorphTargets")), TEXT("4"));
	Tags.Add(FName(TEXT("NaniteEnabled")), TEXT("False"));
	Tags.Add(FName(TEXT("NaniteTriangles")), TEXT("0"));
	Tags.Add(FName(TEXT("NaniteVertices")), TEXT("0"));
	Tags.Add(FName(TEXT("Triangles")), TEXT("5000"));
	Tags.Add(FName(TEXT("Vertices")), TEXT("2600"));
	Tags.Add(FName(TEXT("PhysicsAsset")), TEXT("/Game/Characters/PA_Hero.PA_Hero"));
	Tags.Add(FName(TEXT("Skeleton")), TEXT("/Game/Characters/SK_Hero_Skeleton.SK_Hero_Skeleton"));
	Tags.Add(FName(TEXT("CollisionPrims")), TEXT("3"));

	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsSkeletalMeshPath, MoveTemp(Tags));
	if (!Metadata)
	{
		return true;
	}
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Bones"), TEXT("65"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Morph Targets"), TEXT("4"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Nanite Enabled"), TEXT("False"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Nanite Triangles"), TEXT("0"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Nanite Vertices"), TEXT("0"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Triangles"), TEXT("5000"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Vertices"), TEXT("2600"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Physics Asset"), TEXT("/Game/Characters/PA_Hero.PA_Hero"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Skeleton"), TEXT("/Game/Characters/SK_Hero_Skeleton.SK_Hero_Skeleton"));
	BuiltInProcessorsTestNoField(*this, *Metadata, TEXT("Collision Primitives"));
	TestEqual(TEXT("Tags the skeletal mesh processor does not describe are left out"), Metadata->Values.Num(), 9);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsTextureMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.TextureMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsTextureMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsTexturePath);
	if (!Processor)
	{
		return true;
	}

	const UEnum* AddressEnum = StaticEnum<TextureAddress>();
	const UEnum* CompressionEnum = StaticEnum<TextureCompressionSettings>();
	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("Dimensions")), TEXT("512x256"));
	Tags.Add(FName(TEXT("MaxTextureSize")), TEXT("2048"));
	Tags.Add(FName(TEXT("AddressX")), BuiltInProcessorsEnumName(AddressEnum, TA_Clamp));
	Tags.Add(FName(TEXT("AddressY")), BuiltInProcessorsEnumName(AddressEnum, TA_Mirror));
	Tags.Add(FName(TEXT("AddressZ")), BuiltInProcessorsEnumName(AddressEnum, TA_Wrap));
	Tags.Add(FName(TEXT("AddressMode")), BuiltInProcessorsEnumName(AddressEnum, TA_Clamp));
	Tags.Add(FName(TEXT("CompressionSettings")), BuiltInProcessorsEnumName(CompressionEnum, TC_Normalmap));
	Tags.Add(FName(TEXT("SRGB")), TEXT("False"));
	Tags.Add(FName(TEXT("VirtualTextureStreaming")), TEXT("True"));

	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, TEXT("/Script/Engine.Texture2D"), MoveTemp(Tags));
	if (!Metadata)
	{
		return true;
	}
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Dimensions"), TEXT("512x256"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("MaxTextureSize"), TEXT("2048"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("X-axis Tiling Method"), BuiltInProcessorsEnumDisplay(AddressEnum, TA_Clamp));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Y-axis Tiling Method"), BuiltInProcessorsEnumDisplay(AddressEnum, TA_Mirror));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Z-axis Tiling Method"), BuiltInProcessorsEnumDisplay(AddressEnum, TA_Wrap));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Tiling Method"), BuiltInProcessorsEnumDisplay(AddressEnum, TA_Clamp));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Compression Settings"), BuiltInProcessorsEnumDisplay(CompressionEnum, TC_Normalmap));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("sRGB"), TEXT("False"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Virtual Texture Streaming"), TEXT("True"));
	TestEqual(TEXT("Every texture tag becomes one field"), Metadata->Values.Num(), 9);

	FAssetDataTagMap UnlimitedTags;
	UnlimitedTags.Add(FName(TEXT("MaxTextureSize")), TEXT("0"));
	const TSharedPtr<FJsonObject> UnlimitedMetadata = BuiltInProcessorsGetMetadata(*this, *Processor, TEXT("/Script/Engine.Texture2D"), MoveTemp(UnlimitedTags));
	if (UnlimitedMetadata)
	{
		BuiltInProcessorsTestNoField(*this, *UnlimitedMetadata, TEXT("MaxTextureSize"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsMaterialMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.MaterialMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsMaterialMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsMaterialPath);
	if (!Processor)
	{
		return true;
	}

	const UEnum* DomainEnum = StaticEnum<EMaterialDomain>();
	const UEnum* BlendEnum = StaticEnum<EBlendMode>();
	const UEnum* ShadingEnum = StaticEnum<EMaterialShadingModel>();
	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("MaterialDomain")), BuiltInProcessorsEnumName(DomainEnum, MD_DeferredDecal));
	Tags.Add(FName(TEXT("BlendMode")), BuiltInProcessorsEnumName(BlendEnum, BLEND_Masked));
	Tags.Add(FName(TEXT("ShadingModel")), BuiltInProcessorsEnumName(ShadingEnum, MSM_Subsurface));
	Tags.Add(FName(TEXT("ShadingModels")), FString::Printf(TEXT("(ShadingModelField=%d)"), (1 << MSM_DefaultLit) | (1 << MSM_Subsurface)));
	Tags.Add(FName(TEXT("MaterialDecalResponse")), TEXT("BuiltInProcessorsUnknownResponse"));
	Tags.Add(FName(TEXT("HasSceneColor")), TEXT("True"));
	Tags.Add(FName(TEXT("HasPerInstanceRandom")), TEXT("False"));
	Tags.Add(FName(TEXT("HasPerInstanceCustomData")), TEXT("True"));
	Tags.Add(FName(TEXT("HasVertexInterpolator")), TEXT("False"));

	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsMaterialPath, MoveTemp(Tags));
	if (!Metadata)
	{
		return true;
	}
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Material Domain"), BuiltInProcessorsEnumDisplay(DomainEnum, MD_DeferredDecal));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Blend Mode"), BuiltInProcessorsEnumDisplay(BlendEnum, BLEND_Masked));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Shading Model"), BuiltInProcessorsEnumDisplay(ShadingEnum, MSM_Subsurface));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Shading Models"),
		BuiltInProcessorsEnumDisplay(ShadingEnum, MSM_DefaultLit) + TEXT(", ") + BuiltInProcessorsEnumDisplay(ShadingEnum, MSM_Subsurface));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Decal Response"), TEXT("BuiltInProcessorsUnknownResponse"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Has Scene Color"), TEXT("True"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Has Per Instance Random"), TEXT("False"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Has Per Instance Custom Data"), TEXT("True"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Has Vertex Interpolator"), TEXT("False"));
	BuiltInProcessorsTestNoField(*this, *Metadata, TEXT("Translucency Lighting Mode"));
	TestEqual(TEXT("Every material tag becomes one field"), Metadata->Values.Num(), 9);

	FAssetDataTagMap NoModelTags;
	NoModelTags.Add(FName(TEXT("ShadingModels")), TEXT("(ShadingModelField=0)"));
	const TSharedPtr<FJsonObject> NoModelMetadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsMaterialPath, MoveTemp(NoModelTags));
	if (NoModelMetadata)
	{
		BuiltInProcessorsTestNoField(*this, *NoModelMetadata, TEXT("Shading Models"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsMaterialInstanceMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.MaterialInstanceMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsMaterialInstanceMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsMaterialInstancePath);
	if (!Processor)
	{
		return true;
	}

	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("Parent")), TEXT("/Game/Materials/M_Base.M_Base"));
	Tags.Add(FName(TEXT("HasSceneColor")), TEXT("False"));
	Tags.Add(FName(TEXT("HasPerInstanceRandom")), TEXT("True"));
	Tags.Add(FName(TEXT("HasPerInstanceCustomData")), TEXT("False"));
	Tags.Add(FName(TEXT("HasVertexInterpolator")), TEXT("True"));
	Tags.Add(FName(TEXT("BlendMode")), TEXT("BLEND_Opaque"));

	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, TEXT("/Script/Engine.MaterialInstanceConstant"), MoveTemp(Tags));
	if (!Metadata)
	{
		return true;
	}
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Parent"), TEXT("/Game/Materials/M_Base.M_Base"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Has Scene Color"), TEXT("False"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Has Per Instance Random"), TEXT("True"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Has Per Instance Custom Data"), TEXT("False"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Has Vertex Interpolator"), TEXT("True"));
	BuiltInProcessorsTestNoField(*this, *Metadata, TEXT("Blend Mode"));
	TestEqual(TEXT("Tags the material instance processor does not describe are left out"), Metadata->Values.Num(), 5);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsBlueprintMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.BlueprintMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsBlueprintMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsBlueprintPath);
	if (!Processor)
	{
		return true;
	}

	FAssetDataTagMap Tags;
	Tags.Add(FBlueprintTags::ParentClassPath, TEXT("/Script/Engine.Actor"));
	Tags.Add(FBlueprintTags::NativeParentClassPath, TEXT("/Script/Engine.Pawn"));
	Tags.Add(FBlueprintTags::BlueprintType, TEXT("BPTYPE_Normal"));
	Tags.Add(FBlueprintTags::BlueprintDescription, TEXT("A door that opens when a player is near"));
	Tags.Add(FBlueprintTags::BlueprintCategory, TEXT("Gameplay"));
	Tags.Add(FBlueprintTags::IsDataOnly, TEXT("False"));
	Tags.Add(FBlueprintTags::NumReplicatedProperties, TEXT("2"));
	Tags.Add(FBlueprintTags::NumNativeComponents, TEXT("1"));
	Tags.Add(FBlueprintTags::NumBlueprintComponents, TEXT("3"));
	Tags.Add(FBlueprintTags::ImplementedInterfaces, TEXT("(Interfaces=)"));
	Tags.Add(FBlueprintTags::GeneratedClassPath, TEXT("/Game/Blueprints/BP_Door.BP_Door_C"));

	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsBlueprintPath, MoveTemp(Tags));
	if (!Metadata)
	{
		return true;
	}
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Parent Class"), TEXT("/Script/Engine.Actor"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Native Parent Class"), TEXT("/Script/Engine.Pawn"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Blueprint Type"), TEXT("BPTYPE_Normal"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Description"), TEXT("A door that opens when a player is near"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Category"), TEXT("Gameplay"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Is Data Only"), TEXT("False"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Replicated Properties"), TEXT("2"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Native Components"), TEXT("1"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Blueprint Components"), TEXT("3"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Implemented Interfaces"), TEXT("(Interfaces=)"));
	TestEqual(TEXT("Tags the blueprint processor does not describe, such as the generated class, are left out"), Metadata->Values.Num(), 10);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsDataAssetMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.DataAssetMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsDataAssetMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsDataAssetPath);
	if (!Processor)
	{
		return true;
	}

	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("Rarity")), TEXT("Epic"));
	Tags.Add(FName(TEXT("MaxStack")), TEXT("16"));
	Tags.Add(FName(TEXT("AssetImportData")), TEXT("[{\"RelativeFilename\":\"Item.json\"}]"));

	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, TEXT("/Script/Engine.PrimaryDataAsset"), MoveTemp(Tags));
	if (!Metadata)
	{
		return true;
	}
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Class"), TEXT("PrimaryDataAsset"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Rarity"), TEXT("Epic"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("MaxStack"), TEXT("16"));
	BuiltInProcessorsTestNoField(*this, *Metadata, TEXT("AssetImportData"));
	TestEqual(TEXT("The concrete class plus each searchable tag become fields"), Metadata->Values.Num(), 3);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsAudioMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.AudioMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsAudioMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsSoundWavePath);
	if (!Processor)
	{
		return true;
	}

	const UEnum* CompressionEnum = StaticEnum<ESoundAssetCompressionType>();
	const int64 Adpcm = static_cast<int64>(ESoundAssetCompressionType::ADPCM);
	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("NumChannels")), TEXT("2"));
	Tags.Add(FName(TEXT("SampleRate")), TEXT("48000"));
	Tags.Add(FName(TEXT("ImportedSampleRate")), TEXT("44100"));
	Tags.Add(FName(TEXT("CompressionQuality")), TEXT("40"));
	Tags.Add(FName(TEXT("SoundAssetCompressionType")), BuiltInProcessorsEnumName(CompressionEnum, Adpcm));
	Tags.Add(FName(TEXT("Duration")), TEXT("1.5"));

	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsSoundWavePath, MoveTemp(Tags));
	if (!Metadata)
	{
		return true;
	}
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Channels"), TEXT("2"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Sample Rate"), TEXT("48000"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Imported Sample Rate"), TEXT("44100"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Compression Quality"), TEXT("40"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Compression Type"), BuiltInProcessorsEnumDisplay(CompressionEnum, Adpcm));
	TestEqual(TEXT("Tags the audio processor does not describe are left out"), Metadata->Values.Num(), 5);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsPCGGraphMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.PCGGraphMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsPCGGraphMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsPCGGraphPath);
	if (!Processor)
	{
		return true;
	}

	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("bOverrideTitle")), TEXT("True"));
	Tags.Add(FName(TEXT("Title")), TEXT("Forest Scatter"));
	Tags.Add(FName(TEXT("Category")), TEXT("Biomes"));
	Tags.Add(FName(TEXT("bIsTemplate")), TEXT("False"));
	Tags.Add(FName(TEXT("GraphUsageContext")), TEXT("Standard"));

	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsPCGGraphPath, MoveTemp(Tags));
	if (!Metadata)
	{
		return true;
	}
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Title"), TEXT("Forest Scatter"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Category"), TEXT("Biomes"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Is Template"), TEXT("False"));
	BuiltInProcessorsTestField(*this, *Metadata, TEXT("Usage"), TEXT("Standard"));
	TestEqual(TEXT("The override flag itself is not a field"), Metadata->Values.Num(), 4);

	FAssetDataTagMap DefaultTitleTags;
	DefaultTitleTags.Add(FName(TEXT("bOverrideTitle")), TEXT("False"));
	DefaultTitleTags.Add(FName(TEXT("Title")), TEXT("Forest Scatter"));
	const TSharedPtr<FJsonObject> DefaultTitleMetadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsPCGGraphPath, MoveTemp(DefaultTitleTags));
	if (DefaultTitleMetadata)
	{
		BuiltInProcessorsTestNoField(*this, *DefaultTitleMetadata, TEXT("Title"));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsWardrobeItemMetadataTest,
	"System.SemanticSearch.BuiltInProcessors.WardrobeItemMetadata",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsWardrobeItemMetadataTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	// Without the MetaHuman class only registration goes untested: these methods never touch the class, unlike GetSupportedClass.
	TSharedPtr<IAssetProcessor> Processor = BuiltInProcessorsRequire(*this, BuiltInProcessorsWardrobeItemPath);
	if (!Processor)
	{
		AddInfo(TEXT("Checking a wardrobe item processor built by the test instead of a registered one."));
		Processor = MakeShared<UE::SemanticSearch::Private::FMetaHumanWardrobeItemProcessor>();
	}

	FAssetDataTagMap Tags;
	Tags.Add(FName(TEXT("Category")), TEXT("Hair"));
	const TSharedPtr<FJsonObject> Metadata = BuiltInProcessorsGetMetadata(*this, *Processor, BuiltInProcessorsWardrobeItemPath, MoveTemp(Tags));
	if (Metadata)
	{
		TestEqual(TEXT("Wardrobe items describe themselves through their thumbnail, so their metadata has no fields"), Metadata->Values.Num(), 0);
	}
	const FString UserPrompt = Processor->GetUserPrompt(MakeShared<FAssetData>(BuiltInProcessorsMakeAsset(FTopLevelAssetPath(BuiltInProcessorsWardrobeItemPath))));
	TestTrue(TEXT("The wardrobe prompt has rules for grooms"), UserPrompt.Contains(TEXT("Groom Assets:")));
	TestTrue(TEXT("The wardrobe prompt has rules for clothing"), UserPrompt.Contains(TEXT("Clothing Assets:")));
	TestFalse(TEXT("The wardrobe processor handles only its exact class"), Processor->SupportDerivedClasses());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchBuiltInProcessorsBasicShapeTest,
	"System.SemanticSearch.BuiltInProcessors.BasicShape",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchBuiltInProcessorsBasicShapeTest::RunTest(const FString& Parameters)
{
	using namespace UE::SemanticSearch;
	using namespace UE::SemanticSearch::Private::Tests;

	const TSharedPtr<IAssetProcessor> StaticMeshProcessor = BuiltInProcessorsRequire(*this, BuiltInProcessorsStaticMeshPath);
	if (!StaticMeshProcessor)
	{
		return true;
	}
	const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
	if (!Cube.IsValid())
	{
		AddInfo(TEXT("Skipped: /Engine/BasicShapes/Cube is not in the asset registry."));
		return true;
	}

	const TSharedPtr<IAssetProcessor> Processor = FAssetProcessorManager::Get().GetProcessorForAsset(Cube);
	TestTrue(TEXT("A registered static mesh resolves to the static mesh processor"), Processor == StaticMeshProcessor);
	if (!Processor)
	{
		return true;
	}

	const TSharedPtr<FJsonObject> Metadata = Processor->GetMetadata(MakeShared<FAssetData>(Cube));
	if (!TestNotNull(TEXT("The processor returns a metadata object for a registered asset"), Metadata.Get()))
	{
		return true;
	}

	struct FRawField
	{
		const TCHAR* Tag;
		const TCHAR* Key;
	};
	const FRawField RawFields[] =
	{
		{ TEXT("CollisionPrims"), TEXT("Collision Primitives") },
		{ TEXT("DefaultCollision"), TEXT("Default Collision") },
		{ TEXT("NaniteEnabled"), TEXT("Nanite Enabled") },
		{ TEXT("NaniteTriangles"), TEXT("Nanite Triangles") },
		{ TEXT("NaniteVertices"), TEXT("Nanite Vertices") },
		{ TEXT("Triangles"), TEXT("Triangles") },
		{ TEXT("Vertices"), TEXT("Vertices") },
	};
	for (const FRawField& Field : RawFields)
	{
		FString TagValue;
		if (Cube.GetTagValue(FName(Field.Tag), TagValue))
		{
			BuiltInProcessorsTestField(*this, *Metadata, Field.Key, TagValue);
		}
		else
		{
			BuiltInProcessorsTestNoField(*this, *Metadata, Field.Key);
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
