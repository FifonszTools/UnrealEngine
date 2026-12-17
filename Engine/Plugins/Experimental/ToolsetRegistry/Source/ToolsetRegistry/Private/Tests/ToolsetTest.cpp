// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ToolsetRegistry/Toolset.h"

#include "Async/Future.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/AutomationTest.h"
#include "Templates/ValueOrError.h"

#include "ToolsetRegistryTestFlags.h"
#include "FakeToolset.h"
#include "ToolsetRegistryTestFactory.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "ToolsetRegistry/Module.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::ToolsetRegistry
{
	namespace Tests
	{
		class FCaseNameToolset : public FToolset
		{
		public:
			bool bAllowCaseDistinctNames = false;
			int32 InvocationCount = 0;
			mutable int32 NameEnumerationCount = 0;
			TArray<FString> ToolNames = {TEXT("CaseNames.Read"), TEXT("CaseNames.read")};
			TOptional<FToolsetJsonSchema> CatalogOverride;
			virtual FString GetToolsetName() const override { return TEXT("CaseNames"); }
			virtual FString GetToolsetVersion() const override { return TEXT("1.0"); }
			virtual FString GetToolsetDescription() const override { return TEXT("Tests case-distinct tool names."); }
			virtual bool AllowsCaseDistinctToolNames() const override { return bAllowCaseDistinctNames; }
			virtual TArray<FString> ListToolNames() const override { ++NameEnumerationCount; return FToolset::ListToolNames(); }

		protected:
			virtual TFuture<TValueOrError<FString, FString>> ExecuteToolInternal(const FString& ToolName, const FString& JsonInput, FToolCallContext Context) override
			{
				++InvocationCount;
				return MakeFulfilledPromise<TValueOrError<FString, FString>>(MakeValue(FString(ToolName))).GetFuture();
			}

			virtual FToolsetJsonSchema GetJsonSchemaInternal() const override
			{
				if (CatalogOverride.IsSet())
				{
					return CatalogOverride.GetValue();
				}
				const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
				Schema->SetStringField(TEXT("name"), GetToolsetName());
				TArray<TSharedPtr<FJsonValue>> Tools;
				for (const FString& Name : ToolNames)
				{
					const TSharedRef<FJsonObject> Tool = MakeShared<FJsonObject>();
					Tool->SetStringField(TEXT("name"), Name);
					Tools.Add(MakeShared<FJsonValueObject>(Tool));
				}
				Schema->SetArrayField(TEXT("tools"), MoveTemp(Tools));
				return FToolsetJsonSchema(Schema);
			}
		};
	}

	BEGIN_DEFINE_SPEC(
		FToolsetSpec,
		"AIAssistant.ToolsetRegistry.Toolset",
		ToolsetRegistryTest::Flags)
		TSharedPtr<FFakeToolset> Toolset;
	END_DEFINE_SPEC(FToolsetSpec)

	void FToolsetSpec::Define()
	{
		Describe(TEXT("RegisteredNames"), [this]()
		{
			It(TEXT("keeps filtered case-distinct names until the catalog removes them"), [this]()
			{
				Tests::FCaseNameToolset Provider;
				Provider.bAllowCaseDistinctNames = true;
				Provider.SetNameFilters({TEXT("/[.]Read$/")}, {});
				Provider.SetEnabled(false);
				const TArray<FString> Names = Provider.ListToolNames();
				if (!TestEqual(TEXT("Disabled tools retain both names"), Names.Num(), 2)) { return; }
				TestEqualSensitive(TEXT("Uppercase name remains canonical"), Names[0], TEXT("CaseNames.Read"));
				TestEqualSensitive(TEXT("Lowercase name remains distinct"), Names[1], TEXT("CaseNames.read"));
				TestTrue(TEXT("Disabled uppercase name remains registered"), Provider.HasRegisteredToolName(TEXT("CaseNames.Read")));
				TestTrue(TEXT("Disabled lowercase name remains registered"), Provider.HasRegisteredToolName(TEXT("CaseNames.read")));
				TestFalse(TEXT("Unregistered case aliases remain distinct"), Provider.HasRegisteredToolName(TEXT("CaseNames.READ")));
				Provider.ToolNames = {TEXT("read")};
				const TArray<FString> Replacement = Provider.ListToolNames();
				if (!TestEqual(TEXT("Catalog removal releases the old name"), Replacement.Num(), 1)) { return; }
				TestEqualSensitive(TEXT("Bare catalog names become qualified"), Replacement[0], TEXT("CaseNames.read"));
				TestFalse(TEXT("Replacement removes the uppercase registration"), Provider.HasRegisteredToolName(TEXT("CaseNames.Read")));
				TestTrue(TEXT("Replacement keeps the qualified lowercase registration"), Provider.HasRegisteredToolName(TEXT("CaseNames.read")));
				Provider.ToolNames.Reset();
				TestTrue(TEXT("An empty catalog releases every name"), Provider.ListToolNames().IsEmpty());
				TestFalse(TEXT("An empty catalog has no registered names"), Provider.HasRegisteredToolName(TEXT("CaseNames.read")));
			});
		});

		Describe("FilteredSchemaCache", [this]()
		{
			It(TEXT("reuses exact external names across repeated dispatch"), [this]()
			{
				Tests::FCaseNameToolset Provider;
				Provider.bAllowCaseDistinctNames = true;
				Provider.CatalogOverride = Provider.GetJsonSchema();
				Provider.SetNameFilters({}, {});
				TestTrue(TEXT("The first advertised call succeeds"), Provider.ExecuteTool(TEXT("Read"), TEXT("{}")).Get().HasValue());
				const int32 EnumerationsBefore = Provider.NameEnumerationCount;
				for (int32 Index = 0; Index < 4; ++Index)
				{
					TestTrue(TEXT("Repeated advertised calls succeed"), Provider.ExecuteTool(TEXT("Read"), TEXT("{}")).Get().HasValue());
					TestTrue(TEXT("Unadvertised case aliases remain blocked"), Provider.ExecuteTool(TEXT("READ"), TEXT("{}")).Get().HasError());
				}
				TestEqual(TEXT("Repeated dispatch does not enumerate ownership names"), Provider.NameEnumerationCount, EnumerationsBefore);
				Provider.CatalogOverride.Reset();
				Provider.ToolNames = {TEXT("CaseNames.Other")};
				Provider.CatalogOverride = Provider.GetJsonSchema();
				TestTrue(TEXT("Catalog replacement removes the old exact name"), Provider.ExecuteTool(TEXT("Read"), TEXT("{}")).Get().HasError());
				TestTrue(TEXT("Catalog replacement enables the new exact name"), Provider.ExecuteTool(TEXT("Other"), TEXT("{}")).Get().HasValue());
			});

			for (const bool bAllowList : {false, true})
			{
				It(FString::Printf(TEXT("refreshes %s filters after external catalog replacement"), bAllowList ? TEXT("allow") : TEXT("block")), [this, bAllowList]()
				{
					const TSharedPtr<FToolsetRegistry> Registry = FToolsetRegistryTestFactory::CreateForTesting();
					for (const FString& Pattern : TArray<FString>(Registry->GetAllowedNames())) { Registry->RemoveAllowedName(Pattern); }
					for (const FString& Pattern : TArray<FString>(Registry->GetBlockedNames())) { Registry->RemoveBlockedName(Pattern); }
					const TSharedRef<Tests::FCaseNameToolset> Provider = MakeShared<Tests::FCaseNameToolset>();
					Provider->bAllowCaseDistinctNames = true;
					const auto ReplaceCatalog = [&Provider](const TArray<FString>& Names)
					{
						const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
						Schema->SetStringField(TEXT("name"), Provider->GetToolsetName());
						TArray<TSharedPtr<FJsonValue>> Tools;
						for (const FString& Name : Names)
						{
							const TSharedRef<FJsonObject> Tool = MakeShared<FJsonObject>();
							Tool->SetStringField(TEXT("name"), Name);
							Tools.Add(MakeShared<FJsonValueObject>(Tool));
						}
						Schema->SetArrayField(TEXT("tools"), MoveTemp(Tools));
						Provider->CatalogOverride = FToolsetJsonSchema(Schema);
					};
					ReplaceCatalog({TEXT("Read")});
					if (!TestTrue(TEXT("provider registers"), Registry->RegisterToolset(Provider))) { return; }
					Provider->SetNameFilters(bAllowList ? TArray<FString>() : TArray<FString>{TEXT("/Delete$/")}, bAllowList ? TArray<FString>{TEXT("/^CaseNames$/"), TEXT("/[.](Read|delete)$/")} : TArray<FString>());
					const TArray<FString> ReplacementNames = {TEXT("Read"), TEXT("Delete"), TEXT("delete")};
					ReplaceCatalog(ReplacementNames);
					TestTrue(TEXT("newly blocked tool cannot dispatch before discovery"), Registry->ExecuteTool(TEXT("CaseNames.Delete"), TEXT("{}")).Get().HasError());
					TestEqual(TEXT("blocked tool never executes"), Provider->InvocationCount, 0);
					TestTrue(TEXT("lowercase name remains independent"), Registry->ExecuteTool(TEXT("CaseNames.delete"), TEXT("{}")).Get().HasValue());
					const FToolsetJsonSchema Filtered = Provider->GetJsonSchema();
					TestEqual(TEXT("replacement discovery applies the retained filters"), Filtered.ListToolNames().Num(), 2);
					TestTrue(TEXT("unchanged filtered snapshot is reused"), Filtered.GetJsonObject() == Provider->GetJsonSchema().GetJsonObject());
					ReplaceCatalog({TEXT("Delete")});
					TestFalse(TEXT("all-blocked replacement disables the provider"), Provider->IsEnabled());
					ReplaceCatalog({TEXT("Read")});
					TestTrue(TEXT("allowed replacement restores direct dispatch"), Registry->ExecuteTool(TEXT("CaseNames.Read"), TEXT("{}")).Get().HasValue());
					ReplaceCatalog({});
					TestFalse(TEXT("empty catalog disables the provider"), Provider->IsEnabled());
					ReplaceCatalog({TEXT("Read")});
					TestTrue(TEXT("nonempty catalog restores the provider"), Provider->IsEnabled());
					Provider->SetEnabled(false);
					ReplaceCatalog({TEXT("Read"), TEXT("Delete")});
					TestFalse(TEXT("replacement preserves explicit disable"), Provider->IsEnabled());
					TestTrue(TEXT("explicitly disabled provider has no schema"), Provider->GetJsonSchema().IsEmpty());
					Provider->SetEnabled(true);
					TestEqual(TEXT("reenabling applies filters to the latest catalog"), Provider->GetJsonSchema().ListToolNames().Num(), 1);
					Provider->SetNameFilters({}, {});
					TestEqual(TEXT("clearing filters restores the latest catalog"), Provider->GetJsonSchema().ListToolNames().Num(), 2);
				});
			}

			It("reuses a filtered snapshot until the catalog or filters change", [this]()
			{
				const TSharedRef<Tests::FCaseNameToolset> Provider = MakeShared<Tests::FCaseNameToolset>();
				Provider->bAllowCaseDistinctNames = true;
				Provider->ToolNames = {TEXT("CaseNames.Read"), TEXT("CaseNames.read"), TEXT("CaseNames.Other")};
				Provider->CatalogOverride = Provider->GetJsonSchema();
				const TSharedPtr<FJsonObject> Original = Provider->GetJsonSchema().GetJsonObject();
				Provider->SetNameFilters({TEXT("/Read$/")}, {});
				const FToolsetJsonSchema First = Provider->GetJsonSchema();
				TestEqual(TEXT("first snapshot omits the blocked name"), First.ListToolNames().Num(), 2);
				TestTrue(TEXT("unchanged catalog reuses its filtered snapshot"), First.GetJsonObject() == Provider->GetJsonSchema().GetJsonObject());
				const TSharedRef<FJsonObject> Replacement = MakeShared<FJsonObject>(*Original);
				Replacement->SetStringField(TEXT("description"), TEXT("replacement"));
				Provider->CatalogOverride = FToolsetJsonSchema(Replacement);
				const FToolsetJsonSchema Second = Provider->GetJsonSchema();
				TestTrue(TEXT("replacement invalidates the filtered snapshot"), Second.GetJsonObject() != First.GetJsonObject());
				TestEqual(TEXT("replacement remains filtered"), Second.ListToolNames().Num(), 2);
				TestEqual(TEXT("replacement metadata is current"), Second.GetJsonObject()->GetStringField(TEXT("description")), TEXT("replacement"));
				TestTrue(TEXT("replacement snapshot is reused"), Second.GetJsonObject() == Provider->GetJsonSchema().GetJsonObject());
				Provider->SetNameFilters({TEXT("/read$/")}, {});
				const FToolsetJsonSchema Third = Provider->GetJsonSchema();
				TestTrue(TEXT("new filters invalidate the snapshot"), Third.GetJsonObject() != Second.GetJsonObject());
				TestTrue(TEXT("changed filter permits the uppercase name"), Third.ListToolNames().ContainsByPredicate([](const FString& Name) { return Name.Equals(TEXT("CaseNames.Read"), ESearchCase::CaseSensitive); }));
				TestFalse(TEXT("changed filter blocks the lowercase name"), Third.ListToolNames().ContainsByPredicate([](const FString& Name) { return Name.Equals(TEXT("CaseNames.read"), ESearchCase::CaseSensitive); }));
				Provider->SetEnabled(false);
				TestTrue(TEXT("disabled provider has no schema"), Provider->GetJsonSchema().IsEmpty());
				Provider->SetEnabled(true);
				TestEqual(TEXT("reenabled provider retains its filters"), Provider->GetJsonSchema().ListToolNames().Num(), 2);
				Provider->SetNameFilters({}, {});
				TestTrue(TEXT("cleared filters return the raw snapshot"), Provider->GetJsonSchema().GetJsonObject() == Replacement);
				TestEqual(TEXT("source schema remains unchanged"), Original->GetArrayField(TEXT("tools")).Num(), 3);
				Provider->CatalogOverride = FToolsetJsonSchema();
				TestTrue(TEXT("empty replacement removes the snapshot"), Provider->GetJsonSchema().IsEmpty());
			});
		});

		Describe("CaseSensitiveNames", [this]()
		{
			for (const FString& QualifiedName : {FString(TEXT("CaseNames.Read")), FString(TEXT("CaseNames.read"))})
			{
				It(FString::Printf(TEXT("rejects a bare local name with a qualified %s duplicate"), QualifiedName.EndsWith(TEXT(".Read"), ESearchCase::CaseSensitive) ? TEXT("same-spelling") : TEXT("case-variant")), [this, QualifiedName]()
				{
					const TSharedPtr<FToolsetRegistry> Registry = FToolsetRegistryTestFactory::CreateForTesting();
					const TSharedRef<Tests::FCaseNameToolset> LocalToolset = MakeShared<Tests::FCaseNameToolset>();
					LocalToolset->ToolNames = {TEXT("Read"), QualifiedName};
#if !NO_LOGGING
					LOG_SCOPE_VERBOSITY_OVERRIDE(LogToolsetRegistry, ELogVerbosity::Error);
					AddExpectedMessage(TEXT("Local tool names must be unique ignoring case"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
#endif
					TestFalse(TEXT("Mixed name forms prevent registration"), Registry->RegisterToolset(LocalToolset));
					TestFalse(TEXT("Rejected toolset remains absent"), Registry->Find(LocalToolset->GetToolsetName()).IsValid());
				});
			}

			It("lists full names without changing raw schema names", [this]()
			{
				const TSharedRef<Tests::FCaseNameToolset> LocalToolset = MakeShared<Tests::FCaseNameToolset>();
				LocalToolset->ToolNames = {TEXT("Read"), TEXT("CaseNames.Other")};
				LocalToolset->SetEnabled(false);
				const TArray<FString> FullNames = LocalToolset->ListToolNames();
				if (TestEqual(TEXT("Disabled toolset still lists both names"), FullNames.Num(), 2))
				{
					TestEqualSensitive(TEXT("Bare name becomes qualified"), FullNames[0], TEXT("CaseNames.Read"));
					TestEqualSensitive(TEXT("Qualified name stays unchanged"), FullNames[1], TEXT("CaseNames.Other"));
				}
				LocalToolset->SetEnabled(true);
				const TArray<FString> RawNames = LocalToolset->GetJsonSchema().ListToolNames();
				if (TestEqual(TEXT("Raw schema still has both names"), RawNames.Num(), 2))
				{
					TestEqualSensitive(TEXT("Bare descriptor stays bare"), RawNames[0], TEXT("Read"));
					TestEqualSensitive(TEXT("Qualified descriptor stays qualified"), RawNames[1], TEXT("CaseNames.Other"));
				}
			});

			for (const bool bAllowCaseDistinctNames : {false, true})
			{
				It(FString::Printf(TEXT("filters bare names for %s providers"), bAllowCaseDistinctNames ? TEXT("case-distinct") : TEXT("native-style")), [this, bAllowCaseDistinctNames]()
				{
					const TSharedRef<Tests::FCaseNameToolset> FilteredToolset = MakeShared<Tests::FCaseNameToolset>();
					FilteredToolset->bAllowCaseDistinctNames = bAllowCaseDistinctNames;
					FilteredToolset->ToolNames = {TEXT("Read"), TEXT("Other")};
					if (bAllowCaseDistinctNames) { FilteredToolset->ToolNames.Add(TEXT("read")); }
					FilteredToolset->SetNameFilters({TEXT("/Read$/")}, {});
					TestTrue(TEXT("Unblocked tools keep the provider enabled"), FilteredToolset->IsEnabled());
					TestFalse(TEXT("Qualified name is blocked"), FilteredToolset->IsToolEnabled(TEXT("CaseNames.Read")));
					TestEqual(TEXT("Lowercase alias follows provider identity"), FilteredToolset->IsToolEnabled(TEXT("CaseNames.read")), bAllowCaseDistinctNames);
					const TArray<FString> Names = FilteredToolset->GetJsonSchema().ListToolNames();
					if (TestEqual(TEXT("Filtered schema contains only permitted names"), Names.Num(), bAllowCaseDistinctNames ? 2 : 1))
					{
						TestEqualSensitive(TEXT("Permitted descriptor keeps its bare name"), Names[0], TEXT("Other"));
						if (bAllowCaseDistinctNames) { TestEqualSensitive(TEXT("Case-distinct descriptor keeps its spelling"), Names[1], TEXT("read")); }
					}
					TestTrue(TEXT("Blocked bare call fails"), FilteredToolset->ExecuteTool(TEXT("Read"), TEXT("{}")).Get().HasError());
					TestEqual(TEXT("Blocked call never reaches the provider"), FilteredToolset->InvocationCount, 0);
					TestEqual(TEXT("Lowercase call follows provider identity"), FilteredToolset->ExecuteTool(TEXT("read"), TEXT("{}")).Get().HasValue(), bAllowCaseDistinctNames);
					TestEqual(TEXT("Only the distinct lowercase call reaches the provider"), FilteredToolset->InvocationCount, bAllowCaseDistinctNames ? 1 : 0);
					TestTrue(TEXT("Unblocked bare call succeeds"), FilteredToolset->ExecuteTool(TEXT("Other"), TEXT("{}")).Get().HasValue());
					FilteredToolset->SetNameFilters({}, {});
					TestTrue(TEXT("Clearing filters restores the blocked call"), FilteredToolset->ExecuteTool(TEXT("Read"), TEXT("{}")).Get().HasValue());
					TestEqual(TEXT("Clearing filters restores every descriptor"), FilteredToolset->GetJsonSchema().ListToolNames().Num(), FilteredToolset->ToolNames.Num());
				});
			}

			It("rejects local tool names that differ only by case", [this]()
			{
				const TSharedPtr<FToolsetRegistry> Registry = FToolsetRegistryTestFactory::CreateForTesting();
				const TSharedRef<Tests::FCaseNameToolset> LocalToolset = MakeShared<Tests::FCaseNameToolset>();
#if !NO_LOGGING
				LOG_SCOPE_VERBOSITY_OVERRIDE(LogToolsetRegistry, ELogVerbosity::Error);
				AddExpectedMessage(TEXT("Local tool names must be unique ignoring case"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
#endif
				TestFalse(TEXT("Conflicting local names prevent registration"), Registry->RegisterToolset(LocalToolset));
				TestFalse(TEXT("Rejected toolset remains absent"), Registry->Find(LocalToolset->GetToolsetName()).IsValid());
			});

			It("allows providers that preserve case-distinct names", [this]()
			{
				const TSharedPtr<FToolsetRegistry> Registry = FToolsetRegistryTestFactory::CreateForTesting();
				for (const FString& Pattern : TArray<FString>(Registry->GetAllowedNames())) { Registry->RemoveAllowedName(Pattern); }
				for (const FString& Pattern : TArray<FString>(Registry->GetBlockedNames())) { Registry->RemoveBlockedName(Pattern); }
				const TSharedRef<Tests::FCaseNameToolset> ExternalToolset = MakeShared<Tests::FCaseNameToolset>();
				ExternalToolset->bAllowCaseDistinctNames = true;
				TestTrue(TEXT("Case-distinct provider registers"), Registry->RegisterToolset(ExternalToolset));
				TestEqual(TEXT("Both names remain in the catalog"), ExternalToolset->GetJsonSchema().ListToolNames().Num(), 2);
			});

			for (const bool bBareNames : {false, true})
			{
				It(FString::Printf(TEXT("rejects unadvertised aliases for %s external names"), bBareNames ? TEXT("bare") : TEXT("qualified")), [this, bBareNames]()
				{
					const TSharedRef<Tests::FCaseNameToolset> ExternalToolset = MakeShared<Tests::FCaseNameToolset>();
					ExternalToolset->bAllowCaseDistinctNames = true;
					if (bBareNames) { ExternalToolset->ToolNames = {TEXT("Read"), TEXT("read")}; }
					ExternalToolset->SetNameFilters({TEXT("/Read$/")}, {});
					TestTrue(TEXT("Unadvertised case alias fails"), ExternalToolset->ExecuteTool(TEXT("READ"), TEXT("{}")).Get().HasError());
					TestTrue(TEXT("Blocked advertised name fails"), ExternalToolset->ExecuteTool(TEXT("Read"), TEXT("{}")).Get().HasError());
					TestEqual(TEXT("Neither rejected call reaches the provider"), ExternalToolset->InvocationCount, 0);
					TestTrue(TEXT("Advertised case-distinct name succeeds"), ExternalToolset->ExecuteTool(TEXT("read"), TEXT("{}")).Get().HasValue());
					TestEqual(TEXT("Only the permitted name reaches the provider"), ExternalToolset->InvocationCount, 1);
					ExternalToolset->SetNameFilters({}, {});
					TestTrue(TEXT("Clearing filters does not permit an unadvertised alias"), ExternalToolset->ExecuteTool(TEXT("READ"), TEXT("{}")).Get().HasError());
					TestTrue(TEXT("Clearing filters restores the exact advertised name"), ExternalToolset->ExecuteTool(TEXT("Read"), TEXT("{}")).Get().HasValue());
					ExternalToolset->ToolNames = {TEXT("CaseNames.Other")};
					TestTrue(TEXT("A removed name cannot reach the provider"), ExternalToolset->ExecuteTool(TEXT("Read"), TEXT("{}")).Get().HasError());
					TestTrue(TEXT("A replacement advertised name succeeds"), ExternalToolset->ExecuteTool(TEXT("Other"), TEXT("{}")).Get().HasValue());
					TestEqual(TEXT("Only three advertised permitted calls reach the provider"), ExternalToolset->InvocationCount, 3);
				});
			}

			It("blocks only the exact tool selected by a regex", [this]()
			{
				const TSharedRef<Tests::FCaseNameToolset> ExternalToolset = MakeShared<Tests::FCaseNameToolset>();
				ExternalToolset->bAllowCaseDistinctNames = true;
				ExternalToolset->SetNameFilters({TEXT("/^CaseNames[.]Read$/")}, {});
				TestTrue(TEXT("Lowercase tool keeps the toolset enabled"), ExternalToolset->IsEnabled());
				TestFalse(TEXT("Uppercase tool is disabled"), ExternalToolset->IsToolEnabled(TEXT("CaseNames.Read")));
				TestTrue(TEXT("Lowercase tool remains enabled"), ExternalToolset->IsToolEnabled(TEXT("CaseNames.read")));
				const TArray<FString> Names = ExternalToolset->GetJsonSchema().ListToolNames();
				if (TestEqual(TEXT("One advertised tool remains"), Names.Num(), 1)) { TestEqualSensitive(TEXT("The lowercase name remains"), Names[0], TEXT("CaseNames.read")); }
				TestTrue(TEXT("Blocked call fails"), ExternalToolset->ExecuteTool(TEXT("Read"), TEXT("{}")).Get().HasError());
				TestEqual(TEXT("Blocked call never reaches the provider"), ExternalToolset->InvocationCount, 0);
				TestTrue(TEXT("Distinct lowercase call succeeds"), ExternalToolset->ExecuteTool(TEXT("read"), TEXT("{}")).Get().HasValue());
				TestEqual(TEXT("Only the permitted call reaches the provider"), ExternalToolset->InvocationCount, 1);
			});

			It("disables the toolset when both case-distinct names are blocked", [this]()
			{
				const TSharedRef<Tests::FCaseNameToolset> ExternalToolset = MakeShared<Tests::FCaseNameToolset>();
				ExternalToolset->bAllowCaseDistinctNames = true;
				ExternalToolset->SetNameFilters({TEXT("/^CaseNames[.]Read$/"), TEXT("/^CaseNames[.]read$/")}, {});
				TestFalse(TEXT("Every tool is blocked"), ExternalToolset->IsEnabled());
				TestTrue(TEXT("Blocked catalog is empty"), ExternalToolset->GetJsonSchema().IsEmpty());
				TestTrue(TEXT("An unlisted name cannot reach the disabled provider"), ExternalToolset->ExecuteTool(TEXT("Other"), TEXT("{}")).Get().HasError());
				TestEqual(TEXT("No call reaches the disabled provider"), ExternalToolset->InvocationCount, 0);
			});

			It("keeps substring patterns case insensitive", [this]()
			{
				const TSharedRef<Tests::FCaseNameToolset> ExternalToolset = MakeShared<Tests::FCaseNameToolset>();
				ExternalToolset->bAllowCaseDistinctNames = true;
				ExternalToolset->SetNameFilters({TEXT("read")}, {});
				TestFalse(TEXT("Substring selects both names"), ExternalToolset->IsEnabled());
				ExternalToolset->SetNameFilters({}, {});
				TestTrue(TEXT("Clearing filters restores the toolset"), ExternalToolset->IsEnabled());
				TestEqual(TEXT("Clearing filters restores both names"), ExternalToolset->GetJsonSchema().ListToolNames().Num(), 2);
			});
		});

		Describe("IsEnabled", [this]()
		{
			BeforeEach([this]()
			{
				Toolset = MakeShared<FFakeToolset>(TEXT("Fake"));
			});

			It("can be disabled and enabled", [this]()
			{
				TestTrue(TEXT("IsEnabled_Default"), Toolset->IsEnabled());
				Toolset->SetEnabled(false);
				TestFalse(TEXT("IsEnabled_False"), Toolset->IsEnabled());
				Toolset->SetEnabled(true);
				TestTrue(TEXT("IsEnabled_True"), Toolset->IsEnabled());
			});

			It("returns empty schema when disabled", [this]()
			{
				Toolset->SetEnabled(false);
				TestTrue(TEXT("Schema_Empty"), Toolset->GetJsonSchema().IsEmpty());
			});
		});

		Describe("ToolsetLevelFilter", [this]()
		{
			BeforeEach([this]()
			{
				Toolset = MakeShared<FFakeToolset>(TEXT("Fake"));
			});

			for (const FString& Pattern : TArray<FString>{TEXT("Fake"), TEXT("/^Fake$/")})
			{
				Describe(FString::Printf(TEXT("BlockList/%s"), *Pattern), [this, Pattern]()
				{
					BeforeEach([this, Pattern]()
					{
						Toolset->SetNameFilters({Pattern}, {});
					});

					It("disables the toolset", [this]()
					{
						TestFalse(TEXT("Blocked_IsEnabled"), Toolset->IsEnabled());
					});

					It("returns empty schema", [this]()
					{
						TestTrue(TEXT("Blocked_SchemaEmpty"), Toolset->GetJsonSchema().IsEmpty());
					});

					It("returns error when tool is executed", [this]()
					{
						TValueOrError<FString, FString> Result =
							Toolset->ExecuteTool(TEXT("SomeTool"), FString()).Get();
						TestTrue(TEXT("Blocked_ExecuteError"), Result.HasError());
					});
				});

				Describe(FString::Printf(TEXT("AllowList/%s"), *Pattern), [this, Pattern]()
				{
					It("disables a toolset whose name doesn't match", [this, Pattern]()
					{
						TSharedPtr<FFakeToolset> Other = MakeShared<FFakeToolset>(TEXT("Other"));
						Other->SetNameFilters({}, {Pattern});
						TestFalse(TEXT("NonAllowed_IsDisabled"), Other->IsEnabled());
					});
				});
			}

			Describe("AllowList", [this]()
			{
				It("keeps the toolset enabled when its name matches", [this]()
				{
					Toolset->SetNameFilters({}, {TEXT("Fake")});
					TestTrue(TEXT("Allowed_IsEnabled"), Toolset->IsEnabled());
				});
			});

			Describe("BlockWinsOverAllow", [this]()
			{
				BeforeEach([this]()
				{
					Toolset->SetNameFilters({TEXT("Fake")}, {TEXT("Fake")});
				});

				It("disables the toolset when both blocked and allowed", [this]()
				{
					TestFalse(TEXT("BlockedAndAllowed_IsDisabled"), Toolset->IsEnabled());
				});
			});
		});

		Describe("PerToolFilter", [this]()
		{
			BeforeEach([this]()
			{
				Toolset = MakeShared<FFakeToolset>(TEXT("Fake"));
				Toolset->AddFakeToolCall(
					TEXT("AnotherTool"),
					MakeFulfilledPromise<TValueOrError<FString, FString>>(
						MakeValue(FFakeToolset::SUCCESSFUL_RESULT)));
			});

			Describe("BlockList", [this]()
			{
				BeforeEach([this]()
				{
					Toolset->SetNameFilters({TEXT("Fake.SomeTool")}, {});
				});

				It("excludes blocked tool from schema", [this]()
				{
					const TArray<FString> ToolNames = Toolset->GetJsonSchema().ListToolNames();
					TestFalse(TEXT("BlockedTool_Absent"),
						ToolNames.Contains(TEXT("Fake.SomeTool")));
					TestTrue(TEXT("NonBlockedTool_Present"),
						ToolNames.Contains(TEXT("Fake.AnotherTool")));
					TestFalse(TEXT("BlockedTool_IsToolEnabled"),
						Toolset->IsToolEnabled(TEXT("Fake.SomeTool")));
					TestTrue(TEXT("NonBlockedTool_IsToolEnabled"),
						Toolset->IsToolEnabled(TEXT("Fake.AnotherTool")));
				});

				It("returns error when blocked tool is executed", [this]()
				{
					TValueOrError<FString, FString> Result =
						Toolset->ExecuteTool(TEXT("SomeTool"), FString()).Get();
					TestTrue(TEXT("BlockedTool_Error"), Result.HasError());
				});

				It("executes non-blocked tool successfully", [this]()
				{
					TValueOrError<FString, FString> Result =
						Toolset->ExecuteTool(TEXT("AnotherTool"), FString()).Get();
					TestTrue(TEXT("NonBlockedTool_Success"), Result.HasValue());
				});

				It("returns empty schema when all tools are blocked", [this]()
				{
					Toolset->SetNameFilters({TEXT("Fake.SomeTool"), TEXT("Fake.AnotherTool")}, {});
					TestTrue(TEXT("AllBlocked_SchemaEmpty"),
						Toolset->GetJsonSchema().IsEmpty());
				});
			});

			Describe("AllowList", [this]()
			{
				BeforeEach([this]()
				{
					Toolset->SetNameFilters({}, {TEXT("/^Fake$/"), TEXT("Fake.SomeTool")});
				});

				It("excludes non-allowed tools from schema", [this]()
				{
					const TArray<FString> ToolNames = Toolset->GetJsonSchema().ListToolNames();
					TestTrue(TEXT("AllowedTool_Present"),
						ToolNames.Contains(TEXT("Fake.SomeTool")));
					TestFalse(TEXT("NonAllowedTool_Absent"),
						ToolNames.Contains(TEXT("Fake.AnotherTool")));
					TestTrue(TEXT("AllowedTool_IsToolEnabled"),
						Toolset->IsToolEnabled(TEXT("Fake.SomeTool")));
					TestFalse(TEXT("NonAllowedTool_IsToolEnabled"),
						Toolset->IsToolEnabled(TEXT("Fake.AnotherTool")));
				});

				It("executes allowed tool successfully", [this]()
				{
					TValueOrError<FString, FString> Result =
						Toolset->ExecuteTool(TEXT("SomeTool"), FString()).Get();
					TestTrue(TEXT("AllowedTool_Success"), Result.HasValue());
				});

				It("returns error when non-allowed tool is executed", [this]()
				{
					TValueOrError<FString, FString> Result =
						Toolset->ExecuteTool(TEXT("AnotherTool"), FString()).Get();
					TestTrue(TEXT("NonAllowedTool_Error"), Result.HasError());
				});
			});

			Describe("BlockWinsOverAllow", [this]()
			{
				BeforeEach([this]()
				{
					Toolset->SetNameFilters({TEXT("Fake.SomeTool")}, {TEXT("/^Fake$/"), TEXT("Fake.SomeTool")});
				});

				It("excludes tool from schema when both blocked and allowed", [this]()
				{
					TestFalse(TEXT("BlockedAndAllowed_Absent"),
						Toolset->GetJsonSchema().ListToolNames().Contains(TEXT("Fake.SomeTool")));
					TestFalse(TEXT("BlockedAndAllowed_IsToolEnabled"),
						Toolset->IsToolEnabled(TEXT("Fake.SomeTool")));
				});

				It("returns error when executing tool that is both blocked and allowed", [this]()
				{
					TValueOrError<FString, FString> Result =
						Toolset->ExecuteTool(TEXT("SomeTool"), FString()).Get();
					TestTrue(TEXT("BlockedAndAllowed_Error"), Result.HasError());
				});
			});

		Describe("BlockList - regex", [this]()
		{
			BeforeEach([this]()
			{
				Toolset->SetNameFilters({TEXT("/SomeTool/")}, {});
			});

			It("excludes regex-matched tool from schema", [this]()
			{
				const TArray<FString> ToolNames = Toolset->GetJsonSchema().ListToolNames();
				TestFalse(TEXT("RegexBlocked_Absent"),
					ToolNames.Contains(TEXT("Fake.SomeTool")));
				TestTrue(TEXT("RegexNonBlocked_Present"),
					ToolNames.Contains(TEXT("Fake.AnotherTool")));
				TestFalse(TEXT("RegexBlocked_IsToolEnabled"),
					Toolset->IsToolEnabled(TEXT("Fake.SomeTool")));
				TestTrue(TEXT("RegexNonBlocked_IsToolEnabled"),
					Toolset->IsToolEnabled(TEXT("Fake.AnotherTool")));
			});

			It("returns error when regex-blocked tool is executed", [this]()
			{
				TValueOrError<FString, FString> Result =
					Toolset->ExecuteTool(TEXT("SomeTool"), FString()).Get();
				TestTrue(TEXT("RegexBlocked_Error"), Result.HasError());
			});

			It("executes non-matched tool successfully", [this]()
			{
				TValueOrError<FString, FString> Result =
					Toolset->ExecuteTool(TEXT("AnotherTool"), FString()).Get();
				TestTrue(TEXT("RegexNonBlocked_Success"), Result.HasValue());
			});
		});

		Describe("AllowList - regex", [this]()
		{
			BeforeEach([this]()
			{
				Toolset->SetNameFilters({}, {TEXT("/^Fake$/"), TEXT("/SomeTool/")});
			});

			It("excludes non-matched tools from schema", [this]()
			{
				const TArray<FString> ToolNames = Toolset->GetJsonSchema().ListToolNames();
				TestTrue(TEXT("RegexAllowed_Present"),
					ToolNames.Contains(TEXT("Fake.SomeTool")));
				TestFalse(TEXT("RegexNonAllowed_Absent"),
					ToolNames.Contains(TEXT("Fake.AnotherTool")));
				TestTrue(TEXT("RegexAllowed_IsToolEnabled"),
					Toolset->IsToolEnabled(TEXT("Fake.SomeTool")));
				TestFalse(TEXT("RegexNonAllowed_IsToolEnabled"),
					Toolset->IsToolEnabled(TEXT("Fake.AnotherTool")));
			});

			It("executes regex-allowed tool successfully", [this]()
			{
				TValueOrError<FString, FString> Result =
					Toolset->ExecuteTool(TEXT("SomeTool"), FString()).Get();
				TestTrue(TEXT("RegexAllowed_Success"), Result.HasValue());
			});

			It("returns error when non-matched tool is executed", [this]()
			{
				TValueOrError<FString, FString> Result =
					Toolset->ExecuteTool(TEXT("AnotherTool"), FString()).Get();
				TestTrue(TEXT("RegexNonAllowed_Error"), Result.HasError());
			});
		});

		It("ListTools returns all tools regardless of filters and enabled state", [this]()
			{
				Toolset->SetNameFilters({TEXT("Fake.SomeTool")}, {});
				Toolset->SetEnabled(false);
				TArray<FString> Tools = Toolset->ListToolNames();
				Tools.Sort();
				TArray<FString> Expected = {TEXT("Fake.AnotherTool"), TEXT("Fake.SomeTool")};
				TestEqual(TEXT("ListTools_ExactMatch"), Tools, Expected);
			});
		});
	}

}  // namespace UE::ToolsetRegistry

#endif
