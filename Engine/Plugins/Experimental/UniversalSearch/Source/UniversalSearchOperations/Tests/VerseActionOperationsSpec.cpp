// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER

#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Guid.h"
#include "TedsActionSystem.h"
#include "TedsAssetDataColumns.h"
#include "TedsStandardActions.h"
#include "TedsVersePathAccess.h"
#include "TedsVersePathRegistry.h"
#include "VerseActionOperations.h"
#include "Verse/VersePathRegistry.h"

namespace UE::UniversalSearch::Tests
{
	using namespace UE::Editor::DataStorage;

	BEGIN_DEFINE_SPEC(FVerseActionOperationsSpec,
		"Editor.DataStorage.Actions.VerseOperations",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		ICoreProvider* Storage = nullptr;
		UActionSystem* ActionSystem = nullptr;
		FString Root;
		TArray<RowHandle> RowsToRemove;
		TArray<FString> PathsToUnmap;

		RowHandle AddPathRow(EVersePathKind Kind, const FString& Name, RowHandle Parent = InvalidRowHandle)
		{
			const FString Path = Root + Name;
			const RowHandle Row = AddVersePathRowForTesting(*Storage, Kind, Path, Parent);
			if (Row == InvalidRowHandle)
			{
				AddError(FString::Printf(TEXT("Couldn't stage Verse path '%s'."), *Path));
				return InvalidRowHandle;
			}
			RowsToRemove.Add(Row);
			PathsToUnmap.Add(Path);
			return Row;
		}

		/** A stand-in type info row for the class, linked to a stand-in asset row. bGeneratedBase tags it as a Verse asset type. */
		bool LinkClassToAsset(RowHandle ClassRow, bool bGeneratedBase = false)
		{
			const RelationTypeHandle TypeInfoOf = Storage->FindRelationType(TEXT("VersePathTypeInfoOf"));
			const RelationTypeHandle VerseTypeAsset = Storage->FindRelationType(UE::Editor::AssetData::VerseTypeAssetRelationName);
			if (!Storage->IsValidRelationType(TypeInfoOf) || !Storage->IsValidRelationType(VerseTypeAsset))
			{
				AddError(TEXT("The Verse type relations aren't registered."));
				return false;
			}
			static const FName TableName = TEXT("VerseActionOperationsSpec");
			TableHandle Table = Storage->FindTable(TableName);
			if (Table == InvalidTableHandle)
			{
				Table = Storage->RegisterTable({ FTypedElementLabelColumn::StaticStruct() }, TableName);
			}
			const RowHandle TypeInfoRow = Storage->AddRow(Table);
			const RowHandle AssetRow = Storage->AddRow(Table);
			RowsToRemove.Append({ TypeInfoRow, AssetRow });
			Storage->CreateRelation(TypeInfoOf, TypeInfoRow, ClassRow);
			Storage->CreateRelation(VerseTypeAsset, TypeInfoRow, AssetRow);
			if (bGeneratedBase)
			{
				Storage->AddColumn<FVerseAssetTag>(TypeInfoRow);
			}
			return true;
		}

		static FRowHandleArrayView View(const RowHandle& Row)
		{
			return FRowHandleArrayView(&Row, 1, FRowHandleArrayView::EFlags::IsSorted | FRowHandleArrayView::EFlags::IsUnique);
		}

		/** The path of a function the project declares, and its parent's, from the Verse path registry. False if there's none. */
		static bool FindProjectFunction(FString& OutPath, FString& OutParentPath)
		{
			using namespace UE::VersePathRegistry;
			TArray<FString> ProjectPaths;
			for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
			{
				const EPluginType Type = Plugin->GetType();
				if ((Type == EPluginType::Project || Type == EPluginType::Mod || Type == EPluginType::External) && !Plugin->GetDescriptor().VersePath.IsEmpty())
				{
					ProjectPaths.Add(Plugin->GetDescriptor().VersePath + TEXT("/"));
				}
			}
			TArray<TPair<FString, FPathHandle>> Functions;
			const FVersePathRegistry& Registry = FVersePathRegistry::Get();
			Registry.ForEachPath([&Functions, &ProjectPaths](FPathHandle, const FPathData& Data)
				{
					const FString Path(Data.Path.ToString());
					if (Data.Kind == EPathKind::Function && !Path.Contains(TEXT("operator'"))
						&& ProjectPaths.ContainsByPredicate([&Path](const FString& Root) { return Path.StartsWith(Root, ESearchCase::IgnoreCase); }))
					{
						Functions.Emplace(Path, Data.Parent);
					}
				});
			// A class's method if there's one, as its path spells the class differently in the registry and the compiler.
			const TPair<FString, FPathHandle>* Function = Functions.FindByPredicate([&Registry](const TPair<FString, FPathHandle>& Candidate)
				{
					FPathData ParentData;
					return Registry.TryGetPathData(Candidate.Value, ParentData) && ParentData.Kind == EPathKind::Class;
				});
			Function = Function ? Function : (Functions.IsEmpty() ? nullptr : &Functions[0]);
			if (!Function)
			{
				return false;
			}
			OutPath = Function->Key;
			OutParentPath = FString(Registry.GetPath(Function->Value).ToString());
			return !OutParentPath.IsEmpty();
		}

		/** The registry path of a class of a module the project declares, such as a state. Empty if there's none. */
		static FString FindProjectModuleClass()
		{
			using namespace UE::VersePathRegistry;
			TArray<FString> ProjectPaths;
			for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
			{
				const EPluginType Type = Plugin->GetType();
				if ((Type == EPluginType::Project || Type == EPluginType::Mod || Type == EPluginType::External) && !Plugin->GetDescriptor().VersePath.IsEmpty())
				{
					ProjectPaths.Add(Plugin->GetDescriptor().VersePath + TEXT("/"));
				}
			}
			const FVersePathRegistry& Registry = FVersePathRegistry::Get();
			TArray<TPair<FString, FPathHandle>> Classes;
			Registry.ForEachPath([&Classes, &ProjectPaths](FPathHandle, const FPathData& Data)
				{
					const FString Path(Data.Path.ToString());
					if (Data.Kind == EPathKind::Class
						&& ProjectPaths.ContainsByPredicate([&Path](const FString& Root) { return Path.StartsWith(Root, ESearchCase::IgnoreCase); }))
					{
						Classes.Emplace(Path, Data.Parent);
					}
				});
			for (const TPair<FString, FPathHandle>& Class : Classes)
			{
				FPathData ParentData;
				if (Registry.TryGetPathData(Class.Value, ParentData) && ParentData.Kind == EPathKind::Module)
				{
					return Class.Key;
				}
			}
			return FString();
		}

	END_DEFINE_SPEC(FVerseActionOperationsSpec)

	void FVerseActionOperationsSpec::Define()
	{
		BeforeEach([this]()
			{
				Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
				ActionSystem = Storage ? Storage->FindFactory<UActionSystem>() : nullptr;
				TestTrueExpr(ActionSystem != nullptr);
				// Each test stages its paths under its own domain so they can't collide with real Verse paths.
				Root = FString::Printf(TEXT("/VerseActionOperationsSpec_%s@test.com/"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
			});

		AfterEach([this]()
			{
				for (RowHandle Row : RowsToRemove)
				{
					if (Storage->IsRowAvailable(Row))
					{
						Storage->RemoveRow(Row);
					}
				}
				for (const FString& Path : PathsToUnmap)
				{
					RemoveVersePathRowMappingForTesting(*Storage, Path);
				}
				RowsToRemove.Reset();
				PathsToUnmap.Reset();
			});

		It("Offers Open for Verse classes and fields but not folders", [this]()
			{
				const RowHandle Module = AddPathRow(EVersePathKind::Module, TEXT("module"));
				const RowHandle Class = AddPathRow(EVersePathKind::Class, TEXT("module/my_class"), Module);
				const RowHandle Field = AddPathRow(EVersePathKind::Field, TEXT("module/my_constant"), Module);
				const RowHandle Open = ActionSystem->FindAction(Actions::Standard::Open);

				TArray<RowHandle> Found;
				ActionSystem->GetActions(Found, View(Class));
				TestTrueExpr(Found.Contains(Open));

				ActionSystem->GetActions(Found, View(Field));
				TestTrueExpr(Found.Contains(Open));

				ActionSystem->GetActions(Found, View(Module));
				TestFalseExpr(Found.Contains(Open));
			});

		It("Offers Browse for Verse classes and fields", [this]()
			{
				const RowHandle Module = AddPathRow(EVersePathKind::Module, TEXT("module"));
				const RowHandle Class = AddPathRow(EVersePathKind::Class, TEXT("module/my_class"), Module);
				const RowHandle Browse = ActionSystem->FindAction(Actions::Standard::Browse);

				TArray<RowHandle> Found;
				ActionSystem->GetActions(Found, View(Class));
				TestTrueExpr(Found.Contains(Browse));
				ActionSystem->GetActions(Found, View(Module));
				TestFalseExpr(Found.Contains(Browse));

				TArray<Actions::FRowOutcome> Outcomes;
				ActionSystem->Test(Outcomes, Browse, View(Class));
				TestTrue("Can browse", Outcomes.Num() == 1 && Outcomes[0].bSuccess);
			});

		It("Offers Open and Browse for Verse functions", [this]()
			{
				const RowHandle Module = AddPathRow(EVersePathKind::Module, TEXT("module"));
				const RowHandle Class = AddPathRow(EVersePathKind::Class, TEXT("module/my_class"), Module);
				const RowHandle Function = AddPathRow(EVersePathKind::Function, TEXT("module/my_class/my_function"), Class);
				const RowHandle Open = ActionSystem->FindAction(Actions::Standard::Open);
				const RowHandle Browse = ActionSystem->FindAction(Actions::Standard::Browse);

				TArray<RowHandle> Found;
				ActionSystem->GetActions(Found, View(Function));
				TestTrueExpr(Found.Contains(Open));
				TestTrueExpr(Found.Contains(Browse));

				TArray<Actions::FRowOutcome> Outcomes;
				ActionSystem->Test(Outcomes, Browse, View(Function));
				TestTrue("Can browse", Outcomes.Num() == 1 && Outcomes[0].bSuccess);
				// Not compiled, so there's no source to open.
				ActionSystem->Test(Outcomes, Open, View(Function));
				TestTrue("Can't open", Outcomes.Num() == 1 && !Outcomes[0].bSuccess);
			});

		It("Opens the source of a function the project declares", [this]()
			{
				FString Path;
				FString ParentPath;
				if (!FindProjectFunction(Path, ParentPath))
				{
					AddInfo(TEXT("The project declares no Verse functions."));
					return;
				}
				TestTrue(*FString::Printf(TEXT("Finds %s"), *Path), UniversalSearch::VerseOperations::CanOpenVerseDefinition(Path));
				const RowHandle Parent = ResolveVersePathRow(*Storage, ParentPath).GetValueOr(FTedsRowHandle{});
				if (!TestTrue(*FString::Printf(TEXT("Row for %s"), *ParentPath), Storage->IsRowAvailable(Parent)))
				{
					return;
				}
				// Functions have no registry rows; stage one as function search does.
				const RowHandle Function = AddVersePathRowForTesting(*Storage, EVersePathKind::Function, Path, Parent);
				if (!TestTrue(*FString::Printf(TEXT("Row for %s"), *Path), Storage->IsRowAvailable(Function)))
				{
					return;
				}
				RowsToRemove.Add(Function);
				PathsToUnmap.Add(Path);

				// Through Code Editor under Open With, as an editor for its class, such as the Verse Class Editor, goes first.
				const RowHandle Open = ActionSystem->FindAction(Actions::Standard::Open);
				TArray<RowHandle> Operations;
				ActionSystem->GetOperations(Operations, Open, Function);
				const RowHandle* Source = Operations.FindByPredicate([this](RowHandle Operation)
					{
						return ActionSystem->GetOperationLabel(Operation).BuildSourceString() == TEXT("Code Editor");
					});
				if (!TestNotNull("Code Editor operation", Source))
				{
					return;
				}
				TArray<Actions::FRowOutcome> Outcomes;
				ActionSystem->Test(Outcomes, Open, View(Function), *Source);
				if (TestEqual("Outcomes", Outcomes.Num(), 1))
				{
					TestTrue(*FString::Printf(TEXT("Can open %s: %s"), *Path, *Outcomes[0].Description.ToString()), Outcomes[0].bSuccess);
					TestEqual("Through the source", Outcomes[0].Description.BuildSourceString(), TEXT("Open the Verse source."));
				}
			});

		It("Opens the source of a class the project declares, by its path", [this]()
			{
				const FString Path = FindProjectModuleClass();
				if (Path.IsEmpty())
				{
					AddInfo(TEXT("The project declares no Verse classes in a module."));
					return;
				}
				// Not through a UClass, which a class such as a state doesn't have.
				TestTrue(*FString::Printf(TEXT("Finds %s"), *Path), UniversalSearch::VerseOperations::CanOpenVerseDefinition(Path));
				TestFalse("Doesn't find a missing class", UniversalSearch::VerseOperations::CanOpenVerseDefinition(Path + TEXT("_missing")));
			});

		It("Explains why a Verse definition with no asset or source can't open", [this]()
			{
				const RowHandle Class = AddPathRow(EVersePathKind::Class, TEXT("my_class"));
				const RowHandle Field = AddPathRow(EVersePathKind::Field, TEXT("my_constant"));
				const RowHandle Open = ActionSystem->FindAction(Actions::Standard::Open);

				TArray<Actions::FRowOutcome> Outcomes;
				ActionSystem->Test(Outcomes, Open, View(Class));
				if (TestEqual("Class outcomes", Outcomes.Num(), 1))
				{
					TestFalse("Class can't open", Outcomes[0].bSuccess);
					// The asset operation runs first, then the source operation, whose reason is kept.
					TestTrue(*FString::Printf(TEXT("Class reason: %s"), *Outcomes[0].Description.ToString()),
						Outcomes[0].Description.BuildSourceString().Contains(TEXT("Verse source")));
				}

				ActionSystem->Test(Outcomes, Open, View(Field));
				if (TestEqual("Field outcomes", Outcomes.Num(), 1))
				{
					TestFalse("Field can't open", Outcomes[0].bSuccess);
					TestTrue(*FString::Printf(TEXT("Field reason: %s"), *Outcomes[0].Description.ToString()),
						Outcomes[0].Description.BuildSourceString().Contains(TEXT("no asset")));
				}

				TestEqual("Apply does nothing", ActionSystem->Apply(Open, View(Class)).NumApplied, 0);
			});

		It("Opens the asset of the direct supertype for a class with no asset of its own", [this]()
			{
				// As asset reflection pairs the class it generates from an asset with a concrete class declared over it.
				const RowHandle Module = AddPathRow(EVersePathKind::Module, TEXT("module"));
				const RowHandle Reflected = AddPathRow(EVersePathKind::Class, TEXT("module/thing_reflected"), Module);
				const RowHandle Concrete = AddPathRow(EVersePathKind::Class, TEXT("module/thing"), Module);
				if (Reflected == InvalidRowHandle || Concrete == InvalidRowHandle || !LinkClassToAsset(Reflected, /*bGeneratedBase*/ true))
				{
					return;
				}
				// The generated base has an internal constructor, which hides it from the Verse view.
				if (!TestFalse("Set construct access",
					SetVersePathAccess(*Storage, Reflected, EVersePathAccessSetting::Construct, EVerseAccessLevel::Internal).HasError()))
				{
					return;
				}
				AddVersePathSubClassForTesting(*Storage, Concrete, Reflected);

				const RowHandle Open = ActionSystem->FindAction(Actions::Standard::Open);
				TArray<Actions::FRowOutcome> Outcomes;
				ActionSystem->Test(Outcomes, Open, View(Concrete));
				if (TestEqual("Outcomes", Outcomes.Num(), 1))
				{
					TestTrue("Can open", Outcomes[0].bSuccess);
					TestEqual("Through the asset", Outcomes[0].Description.BuildSourceString(), TEXT("Open the Verse asset."));
				}
			});
	}
}

#endif // WITH_AUTOMATION_WORKER
