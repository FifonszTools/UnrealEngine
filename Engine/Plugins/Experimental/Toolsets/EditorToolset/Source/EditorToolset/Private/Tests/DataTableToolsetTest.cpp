// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataTableToolsetTestFixtures.h"

#include "DataTableToolset.h"

#include "DataTableUtils.h"
#include "DiffTestHelpers.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Engine/DataTable.h"
#include "ImportTestHelpers.h"
#include "Kismet/DataTableFunctionLibrary.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "ReadOnlyAssetTestHelpers.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "StructUtils/UserDefinedStruct.h"
#include "Subsystems/EditorAssetSubsystem.h"
#include "ToolsetRegistry/Tests/TestAssetSandbox.h"
#include "ToolsetRegistry/AssetHelpers.h"
#include "ToolsetRegistry/ToolCallExceptionHandler.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UserDefinedStructToolset.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace DataTableToolsetTest
{
	class FDataTableAssetSandbox : public FTestAssetSandbox
	{
	public:
		FDataTableAssetSandbox() : FTestAssetSandbox(TEXT("DataTableToolsetSpecTemp")) {}

		UDataTable* CreateTable(const TCHAR* Prefix = TEXT("Table"))
		{
			UDataTable* Table = UDataTableToolset::Create(
				Folder(), UniqueName(Prefix), FDataTableToolsetTestRow::StaticStruct());
			return Table;
		}

		UAsyncImportResult* ImportFile(const FString& SourceFile)
		{
			return UDataTableToolset::ImportFile(
				Folder(), UniqueName(TEXT("Imported")), SourceFile,
				FDataTableToolsetTestRow::StaticStruct());
		}
	};

	FString WriteCsvFile(const FString& Content)
	{
		const FString Path = FPaths::CreateTempFilename(
			*FPaths::ProjectIntermediateDir(), TEXT("DataTableToolsetSpec-"), TEXT(".csv"));
		FFileHelper::SaveStringToFile(Content, *Path);
		return Path;
	}
}

BEGIN_DEFINE_SPEC(FDataTableToolsetSpec, "AIAssistant.Toolsets.EditorToolset.DataTableToolset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
	| EAutomationTestFlags::CriticalPriority)

	// Captures the error raised by a tool call, or empty if none was raised.
	FString CaptureError(TFunction<void()> Body)
	{
		UE::ToolsetRegistry::FToolCallExceptionHandler ExceptionHandler;
		ExceptionHandler.CaptureErrorsIn(MoveTemp(Body));
		return ExceptionHandler.GetException();
	}

	// Imports SourceFile via Sandbox, waits for the import to complete (ImportFile is async, though
	// it completes synchronously here since Schema pins a Factory), then runs Body with the
	// completed result.
	void ImportFileThen(const FString& SourceFile, TFunction<void(UAsyncImportResult*)> Body)
	{
		TStrongObjectPtr<UAsyncImportResult> StrongResult(Sandbox->ImportFile(SourceFile));
		AddCommand(new FFunctionLatentCommand([this, StrongResult, Body]() mutable -> bool
		{
			if (!StrongResult->bIsComplete)
			{
				return false;
			}
			Body(StrongResult.Get());
			return true;
		}));
	}

	TUniquePtr<DataTableToolsetTest::FDataTableAssetSandbox> Sandbox;

END_DEFINE_SPEC(FDataTableToolsetSpec)

