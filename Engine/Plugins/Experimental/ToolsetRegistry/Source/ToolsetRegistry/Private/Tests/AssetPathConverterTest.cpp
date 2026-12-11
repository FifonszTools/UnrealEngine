// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetPathConverterTest.h"

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/AutomationTest.h"

#include "ToolsetRegistry/JsonValueOrError.h"
#include "ToolsetRegistry/ToolsetJson.h"
#include "Tests/ToolCallTestHelpers.h"
#include "UObject/Class.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace
{
	const TCHAR* const SampleAssetPath = TEXT("/Engine/BasicShapes/Cube.Cube");
	const TCHAR* const SamplePackagePath = TEXT("/Engine/BasicShapes/Cube");

	FProperty* FindTestProperty(const TCHAR* Name)
	{
		return FAssetPathConverterTest::StaticStruct()->FindPropertyByName(Name);
	}

	TSharedRef<FJsonValue> MakePathObject(const FString& Path)
	{
		const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TEXT("assetPath"), Path);
		return MakeShared<FJsonValueObject>(Object);
	}
}

BEGIN_DEFINE_SPEC(FToolsetAssetPathConverterSpec, "AIAssistant.ToolsetRegistry.AssetPathConverterSpec",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	void TestAssetPathData(const TSharedPtr<FJsonValue>& Json, const FString& ExpectedPath, const TCHAR* ExpectedKind);
END_DEFINE_SPEC(FToolsetAssetPathConverterSpec)

/** @param ExpectedKind Null when the object must carry no kind, as for an empty path */
void FToolsetAssetPathConverterSpec::TestAssetPathData(const TSharedPtr<FJsonValue>& Json, const FString& ExpectedPath, const TCHAR* ExpectedKind)
{
	const TSharedPtr<FJsonObject>* Object = nullptr;
	if (!TestTrue("An object", Json.IsValid() && Json->TryGetObject(Object) && Object) || !Object)
	{
		return;
	}
	FString Path;
	TestTrue("Has a path", (*Object)->TryGetStringField(TEXT("assetPath"), Path));
	TestEqual("The path", Path, ExpectedPath);
	FString Kind;
	if (ExpectedKind)
	{
		TestTrue("Has a kind", (*Object)->TryGetStringField(TEXT("kind"), Kind));
		TestEqual("The kind", Kind, FString(ExpectedKind));
	}
	else
	{
		TestFalse("Has no kind", (*Object)->HasField(TEXT("kind")));
	}
}

void FToolsetAssetPathConverterSpec::Define()
{
	using namespace UE::ToolsetRegistry::Internal::ToolsetJson;

	It("Publishes an object schema with an assetPath string and a read-only kind", [this]()
	{
		const TSharedPtr<FJsonObject> Schema = PropertyToJsonSchema(FindTestProperty(TEXT("TestAssetPath")));
		if (!TestTrue("Schema", Schema.IsValid()))
		{
			return;
		}
		FString Type;
		TestTrue("Type", Schema->TryGetStringField(TEXT("type"), Type));
		TestEqual("Type", Type, FString(TEXT("object")));
		TestFalse("No type-level description", Schema->HasField(TEXT("description")));

		const TSharedPtr<FJsonObject>* Properties = nullptr;
		if (!TestTrue("Properties", Schema->TryGetObjectField(TEXT("properties"), Properties) && Properties) || !Properties)
		{
			return;
		}
		const TSharedPtr<FJsonObject>* Path = nullptr;
		if (TestTrue("assetPath", (*Properties)->TryGetObjectField(TEXT("assetPath"), Path) && Path) && Path)
		{
			TestEqual("assetPath is a string", (*Path)->GetStringField(TEXT("type")), FString(TEXT("string")));
			TestFalse("assetPath has no default", (*Path)->HasField(TEXT("default")));
		}
		const TSharedPtr<FJsonObject>* Kind = nullptr;
		if (TestTrue("kind", (*Properties)->TryGetObjectField(TEXT("kind"), Kind) && Kind) && Kind)
		{
			TestTrue("kind is read-only", (*Kind)->GetBoolField(TEXT("readOnly")));
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			if (TestTrue("kind lists its values", (*Kind)->TryGetArrayField(TEXT("enum"), Values) && Values && Values->Num() == 2) && Values)
			{
				TestEqual("package", (*Values)[0]->AsString(), FString(TEXT("package")));
				TestEqual("asset", (*Values)[1]->AsString(), FString(TEXT("asset")));
			}
		}
		const TArray<TSharedPtr<FJsonValue>>* Required = nullptr;
		if (TestTrue("required", Schema->TryGetArrayField(TEXT("required"), Required) && Required && Required->Num() == 1) && Required)
		{
			TestEqual("Only assetPath is required", (*Required)[0]->AsString(), FString(TEXT("assetPath")));
		}
	});

	It("Leaves an asset path property's description to the property itself", [this]()
	{
		const TSharedPtr<FJsonObject> Documented = StructToJsonSchema(FAssetPathConverterTest::StaticStruct(), false);
		const TSharedPtr<FJsonObject>* Properties = nullptr;
		if (!TestTrue("properties", Documented.IsValid() && Documented->TryGetObjectField(TEXT("properties"), Properties) && Properties) || !Properties)
		{
			return;
		}
		const TSharedPtr<FJsonObject>* DocumentedPath = nullptr;
		if (TestTrue("testDocumentedAssetPath", (*Properties)->TryGetObjectField(TEXT("testDocumentedAssetPath"), DocumentedPath) && DocumentedPath) && DocumentedPath)
		{
			FString Description;
			TestTrue("Has description", (*DocumentedPath)->TryGetStringField(TEXT("description"), Description));
			TestEqual("Description", Description, FString(TEXT("TestDocumentedAssetPathDesc")));
		}
	});

	It("Converts an asset path to and from a path object, saying it names an asset", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPath"));
		FAssetPathConverterTest TestIn;
		TestIn.TestAssetPath = FTopLevelAssetPath(SampleAssetPath);

		const TSharedPtr<FJsonValue> OutJson = PropertyToJsonData(Property, &TestIn.TestAssetPath);
		TestAssetPathData(OutJson, SampleAssetPath, TEXT("asset"));

		// What a tool returned goes back in as it is, kind included
		FAssetPathConverterTest TestOut;
		TestTrue("Read back", JsonDataToProperty(OutJson, Property, &TestOut.TestAssetPath));
		TestEqual("Same path", TestOut.TestAssetPath, TestIn.TestAssetPath);
	});

	It("Converts a package path to and from a path object, saying it names a package", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPath"));
		FAssetPathConverterTest TestIn;
		TestIn.TestAssetPath = FTopLevelAssetPath(FName(SamplePackagePath), NAME_None);

		const TSharedPtr<FJsonValue> OutJson = PropertyToJsonData(Property, &TestIn.TestAssetPath);
		TestAssetPathData(OutJson, SamplePackagePath, TEXT("package"));

		FAssetPathConverterTest TestOut;
		TestTrue("Read back", JsonDataToProperty(OutJson, Property, &TestOut.TestAssetPath));
		TestEqual("Package alone", TestOut.TestAssetPath, FTopLevelAssetPath(FName(SamplePackagePath), NAME_None));
	});

	It("Writes an empty path as an empty path string with no kind, and reads empty forms as an empty path", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPath"));
		FAssetPathConverterTest Empty;
		const TSharedPtr<FJsonValue> EmptyJson = PropertyToJsonData(Property, &Empty.TestAssetPath);
		TestAssetPathData(EmptyJson, FString(), nullptr);

		const TSharedPtr<FJsonValue> EmptyForms[] = {
			EmptyJson,
			MakeShared<FJsonValueNull>(),
			MakeShared<FJsonValueString>(FString()),
			MakeShared<FJsonValueString>(TEXT("None")),
		};
		for (const TSharedPtr<FJsonValue>& EmptyForm : EmptyForms)
		{
			FAssetPathConverterTest TestOut;
			TestOut.TestAssetPath = FTopLevelAssetPath(SampleAssetPath);
			TestTrue("Read", JsonDataToProperty(EmptyForm, Property, &TestOut.TestAssetPath));
			TestTrue("As an empty path", TestOut.TestAssetPath.IsNull());
		}
	});

	It("Takes a bare path string as well as a path object", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPath"));
		FAssetPathConverterTest TestOut;
		TestTrue("Asset path string", JsonDataToProperty(MakeShared<FJsonValueString>(SampleAssetPath), Property, &TestOut.TestAssetPath));
		TestEqual("Asset path", TestOut.TestAssetPath, FTopLevelAssetPath(SampleAssetPath));
		TestTrue("Package path string", JsonDataToProperty(MakeShared<FJsonValueString>(SamplePackagePath), Property, &TestOut.TestAssetPath));
		TestEqual("Package path", TestOut.TestAssetPath, FTopLevelAssetPath(FName(SamplePackagePath), NAME_None));
	});

	It("Reads the path alone, whatever kind comes with it", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPath"));
		const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TEXT("assetPath"), SampleAssetPath);
		Object->SetStringField(TEXT("kind"), TEXT("package"));

		FAssetPathConverterTest TestOut;
		TestTrue("Read", JsonDataToProperty(MakeShared<FJsonValueObject>(Object), Property, &TestOut.TestAssetPath));
		TestEqual("The asset the path names", TestOut.TestAssetPath, FTopLevelAssetPath(SampleAssetPath));
	});

	It("Keys a map by the path string", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPathKeys"));
		FAssetPathConverterTest TestIn;
		TestIn.TestAssetPathKeys.Add(FTopLevelAssetPath(SampleAssetPath), 1);
		TestIn.TestAssetPathKeys.Add(FTopLevelAssetPath(FName(SamplePackagePath), NAME_None), 2);

		const TSharedPtr<FJsonValue> OutJson = PropertyToJsonData(Property, &TestIn.TestAssetPathKeys);
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!TestTrue("An object", OutJson.IsValid() && OutJson->TryGetObject(Object) && Object) || !Object)
		{
			return;
		}
		TestEqual("Two keys", (*Object)->Values.Num(), 2);
		TestTrue("Keyed by the asset path", (*Object)->HasField(SampleAssetPath));
		TestTrue("Keyed by the package path", (*Object)->HasField(SamplePackagePath));

		FAssetPathConverterTest TestOut;
		TestTrue("Read back", JsonDataToProperty(OutJson, Property, &TestOut.TestAssetPathKeys));
		TestEqual("Two entries", TestOut.TestAssetPathKeys.Num(), 2);
		TestEqual("Asset entry", TestOut.TestAssetPathKeys.FindRef(FTopLevelAssetPath(SampleAssetPath)), 1);
		TestEqual("Package entry", TestOut.TestAssetPathKeys.FindRef(FTopLevelAssetPath(FName(SamplePackagePath), NAME_None)), 2);
	});

	It("Refuses a map key that is not a full path", [this]()
	{
		const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetNumberField(TEXT("Cube"), 1);

		FAssetPathConverterTest TestOut;
		TestFalse("Refused", JsonDataToProperty(MakeShared<FJsonValueObject>(Object),
			FindTestProperty(TEXT("TestAssetPathKeys")), &TestOut.TestAssetPathKeys));
	});

	It("Converts the values of a map to and from path objects, an empty path included", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPathValues"));
		FAssetPathConverterTest TestIn;
		TestIn.TestAssetPathValues.Add(TEXT("Asset"), FTopLevelAssetPath(SampleAssetPath));
		TestIn.TestAssetPathValues.Add(TEXT("Package"), FTopLevelAssetPath(FName(SamplePackagePath), NAME_None));
		TestIn.TestAssetPathValues.Add(TEXT("Empty"), FTopLevelAssetPath());

		const TSharedPtr<FJsonValue> OutJson = PropertyToJsonData(Property, &TestIn.TestAssetPathValues);
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!TestTrue("An object", OutJson.IsValid() && OutJson->TryGetObject(Object) && Object) || !Object)
		{
			return;
		}
		TestEqual("Three values", (*Object)->Values.Num(), 3);
		TestAssetPathData((*Object)->TryGetField(TEXT("Asset")), SampleAssetPath, TEXT("asset"));
		TestAssetPathData((*Object)->TryGetField(TEXT("Package")), SamplePackagePath, TEXT("package"));
		TestAssetPathData((*Object)->TryGetField(TEXT("Empty")), FString(), nullptr);

		FAssetPathConverterTest TestOut;
		TestTrue("Read back", JsonDataToProperty(OutJson, Property, &TestOut.TestAssetPathValues));
		TestTrue("Same entries, the empty path kept", TestOut.TestAssetPathValues.OrderIndependentCompareEqual(TestIn.TestAssetPathValues));
	});

	It("Converts an array to and from path objects, in order", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPathArray"));
		FAssetPathConverterTest TestIn;
		TestIn.TestAssetPathArray.Add(FTopLevelAssetPath(SampleAssetPath));
		TestIn.TestAssetPathArray.Add(FTopLevelAssetPath());
		TestIn.TestAssetPathArray.Add(FTopLevelAssetPath(FName(SamplePackagePath), NAME_None));

		const TSharedPtr<FJsonValue> OutJson = PropertyToJsonData(Property, &TestIn.TestAssetPathArray);
		const TArray<TSharedPtr<FJsonValue>>* Elements = nullptr;
		if (!TestTrue("An array of three", OutJson.IsValid() && OutJson->TryGetArray(Elements) && Elements && Elements->Num() == 3) || !Elements)
		{
			return;
		}
		TestAssetPathData((*Elements)[0], SampleAssetPath, TEXT("asset"));
		TestAssetPathData((*Elements)[1], FString(), nullptr);
		TestAssetPathData((*Elements)[2], SamplePackagePath, TEXT("package"));

		FAssetPathConverterTest TestOut;
		TestTrue("Read back", JsonDataToProperty(OutJson, Property, &TestOut.TestAssetPathArray));
		TestTrue("Same paths in the same order", TestOut.TestAssetPathArray == TestIn.TestAssetPathArray);

		// Path strings are taken for elements as they are for a single path
		const TSharedPtr<FJsonValue> Strings = MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>{
			MakeShared<FJsonValueString>(SampleAssetPath), MakeShared<FJsonValueString>(SamplePackagePath) });
		FAssetPathConverterTest FromStrings;
		TestTrue("Read path strings", JsonDataToProperty(Strings, Property, &FromStrings.TestAssetPathArray));
		if (TestEqual("Two paths", FromStrings.TestAssetPathArray.Num(), 2))
		{
			TestEqual("Asset", FromStrings.TestAssetPathArray[0], FTopLevelAssetPath(SampleAssetPath));
			TestEqual("Package", FromStrings.TestAssetPathArray[1], FTopLevelAssetPath(FName(SamplePackagePath), NAME_None));
		}
	});

	It("Refuses an array when one of its elements is not a full path", [this]()
	{
		const TSharedPtr<FJsonValue> Elements = MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>{
			MakePathObject(SampleAssetPath), MakePathObject(TEXT("Cube.Cube")) });

		FAssetPathConverterTest TestOut;
		TestFalse("Refused", JsonDataToProperty(Elements, FindTestProperty(TEXT("TestAssetPathArray")), &TestOut.TestAssetPathArray));
	});

	It("Converts a set to and from an array of path objects", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPathSet"));
		FAssetPathConverterTest TestIn;
		TestIn.TestAssetPathSet.Add(FTopLevelAssetPath(SampleAssetPath));
		TestIn.TestAssetPathSet.Add(FTopLevelAssetPath(FName(SamplePackagePath), NAME_None));

		const TSharedPtr<FJsonValue> OutJson = PropertyToJsonData(Property, &TestIn.TestAssetPathSet);
		const TArray<TSharedPtr<FJsonValue>>* Elements = nullptr;
		if (!TestTrue("An array of two", OutJson.IsValid() && OutJson->TryGetArray(Elements) && Elements && Elements->Num() == 2) || !Elements)
		{
			return;
		}
		// A set has no order to rely on
		for (const TSharedPtr<FJsonValue>& Element : *Elements)
		{
			const TSharedPtr<FJsonObject>* ElementObject = nullptr;
			const bool bAsset = Element.IsValid() && Element->TryGetObject(ElementObject) && ElementObject
				&& (*ElementObject)->GetStringField(TEXT("assetPath")) == SampleAssetPath;
			TestAssetPathData(Element, bAsset ? SampleAssetPath : SamplePackagePath, bAsset ? TEXT("asset") : TEXT("package"));
		}

		FAssetPathConverterTest TestOut;
		TestTrue("Read back", JsonDataToProperty(OutJson, Property, &TestOut.TestAssetPathSet));
		TestEqual("Two paths", TestOut.TestAssetPathSet.Num(), 2);
		TestTrue("The asset", TestOut.TestAssetPathSet.Contains(FTopLevelAssetPath(SampleAssetPath)));
		TestTrue("The package", TestOut.TestAssetPathSet.Contains(FTopLevelAssetPath(FName(SamplePackagePath), NAME_None)));
	});

	It("Publishes the path object schema for the elements of an array and a set, and the values of a map", [this]()
	{
		const TPair<const TCHAR*, const TCHAR*> Containers[] = {
			{ TEXT("TestAssetPathArray"), TEXT("items") },
			{ TEXT("TestAssetPathSet"), TEXT("items") },
			{ TEXT("TestAssetPathValues"), TEXT("additionalProperties") },
		};
		for (const TPair<const TCHAR*, const TCHAR*>& Container : Containers)
		{
			const TSharedPtr<FJsonObject> Schema = PropertyToJsonSchema(FindTestProperty(Container.Key));
			const TSharedPtr<FJsonObject>* ElementSchema = nullptr;
			if (!TestTrue(FString::Printf(TEXT("%s has %s"), Container.Key, Container.Value),
				Schema.IsValid() && Schema->TryGetObjectField(Container.Value, ElementSchema) && ElementSchema) || !ElementSchema)
			{
				continue;
			}
			FString Type;
			(*ElementSchema)->TryGetStringField(TEXT("type"), Type);
			TestEqual(FString::Printf(TEXT("%s element type"), Container.Key), Type, FString(TEXT("object")));
			const TSharedPtr<FJsonObject>* Properties = nullptr;
			TestTrue(FString::Printf(TEXT("%s element has assetPath and kind"), Container.Key),
				(*ElementSchema)->TryGetObjectField(TEXT("properties"), Properties) && Properties
				&& (*Properties)->HasField(TEXT("assetPath")) && (*Properties)->HasField(TEXT("kind")));
		}
	});

	It("Refuses a value that holds no path", [this]()
	{
		FProperty* Property = FindTestProperty(TEXT("TestAssetPath"));
		const TSharedRef<FJsonObject> NoPath = MakeShared<FJsonObject>();
		NoPath->SetStringField(TEXT("refPath"), SampleAssetPath);
		const TSharedPtr<FJsonValue> Refused[] = {
			MakeShared<FJsonValueObject>(NoPath),
			MakeShared<FJsonValueObject>(MakeShared<FJsonObject>()),
			MakeShared<FJsonValueNumber>(3),
		};
		for (const TSharedPtr<FJsonValue>& Value : Refused)
		{
			FAssetPathConverterTest TestOut;
			TestFalse("Refused", JsonDataToProperty(Value, Property, &TestOut.TestAssetPath));
		}
	});

	It("Takes a well formed path under a root that is not mounted", [this]()
	{
		// A tool can name a package the editor has not mounted
		const FString UnmountedAssetPath = TEXT("/AssetPathConverterTestUnmounted/Folder/Asset.Asset");
		const FString UnmountedPackagePath = TEXT("/AssetPathConverterTestUnmounted/Folder/Asset");
		FProperty* Property = FindTestProperty(TEXT("TestAssetPath"));
		FAssetPathConverterTest TestOut;
		TestTrue("Asset path", JsonDataToProperty(MakePathObject(UnmountedAssetPath), Property, &TestOut.TestAssetPath));
		TestEqual("Asset path kept", TestOut.TestAssetPath.ToString(), UnmountedAssetPath);
		TestTrue("Package path", JsonDataToProperty(MakePathObject(UnmountedPackagePath), Property, &TestOut.TestAssetPath));
		TestEqual("Package path kept", TestOut.TestAssetPath, FTopLevelAssetPath(FName(UnmountedPackagePath), NAME_None));
	});

	It("Refuses a short name, an object inside an asset, a malformed path and an over-long name, without ensuring", [this]()
	{
		TObjectPtr<UAssetPathConverterTestObject> TestObject = NewObject<UAssetPathConverterTestObject>();
		auto ExpectRefused = [this, &TestObject](const FString& Path, const TCHAR* ExpectedError)
		{
			const UE::ToolsetRegistry::FJsonValueOrError Result = UE::ToolsetRegistry::TestHelpers::ExecuteToolCallWithJson(
				TestObject, TEXT("TestAssetPathParam"), FString::Printf(TEXT(R"({"testAssetPath": {"assetPath": "%s"}})"), *Path));
			if (TestTrue(FString::Printf(TEXT("%.40s refused"), *Path), Result.HasError()))
			{
				TestTrue(FString::Printf(TEXT("%.40s error (got '%s')"), *Path, *Result.GetError()), Result.GetError().Contains(ExpectedError));
			}
		};

		for (const TCHAR* ShortName : { TEXT("Cube.Cube"), TEXT("Cube") })
		{
			ExpectRefused(ShortName, TEXT("is not a valid asset path for property"));
		}
		ExpectRefused(TEXT("/Engine/BasicShapes/Cube.Cube:BodySetup"), TEXT("is an object inside the asset"));
		for (const TCHAR* Malformed : { TEXT("/Game/Foo.Bar/Baz"), TEXT("/Game/Foo.None"), TEXT("/Game/Foo.Foo..Bar") })
		{
			ExpectRefused(Malformed, TEXT("is not a valid asset path for property"));
		}
		ExpectRefused(TEXT("/Game/") + FString::ChrN(NAME_SIZE, TEXT('a')) + TEXT(".a"), TEXT("is too long for property"));
	});

	It("Takes a path longer than a name can be when each of its names fits", [this]()
	{
		// The package name and the asset name are separate names, so only each of them is limited
		const FString LongPath = TEXT("/Game/") + FString::ChrN(600, TEXT('a')) + TEXT(".") + FString::ChrN(600, TEXT('b'));
		FAssetPathConverterTest TestOut;
		TestTrue("Read", JsonDataToProperty(MakePathObject(LongPath), FindTestProperty(TEXT("TestAssetPath")), &TestOut.TestAssetPath));
		TestEqual("Kept", TestOut.TestAssetPath.ToString(), LongPath);
	});
}

#endif
