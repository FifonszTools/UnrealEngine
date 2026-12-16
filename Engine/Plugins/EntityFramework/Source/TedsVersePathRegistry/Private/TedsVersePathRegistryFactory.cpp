// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsVersePathRegistryFactory.h"

#include "Algo/Reverse.h"
#include "DataStorage/Features.h"
#include "DataStorage/MapKey.h"
#include "Elements/Columns/TedsTypeInfoColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Features/IModularFeatures.h"
#include "HAL/IConsoleManager.h"
#include "IVerseAccessSpecifierProvider.h"
#include "Modules/ModuleManager.h"
#include "TedsVerseAccessProviderImpl.h"
#include "TedsVersePathRegistry.h"
#include "TedsVersePathRegistryColumns.h"
#include "TedsVersePathSyncImpl.h"
#include "Verse/VersePathRegistry.h"
#include "VersePathRegistryView.h"
#include "VersePathRowUtils.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"

namespace
{
	/** Activation name of the query which links the class type info rows to their Verse path rows */
	const FName LinkTypeInfoRowsActivationName("VersePathRegistry.LinkTypeInfoRows");
}

UTedsVersePathRegistryFactory::UTedsVersePathRegistryFactory() = default;
UTedsVersePathRegistryFactory::~UTedsVersePathRegistryFactory() = default;

UE::Editor::DataStorage::IVerseAccessSpecifierProvider& UTedsVersePathRegistryFactory::GetAccessProvider() const
{
	check(AccessProvider);
	return *AccessProvider;
}

void UTedsVersePathRegistryFactory::PreRegister(ICoreProvider& InDataStorage)
{
	DataStorage = &InDataStorage;
}

void UTedsVersePathRegistryFactory::RegisterTables(
	ICoreProvider& InDataStorage,
	UE::Editor::DataStorage::ICompatibilityProvider& /*Compat*/)
{
	using namespace UE::Editor::DataStorage;

	VersePathTable = InDataStorage.RegisterTable<
		FVersePathNameSegmentColumn,
		FVersePathRegistryHandleColumn>(VersePathTableName);

	const FTableRegistrationOptions DerivedFromBase{.SourceTable = VersePathTable};

	// Each kind gets its own table; the per-kind schema tag is the row-level kind
	// discriminator queries already use via HasColumns.
	VersePathDomainTable = InDataStorage.RegisterTable<
		FVersePathKindDomainTag>(VersePathDomainTableName, DerivedFromBase);

	VersePathModuleTable = InDataStorage.RegisterTable<
		FVersePathKindModuleTag,
		FVersePathReadAccessColumn>(VersePathModuleTableName, DerivedFromBase);

	VersePathClassTable = InDataStorage.RegisterTable<
		FVersePathKindClassTag,
		FVersePathReadAccessColumn,
		FVersePathConstructorAccessColumn>(VersePathClassTableName, DerivedFromBase);

	VersePathInterfaceTable = InDataStorage.RegisterTable<
		FVersePathKindInterfaceTag,
		FVersePathReadAccessColumn,
		FVersePathConstructorAccessColumn>(VersePathInterfaceTableName, DerivedFromBase);

	VersePathFunctionTable = InDataStorage.RegisterTable<
		FVersePathKindFunctionTag,
		FVersePathReadAccessColumn>(VersePathFunctionTableName, DerivedFromBase);

	VersePathFieldTable = InDataStorage.RegisterTable<
		FVersePathKindFieldTag,
		FVersePathReadAccessColumn>(VersePathFieldTableName, DerivedFromBase);

	VersePathAliasTable = InDataStorage.RegisterTable<
		FVersePathKindAliasTag>(VersePathAliasTableName, DerivedFromBase);
}

