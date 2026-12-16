// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Ticker.h"
#include "DataStorage/Features.h"
#include "DataStorage/Queries/Conditions.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Interfaces/IPluginManager.h"
#include "Deletion/DeletionOperationSystem.h"
#include "Misc/Guid.h"
#include "Misc/TextBuffer.h"
#include "Modules/ModuleManager.h"
#include "SearchProviderFactory.h"
#include "Standard/StandardOperationSystems.h"
#include "TedsActionSystem.h"
#include "TedsAssetDataColumns.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"
#include "TedsStandardActions.h"
#include "UI/ResultActions.h"
#include "UniversalSearchModule.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Verse/VersePathRegistry.h"
#include "VerseVM/VVMNames.h"

namespace UE::UniversalSearch::Tests
{
	using namespace UE::Editor::DataStorage;

	BEGIN_DEFINE_SPEC(FUniversalSearchActionsSpec,
		"Editor.UniversalSearch.Actions",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		static constexpr int32 MaxFramesToWait = 300;
		const FName VerseGroup = TEXT("UniSearch::Verse");
		const FName AssetsGroup = TEXT("UniSearch::Assets");

		ICoreProvider* Storage = nullptr;
		UUniversalSearchProviderFactory* TedsProvider = nullptr;
		TSharedPtr<FSearchResults> Results;
		FTSTicker::FDelegateHandle PendingTicker;

		/** Searches the Verse and Assets groups for Text and calls Done once the search finished. */
		void SearchVerse(const FString& Text, const FDoneDelegate& Done)
		{
			Results = MakeShared<FSearchResults>();
			Results->AddSearchProvider();
			const FName Groups[] = { VerseGroup, AssetsGroup };
			TedsProvider->TimedSearch(Results, Groups, Text);
			PendingTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
				[this, Done, FramesLeft = MaxFramesToWait](float) mutable
				{
					if (!Results->HasPendingSearches() || --FramesLeft <= 0)
					{
						TestFalse("Search finished", Results->HasPendingSearches());
						Done.Execute();
						return false;
					}
					return true;
				}));
		}

		TArray<RowHandle> RowsToRemove;

		/** A row with no data, so only the test's own operations accept it. */
		RowHandle AddPlainRow()
		{
			static const FName TableName = TEXT("UniversalSearchActionsSpec_Plain");
			TableHandle Table = Storage->FindTable(TableName);
			if (Table == InvalidTableHandle)
			{
				Table = Storage->RegisterTable({ FTypedElementLabelColumn::StaticStruct() }, TableName);
			}
			const RowHandle Row = Storage->AddRow(Table);
			RowsToRemove.Add(Row);
			return Row;
		}

		/** Adds an operation that accepts only Row and does nothing, removed after the test. */
		RowHandle AddOperationFor(UOperationSystem* System, RowHandle Row, FName Name, FText Label = FText(),
			int64 Priority = UOperationSystem::DefaultPriority)
		{
			if (!TestNotNull("Operation system", System))
			{
				return InvalidRowHandle;
			}
			const RowHandle Operation = System->AddOperation(Name,
				[](ICoreProvider&, RowHandle) -> TOptional<Operations::FResult> { return Operations::FResult(); },
				[](ICoreProvider&, RowHandle) { return true; },
				[Row](const ICoreProvider& InStorage, RowHandle Input) { return Operations::Utilities::GetSourceRow(InStorage, Input) == Row; },
				Priority);
			if (!Label.IsEmpty() && Storage->IsRowAvailable(Operation))
			{
				Storage->AddColumn(Operation, Operations::FLabelColumn{ .Value = MoveTemp(Label) });
			}
			RowsToRemove.Add(Operation);
			return Operation;
		}

		/**
		 * A Verse class row named Name, made the way the Verse path registry makes them, without depending on it. Its type info row is
		 * tagged as asset-backed if bAssetBacked.
		 */
		RowHandle AddVerseClassRow(FName Name, bool bAssetBacked)
		{
			using namespace UE::Editor::DataStorage::Queries;
			const UScriptStruct* ClassTag = "/Script/TedsVersePathRegistry.VersePathKindClassTag"_TypeOptional;
			const UScriptStruct* NameColumn = "/Script/TedsVersePathRegistry.VersePathNameSegmentColumn"_TypeOptional;
			const FNameProperty* NameProperty = NameColumn ? FindFProperty<FNameProperty>(NameColumn, TEXT("NameSegment")) : nullptr;
			const RelationTypeHandle TypeInfoOf = Storage->FindRelationType(TEXT("VersePathTypeInfoOf"));
			if (!ClassTag || !NameProperty || !Storage->IsValidRelationType(TypeInfoOf))
			{
				AddError(TEXT("The Verse path registry isn't loaded."));
				return InvalidRowHandle;
			}

			static const FName ClassTableName = TEXT("UniversalSearchActionsSpecVerseClass");
			static const FName TypeTableName = TEXT("UniversalSearchActionsSpecVerseType");
			TableHandle ClassTable = Storage->FindTable(ClassTableName);
			if (ClassTable == InvalidTableHandle)
			{
				ClassTable = Storage->RegisterTable({ ClassTag, NameColumn }, ClassTableName);
			}
			TableHandle TypeTable = Storage->FindTable(TypeTableName);
			if (TypeTable == InvalidTableHandle)
			{
				TypeTable = Storage->RegisterTable({ FVerseAssetTag::StaticStruct() }, TypeTableName);
			}

			const RowHandle ClassRow = Storage->AddRow(ClassTable);
			NameProperty->SetPropertyValue_InContainer(Storage->GetColumnData(ClassRow, NameColumn), Name);
			RowsToRemove.Add(ClassRow);
			if (bAssetBacked)
			{
				const RowHandle TypeInfoRow = Storage->AddRow(TypeTable);
				RowsToRemove.Add(TypeInfoRow);
				Storage->CreateRelation(TypeInfoOf, TypeInfoRow, ClassRow);
			}
			return ClassRow;
		}

		/** A Verse field row named Name in Parent, made the way the Verse path registry makes them. */
		RowHandle AddVerseFieldRow(FName Name, RowHandle Parent)
		{
			using namespace UE::Editor::DataStorage::Queries;
			const UScriptStruct* FieldTag = "/Script/TedsVersePathRegistry.VersePathKindFieldTag"_TypeOptional;
			const UScriptStruct* NameColumn = "/Script/TedsVersePathRegistry.VersePathNameSegmentColumn"_TypeOptional;
			const FNameProperty* NameProperty = NameColumn ? FindFProperty<FNameProperty>(NameColumn, TEXT("NameSegment")) : nullptr;
			const RelationTypeHandle ChildOf = Storage->FindRelationType(TEXT("VersePathChildOf"));
			if (!FieldTag || !NameProperty || !Storage->IsValidRelationType(ChildOf))
			{
				AddError(TEXT("The Verse path registry isn't loaded."));
				return InvalidRowHandle;
			}

			static const FName FieldTableName = TEXT("UniversalSearchActionsSpecVerseField");
			TableHandle FieldTable = Storage->FindTable(FieldTableName);
			if (FieldTable == InvalidTableHandle)
			{
				FieldTable = Storage->RegisterTable({ FieldTag, NameColumn }, FieldTableName);
			}
			const RowHandle FieldRow = Storage->AddRow(FieldTable);
			NameProperty->SetPropertyValue_InContainer(Storage->GetColumnData(FieldRow, NameColumn), Name);
			RowsToRemove.Add(FieldRow);
			Storage->CreateRelation(ChildOf, FieldRow, Parent);
			return FieldRow;
		}

		/** A Verse module row named Name, made the way the Verse path registry makes them. */
		RowHandle AddVerseModuleRow(FName Name)
		{
			using namespace UE::Editor::DataStorage::Queries;
			const UScriptStruct* ModuleTag = "/Script/TedsVersePathRegistry.VersePathKindModuleTag"_TypeOptional;
			const UScriptStruct* NameColumn = "/Script/TedsVersePathRegistry.VersePathNameSegmentColumn"_TypeOptional;
			const FNameProperty* NameProperty = NameColumn ? FindFProperty<FNameProperty>(NameColumn, TEXT("NameSegment")) : nullptr;
			if (!ModuleTag || !NameProperty)
			{
				AddError(TEXT("The Verse path registry isn't loaded."));
				return InvalidRowHandle;
			}

			static const FName ModuleTableName = TEXT("UniversalSearchActionsSpecVerseModule");
			TableHandle ModuleTable = Storage->FindTable(ModuleTableName);
			if (ModuleTable == InvalidTableHandle)
			{
				ModuleTable = Storage->RegisterTable({ ModuleTag, NameColumn }, ModuleTableName);
			}
			const RowHandle ModuleRow = Storage->AddRow(ModuleTable);
			NameProperty->SetPropertyValue_InContainer(Storage->GetColumnData(ModuleRow, NameColumn), Name);
			RowsToRemove.Add(ModuleRow);
			return ModuleRow;
		}

		/** The value row of a module-level Verse instance, linked to its field as the registry links them. */
		RowHandle AddVerseValueRow(UObject& Value, RowHandle Field)
		{
			const RelationTypeHandle ValueOf = Storage->FindRelationType(TEXT("VerseEntityFields.VerseFieldValueOf"));
			if (!Storage->IsValidRelationType(ValueOf))
			{
				AddError(TEXT("The Verse entity fields aren't loaded."));
				return InvalidRowHandle;
			}

			static const FName ValueTableName = TEXT("UniversalSearchActionsSpecVerseValue");
			TableHandle ValueTable = Storage->FindTable(ValueTableName);
			if (ValueTable == InvalidTableHandle)
			{
				ValueTable = Storage->RegisterTable({ FTypedElementUObjectColumn::StaticStruct() }, ValueTableName);
			}
			const RowHandle ValueRow = Storage->AddRow(ValueTable);
			Storage->GetColumn<FTypedElementUObjectColumn>(ValueRow)->Object = &Value;
			RowsToRemove.Add(ValueRow);
			Storage->CreateRelation(ValueOf, ValueRow, Field);
			return ValueRow;
		}

		TArray<RowHandle> GetVerseResults(FName GroupName = NAME_None)
		{
			GroupName = GroupName.IsNone() ? VerseGroup : GroupName;
			TArray<RowHandle> Rows;
			if (Results && Results->HasGroup(GroupName))
			{
				FSearchResults::FScopedDataGroup Group = Results->GetResultsFor(GroupName);
				Rows.Append(Group.GetData().GetRows().begin(), Group.GetData().GetRows().Num());
			}
			return Rows;
		}

		struct FVerseFunctionName
		{
			FString Name;
			bool bInProject = false;
		};

		/** The names of the registered Verse functions, and whether each is in the project's code: under a project plugin's Verse path. */
		static TArray<FVerseFunctionName> ListVerseFunctions()
		{
			TArray<FString> ProjectPaths;
			for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
			{
				const EPluginType Type = Plugin->GetType();
				if ((Type == EPluginType::Project || Type == EPluginType::Mod || Type == EPluginType::External) && !Plugin->GetDescriptor().VersePath.IsEmpty())
				{
					ProjectPaths.Add(Plugin->GetDescriptor().VersePath);
				}
			}
			TArray<FVerseFunctionName> Functions;
			UE::VersePathRegistry::FVersePathRegistry::Get().ForEachPath(
				[&Functions, &ProjectPaths](UE::VersePathRegistry::FPathHandle, const UE::VersePathRegistry::FPathData& Data)
				{
					if (Data.Kind != UE::VersePathRegistry::EPathKind::Function)
					{
						return;
					}
					const FString Path(Data.Path.ToString());
					const int32 NameStart = Path.FindLastCharByPredicate([](TCHAR Char) { return Char == TEXT('/') || Char == TEXT('.'); }) + 1;
					const bool bInProject = ProjectPaths.ContainsByPredicate([&Path](const FString& Root)
						{
							return Path.StartsWith(Root, ESearchCase::IgnoreCase) && (Path.Len() == Root.Len() || Path[Root.Len()] == TEXT('/'));
						});
					if (!Path.RightChop(NameStart).StartsWith(TEXT("operator'")))
					{
						Functions.Add({ Path.RightChop(NameStart), bInProject });
					}
				});
			return Functions;
		}

		TArray<RowHandle> GetVerseFunctionResults()
		{
			const UScriptStruct* FunctionTag = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathKindFunctionTag"));
			TArray<RowHandle> Rows = GetVerseResults();
			Rows.RemoveAll([this, FunctionTag](RowHandle Row)
				{
					return !FunctionTag || !Storage->HasColumns(Row, TConstArrayView<const UScriptStruct*>({ FunctionTag }));
				});
			return Rows;
		}

	END_DEFINE_SPEC(FUniversalSearchActionsSpec)

	void FUniversalSearchActionsSpec::Define()
	{
		BeforeEach([this]()
			{
				Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
				TestTrueExpr(Storage != nullptr);

				TedsProvider = nullptr;
				const FUniversalSearchModule& Module = FModuleManager::GetModuleChecked<FUniversalSearchModule>(TEXT("UniversalSearch"));
				if (USearchProviderContainer* Container = Module.GetProvidersForTesting())
				{
					const UClass* TedsProviderClass = FindObject<UClass>(nullptr, TEXT("/Script/TedsSearchProvider.TedsQueryStackSearchProviderFactory"));
					for (UUniversalSearchProviderFactory* Provider : Container->GetProviders())
					{
						if (Provider && Provider->GetClass() == TedsProviderClass)
						{
							TedsProvider = Provider;
						}
					}
				}
				if (!TedsProvider)
				{
					AddError(TEXT("The TEDS search provider wasn't created."));
				}
			});

		AfterEach([this]()
			{
				FTSTicker::RemoveTicker(PendingTicker);
				for (RowHandle Row : RowsToRemove)
				{
					if (Storage->IsRowAvailable(Row))
					{
						Storage->RemoveRow(Row);
					}
				}
				RowsToRemove.Reset();
				if (Results && TedsProvider)
				{
					TedsProvider->ClearSearch(Results);
				}
				Results.Reset();
			});

		It("Leaves online documentation search off by default", [this]()
			{
				const UClass* OnlineDocClass = FindObject<UClass>(nullptr, TEXT("/Script/OnlineDocSearchProvider.OnlineDocSearchProviderFactory"));
				if (TestNotNull("Online doc provider class", OnlineDocClass))
				{
					TestFalse("Enabled", OnlineDocClass->GetDefaultObject<UUniversalSearchProviderFactory>()->IsEnabled());
				}
			});

		It("Has a Verse group", [this]()
			{
				TArray<FGroupDescription> Groups;
				if (TedsProvider)
				{
					TedsProvider->GetGroups(Groups);
				}
				TestTrue("Verse group", Groups.ContainsByPredicate([this](const FGroupDescription& Group) { return Group.Id == VerseGroup; }));
			});

		LatentIt("Finds only Verse classes, interfaces, fields and functions in the Verse group", [this](const FDoneDelegate& Done)
			{
				if (!TedsProvider)
				{
					Done.Execute();
					return;
				}
				// verse::entity is /Verse.org/SceneGraph/entity
				SearchVerse(TEXT("entity"), FDoneDelegate::CreateLambda([this, Done]()
					{
						const TArray<RowHandle> Rows = GetVerseResults();
						TestTrue("Found Verse classes", !Rows.IsEmpty());

						const UScriptStruct* ClassTag = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathKindClassTag"));
						const UScriptStruct* InterfaceTag = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathKindInterfaceTag"));
						const UScriptStruct* FieldTag = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathKindFieldTag"));
						const UScriptStruct* FunctionTag = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathKindFunctionTag"));
						for (RowHandle Row : Rows)
						{
							const bool bIsVerseType = Storage->HasColumns(Row, TConstArrayView<const UScriptStruct*>({ ClassTag }))
								|| Storage->HasColumns(Row, TConstArrayView<const UScriptStruct*>({ InterfaceTag }))
								|| Storage->HasColumns(Row, TConstArrayView<const UScriptStruct*>({ FieldTag }))
								|| Storage->HasColumns(Row, TConstArrayView<const UScriptStruct*>({ FunctionTag }));
							if (!bIsVerseType)
							{
								AddError(FString::Printf(TEXT("Row %llu in the Verse group isn't a Verse class, interface, field or function."), Row.AsNumber()));
								break;
							}
						}
						Done.Execute();
					}));
			});

		LatentIt("Finds Verse fields, except in a class asset reflection generates", [this](const FDoneDelegate& Done)
			{
				const FString Unique = FString::Printf(TEXT("uspec%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)).ToLower();
				const RowHandle Class = AddVerseClassRow(FName(Unique + TEXT("_device")), false);
				const RowHandle Reflected = AddVerseClassRow(FName(Unique + TEXT("_mesh_reflected")), true);
				const RowHandle Field = Class != InvalidRowHandle ? AddVerseFieldRow(FName(Unique + TEXT("_count")), Class) : InvalidRowHandle;
				const RowHandle ReflectedField = Reflected != InvalidRowHandle ? AddVerseFieldRow(FName(Unique + TEXT("_scale")), Reflected) : InvalidRowHandle;
				// The reflected class is hidden once its concrete class exists.
				const RowHandle Concrete = AddVerseClassRow(FName(Unique + TEXT("_mesh")), false);
				const RelationTypeHandle SubClass = Storage->FindRelationType(TEXT("VersePathSubClass"));
				if (!TedsProvider || Field == InvalidRowHandle || ReflectedField == InvalidRowHandle || Concrete == InvalidRowHandle
					|| !Storage->IsValidRelationType(SubClass))
				{
					AddError(TEXT("Couldn't stage the Verse fields."));
					Done.Execute();
					return;
				}
				Storage->CreateRelation(SubClass, Concrete, Reflected);

				SearchVerse(Unique, FDoneDelegate::CreateLambda([this, Done, Class, Field, ReflectedField]()
					{
						const TArray<RowHandle> Rows = GetVerseResults();
						TestTrue("Field listed", Rows.Contains(Field));
						TestTrue("Its class listed", Rows.Contains(Class));
						TestTrue("Field after its class", Rows.IndexOfByKey(Class) < Rows.IndexOfByKey(Field));
						TestFalse("Field of a reflected class hidden", Rows.Contains(ReflectedField) || GetVerseResults(AssetsGroup).Contains(ReflectedField));
						Done.Execute();
					}));
			});

		LatentIt("Lists the concrete class of a reflected asset, not the class generated from the asset", [this](const FDoneDelegate& Done)
			{
				const RelationTypeHandle SubClass = Storage->FindRelationType(TEXT("VersePathSubClass"));
				const FString Unique = FString::Printf(TEXT("uspec%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)).ToLower();
				const RowHandle Concrete = AddVerseClassRow(FName(Unique + TEXT("_mesh")), false);
				const RowHandle Reflected = AddVerseClassRow(FName(Unique + TEXT("_mesh_reflected")), true);
				// An asset-backed class without a concrete class, as Fortnite's, stays listed.
				const RowHandle AssetClass = AddVerseClassRow(FName(Unique + TEXT("_item")), true);
				if (!TedsProvider || !Storage->IsValidRelationType(SubClass) || Concrete == InvalidRowHandle || Reflected == InvalidRowHandle)
				{
					AddError(TEXT("Couldn't stage the Verse classes."));
					Done.Execute();
					return;
				}
				Storage->CreateRelation(SubClass, Concrete, Reflected);

				SearchVerse(Unique, FDoneDelegate::CreateLambda([this, Done, Concrete, Reflected, AssetClass]()
					{
						// The concrete class gets its asset from the reflected class it derives from.
						const TArray<RowHandle> Rows = GetVerseResults();
						const TArray<RowHandle> AssetRows = GetVerseResults(AssetsGroup);
						TestTrue("Concrete class listed in Assets", AssetRows.Contains(Concrete));
						TestFalse("Concrete class not in Verse", Rows.Contains(Concrete));
						TestFalse("Reflected class hidden", Rows.Contains(Reflected) || AssetRows.Contains(Reflected));
						TestTrue("Asset class without a concrete class listed in Assets", AssetRows.Contains(AssetClass));
						TestFalse("Asset class not in Verse", Rows.Contains(AssetClass));
						Done.Execute();
					}));
			});

		LatentIt("Lists the project's Verse functions, and removes them on the next search", [this](const FDoneDelegate& Done)
			{
				const TArray<FVerseFunctionName> Functions = ListVerseFunctions();
				const FVerseFunctionName* ProjectFunction = Functions.FindByPredicate([](const FVerseFunctionName& Function) { return Function.bInProject; });
				if (!TedsProvider || !ProjectFunction)
				{
					AddInfo(TEXT("The project has no Verse functions."));
					Done.Execute();
					return;
				}
				const FString Name = ProjectFunction->Name;
				int32 Expected = 0;
				for (const FVerseFunctionName& Function : Functions)
				{
					Expected += Function.bInProject && Function.Name.Contains(Name) ? 1 : 0;
				}
				SearchVerse(Name, FDoneDelegate::CreateLambda([this, Done, Name, Expected]()
					{
						const TArray<RowHandle> Rows = GetVerseFunctionResults();
						const UScriptStruct* NameColumn = FindObject<UScriptStruct>(nullptr, TEXT("/Script/TedsVersePathRegistry.VersePathNameSegmentColumn"));
						const FNameProperty* NameProperty = NameColumn ? FindFProperty<FNameProperty>(NameColumn, TEXT("NameSegment")) : nullptr;
						TestEqual(*FString::Printf(TEXT("Functions listed for '%s'"), *Name), Rows.Num(), Expected);
						if (!Rows.IsEmpty() && TestNotNull("Name property", NameProperty))
						{
							const void* Column = Storage->GetColumnData(Rows[0], NameColumn);
							const FString RowName = Column ? NameProperty->GetPropertyValue_InContainer(Column).ToString() : FString();
							TestTrue(*FString::Printf(TEXT("'%s' has the name searched"), *RowName), RowName.Contains(Name));
							// Kept after ClearSearch, for an action the palette runs after it closes.
							TedsProvider->ClearSearch(Results);
							TestTrue("Row kept after the search is cleared", Storage->IsRowAvailable(Rows[0]));
							const RowHandle Row = Rows[0];
							SearchVerse(Name + TEXT("_next"), FDoneDelegate::CreateLambda([this, Done, Row]()
								{
									TestFalse("Row removed by the next search", Storage->IsRowAvailable(Row));
									Done.Execute();
								}));
							return;
						}
						Done.Execute();
					}));
			});

		LatentIt("Hides Verse operators", [this](const FDoneDelegate& Done)
			{
				if (!TedsProvider)
				{
					Done.Execute();
					return;
				}
				SearchVerse(TEXT("operator'"), FDoneDelegate::CreateLambda([this, Done]()
					{
						TestEqual("Operators listed", GetVerseFunctionResults().Num(), 0);
						Done.Execute();
					}));
			});

		LatentIt("Lists no Verse functions from outside the project", [this](const FDoneDelegate& Done)
			{
				const TArray<FVerseFunctionName> Functions = ListVerseFunctions();
				// A function outside the project whose name no project function's name contains.
				const FVerseFunctionName* OtherFunction = Functions.FindByPredicate([&Functions](const FVerseFunctionName& Candidate)
					{
						return !Candidate.bInProject && Candidate.Name.Len() > 2 && !Functions.ContainsByPredicate([&Candidate](const FVerseFunctionName& Function)
							{
								return Function.bInProject && Function.Name.Contains(Candidate.Name);
							});
					});
				if (!TedsProvider || !OtherFunction)
				{
					AddInfo(TEXT("No Verse function outside the project to search for."));
					Done.Execute();
					return;
				}
				SearchVerse(OtherFunction->Name, FDoneDelegate::CreateLambda([this, Done, Name = OtherFunction->Name]()
					{
						TestEqual(*FString::Printf(TEXT("Functions listed for '%s'"), *Name), GetVerseFunctionResults().Num(), 0);
						Done.Execute();
					}));
			});

		LatentIt("Hides a module-level value asset reflection generates", [this](const FDoneDelegate& Done)
			{
				const FString Unique = FString::Printf(TEXT("uspec%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)).ToLower();
				const RowHandle Module = AddVerseModuleRow(FName(Unique + TEXT("_module")));
				const RowHandle Generated = Module != InvalidRowHandle ? AddVerseFieldRow(FName(Unique + TEXT("_mesh_asset")), Module) : InvalidRowHandle;
				const RowHandle Authored = Module != InvalidRowHandle ? AddVerseFieldRow(FName(Unique + TEXT("_settings")), Module) : InvalidRowHandle;
				// The asset digest puts a plugin's generated values in its Assets Verse package; authored code is in its content package.
				const TStrongObjectPtr<UObject> GeneratedValue(NewObject<UTextBuffer>(
					CreatePackage(*FString(Verse::Names::GetUPackagePathForAssets(FStringView(Unique)))), NAME_None, RF_Transient));
				const TStrongObjectPtr<UObject> AuthoredValue(NewObject<UTextBuffer>(
					CreatePackage(*FString(Verse::Names::GetUPackagePathForContent(FStringView(Unique)))), NAME_None, RF_Transient));
				if (!TedsProvider || Generated == InvalidRowHandle || Authored == InvalidRowHandle
					|| AddVerseValueRow(*GeneratedValue, Generated) == InvalidRowHandle || AddVerseValueRow(*AuthoredValue, Authored) == InvalidRowHandle)
				{
					AddError(TEXT("Couldn't stage the module-level values."));
					Done.Execute();
					return;
				}

				SearchVerse(Unique, FDoneDelegate::CreateLambda([this, Done, Generated, Authored, GeneratedValue, AuthoredValue]()
					{
						const TArray<RowHandle> Rows = GetVerseResults();
						TestTrue("Authored value listed", Rows.Contains(Authored));
						TestFalse("Generated value hidden", Rows.Contains(Generated));
						Done.Execute();
					}));
			});

		LatentIt("Lists an asset in Assets unless a Verse type stands for it", [this](const FDoneDelegate& Done)
			{
				const FString Unique = FString::Printf(TEXT("uspec%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits)).ToLower();
				const RelationTypeHandle VerseTypeAsset = Storage->FindRelationType(TEXT("VerseTypeAsset"));
				const RowHandle Module = AddVerseModuleRow(FName(Unique + TEXT("_module")));
				const RowHandle Field = Module != InvalidRowHandle ? AddVerseFieldRow(FName(Unique + TEXT("_value")), Module) : InvalidRowHandle;
				const TStrongObjectPtr<UObject> Value(NewObject<UTextBuffer>(GetTransientPackage(), NAME_None, RF_Transient));
				const RowHandle ValueRow = Field != InvalidRowHandle ? AddVerseValueRow(*Value, Field) : InvalidRowHandle;
				if (!TedsProvider || !Storage->IsValidRelationType(VerseTypeAsset) || ValueRow == InvalidRowHandle)
				{
					AddError(TEXT("Couldn't stage the assets."));
					Done.Execute();
					return;
				}

				static const FName AssetTableName = TEXT("UniversalSearchActionsSpecAsset");
				static const FName TypeTableName = TEXT("UniversalSearchActionsSpecClassType");
				TableHandle AssetTable = Storage->FindTable(AssetTableName);
				if (AssetTable == InvalidTableHandle)
				{
					AssetTable = Storage->RegisterTable({ FAssetTag::StaticStruct(), FAssetNameColumn::StaticStruct() }, AssetTableName);
				}
				TableHandle TypeTable = Storage->FindTable(TypeTableName);
				if (TypeTable == InvalidTableHandle)
				{
					TypeTable = Storage->RegisterTable({ FTypedElementClassTypeInfoColumn::StaticStruct() }, TypeTableName);
				}
				auto AddAsset = [this, AssetTable](const FString& Name)
					{
						const RowHandle Row = Storage->AddRow(AssetTable);
						Storage->GetColumn<FAssetNameColumn>(Row)->Name = FName(Name);
						RowsToRemove.Add(Row);
						return Row;
					};
				// A module-level value's asset, such as a texture the asset digest makes a value for, and a Verse class's asset.
				const RowHandle ValueAsset = AddAsset(Unique + TEXT("_texture"));
				const RowHandle TypeAsset = AddAsset(Unique + TEXT("_mesh"));
				const RowHandle TypeRow = Storage->AddRow(TypeTable);
				RowsToRemove.Add(TypeRow);
				Storage->CreateRelation(VerseTypeAsset, ValueRow, ValueAsset);
				Storage->CreateRelation(VerseTypeAsset, TypeRow, TypeAsset);

				SearchVerse(Unique, FDoneDelegate::CreateLambda([this, Done, ValueAsset, TypeAsset, Value]()
					{
						const TArray<RowHandle> AssetRows = GetVerseResults(AssetsGroup);
						TestTrue("Value's asset listed", AssetRows.Contains(ValueAsset));
						TestFalse("Verse type's asset not listed", AssetRows.Contains(TypeAsset));
						Done.Execute();
					}));
			});

		It("Lists only actions that take you to a result", [this]()
			{
				UActionSystem* ActionSystem = Storage->FindFactory<UActionSystem>();
				const RowHandle Row = AddVerseClassRow(*FString::Printf(TEXT("spec_%s"), *FGuid::NewGuid().ToString()), false);
				if (!TestNotNull("Action system", ActionSystem) || Row == InvalidRowHandle)
				{
					return;
				}
				using namespace Actions;
				AddOperationFor(Storage->FindFactory<UFocusOperationSystem>(), Row, TEXT("UniversalSearchSpecFocus"));
				AddOperationFor(Storage->FindFactory<UDeletionOperationSystem>(), Row, TEXT("UniversalSearchSpecDelete"));

				TArray<RowHandle> Applicable;
				ActionSystem->GetActions(Applicable, FRowHandleArrayView(&Row, 1, FRowHandleArrayView::EFlags::IsSorted | FRowHandleArrayView::EFlags::IsUnique));
				TestTrue("Delete applies", Applicable.Contains(ActionSystem->FindAction(Standard::Delete)));

				TArray<UI::ResultActions::FEntry> Entries;
				UI::ResultActions::GetEntries(Entries, *Storage, Row);
				const auto Lists = [&Entries](RowHandle Action) { return Entries.ContainsByPredicate([Action](const UI::ResultActions::FEntry& Entry) { return Entry.Action == Action; }); };
				TestTrue("Focus", Lists(ActionSystem->FindAction(Standard::Focus)));
				TestFalse("Delete", Lists(ActionSystem->FindAction(Standard::Delete)));
			});

		It("Puts Open first as the default, with a choice of where to open", [this]()
			{
				UActionSystem* ActionSystem = Storage->FindFactory<UActionSystem>();
				const RowHandle Row = AddPlainRow();
				if (!TestNotNull("Action system", ActionSystem) || Row == InvalidRowHandle)
				{
					return;
				}
				using namespace Actions;
				AddOperationFor(Storage->FindFactory<UFocusOperationSystem>(), Row, TEXT("UniversalSearchSpecFocus"));
				UOpenOperationSystem* Open = Storage->FindFactory<UOpenOperationSystem>();
				const RowHandle Second = AddOperationFor(Open, Row, TEXT("UniversalSearchSpecOpenSecond"), INVTEXT("Second Editor"));
				const RowHandle First = AddOperationFor(Open, Row, TEXT("UniversalSearchSpecOpenFirst"), INVTEXT("First Editor"),
					UOperationSystem::DefaultPriority + 1);

				TArray<UI::ResultActions::FEntry> Entries;
				UI::ResultActions::GetEntries(Entries, *Storage, Row);
				if (!TestTrue("Entries", !Entries.IsEmpty()))
				{
					return;
				}
				TestEqual("Open first", Entries[0].Action, ActionSystem->FindAction(Standard::Open));
				TestTrue("Open is the default", Entries[0].bIsDefault);
				if (TestEqual("Choices", Entries[0].Choices.Num(), 2))
				{
					TestEqual("First choice", Entries[0].Choices[0].Operation, First);
					TestEqual("First label", Entries[0].Choices[0].Label.ToString(), FString(TEXT("First Editor")));
					TestEqual("Second choice", Entries[0].Choices[1].Operation, Second);
				}
				for (const UI::ResultActions::FEntry& Entry : Entries)
				{
					TestTrue(FString::Printf(TEXT("No choice for %s"), *Entry.Label.ToString()), Entry.Action == Entries[0].Action || Entry.Choices.IsEmpty());
				}
			});

		LatentIt("Builds an action menu for a Verse result", [this](const FDoneDelegate& Done)
			{
				if (!TedsProvider)
				{
					Done.Execute();
					return;
				}
				SearchVerse(TEXT("entity"), FDoneDelegate::CreateLambda([this, Done]()
					{
						const TArray<RowHandle> Rows = GetVerseResults();
						if (TestTrue("Found Verse classes", !Rows.IsEmpty()))
						{
							TestTrue("Menu", UI::ResultActions::MakeMenu(*Storage, Rows[0]).IsValid());
						}
						TestFalse("No menu for an invalid row", UI::ResultActions::MakeMenu(*Storage, InvalidRowHandle).IsValid());
						Done.Execute();
					}));
			});
	}
}

#endif // WITH_AUTOMATION_TESTS