void FDataTableToolsetSpec::Define()
{
	using namespace DataTableToolsetTest;
	using namespace UE::EditorToolset::Testing;

	BeforeAll([this]()
	{
		Sandbox = MakeUnique<FDataTableAssetSandbox>();
	});

	AfterAll([this]()
	{
		Sandbox.Reset();
	});

	Describe(TEXT("Create"), [this]()
	{
		It(TEXT("creates an empty table with the given schema"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			if (TestNotNull(TEXT("Table created"), Table))
			{
				TestTrue(TEXT("Schema matches"),
					Table->GetRowStruct() == FDataTableToolsetTestRow::StaticStruct());
				TestEqual(TEXT("No rows"), UDataTableToolset::ListRows(Table).Num(), 0);
			}
		});

		It(TEXT("accepts a schema struct that does not derive from TableRowBase"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), FDataTableAssetSandbox::UniqueName(TEXT("NonTableRowBase")),
				TBaseStructure<FVector>::Get());
			if (TestNotNull(TEXT("Table created"), Table))
			{
				TestTrue(TEXT("Schema matches"), Table->GetRowStruct() == TBaseStructure<FVector>::Get());
			}
		});
	});

	Describe(TEXT("GetSchema"), [this]()
	{
		It(TEXT("returns the row struct's column names as JSON"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			const FString Schema = UDataTableToolset::GetSchema(Table);
			TSharedPtr<FJsonObject> Parsed;
			const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Schema);
			if (TestTrue(TEXT("Schema parses as JSON"),
				FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid()))
			{
				TestEqual(TEXT("Schema has exactly the fixture's non-deprecated columns"),
					Parsed->Values.Num(), 3);
				TestTrue(TEXT("Has BaseValue"), Parsed->HasField(TEXT("BaseValue")));
				TestTrue(TEXT("Has bFlag"), Parsed->HasField(TEXT("bFlag")));
				TestTrue(TEXT("Has Description"), Parsed->HasField(TEXT("Description")));
				TestFalse(TEXT("Deprecated column excluded"), Parsed->HasField(TEXT("bDeprecatedFlag")));
			}
		});
	});

	Describe(TEXT("SearchRowStructs"), [this]()
	{
		It(TEXT("finds a native struct derived from TableRowBase"), [this]()
		{
			const TArray<FSoftObjectPath> Matches =
				UDataTableToolset::SearchRowStructs(TEXT("DataTableToolsetTestRow"));
			TestTrue(TEXT("Fixture struct found"), Matches.ContainsByPredicate(
				[](const FSoftObjectPath& Path)
				{
					return Path == FSoftObjectPath(FDataTableToolsetTestRow::StaticStruct());
				}));
		});

		It(TEXT("returns nothing for a name that matches no struct"), [this]()
		{
			TestEqual(TEXT("No matches"),
				UDataTableToolset::SearchRowStructs(TEXT("ZZZNoSuchStruct")).Num(), 0);
		});

		It(TEXT("returns results when called with the default wildcard"), [this]()
		{
			const TArray<FSoftObjectPath> Matches = UDataTableToolset::SearchRowStructs();
			TestTrue(TEXT("Fixture struct found via default wildcard"), Matches.ContainsByPredicate(
				[](const FSoftObjectPath& Path)
				{
					return Path == FSoftObjectPath(FDataTableToolsetTestRow::StaticStruct());
				}));
		});

		It(TEXT("finds a real UserDefinedStruct asset by path, without loading it"), [this]()
		{
			// Creating a UserDefinedStruct compiles it, which walks every loaded UClass to force-create
			// CDOs. Flushing async loading first ensures none of them are still mid-registration when
			// that happens, so this test doesn't depend on what else is loading around it in a larger
			// automation run.
			FlushAsyncLoading();

			UUserDefinedStruct* UserStruct = UUserDefinedStructToolset::Create(
				Sandbox->Folder(), FDataTableAssetSandbox::UniqueName(TEXT("UserStruct")));
			if (TestNotNull(TEXT("User-defined struct created"), UserStruct))
			{
				const TArray<FSoftObjectPath> Matches =
					UDataTableToolset::SearchRowStructs(UserStruct->GetName());
				TestTrue(TEXT("User-defined struct found"), Matches.ContainsByPredicate(
					[UserStruct](const FSoftObjectPath& Path)
					{
						return Path == FSoftObjectPath(UserStruct);
					}));
			}
		});
	});

	Describe(TEXT("AddRows / RemoveRows / RenameRows"), [this]()
	{
		It(TEXT("adds rows that then appear in ListRows and marks the package dirty"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			Table->GetOutermost()->SetDirtyFlag(false);
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			TestTrue(TEXT("Marked dirty"), Table->GetOutermost()->IsDirty());
			TestEqual(TEXT("Two rows"), UDataTableToolset::ListRows(Table), TArray<FString>{TEXT("RowA"), TEXT("RowB")});
		});

		It(TEXT("raises when adding a row that already exists"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			const FString Error = CaptureError([&]() { UDataTableToolset::AddRows(Table, {TEXT("RowA")}); });
			TestTrue(TEXT("Duplicate row raises"), Error.Contains(TEXT("already exist")));
		});

		It(TEXT("raises when the input list has duplicate names"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowA")});
			});
			TestTrue(TEXT("Duplicate name raises"), Error.Contains(TEXT("same name")));
		});

		It(TEXT("removes rows and marks the package dirty"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			Table->GetOutermost()->SetDirtyFlag(false);
			UDataTableToolset::RemoveRows(Table, {TEXT("RowA")});
			TestTrue(TEXT("Marked dirty"), Table->GetOutermost()->IsDirty());
			TestEqual(TEXT("One row remains"), UDataTableToolset::ListRows(Table), TArray<FString>{TEXT("RowB")});
		});

		It(TEXT("raises when removing a nonexistent row"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::RemoveRows(Table, {TEXT("DoesNotExist")});
			});
			TestTrue(TEXT("Nonexistent row raises"), Error.Contains(TEXT("do not exist")));
		});

		It(TEXT("raises when remove_rows' own input list has duplicate names"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::RemoveRows(Table, {TEXT("RowA"), TEXT("RowB"), TEXT("RowA")});
			});
			TestTrue(TEXT("Duplicate name raises"), Error.Contains(TEXT("same name")));
		});

		It(TEXT("adds rows holding the struct's default values"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("Defaults")),
				FDataTableToolsetReferenceTestRow::StaticStruct());
			if (!TestNotNull(TEXT("Table created"), Table))
			{
				return;
			}
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			const FDataTableToolsetReferenceTestRow* Row =
				Table->FindRow<FDataTableToolsetReferenceTestRow>(TEXT("RowA"), TEXT(""));
			if (TestNotNull(TEXT("Row exists"), Row))
			{
				TestEqual(TEXT("Priority default"), Row->Priority, 7);
				TestEqual(TEXT("Label default"), Row->Label, FString(TEXT("default")));
				TestNull(TEXT("Asset default"), Row->Asset.Get());
			}
		});

		It(TEXT("renames rows, preserves their data, and marks the package dirty"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"BaseValue\":7.0}}"));
			Table->GetOutermost()->SetDirtyFlag(false);
			UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("RowX")}});
			TestTrue(TEXT("Marked dirty"), Table->GetOutermost()->IsDirty());
			TestEqual(TEXT("Renamed"), UDataTableToolset::ListRows(Table), TArray<FString>{TEXT("RowX")});
			const FString Rows = UDataTableToolset::GetRows(Table, {TEXT("RowX")});
			TestTrue(TEXT("Value preserved"), Rows.Contains(TEXT("7")));
		});

		It(TEXT("renaming leaves every row's data exactly as it was"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB"), TEXT("RowC")});
			// Written straight into the rows, so the values are not shaped by any tool's conversion.
			FDataTableToolsetTestRow* A = Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowA"), TEXT(""));
			A->BaseValue = 1.906294f;
			A->bFlag = true;
			A->Description = TEXT("alpha");
			FDataTableToolsetTestRow* C = Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowC"), TEXT(""));
			C->BaseValue = 3.141592f;
			const FDataTableToolsetTestRow BeforeA = *A;
			const FDataTableToolsetTestRow BeforeC = *C;
			const FDataTableToolsetTestRow BeforeB = *Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowB"), TEXT(""));

			UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("RowX")}});

			const UScriptStruct* Struct = FDataTableToolsetTestRow::StaticStruct();
			TestTrue(TEXT("Renamed row identical"), Struct->CompareScriptStruct(
				Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowX"), TEXT("")), &BeforeA, PPF_None));
			TestTrue(TEXT("Row not renamed identical"), Struct->CompareScriptStruct(
				Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowB"), TEXT("")), &BeforeB, PPF_None));
			TestTrue(TEXT("Other row identical"), Struct->CompareScriptStruct(
				Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowC"), TEXT("")), &BeforeC, PPF_None));
		});

		It(TEXT("keeps table order when renaming"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB"), TEXT("RowC")});
			UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("RowX")}, {TEXT("RowC"), TEXT("RowZ")}});
			TestEqual(TEXT("Order"), UDataTableToolset::ListRows(Table),
				TArray<FString>({TEXT("RowX"), TEXT("RowB"), TEXT("RowZ")}));
		});

		It(TEXT("keeps a row's place when it is renamed in the middle of the table"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB"), TEXT("RowC"), TEXT("RowD")});
			UDataTableToolset::RenameRows(Table, {{TEXT("RowB"), TEXT("RowZ")}});
			TestEqual(TEXT("Order after renaming a middle row"), UDataTableToolset::ListRows(Table),
				TArray<FString>({TEXT("RowA"), TEXT("RowZ"), TEXT("RowC"), TEXT("RowD")}));
			UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("RowZ")}, {TEXT("RowZ"), TEXT("RowA")}});
			TestEqual(TEXT("Order after swapping two rows' names"), UDataTableToolset::ListRows(Table),
				TArray<FString>({TEXT("RowZ"), TEXT("RowA"), TEXT("RowC"), TEXT("RowD")}));
		});

		It(TEXT("swaps two rows' names"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"BaseValue\":1.0},\"RowB\":{\"BaseValue\":2.0}}"));
			UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("RowB")}, {TEXT("RowB"), TEXT("RowA")}});
			const FString Rows = UDataTableToolset::GetRows(Table, {TEXT("RowA"), TEXT("RowB")});
			TSharedPtr<FJsonObject> Parsed;
			const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Rows);
			if (TestTrue(TEXT("Result parses as JSON"),
				FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid()))
			{
				const TSharedPtr<FJsonObject>* RowAObj = nullptr;
				const TSharedPtr<FJsonObject>* RowBObj = nullptr;
				if (TestTrue(TEXT("Has RowA"), Parsed->TryGetObjectField(TEXT("RowA"), RowAObj))
					&& TestTrue(TEXT("Has RowB"), Parsed->TryGetObjectField(TEXT("RowB"), RowBObj)))
				{
					double RowAValue = 0.0;
					double RowBValue = 0.0;
					(*RowAObj)->TryGetNumberField(TEXT("BaseValue"), RowAValue);
					(*RowBObj)->TryGetNumberField(TEXT("BaseValue"), RowBValue);
					TestEqual(TEXT("RowA now has RowB's old value"), RowAValue, 2.0);
					TestEqual(TEXT("RowB now has RowA's old value"), RowBValue, 1.0);
				}
			}
		});

		It(TEXT("raises when renaming a source row that does not exist"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::RenameRows(Table, {{TEXT("DoesNotExist"), TEXT("NewName")}});
			});
			TestTrue(TEXT("Nonexistent source raises"), Error.Contains(TEXT("do not exist")));
		});

		It(TEXT("raises when renaming to a name already in use"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("RowB")}});
			});
			TestTrue(TEXT("Conflict raises"), Error.Contains(TEXT("already exist")));
		});

		It(TEXT("raises when renaming two rows to the same new name"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("RowX")}, {TEXT("RowB"), TEXT("RowX")}});
			});
			TestTrue(TEXT("Duplicate new names raise"), Error.Contains(TEXT("same name")));
		});

		It(TEXT("raises when a rename is blocked by a row whose own rename is empty, and changes nothing"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("RowB")}, {TEXT("RowB"), TEXT("")}});
			});
			TestTrue(TEXT("Conflict raises"), Error.Contains(TEXT("already exist")));
			TestEqual(TEXT("Names unchanged"), UDataTableToolset::ListRows(Table),
				TArray<FString>({TEXT("RowA"), TEXT("RowB")}));
		});

		It(TEXT("refreshes rows that derive from the table when rows are added or renamed"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("HookTable")), FDataTableToolsetHookTestRow::StaticStruct());
			if (!TestNotNull(TEXT("Table created"), Table))
			{
				return;
			}
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			int32 Before = Table->FindRow<FDataTableToolsetHookTestRow>(TEXT("RowA"), TEXT(""))->Refreshes;
			UDataTableToolset::AddRows(Table, {TEXT("RowB")});
			int32 After = Table->FindRow<FDataTableToolsetHookTestRow>(TEXT("RowA"), TEXT(""))->Refreshes;
			TestTrue(TEXT("Adding refreshed the existing row"), After > Before);

			Before = After;
			UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("RowC")}});
			After = Table->FindRow<FDataTableToolsetHookTestRow>(TEXT("RowB"), TEXT(""))->Refreshes;
			TestTrue(TEXT("Renaming refreshed the other rows"), After > 0);
		});

		It(TEXT("does not rename to an empty string"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			UDataTableToolset::RenameRows(Table, {{TEXT("RowA"), TEXT("")}});
			TestEqual(TEXT("Row keeps its old name"), UDataTableToolset::ListRows(Table), TArray<FString>{TEXT("RowA")});
		});
	});

	Describe(TEXT("Optional properties"), [this]()
	{
		It(TEXT("SetRows on one row preserves optional values on every row"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("Optional")),
				FDataTableToolsetOptionalTestRow::StaticStruct());
			if (!TestNotNull(TEXT("Table created"), Table))
			{
				return;
			}

			FDataTableToolsetOptionalTestRow Original;
			Original.OptionalString = TEXT("Hello cue");
			Original.OptionalText = FText::FromString(TEXT("Hello text"));
			Original.OptionalInt = 42;
			Table->AddRow(TEXT("Populated"), Original);
			Table->AddRow(TEXT("Unset"), FDataTableToolsetOptionalTestRow());
			Table->AddRow(TEXT("Edited"), FDataTableToolsetOptionalTestRow());

			UDataTableToolset::SetRows(Table, TEXT("{\"Edited\":{\"BaseValue\":9.0}}"));

			const FDataTableToolsetOptionalTestRow* Populated =
				Table->FindRow<FDataTableToolsetOptionalTestRow>(TEXT("Populated"), TEXT("OptionalTest"));
			if (TestNotNull(TEXT("Populated row survives"), Populated))
			{
				TestTrue(TEXT("OptionalString still set"), Populated->OptionalString.IsSet());
				TestEqual(TEXT("OptionalString value"), Populated->OptionalString.Get(FString()), FString(TEXT("Hello cue")));
				TestTrue(TEXT("OptionalText still set"), Populated->OptionalText.IsSet());
				TestEqual(TEXT("OptionalText value"),
					Populated->OptionalText.Get(FText::GetEmpty()).ToString(), FString(TEXT("Hello text")));
				TestTrue(TEXT("OptionalInt still set"), Populated->OptionalInt.IsSet());
				TestEqual(TEXT("OptionalInt value"), Populated->OptionalInt.Get(0), 42);
			}

			const FDataTableToolsetOptionalTestRow* Unset =
				Table->FindRow<FDataTableToolsetOptionalTestRow>(TEXT("Unset"), TEXT("OptionalTest"));
			if (TestNotNull(TEXT("Unset row survives"), Unset))
			{
				TestFalse(TEXT("OptionalString stays unset"), Unset->OptionalString.IsSet());
				TestFalse(TEXT("OptionalText stays unset"), Unset->OptionalText.IsSet());
				TestFalse(TEXT("OptionalInt stays unset"), Unset->OptionalInt.IsSet());
			}
		});

		// The tests below walk down the layers the table round trip depends on, so a failure shows which
		// layer loses a set optional: raw property text, then DataTableUtils string helpers, then JSON.
		It(TEXT("FProperty ExportText/ImportText round-trips a set optional"), [this]()
		{
			const FProperty* Property = FDataTableToolsetOptionalTestRow::StaticStruct()->FindPropertyByName(TEXT("OptionalInt"));
			if (!TestNotNull(TEXT("OptionalInt property"), Property))
			{
				return;
			}

			FDataTableToolsetOptionalTestRow Source;
			Source.OptionalInt = 42;
			const void* SourceValue = Property->ContainerPtrToValuePtr<void>(&Source);

			struct FCase
			{
				const TCHAR* Label;
				bool bDefaultIsValue; // DataTableUtils passes the value as its own default.
				int32 PortFlags;
			};
			const FCase Cases[] =
			{
				{TEXT("null default, PPF_None"), false, PPF_None},
				{TEXT("null default, PPF_ExternalEditor"), false, PPF_ExternalEditor},
				{TEXT("default is value, PPF_ExternalEditor"), true, PPF_ExternalEditor},
			};
			for (const FCase& Case : Cases)
			{
				FString Text;
				Property->ExportText_Direct(Text, SourceValue, Case.bDefaultIsValue ? SourceValue : nullptr, nullptr, Case.PortFlags);
				TestFalse(FString::Printf(TEXT("[%s] exported text '%s' is not empty"), Case.Label, *Text), Text.IsEmpty());

				FDataTableToolsetOptionalTestRow Dest;
				Property->ImportText_Direct(*Text, Property->ContainerPtrToValuePtr<void>(&Dest), nullptr, Case.PortFlags);
				TestTrue(FString::Printf(TEXT("[%s] value still set after importing '%s'"), Case.Label, *Text), Dest.OptionalInt.IsSet());
				TestEqual(FString::Printf(TEXT("[%s] value"), Case.Label), Dest.OptionalInt.Get(0), 42);
			}
		});

		It(TEXT("DataTableUtils string helpers round-trip a set optional"), [this]()
		{
			const FProperty* Property = FDataTableToolsetOptionalTestRow::StaticStruct()->FindPropertyByName(TEXT("OptionalInt"));
			if (!TestNotNull(TEXT("OptionalInt property"), Property))
			{
				return;
			}

			FDataTableToolsetOptionalTestRow Source;
			Source.OptionalInt = 42;
			const FString Text = DataTableUtils::GetPropertyValueAsString(
				Property, reinterpret_cast<const uint8*>(&Source), EDataTableExportFlags::UseJsonObjectsForStructs);
			TestFalse(FString::Printf(TEXT("GetPropertyValueAsString '%s' is not empty"), *Text), Text.IsEmpty());

			FDataTableToolsetOptionalTestRow Dest;
			const FString Error = DataTableUtils::AssignStringToProperty(Text, Property, reinterpret_cast<uint8*>(&Dest));
			TestTrue(FString::Printf(TEXT("AssignStringToProperty('%s') reports no error: '%s'"), *Text, *Error), Error.IsEmpty());
			TestTrue(TEXT("value still set after AssignStringToProperty"), Dest.OptionalInt.IsSet());
			TestEqual(TEXT("value"), Dest.OptionalInt.Get(0), 42);
		});

		It(TEXT("AssignStringToProperty reports an error for malformed optional text"), [this]()
		{
			const FProperty* Property = FDataTableToolsetOptionalTestRow::StaticStruct()->FindPropertyByName(TEXT("OptionalInt"));
			if (!TestNotNull(TEXT("OptionalInt property"), Property))
			{
				return;
			}

			// A bare '42' isn't the optional's '(42)' form.
			FDataTableToolsetOptionalTestRow Dest;
			const FString Error = DataTableUtils::AssignStringToProperty(TEXT("42"), Property, reinterpret_cast<uint8*>(&Dest));
			TestFalse(TEXT("Malformed optional text reports an error"), Error.IsEmpty());
			TestFalse(TEXT("Malformed optional text leaves the value unset"), Dest.OptionalInt.IsSet());
		});

		It(TEXT("DataTableUtils string helpers round-trip set optional string and text without corrupting them"), [this]()
		{
			const UScriptStruct* Struct = FDataTableToolsetOptionalTestRow::StaticStruct();
			const FProperty* StringProperty = Struct->FindPropertyByName(TEXT("OptionalString"));
			const FProperty* TextProperty = Struct->FindPropertyByName(TEXT("OptionalText"));
			if (!TestNotNull(TEXT("OptionalString property"), StringProperty) || !TestNotNull(TEXT("OptionalText property"), TextProperty))
			{
				return;
			}

			FDataTableToolsetOptionalTestRow Current;
			Current.OptionalString = TEXT("Hello (cue), \"quoted\"");
			Current.OptionalText = FText::FromString(TEXT("Hello (text)"));

			// Round trip repeatedly: a stray character added per pass would accumulate.
			for (int32 Pass = 0; Pass < 3; ++Pass)
			{
				FDataTableToolsetOptionalTestRow Next;
				for (const FProperty* Property : {StringProperty, TextProperty})
				{
					const FString Text = DataTableUtils::GetPropertyValueAsString(
						Property, reinterpret_cast<const uint8*>(&Current), EDataTableExportFlags::UseJsonObjectsForStructs);
					const FString Error = DataTableUtils::AssignStringToProperty(Text, Property, reinterpret_cast<uint8*>(&Next));
					TestTrue(FString::Printf(TEXT("Pass %d %s: no import error ('%s') for '%s'"), Pass, *Property->GetName(), *Error, *Text), Error.IsEmpty());
				}
				Current = Next;
			}

			TestTrue(TEXT("OptionalString still set"), Current.OptionalString.IsSet());
			TestEqual(TEXT("OptionalString unchanged after 3 round trips"), Current.OptionalString.Get(FString()), FString(TEXT("Hello (cue), \"quoted\"")));
			TestTrue(TEXT("OptionalText still set"), Current.OptionalText.IsSet());
			TestEqual(TEXT("OptionalText unchanged after 3 round trips"), Current.OptionalText.Get(FText::GetEmpty()).ToString(), FString(TEXT("Hello (text)")));
		});

		// The optional that was lost in practice is nested (array -> FInstancedStruct -> struct -> TOptional<struct>),
		// not a top-level column, so check that shape separately.
		It(TEXT("SetRows preserves an optional struct nested in an instanced struct array"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("NestedOptional")),
				FDataTableToolsetNestedOptionalTestRow::StaticStruct());
			if (!TestNotNull(TEXT("Table created"), Table))
			{
				return;
			}

			FDataTableToolsetOptionalReaction SetReaction;
			SetReaction.Description = FText::FromString(TEXT("Event description"));
			SetReaction.CueTemplate = FDataTableToolsetOptionalTemplate{FText::FromString(TEXT("Say (something), \"nice\""))};
			SetReaction.Significance = 7;

			FDataTableToolsetNestedOptionalTestRow Populated;
			Populated.Reactions.Add(FInstancedStruct::Make(SetReaction));
			Populated.Reactions.Add(FInstancedStruct::Make(FDataTableToolsetOptionalReaction()));
			Table->AddRow(TEXT("Populated"), Populated);
			Table->AddRow(TEXT("Edited"), FDataTableToolsetNestedOptionalTestRow());

			UDataTableToolset::SetRows(Table, TEXT("{\"Edited\":{}}"));

			const FDataTableToolsetNestedOptionalTestRow* Result =
				Table->FindRow<FDataTableToolsetNestedOptionalTestRow>(TEXT("Populated"), TEXT("NestedOptionalTest"));
			if (!TestNotNull(TEXT("Populated row survives"), Result) ||
				!TestEqual(TEXT("Reaction count"), Result->Reactions.Num(), 2))
			{
				return;
			}

			const FDataTableToolsetOptionalReaction* First = Result->Reactions[0].GetPtr<FDataTableToolsetOptionalReaction>();
			if (TestNotNull(TEXT("First reaction keeps its type"), First))
			{
				TestEqual(TEXT("Description"), First->Description.ToString(), FString(TEXT("Event description")));
				TestTrue(TEXT("CueTemplate still set"), First->CueTemplate.IsSet());
				if (First->CueTemplate.IsSet())
				{
					TestEqual(TEXT("CueTemplate text"), First->CueTemplate->Template.ToString(), FString(TEXT("Say (something), \"nice\"")));
				}
				TestEqual(TEXT("Significance"), First->Significance, 7);
			}

			const FDataTableToolsetOptionalReaction* Second = Result->Reactions[1].GetPtr<FDataTableToolsetOptionalReaction>();
			if (TestNotNull(TEXT("Second reaction keeps its type"), Second))
			{
				TestFalse(TEXT("CueTemplate stays unset"), Second->CueTemplate.IsSet());
			}
		});

		It(TEXT("JSON export writes a set optional and import reads it back"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("OptionalJson")),
				FDataTableToolsetOptionalTestRow::StaticStruct());
			if (!TestNotNull(TEXT("Table created"), Table))
			{
				return;
			}

			FDataTableToolsetOptionalTestRow Original;
			Original.OptionalString = TEXT("Hello cue");
			Original.OptionalInt = 42;
			Table->AddRow(TEXT("Populated"), Original);

			FString Json;
			UDataTableFunctionLibrary::ExportDataTableToJSONString(Table, Json);
			TestTrue(FString::Printf(TEXT("Export contains the string payload. Export was: %s"), *Json), Json.Contains(TEXT("Hello cue")));
			TestTrue(FString::Printf(TEXT("Export contains the int payload. Export was: %s"), *Json), Json.Contains(TEXT("42")));

			// Import a hand-written payload in the text form the exporter writes (a string is quoted inside the
			// optional's parentheses), to isolate import from export.
			const FString HandWritten = TEXT("[{\"Name\":\"Imported\",\"BaseValue\":1,\"OptionalString\":\"(\\\"Hello cue\\\")\",\"OptionalInt\":\"(42)\"}]");
			UDataTable* ImportTable = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("OptionalJsonImport")),
				FDataTableToolsetOptionalTestRow::StaticStruct());
			if (TestNotNull(TEXT("Import table created"), ImportTable))
			{
				UDataTableFunctionLibrary::FillDataTableFromJSONString(
					ImportTable, HandWritten, FDataTableToolsetOptionalTestRow::StaticStruct());
				const FDataTableToolsetOptionalTestRow* Imported =
					ImportTable->FindRow<FDataTableToolsetOptionalTestRow>(TEXT("Imported"), TEXT("OptionalTest"));
				if (TestNotNull(TEXT("Imported row exists"), Imported))
				{
					TestTrue(TEXT("Hand-written quoted string imports as set"), Imported->OptionalString.IsSet());
					TestEqual(TEXT("Hand-written quoted string value"), Imported->OptionalString.Get(FString()), FString(TEXT("Hello cue")));
					TestTrue(TEXT("Hand-written '(42)' imports as set"), Imported->OptionalInt.IsSet());
					TestEqual(TEXT("Hand-written '(42)' value"), Imported->OptionalInt.Get(0), 42);
				}
			}
		});
	});

	Describe(TEXT("GetRows / SetRows"), [this]()
	{
		It(TEXT("sets and gets column values for multiple rows and marks the package dirty"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			Table->GetOutermost()->SetDirtyFlag(false);
			UDataTableToolset::SetRows(Table, TEXT(
				"{\"RowA\":{\"BaseValue\":5.0,\"bFlag\":true},\"RowB\":{\"BaseValue\":3.0}}"));
			TestTrue(TEXT("Marked dirty"), Table->GetOutermost()->IsDirty());
			const FString Rows = UDataTableToolset::GetRows(Table, {TEXT("RowA"), TEXT("RowB")});
			TSharedPtr<FJsonObject> Parsed;
			const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Rows);
			if (TestTrue(TEXT("Result parses as JSON"), FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid()))
			{
				const TSharedPtr<FJsonObject>* RowA = nullptr;
				if (TestTrue(TEXT("Has RowA"), Parsed->TryGetObjectField(TEXT("RowA"), RowA)))
				{
					double BaseValue = 0.0;
					(*RowA)->TryGetNumberField(TEXT("BaseValue"), BaseValue);
					TestEqual(TEXT("BaseValue set"), BaseValue, 5.0);
				}
				const TSharedPtr<FJsonObject>* RowB = nullptr;
				if (TestTrue(TEXT("Has RowB"), Parsed->TryGetObjectField(TEXT("RowB"), RowB)))
				{
					double BaseValue = 0.0;
					(*RowB)->TryGetNumberField(TEXT("BaseValue"), BaseValue);
					TestEqual(TEXT("RowB's BaseValue set"), BaseValue, 3.0);
				}
			}
		});

		It(TEXT("keeps the rows in their places when they are set"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB"), TEXT("RowC")});
			const TArray<FString> Order({TEXT("RowA"), TEXT("RowB"), TEXT("RowC")});
			UDataTableToolset::SetRows(Table, TEXT("{\"RowB\":{\"BaseValue\":2.0}}"));
			TestEqual(TEXT("Order after setting a middle row"), UDataTableToolset::ListRows(Table), Order);
			UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"BaseValue\":1.0},\"RowB\":{\"BaseValue\":2.5}}"));
			TestEqual(TEXT("Order after setting two rows"), UDataTableToolset::ListRows(Table), Order);
			const FDataTableToolsetTestRow* B = Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowB"), TEXT(""));
			if (TestNotNull(TEXT("RowB"), B))
			{
				TestEqual(TEXT("RowB holds the last value set"), B->BaseValue, 2.5f);
			}
		});

		It(TEXT("returns only the requested rows, excluding others"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB"), TEXT("RowC")});
			const FString Rows = UDataTableToolset::GetRows(Table, {TEXT("RowA"), TEXT("RowB")});
			TestTrue(TEXT("Contains RowA"), Rows.Contains(TEXT("RowA")));
			TestTrue(TEXT("Contains RowB"), Rows.Contains(TEXT("RowB")));
			TestFalse(TEXT("Excludes RowC"), Rows.Contains(TEXT("RowC")));
		});

		It(TEXT("keeps a float exactly in a row it did not edit, and reads it back unrounded"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			constexpr float Precise = 1.906294f;
			Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowA"), TEXT(""))->BaseValue = Precise;
			UDataTableToolset::SetRows(Table, TEXT("{\"RowB\":{\"Description\":\"edited\"}}"));
			TestEqual(TEXT("RowA float untouched"),
				Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowA"), TEXT(""))->BaseValue, Precise);
			TestEqual(TEXT("RowB edited"),
				Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowB"), TEXT(""))->Description, FString(TEXT("edited")));

			TSharedPtr<FJsonObject> Parsed;
			const TSharedRef<TJsonReader<TCHAR>> Reader =
				TJsonReaderFactory<TCHAR>::Create(UDataTableToolset::GetRows(Table, {TEXT("RowA")}));
			if (TestTrue(TEXT("Result parses"), FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid()))
			{
				const TSharedPtr<FJsonObject>* RowA = nullptr;
				if (TestTrue(TEXT("Has RowA"), Parsed->TryGetObjectField(TEXT("RowA"), RowA)))
				{
					double Value = 0.0;
					(*RowA)->TryGetNumberField(TEXT("BaseValue"), Value);
					TestEqual(TEXT("Read back as the float's value"), static_cast<float>(Value), Precise);
				}
			}
		});

		It(TEXT("sets an object column from a refPath and reads it back the same way"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("RefTable")),
				FDataTableToolsetReferenceTestRow::StaticStruct());
			if (!TestNotNull(TEXT("Table created"), Table))
			{
				return;
			}
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			// The table itself is an asset the reference converter can resolve.
			const FString Path = Table->GetPathName();
			FString Error = CaptureError([&]()
			{
				UDataTableToolset::SetRows(Table, FString::Printf(TEXT("{\"RowA\":{\"Asset\":{\"refPath\":\"%s\"}}}"), *Path));
			});
			TestEqual(TEXT("No error"), Error, FString());
			TestEqual(TEXT("Object set"),
				Table->FindRow<FDataTableToolsetReferenceTestRow>(TEXT("RowA"), TEXT(""))->Asset.Get(),
				static_cast<UObject*>(Table));
			TestTrue(TEXT("Read back as a refPath"), UDataTableToolset::GetRows(Table, {TEXT("RowA")}).Contains(TEXT("refPath")));
		});

		It(TEXT("gives an edited row its post-import fix-up and keeps the edit"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("HookTable")), FDataTableToolsetHookTestRow::StaticStruct());
			if (!TestNotNull(TEXT("Table created"), Table))
			{
				return;
			}
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"Source\":21}}"));
			const FDataTableToolsetHookTestRow* Row = Table->FindRow<FDataTableToolsetHookTestRow>(TEXT("RowA"), TEXT(""));
			TestEqual(TEXT("Edit kept"), Row->Source, 21);
			TestEqual(TEXT("Derived value computed"), Row->Derived, 42);
		});

		It(TEXT("raises the row's import problems and changes nothing"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("HookTable")), FDataTableToolsetHookTestRow::StaticStruct());
			if (!TestNotNull(TEXT("Table created"), Table))
			{
				return;
			}
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"Source\":-1}}"));
			});
			TestTrue(TEXT("Problem reported"), Error.Contains(TEXT("must not be negative")));
			TestEqual(TEXT("Row unchanged"),
				Table->FindRow<FDataTableToolsetHookTestRow>(TEXT("RowA"), TEXT(""))->Source, 0);
		});

		It(TEXT("raises a converter's rejection of an object column, naming the column"), [this]()
		{
			UDataTable* Table = UDataTableToolset::Create(
				Sandbox->Folder(), Sandbox->UniqueName(TEXT("RefTable")),
				FDataTableToolsetReferenceTestRow::StaticStruct());
			if (!TestNotNull(TEXT("Table created"), Table))
			{
				return;
			}
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"Asset\":{\"refPath\":\"/Game/DoesNotExist.DoesNotExist\"}}}"));
			});
			TestTrue(TEXT("Error names the column"), Error.Contains(TEXT("Asset")));
		});

		It(TEXT("raises for a wrong-typed value, naming the column, and changes nothing"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::SetRows(Table, TEXT(
					"{\"RowA\":{\"Description\":\"changed\"},\"RowB\":{\"bFlag\":\"notabool\"}}"));
			});
			TestTrue(TEXT("Error names the column"), Error.Contains(TEXT("bFlag")));
			TestEqual(TEXT("Earlier row not written"),
				Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowA"), TEXT(""))->Description, FString());
		});

		It(TEXT("raises for set_rows with an unknown property"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"NoSuchColumn\":1}}"));
			});
			TestTrue(TEXT("Unknown property raises"), Error.Contains(TEXT("not found in schema")));
		});

		It(TEXT("raises for set_rows on a nonexistent row"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::SetRows(Table, TEXT("{\"DoesNotExist\":{}}"));
			});
			TestTrue(TEXT("Nonexistent row raises"), Error.Contains(TEXT("do not exist")));
		});

		It(TEXT("raises for various malformed JSON payloads"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("TestRow")});
			const TArray<FString> BadValues = {
				TEXT("not json"), TEXT("[]"), TEXT("42"), TEXT("\"hello\""), TEXT("null")
			};
			for (const FString& BadValue : BadValues)
			{
				const FString Error = CaptureError([&]()
				{
					UDataTableToolset::SetRows(Table, BadValue);
				});
				TestFalse(FString::Printf(TEXT("'%s' raises"), *BadValue), Error.IsEmpty());
			}
		});

		It(TEXT("raises when a row's value is not itself a JSON object"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("TestRow")});
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::SetRows(Table, TEXT("{\"TestRow\":\"not an object\"}"));
			});
			TestTrue(TEXT("Non-object row value raises"), Error.Contains(TEXT("must be a JSON object")));
		});

		It(TEXT("raises for get_rows on a nonexistent row"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::GetRows(Table, {TEXT("DoesNotExist")});
			});
			TestTrue(TEXT("Nonexistent row raises"), Error.Contains(TEXT("do not exist")));
		});
	});

	// Each edit is one undo step, so Undo reverts it and not the edit before it.
	Describe(TEXT("undo"), [this]()
	{
		It(TEXT("AddRows adds one undo step, which removes the rows"), [this]()
		{
			UTransactor* Transactor = GEditor ? GEditor->Trans.Get() : nullptr;
			if (!TestNotNull(TEXT("Transaction buffer"), Transactor))
			{
				return;
			}
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA")});
			const int32 Before = Transactor->GetQueueLength();
			UDataTableToolset::AddRows(Table, {TEXT("RowB"), TEXT("RowC")});
			TestEqual(TEXT("One step added"), Transactor->GetQueueLength(), Before + 1);
			GEditor->UndoTransaction(/*bCanRedo=*/false);
			TestEqual(TEXT("Undo removes the rows just added"), UDataTableToolset::ListRows(Table), TArray<FString>({TEXT("RowA")}));
		});

		It(TEXT("RemoveRows adds one undo step, which restores the rows in their places"), [this]()
		{
			UTransactor* Transactor = GEditor ? GEditor->Trans.Get() : nullptr;
			if (!TestNotNull(TEXT("Transaction buffer"), Transactor))
			{
				return;
			}
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB"), TEXT("RowC")});
			const int32 Before = Transactor->GetQueueLength();
			UDataTableToolset::RemoveRows(Table, {TEXT("RowA"), TEXT("RowB")});
			TestEqual(TEXT("One step added"), Transactor->GetQueueLength(), Before + 1);
			GEditor->UndoTransaction(/*bCanRedo=*/false);
			TestEqual(TEXT("Undo restores the rows removed"), UDataTableToolset::ListRows(Table),
				TArray<FString>({TEXT("RowA"), TEXT("RowB"), TEXT("RowC")}));
		});

		It(TEXT("SetRows adds one undo step, which restores the old value"), [this]()
		{
			UTransactor* Transactor = GEditor ? GEditor->Trans.Get() : nullptr;
			if (!TestNotNull(TEXT("Transaction buffer"), Transactor))
			{
				return;
			}
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"BaseValue\":1.0}}"));
			const int32 Before = Transactor->GetQueueLength();
			UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"BaseValue\":9.25}}"));
			TestEqual(TEXT("One step added"), Transactor->GetQueueLength(), Before + 1);
			GEditor->UndoTransaction(/*bCanRedo=*/false);
			const FDataTableToolsetTestRow* A = Table->FindRow<FDataTableToolsetTestRow>(TEXT("RowA"), TEXT(""));
			if (TestNotNull(TEXT("RowA"), A))
			{
				TestEqual(TEXT("Undo restores the value before the last SetRows"), A->BaseValue, 1.0f);
			}
			TestEqual(TEXT("Rows keep their places"), UDataTableToolset::ListRows(Table),
				TArray<FString>({TEXT("RowA"), TEXT("RowB")}));
		});
	});

	Describe(TEXT("Deprecated column"), [this]()
	{
		It(TEXT("is excluded from GetRows, rejected by SetRows, but doesn't block AddRows/RenameRows"), [this]()
		{
			UDataTable* Table = Sandbox->CreateTable();
			UDataTableToolset::AddRows(Table, {TEXT("RowA"), TEXT("RowB")});
			UDataTableToolset::SetRows(Table, TEXT(
				"{\"RowA\":{\"BaseValue\":1.0},\"RowB\":{\"BaseValue\":2.0}}"));

			// GetRows must not expose the deprecated column, even though it's a real property on
			// the row struct and is present in the table's underlying JSON export.
			const FString RowsBefore = UDataTableToolset::GetRows(Table, {TEXT("RowA")});
			TestFalse(TEXT("Deprecated column omitted"), RowsBefore.Contains(TEXT("bDeprecatedFlag")));
			TestTrue(TEXT("BaseValue still present"), RowsBefore.Contains(TEXT("1")));

			// SetRows must reject attempts to write to the deprecated column, since it's excluded
			// from GetSchema.
			const FString Error = CaptureError([&]()
			{
				UDataTableToolset::SetRows(Table, TEXT("{\"RowA\":{\"bDeprecatedFlag\":true}}"));
			});
			TestTrue(TEXT("Deprecated column write raises"), Error.Contains(TEXT("not found in schema")));

			// AddRows and RenameRows must still succeed even though the deprecated column remains
			// present in the underlying JSON export for every existing row.
			UDataTableToolset::AddRows(Table, {TEXT("RowC")});
			UDataTableToolset::RenameRows(Table, {{TEXT("RowC"), TEXT("RowD")}});
			TestTrue(TEXT("RowD present after add+rename"),
				UDataTableToolset::ListRows(Table).Contains(TEXT("RowD")));

			// Confirm the earlier rows' visible data survived those round trips too.
			const FString RowsAfter = UDataTableToolset::GetRows(Table, {TEXT("RowA"), TEXT("RowB")});
			TestTrue(TEXT("RowA value preserved"), RowsAfter.Contains(TEXT("1")));
			TestTrue(TEXT("RowB value preserved"), RowsAfter.Contains(TEXT("2")));
		});
	});

	Describe(TEXT("ImportFile"), [this]()
	{
		It(TEXT("populates a DataTable from CSV row values"), [this]()
		{
			const FString Path = WriteCsvFile(TEXT("---,BaseValue\nRowA,1.5\nRowB,2.5\n"));
			ImportFileThen(Path, [this](UAsyncImportResult* Result)
			{
				TestTrue(TEXT("No error"), Result->Error.IsEmpty());
				if (TestEqual(TEXT("One asset produced"), Result->Value.Num(), 1))
				{
					UDataTable* Table = Cast<UDataTable>(Result->Value[0].Get());
					if (TestNotNull(TEXT("Is a DataTable"), Table))
					{
						TestEqual(TEXT("Two rows"), UDataTableToolset::ListRows(Table).Num(), 2);
					}
				}
			});
		});

		It(TEXT("carries an error for unsupported extensions instead of raising"), [this]()
		{
			const FString Path = FPaths::CreateTempFilename(
				*FPaths::ProjectIntermediateDir(), TEXT("DataTableToolsetSpecBad-"), TEXT(".txt"));
			FFileHelper::SaveStringToFile(TEXT("hello"), *Path);
			ImportFileThen(Path, [this](UAsyncImportResult* Result)
			{
				TestFalse(TEXT("Error is set"), Result->Error.IsEmpty());
			});
		});

		// DataTable imports pin a factory, so each result below is already complete when
		// ImportFile returns.
		It(TEXT("fails on an existing name unless bReplaceExisting is set, and replaces in place"), [this]()
		{
			UScriptStruct* Schema = FDataTableToolsetTestRow::StaticStruct();
			const FString AssetName = FTestAssetSandbox::UniqueName(TEXT("Replace"));
			UAsyncImportResult* First = UDataTableToolset::ImportFile(
				Sandbox->Folder(), AssetName, WriteCsvFile(TEXT("---,BaseValue\nOld,1.0\n")), Schema);
			UDataTable* Original = First->Value.IsEmpty() ? nullptr : Cast<UDataTable>(First->Value[0].Get());
			if (!TestNotNull(TEXT("First import succeeds"), Original))
			{
				return;
			}

			const FString NewCsv = WriteCsvFile(TEXT("---,BaseValue\nNew,2.0\n"));
			UAsyncImportResult* Blocked = UDataTableToolset::ImportFile(Sandbox->Folder(), AssetName, NewCsv, Schema);
			TestTrue(TEXT("Second import without the flag fails"), Blocked->Error.Contains(TEXT("already exists")));
			TestTrue(TEXT("Error names the flag"), Blocked->Error.Contains(TEXT("bReplaceExisting")));

			UAsyncImportResult* Replaced = UDataTableToolset::ImportFile(
				Sandbox->Folder(), AssetName, NewCsv, Schema, /*bReplaceExisting=*/true);
			TestTrue(TEXT("Import with the flag succeeds"), Replaced->Error.IsEmpty());
			if (TestEqual(TEXT("One asset produced"), Replaced->Value.Num(), 1))
			{
				TestTrue(TEXT("Same object, so references stay valid"), Replaced->Value[0].Get() == Original);
				TestEqual(TEXT("Rows come from the new file"), UDataTableToolset::ListRows(Original), TArray<FString>{TEXT("New")});
			}
		});

		It(TEXT("keeps an existing table's rows when the replacement file is invalid"), [this]()
		{
			UScriptStruct* Schema = FDataTableToolsetTestRow::StaticStruct();
			const FString AssetName = FTestAssetSandbox::UniqueName(TEXT("BadReplace"));
			UAsyncImportResult* First = UDataTableToolset::ImportFile(
				Sandbox->Folder(), AssetName, WriteCsvFile(TEXT("---,BaseValue\nKept,1.0\n")), Schema);
			UDataTable* Original = First->Value.IsEmpty() ? nullptr : Cast<UDataTable>(First->Value[0].Get());
			if (!TestNotNull(TEXT("First import succeeds"), Original))
			{
				return;
			}

			UAsyncImportResult* Replaced = UDataTableToolset::ImportFile(
				Sandbox->Folder(), AssetName, WriteCsvFile(TEXT("")), Schema, /*bReplaceExisting=*/true);
			TestTrue(TEXT("Invalid file fails"), Replaced->Error.Contains(TEXT("Cannot import")));
			TestEqual(TEXT("Existing rows are untouched"), UDataTableToolset::ListRows(Original), TArray<FString>{TEXT("Kept")});
		});

		It(TEXT("creates no table for an invalid file"), [this]()
		{
			const FString AssetName = FTestAssetSandbox::UniqueName(TEXT("Invalid"));
			UAsyncImportResult* Result = UDataTableToolset::ImportFile(
				Sandbox->Folder(), AssetName, WriteCsvFile(TEXT("")), FDataTableToolsetTestRow::StaticStruct());
			TestTrue(TEXT("Invalid file fails"), Result->Error.Contains(TEXT("Cannot import")));
			TestFalse(TEXT("No table is created"),
				UE::ToolsetRegistry::GetEditorAssetSubsystem()->DoesAssetExist(Sandbox->Folder() / AssetName));
		});

		It(TEXT("refuses to replace a table with a different schema"), [this]()
		{
			UDataTable* Existing = Sandbox->CreateTable();
			if (!TestNotNull(TEXT("Existing table created"), Existing))
			{
				return;
			}
			UDataTableToolset::AddRows(Existing, {TEXT("Kept")});

			UAsyncImportResult* Result = UDataTableToolset::ImportFile(
				Sandbox->Folder(), Existing->GetName(), WriteCsvFile(TEXT("---\nRow\n")),
				FTableRowBase::StaticStruct(), /*bReplaceExisting=*/true);
			TestTrue(TEXT("Schema mismatch raises"), Result->Error.Contains(TEXT("uses schema")));
			TestEqual(TEXT("Existing schema is untouched"), Existing->RowStruct.Get(), FDataTableToolsetTestRow::StaticStruct());
			TestEqual(TEXT("Existing rows are untouched"), UDataTableToolset::ListRows(Existing), TArray<FString>{TEXT("Kept")});
		});

		It(TEXT("refuses to replace an existing asset of another class"), [this]()
		{
			const FString AssetName = FTestAssetSandbox::UniqueName(TEXT("Clash"));
			if (!TestNotNull(TEXT("Blocking Blueprint created"), CreateBlockingBlueprint(Sandbox->Folder(), AssetName)))
			{
				return;
			}

			UAsyncImportResult* Result = UDataTableToolset::ImportFile(
				Sandbox->Folder(), AssetName, WriteCsvFile(TEXT("---,BaseValue\nRow,1.0\n")),
				FDataTableToolsetTestRow::StaticStruct(), /*bReplaceExisting=*/true);
			TestTrue(TEXT("Class clash raises"), Result->Error.Contains(TEXT("cannot replace")));
		});

		It(TEXT("leaves the asset unsaved by default and saves it when bSave is set"), [this]()
		{
			UScriptStruct* Schema = FDataTableToolsetTestRow::StaticStruct();
			const FString Csv = WriteCsvFile(TEXT("---,BaseValue\nRow,1.0\n"));

			UAsyncImportResult* Unsaved = UDataTableToolset::ImportFile(
				Sandbox->Folder(), FTestAssetSandbox::UniqueName(TEXT("Unsaved")), Csv, Schema);
			if (TestEqual(TEXT("Unsaved import succeeds"), Unsaved->Value.Num(), 1))
			{
				TestTrue(TEXT("Left dirty"), Unsaved->Value[0]->GetPackage()->IsDirty());
			}

			UAsyncImportResult* Saved = UDataTableToolset::ImportFile(
				Sandbox->Folder(), FTestAssetSandbox::UniqueName(TEXT("Saved")), Csv, Schema,
				/*bReplaceExisting=*/false, /*bSave=*/true);
			if (TestEqual(TEXT("Saved import succeeds"), Saved->Value.Num(), 1))
			{
				UPackage* Package = Saved->Value[0]->GetPackage();
				TestFalse(TEXT("Not dirty"), Package->IsDirty());
				TestTrue(TEXT("On disk"), FPackageName::DoesPackageExist(Package->GetName()));
			}
		});

		It(TEXT("reports a failed save and leaves the import in memory"), [this]()
		{
			AddExpectedSaveFailureErrors(*this);
			UScriptStruct* Schema = FDataTableToolsetTestRow::StaticStruct();
			const FString AssetName = FTestAssetSandbox::UniqueName(TEXT("SaveFails"));
			const FString Csv = WriteCsvFile(TEXT("---,BaseValue\nRow,1.0\n"));
			UAsyncImportResult* First = UDataTableToolset::ImportFile(
				Sandbox->Folder(), AssetName, Csv, Schema, /*bReplaceExisting=*/false, /*bSave=*/true);
			if (!TestEqual(TEXT("First import produces one asset"), First->Value.Num(), 1))
			{
				return;
			}
			UObject* Table = First->Value[0].Get();
			if (!TestTrue(TEXT("Package file made read-only"), SetPackageFileReadOnly(Table, true)))
			{
				return;
			}

			UAsyncImportResult* Second = UDataTableToolset::ImportFile(
				Sandbox->Folder(), AssetName, Csv, Schema, /*bReplaceExisting=*/true, /*bSave=*/true);
			SetPackageFileReadOnly(Table, false);
			TestTrue(TEXT("Save failure raises"), Second->Error.Contains(TEXT("failed to save")));
			TestTrue(TEXT("Import is left unsaved in memory"), Table->GetPackage()->IsDirty());
		});

		It(TEXT("refuses to import over a folder of the same name"), [this]()
		{
			const FString AssetName = FTestAssetSandbox::UniqueName(TEXT("Folder"));
			if (!TestTrue(TEXT("Blocking folder created"), CreateBlockingFolder(Sandbox->Folder(), AssetName)))
			{
				return;
			}

			UAsyncImportResult* Result = UDataTableToolset::ImportFile(
				Sandbox->Folder(), AssetName, WriteCsvFile(TEXT("---,BaseValue\nRow,1.0\n")),
				FDataTableToolsetTestRow::StaticStruct(), /*bReplaceExisting=*/true);
			TestTrue(TEXT("Folder clash raises"), Result->Error.Contains(TEXT("already exists as a folder")));
		});

		It(TEXT("carries an error for a source file that does not exist"), [this]()
		{
			ImportFileThen(FPaths::ProjectIntermediateDir() / TEXT("DataTableToolsetSpecDoesNotExist.csv"),
				[this](UAsyncImportResult* Result)
				{
					TestTrue(TEXT("Missing source raises"), Result->Error.Contains(TEXT("not found")));
				});
		});
	});

	Describe(TEXT("Diff"), [this]()
	{
		It(TEXT("returns an empty diff for identical tables"), [this]()
		{
			UDataTable* A = Sandbox->CreateTable();
			UDataTable* B = Sandbox->CreateTable();
			UDataTableToolset::AddRows(A, {TEXT("Row")});
			UDataTableToolset::AddRows(B, {TEXT("Row")});
			TestEqual(TEXT("Empty diff"),
				UDataTableToolset::Diff(A->GetPathName(), B->GetPathName()), FString());
		});

		It(TEXT("diff is exact text for an added row, removed row, and changed value"), [this]()
		{
			UDataTable* Old = Sandbox->CreateTable(TEXT("Old"));
			UDataTable* New = Sandbox->CreateTable(TEXT("New"));
			UDataTableToolset::AddRows(Old, {TEXT("RowA"), TEXT("RowB")});
			UDataTableToolset::AddRows(New, {TEXT("RowB"), TEXT("RowC")});
			UDataTableToolset::SetRows(New, TEXT("{\"RowB\":{\"BaseValue\":99.0}}"));

			const FString Diff = UDataTableToolset::Diff(Old->GetPathName(), New->GetPathName());

			// Exact-text regression test for DiffCanonicalJson's real output shape: three
			// "~ [ old | new ]" triplets (removed-row key line, the changed BaseValue, then the
			// added-row key line), since Canonicalize's alphabetically-sorted, otherwise-identical
			// default row bodies let the LCS-based DiffString align RowA's/RowC's untouched fields
			// with each other, leaving only the three lines below as real differences.
			// NormalizeDiffForComparison strips the platform line-terminator's '\r' from both sides
			// before comparing. Each hunk's Left/Annotations/Right rows must all be the same length,
			// since DiffString pads all three rows of a triplet equally.
			const FString Hunk1Left = FString::ChrN(22, TEXT(' ')) + TEXT("\"RowA\":");
			const FString Hunk1Annotations = FString::ChrN(23, TEXT(' ')) + FString::ChrN(4, TEXT('~')) + FString::ChrN(2, TEXT(' '));
			const FString Hunk1Right = FString::ChrN(22, TEXT(' ')) + TEXT("\"RowB\":");

			const FString Hunk2Left = FString::ChrN(24, TEXT(' ')) + TEXT("\"BaseValue\": 0 ,");
			const FString Hunk2Annotations = FString::ChrN(37, TEXT(' ')) + FString::ChrN(2, TEXT('~')) + FString::ChrN(1, TEXT(' '));
			const FString Hunk2Right = FString::ChrN(24, TEXT(' ')) + TEXT("\"BaseValue\": 99,");

			const FString Hunk3Left = FString::ChrN(22, TEXT(' ')) + TEXT("\"RowB\":");
			const FString Hunk3Annotations = FString::ChrN(23, TEXT(' ')) + FString::ChrN(4, TEXT('~')) + FString::ChrN(2, TEXT(' '));
			const FString Hunk3Right = FString::ChrN(22, TEXT(' ')) + TEXT("\"RowC\":");

			const FString Expected = TEXT("~ [ LINE | LINE ]\n")
				+ Hunk1Left + TEXT("\n") + Hunk1Annotations + TEXT("\n") + Hunk1Right + TEXT("\n")
				+ TEXT("~ [ LINE | LINE ]\n")
				+ Hunk2Left + TEXT("\n") + Hunk2Annotations + TEXT("\n") + Hunk2Right + TEXT("\n")
				+ TEXT("~ [ LINE | LINE ]\n")
				+ Hunk3Left + TEXT("\n") + Hunk3Annotations + TEXT("\n") + Hunk3Right + TEXT("\n");

			TestEqual(TEXT("Exact diff text (line numbers normalized, '\\r' stripped for cross-platform stability)"),
				NormalizeDiffForComparison(Diff), Expected);
		});
	});

	Describe(TEXT("read-only assets"), [this]()
	{
		It(TEXT("refuses to edit rows of a read-only table and leaves it unchanged"), [this]()
		{
			UDataTable* Source = Sandbox->CreateTable();
			if (!TestNotNull(TEXT("Table created"), Source))
			{
				return;
			}
			UDataTableToolset::AddRows(Source, {TEXT("RowA")});
			UE::EditorToolset::Testing::FScopedReadOnlyAssetFolder ReadOnly;
			UDataTable* Table = ReadOnly.Duplicate(Source, TEXT("ReadOnlyTable"));

			FString Error = CaptureError([&]() { UDataTableToolset::AddRows(Table, {TEXT("RowB")}); });
			TestTrue(TEXT("AddRows reports the asset is read-only"), Error.Contains(TEXT("read-only")));
			Error = CaptureError([&]() { UDataTableToolset::RemoveRows(Table, {TEXT("RowA")}); });
			TestTrue(TEXT("RemoveRows reports the asset is read-only"), Error.Contains(TEXT("read-only")));
			const TArray<FString> Rows = UDataTableToolset::ListRows(Table);
			TestEqual(TEXT("Row count unchanged"), Rows.Num(), 1);
			TestTrue(TEXT("Row kept"), Rows.Contains(TEXT("RowA")));
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