void UTedsVersePathRegistryFactory::RegisterHierarchies(ICoreProvider& InDataStorage)
{
	using namespace UE::Editor::DataStorage;

	using EDP = FTedsRelationRoleTraits::EDestructionPolicy;

	VersePathChildOfRelation = InDataStorage.RegisterRelationType(FRelationRegistrationParams{
		.Name = VersePathChildOfRelationName,
		.Traits = FTedsRelationTraits{
			.Subject = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.Object = {.bExclusive = true, .DestructionPolicy = EDP::Cascade},
			.HierarchyMode = EHierarchyMode::WalkOnly,
		},
		// So a view of the Verse path tree updates when a row moves to a new parent
		.bEnableSubjectChangedColumn = true,
	});

	VersePathSubClassRelation = InDataStorage.RegisterRelationType(FRelationRegistrationParams{
		.Name = VersePathSubClassRelationName,
		.Traits = FTedsRelationTraits{
			.Subject = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.Object = {.bExclusive = true, .DestructionPolicy = EDP::CleanUp},
			.HierarchyMode = EHierarchyMode::IntervalEncoded,
			.IntervalGap = 1000,
		},
	});

	VersePathImplementsRelation = InDataStorage.RegisterRelationType(FRelationRegistrationParams{
		.Name = VersePathImplementsRelationName,
		.Traits = FTedsRelationTraits{
			.Subject = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.Object = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.HierarchyMode = EHierarchyMode::Disabled,
		},
	});

	VersePathGrantsReadAccessRelation = InDataStorage.RegisterRelationType(FRelationRegistrationParams{
		.Name = VersePathGrantsReadAccessRelationName,
		.Traits = FTedsRelationTraits{
			.Subject = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.Object = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.HierarchyMode = EHierarchyMode::Disabled,
		},
	});

	VersePathGrantsWriteAccessRelation = InDataStorage.RegisterRelationType(FRelationRegistrationParams{
		.Name = VersePathGrantsWriteAccessRelationName,
		.Traits = FTedsRelationTraits{
			.Subject = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.Object = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.HierarchyMode = EHierarchyMode::Disabled,
		},
	});

	VersePathGrantsConstructionAccessRelation = InDataStorage.RegisterRelationType(FRelationRegistrationParams{
		.Name = VersePathGrantsConstructionAccessRelationName,
		.Traits = FTedsRelationTraits{
			.Subject = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.Object = {.bExclusive = false, .DestructionPolicy = EDP::CleanUp},
			.HierarchyMode = EHierarchyMode::Disabled,
		},
	});

	VersePathTypeInfoOfRelation = InDataStorage.RegisterRelationType(FRelationRegistrationParams{
		.Name = VersePathTypeInfoOfRelationName,
		.Traits = FTedsRelationTraits{
			// A Verse path row has one type info row: the row of its loaded class
			.Subject = {.bExclusive = true, .DestructionPolicy = EDP::CleanUp},
			// A type info row has one Verse path row: the Verse path of its class
			.Object = {.bExclusive = true, .DestructionPolicy = EDP::CleanUp},
			.HierarchyMode = EHierarchyMode::Disabled,
		},
	});
}

void UTedsVersePathRegistryFactory::PostRegister(ICoreProvider& InDataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::VersePathRegistry;

	VersePathRowUtils::EnsureRootRow(InDataStorage);

	Writer = MakePimpl<FWriterImpl>(FWriterImpl::FInit{
		.VersePathTable = VersePathTable,
		.VersePathDomainTable = VersePathDomainTable,
		.VersePathModuleTable = VersePathModuleTable,
		.VersePathClassTable = VersePathClassTable,
		.VersePathInterfaceTable = VersePathInterfaceTable,
		.VersePathFunctionTable = VersePathFunctionTable,
		.VersePathFieldTable = VersePathFieldTable,
		.VersePathAliasTable = VersePathAliasTable,
		.VersePathChildOfRelation = VersePathChildOfRelation,
		.VersePathSubClassRelation = VersePathSubClassRelation,
		.VersePathImplementsRelation = VersePathImplementsRelation,
		.VersePathGrantsReadAccessRelation = VersePathGrantsReadAccessRelation,
		.VersePathGrantsWriteAccessRelation = VersePathGrantsWriteAccessRelation,
		.VersePathGrantsConstructionAccessRelation = VersePathGrantsConstructionAccessRelation,
		.Registry = &GetGlobalVersePathRegistryView(),
	});

	AccessProvider = MakePimpl<FAccessProviderImpl>(FAccessProviderImpl::FInit{
		.VersePathChildOfRelation = VersePathChildOfRelation,
		.VersePathSubClassRelation = VersePathSubClassRelation,
		.VersePathImplementsRelation = VersePathImplementsRelation,
		.VersePathGrantsReadAccessRelation = VersePathGrantsReadAccessRelation,
		.VersePathGrantsWriteAccessRelation = VersePathGrantsWriteAccessRelation,
		.VersePathGrantsConstructionAccessRelation = VersePathGrantsConstructionAccessRelation,
	});

	IModularFeatures::Get().RegisterModularFeature(VerseAccessSpecifierFeatureName, AccessProvider.Get());
	
	InitialSyncTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateLambda([this](float) -> bool
			{
				if (Writer && DataStorage)
				{
					Writer->PerformInitialSync(*DataStorage);
					VersePathRowsSyncedEvent.Broadcast();
					VprUpdatedHandle = GetGlobalVersePathRegistryView().OnRegistryUpdated().AddLambda(
						[this](const FRegistryEvents& Events)
						{
							if (Writer && DataStorage)
							{
								Writer->OnVprAppended(*DataStorage, Events);
								// Rows for this package are interned now, so subscribers can resolve paths to rows.
								VersePathRowsSyncedEvent.Broadcast();
							}
						});
				}
				return false; // One-shot.
			})
	);
}

void UTedsVersePathRegistryFactory::RegisterQueries(ICoreProvider& InDataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Queries;

	const auto LinkTypeInfoRow = [Storage = &InDataStorage, TypeInfoOfRelation = VersePathTypeInfoOfRelation](
		IQueryContext& Context, RowHandle Row, const FTypeInfoVersePathColumn& VersePathColumn)
	{
		if (VersePathColumn.VersePath.IsEmpty() || Context.IsRowAvailable(Storage->GetRelationObject(TypeInfoOfRelation, Row)))
		{
			return;
		}

		const RowHandle VersePathRow = Context.LookupMappedRow(
			VersePathMappingDomain,
			FMapKeyView(NormalizeVersePathForLookup(VersePathColumn.VersePath.ToString())));
		if (Context.IsRowAvailable(VersePathRow)
			&& (Context.HasColumn<FVersePathKindClassTag>(VersePathRow) || Context.HasColumn<FVersePathKindInterfaceTag>(VersePathRow)))
		{
			Context.SetRelation(TypeInfoOfRelation, Row, VersePathRow);
		}
	};

	InDataStorage.RegisterQuery(
		Select(
			TEXT("Link a new class type info row to its Verse path row"),
			FObserver::OnAdd<FTypeInfoVersePathColumn>().SetExecutionMode(EExecutionMode::GameThread),
			LinkTypeInfoRow)
		.Where()
			.All<FClassTypeInfoTag>()
		.Compile());

	InDataStorage.RegisterQuery(
		Select(
			TEXT("Link class type info rows to their Verse path rows"),
			FProcessor(EQueryTickPhase::PostPhysics, InDataStorage.GetQueryTickGroupName(EQueryTickGroups::Update))
				.MakeActivatable(LinkTypeInfoRowsActivationName)
				.SetExecutionMode(EExecutionMode::GameThread),
			LinkTypeInfoRow)
		.Where()
			.All<FClassTypeInfoTag>()
		.Compile());

	// The link query goes over every class type info row when a class or interface row is added, because the Verse path
	// rows have no key to look up their type info rows
	for (const UScriptStruct* KindTag : { FVersePathKindClassTag::StaticStruct(), FVersePathKindInterfaceTag::StaticStruct() })
	{
		InDataStorage.RegisterQuery(
			Select(
				FName(*FString::Printf(TEXT("Activate the type info link query when %s is added"), *KindTag->GetName())),
				FObserver(FObserver::EEvent::Add, KindTag).SetExecutionMode(EExecutionMode::GameThread),
				[](IQueryContext& Context, RowHandle /*Row*/)
				{
					Context.ActivateQueries(LinkTypeInfoRowsActivationName);
				})
			.Compile());
	}
}

void UTedsVersePathRegistryFactory::PreShutdown(ICoreProvider& /*InDataStorage*/)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::VersePathRegistry;

	if (InitialSyncTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(InitialSyncTickerHandle);
		InitialSyncTickerHandle.Reset();
	}
	if (VprUpdatedHandle.IsValid())
	{
		GetGlobalVersePathRegistryView().OnRegistryUpdated().Remove(VprUpdatedHandle);
		VprUpdatedHandle.Reset();
	}
	if (AccessProvider)
	{
		IModularFeatures::Get().UnregisterModularFeature(VerseAccessSpecifierFeatureName, AccessProvider.Get());
	}
	Writer.Reset();
	AccessProvider.Reset();
	DataStorage = nullptr;
}

#if !(UE_BUILD_SHIPPING || UE_BUILD_TEST)

DEFINE_LOG_CATEGORY_STATIC(LogTedsVersePathRegistry, Log, All);

DEFINE_LOG_CATEGORY_STATIC(LogTedsVerseAccessProvider, Log, All);

namespace
{
	// Format a single row's kind, tags, and access columns as a readable string.
	FString FormatVersePathRowColumns(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle Row)
	{
		using namespace UE::Editor::DataStorage;

		const TCHAR* Kind = TEXT("Unknown");
		if (Storage.HasColumns<FVersePathKindRootTag>(Row))
		{
			Kind = TEXT("Root");
		}
		else if (Storage.HasColumns<FVersePathKindDomainTag>(Row))
		{
			Kind = TEXT("Domain");
		}
		else if (Storage.HasColumns<FVersePathKindModuleTag>(Row))
		{
			Kind = TEXT("Module");
		}
		else if (Storage.HasColumns<FVersePathKindClassTag>(Row))
		{
			Kind = TEXT("Class");
		}
		else if (Storage.HasColumns<FVersePathKindInterfaceTag>(Row))
		{
			Kind = TEXT("Interface");
		}
		else if (Storage.HasColumns<FVersePathKindFunctionTag>(Row))
		{
			Kind = TEXT("Function");
		}
		else if (Storage.HasColumns<FVersePathKindFieldTag>(Row))
		{
			Kind = TEXT("Field");
		}
		else if (Storage.HasColumns<FVersePathKindAliasTag>(Row))
		{
			Kind = TEXT("Alias");
		}

		FString Tags;
		if (Storage.HasColumns<FVersePathIsVarTag>(Row))
		{
			Tags += TEXT(" var");
		}
		if (Storage.HasColumns<FVersePathIsAbstractTag>(Row))
		{
			Tags += TEXT(" abstract");
		}
		if (Storage.HasColumns<FVersePathIsFinalTag>(Row))
		{
			Tags += TEXT(" final");
		}
		if (Storage.HasColumns<FVersePathAccessAuthoredTag>(Row))
		{
			Tags += TEXT(" authored");
		}
		if (VersePathRowUtils::IsStubRow(Storage, Row))
		{
			Tags += TEXT(" stub");
		}

		FString Access;
		if (const FVersePathReadAccessColumn* Col = Storage.GetColumn<FVersePathReadAccessColumn>(Row))
		{
			Access += FString::Printf(TEXT("  read=%-12s"), *LexToString(Col->ReadAccess));
		}
		if (const FVersePathWriteAccessColumn* Col = Storage.GetColumn<FVersePathWriteAccessColumn>(Row))
		{
			Access += FString::Printf(TEXT("  write=%-12s"), *LexToString(Col->WriteAccess));
		}
		if (const FVersePathConstructorAccessColumn* Col = Storage.GetColumn<FVersePathConstructorAccessColumn>(Row))
		{
			Access += FString::Printf(TEXT("  ctor=%-12s"), *LexToString(Col->ConstructorAccess));
		}

		return FString::Printf(TEXT("[%-9s]%s%s"), Kind, *Tags, *Access);
	}

	FAutoConsoleCommand GVersePathPrintPath(
		TEXT("TVPR.PrintPath"),
		TEXT("Usage: TVPR.PrintPath <VersePath>\n"
			"  Prints the TEDS row for the given VersePath and each ancestor row, root first."),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
			{
				using namespace UE::Editor::DataStorage;

				if (Args.IsEmpty())
				{
					UE_LOGF(LogTedsVersePathRegistry, Warning,
						"TVPR.PrintPath: expected 1 argument (VersePath)");
					return;
				}

				ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
				if (!Storage)
				{
					UE_LOGF(LogTedsVersePathRegistry, Warning,
						"TVPR.PrintPath: TEDS storage not available");
					return;
				}

				// Normalize so authored casing (e.g. "/Verse.org") resolves to the stored key.
				const FString Path = NormalizeVersePathForLookup(Args[0]);
				const RowHandle Row = Storage->LookupMappedRow(VersePathMappingDomain, FMapKeyView(Path));
				if (Row == InvalidRowHandle)
				{
					UE_LOGF(LogTedsVersePathRegistry, Log,
						"TVPR.PrintPath: '%ls' not found in TEDS Verse Path table", *Path);
					return;
				}

				const RelationTypeHandle VersePathChildOf = Storage->FindRelationType(VersePathChildOfRelationName);

				TArray<RowHandle> Chain;
				{
					RowHandle Current = Storage->GetRelationObject(VersePathChildOf, Row);
					for (int32 Guard = 0; Current != InvalidRowHandle && Guard < 64; ++Guard)
					{
						Chain.Add(Current);
						Current = Storage->GetRelationObject(VersePathChildOf, Current);
					}
				}
				Algo::Reverse(Chain);
				Chain.Add(Row);

				FString RunningPath;
				UE_LOGF(LogTedsVersePathRegistry, Log,
					"TVPR.PrintPath '%ls' (%d rows):", *Path, Chain.Num());

				for (RowHandle R : Chain)
				{
					// The root row's segment is the root path itself, so it starts the path rather than adding to it.
					if (Storage->HasColumns<FVersePathKindRootTag>(R))
					{
						RunningPath = FString(VersePathRowUtils::RootVersePath);
					}
					else
					{
						const FVersePathNameSegmentColumn* Seg = Storage->GetColumn<FVersePathNameSegmentColumn>(R);
						if (!RunningPath.EndsWith(TEXT("/")))
						{
							RunningPath += TEXT("/");
						}
						RunningPath += Seg ? Seg->NameSegment.ToString() : TEXT("?");
					}

					UE_LOGF(LogTedsVersePathRegistry, Log, "  row=%-20llu  %-50ls  %ls",
						R.AsNumber(), *RunningPath, *FormatVersePathRowColumns(*Storage, R));
				}
			})
	);

	FAutoConsoleCommand GVersePathCanRead(
		TEXT("TVPR.CanRead"),
		TEXT("Usage: TVPR.CanRead <ContextVersePath> <TargetVersePath>\n"
			"  Prints whether the context path can read the target path."),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args)
			{
				using namespace UE::Editor::DataStorage;

				if (Args.Num() < 2)
				{
					UE_LOGF(LogTedsVerseAccessProvider, Warning,
						"TVPR.CanRead: expected 2 arguments (ContextVersePath TargetVersePath)");
					return;
				}

				ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
				IVerseAccessSpecifierProvider* Provider = GetVerseAccessSpecifierProvider();
				if (!Storage || !Provider)
				{
					UE_LOGF(LogTedsVerseAccessProvider, Warning,
						"TVPR.CanRead: TEDS storage or provider not available");
					return;
				}

				// Normalize the human-typed arguments to the interned key form
				const RowHandle ScopeRow = Storage->LookupMappedRow(
					VersePathMappingDomain, FMapKeyView(NormalizeVersePathForLookup(Args[0])));
				const RowHandle TargetRow = Storage->LookupMappedRow(
					VersePathMappingDomain, FMapKeyView(NormalizeVersePathForLookup(Args[1])));
				const FVerseAccessResult Result = Provider->CanRead(*Storage, ScopeRow, TargetRow);
				if (Result.HasError())
				{
					UE_LOGF(LogTedsVerseAccessProvider, Log, "TVPR.CanRead('%ls', '%ls') = Error %ls",
						*Args[0], *Args[1], *Provider->DescribeError(*Storage, Result.GetError()).ToString());
				}
				else if (Result.GetValue().bAllowed)
				{
					UE_LOGF(LogTedsVerseAccessProvider, Log, "TVPR.CanRead('%ls', '%ls') = Allowed", *Args[0], *Args[1]);
				}
				else
				{
					UE_LOGF(LogTedsVerseAccessProvider, Log, "TVPR.CanRead('%ls', '%ls') = Denied %ls",
						*Args[0], *Args[1], *Provider->DescribeDenial(*Storage, Result.GetValue().Denial).ToString());
				}
			})
	);
} // namespace

#endif // !(UE_BUILD_SHIPPING || UE_BUILD_TEST)

namespace UE::TedsVersePathRegistry::Private
{
	class FTedsVersePathRegistryModule : public IModuleInterface
	{
	public:
		virtual void StartupModule() override
		{
		}

		virtual void ShutdownModule() override
		{
		}
	};
}

IMPLEMENT_MODULE(UE::TedsVersePathRegistry::Private::FTedsVersePathRegistryModule, TedsVersePathRegistry);
