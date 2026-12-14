// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/Build.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Sort.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Features.h"
#include "DataStorage/MapKey.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "IVerseAccessSpecifierProvider.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "TedsVersePathRegistry.h"
#include "TedsVersePathRegistryColumns.h"
#include "TedsVersePathSyncImpl.h"
#include "Templates/UniquePtr.h"
#include "Tests/FakeVersePathRegistry.h"
#include "Verse/VersePathRegistry.h"
#include "VersePathRowUtils.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"

namespace UE::Editor::DataStorage::VersePathSync::Tests
{
	using EFlags = UE::VersePathRegistry::EFlags;
	using EPathKind = UE::VersePathRegistry::EPathKind;
	using FPathHandle = UE::VersePathRegistry::FPathHandle;
	using FWriterImpl = UTedsVersePathRegistryFactory::FWriterImpl;

	enum class EExpectRead : uint8
	{
		Allowed,
		Denied
	};

	/**
	 * Drives a private FWriterImpl from a FFakeVersePathRegistry. The writer writes into the live TEDS storage, tables and
	 * relation types, so the rows it produces are the same kind of rows production sync produces, and specs for the access
	 * provider can query them through GetVerseAccessSpecifierProvider(). The live factory's writer only listens to the real
	 * registry, which these specs never touch. Every path lives under a per-test root domain that AfterEach removes.
	 *
	 * Declare a path with Registry->Add({.Path = Path(TEXT("/Mod/Thing")), .Kind = EPathKind::Class, ...}) and send the
	 * recorded events with Fire().
	 */
	BEGIN_DEFINE_SPEC(FTedsVersePathSyncSpec, "Editor.DataStorage.VersePathRegistry.Sync",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

		ICoreProvider* Storage = nullptr;
		TUniquePtr<FFakeVersePathRegistry> Registry;
		TUniquePtr<FWriterImpl> Writer;
		FString Root;

		RelationTypeHandle ChildOfRelation = InvalidRelationTypeHandle;
		RelationTypeHandle SubClassRelation = InvalidRelationTypeHandle;
		RelationTypeHandle ImplementsRelation = InvalidRelationTypeHandle;
		RelationTypeHandle GrantsReadRelation = InvalidRelationTypeHandle;
		RelationTypeHandle GrantsWriteRelation = InvalidRelationTypeHandle;
		RelationTypeHandle GrantsConstructionRelation = InvalidRelationTypeHandle;

		/** The test's root domain followed by Suffix, e.g. Path(TEXT("/Mod/Thing")). */
		FString Path(const TCHAR* Suffix) const
		{
			return Root + Suffix;
		}

		/** Sends every event the fake recorded since the last call to the writer as one OnRegistryUpdated batch. */
		void Fire()
		{
			Writer->OnVprAppended(*Storage, Registry->TakeEvents());
		}

		/** Runs the initial sync over everything declared so far; the recorded events are dropped, as the walk covers them. */
		void InitialSync()
		{
			(void)Registry->TakeEvents();
			Writer->PerformInitialSync(*Storage);
		}

		FTedsRowHandle RowAt(const FString& VersePath) const
		{
			return Storage->LookupMappedRow(VersePathMappingDomain, FMapKeyView(NormalizeVersePathForLookup(VersePath)));
		}

		static TConstArrayView<const UScriptStruct*> GetKindTagTypes()
		{
			static const UScriptStruct* const KindTags[] = {
				FVersePathKindDomainTag::StaticStruct(),
				FVersePathKindModuleTag::StaticStruct(),
				FVersePathKindClassTag::StaticStruct(),
				FVersePathKindInterfaceTag::StaticStruct(),
				FVersePathKindFunctionTag::StaticStruct(),
				FVersePathKindFieldTag::StaticStruct(),
				FVersePathKindAliasTag::StaticStruct(),
				FVersePathKindUndeterminedTag::StaticStruct(),
			};
			return KindTags;
		}

		/** Fails unless Row has exactly one kind tag and it is Expected. */
		void TestKindTag(const TCHAR* What, FTedsRowHandle Row, const UScriptStruct* Expected)
		{
			TArray<FString> Found;
			bool bHasExpected = false;
			for (const UScriptStruct* KindTag : GetKindTagTypes())
			{
				if (Storage->HasColumns(Row, TConstArrayView<const UScriptStruct*>(&KindTag, 1)))
				{
					Found.Add(KindTag->GetName());
					bHasExpected |= KindTag == Expected;
				}
			}
			if (Found.Num() != 1 || !bHasExpected)
			{
				AddError(FString::Printf(TEXT("%s: expected only %s, found [%s]."), What, *Expected->GetName(), *FString::Join(Found, TEXT(", "))));
			}
		}

		void TestAccessLevel(const TCHAR* What, EVerseAccessLevel Actual, EVerseAccessLevel Expected)
		{
			TestEqual(What, LexToString(Actual), LexToString(Expected));
		}

		void TestHandleColumn(const TCHAR* What, FTedsRowHandle Row, FPathHandle Expected)
		{
			const FVersePathRegistryHandleColumn* HandleColumn = Storage->GetColumn<FVersePathRegistryHandleColumn>(Row);
			if (TestNotNull(What, HandleColumn))
			{
				TestTrue(What, HandleColumn->Index == Expected.Index && HandleColumn->Generation == Expected.Generation);
			}
		}

		/**
		 * Removes every row mapped at a declared path or at any of its ancestors, then the mappings themselves. Deepest paths
		 * go first so no row is left for the VersePathChildOf cascade to remove behind the mapping's back.
		 */
		void RemoveEverythingUnderRoot()
		{
			TSet<FString> Keys;
			for (const FString& Declared : Registry->GetEverDeclaredPaths())
			{
				FStringView Remaining(Declared);
				while (!Remaining.IsEmpty())
				{
					Keys.Add(NormalizeVersePathForLookup(Remaining));
					const int32 Separator = FindLastVersePathSeparator(Remaining);
					if (Separator <= 0)
					{
						break;
					}
					Remaining = Remaining.Left(Separator);
				}
			}

			TArray<FString> SortedKeys = Keys.Array();
			Algo::Sort(SortedKeys, [](const FString& Lhs, const FString& Rhs)
				{
					return Lhs.Len() > Rhs.Len();
				});
			for (const FString& Key : SortedKeys)
			{
				const FTedsRowHandle Row = Storage->LookupMappedRow(VersePathMappingDomain, FMapKeyView(Key));
				if (Storage->IsRowAvailable(Row))
				{
					Storage->RemoveRow(Row);
				}
				Storage->RemoveRowMapping(VersePathMappingDomain, FMapKeyView(Key));
			}
		}

		struct FPrecedenceRows
		{
			FTedsRowHandle Granter;
			FTedsRowHandle Grantee;
			FString GranterPath;
		};

		/**
		 * Seeds a class row through the writer from a compile that says public read, public construction and no grants,
		 * then edits the row into what a details-panel edit leaves behind: scoped read granted to a sibling module and
		 * internal construction, plus FVersePathAccessAuthoredTag when bAuthored. Then sends the same compile again as an
		 * update, which now disagrees with the row. Returns false, having reported why, when the row never reached the
		 * edited state; callers must not assert after that.
		 */
		bool SeedRowThenSendDisagreeingCompile(bool bAuthored, FPrecedenceRows& OutRows)
		{
			const FFakeVersePathDesc Granter{.Path = Path(TEXT("/Mod/Granter")), .Kind = EPathKind::Class};
			Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
			Registry->Add({.Path = Path(TEXT("/Grantee")), .Kind = EPathKind::Module});
			Registry->Add(Granter);
			Fire();

			OutRows.Granter = RowAt(Granter.Path);
			OutRows.Grantee = RowAt(Path(TEXT("/Grantee")));
			OutRows.GranterPath = Granter.Path;

			FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(OutRows.Granter);
			FVersePathConstructorAccessColumn* ConstructorColumn = Storage->GetColumn<FVersePathConstructorAccessColumn>(OutRows.Granter);
			if (!ReadColumn || !ConstructorColumn || !Storage->IsRowAvailable(OutRows.Grantee))
			{
				AddError(TEXT("Expecting the writer to seed the class row with access columns and a grantee row."));
				return false;
			}
			ReadColumn->ReadAccess = EVerseAccessLevel::Scoped;
			ConstructorColumn->ConstructorAccess = EVerseAccessLevel::Internal;
			// Adding a column moves the row, so the column pointers above are dead past this point.
			if (bAuthored)
			{
				Storage->AddColumn<FVersePathAccessAuthoredTag>(OutRows.Granter);
			}
			if (Storage->CreateRelation(GrantsReadRelation, OutRows.Granter, OutRows.Grantee) == FTedsRowHandle{})
			{
				AddError(TEXT("Expecting the read grant edge to be created."));
				return false;
			}

			Registry->Update(Granter);
			Fire();
			return true;
		}

		/**
		 * Declares a Protected Sides field on the shape interface, plus in another module: square implements shape, fancy_square
		 * extends square, hexagon implements polygon (which extends shape), and unrelated implements neither.
		 */
		void DeclareShapes()
		{
			Registry->Add({.Path = Path(TEXT("/Shapes")), .Kind = EPathKind::Module});
			Registry->Add({.Path = Path(TEXT("/Shapes/shape")), .Kind = EPathKind::Interface});
			Registry->Add({.Path = Path(TEXT("/Shapes/shape/Sides")), .Kind = EPathKind::Data, .ReadAccess = EVerseAccessLevel::Protected});
			Registry->Add({.Path = Path(TEXT("/Shapes/polygon")), .Kind = EPathKind::Interface, .Interfaces = {Path(TEXT("/Shapes/shape"))}});
			Registry->Add({.Path = Path(TEXT("/Game")), .Kind = EPathKind::Module});
			Registry->Add({.Path = Path(TEXT("/Game/square")), .Kind = EPathKind::Class, .Interfaces = {Path(TEXT("/Shapes/shape"))}});
			Registry->Add({.Path = Path(TEXT("/Game/fancy_square")), .Kind = EPathKind::Class, .ClassSuper = Path(TEXT("/Game/square"))});
			Registry->Add({.Path = Path(TEXT("/Game/hexagon")), .Kind = EPathKind::Class, .Interfaces = {Path(TEXT("/Shapes/polygon"))}});
			Registry->Add({.Path = Path(TEXT("/Game/unrelated")), .Kind = EPathKind::Class});
		}

		/** Folder modules scoped to their project, as in UEFN. Lib holds definitions scoped to Friend; Other is ungranted. */
		void DeclareScopedFolderModules()
		{
			Registry->Add({.Path = Path(TEXT("/Project")), .Kind = EPathKind::Module});
			for (const TCHAR* const Module : { TEXT("/Project/Lib"), TEXT("/Project/Lib/Detail"), TEXT("/Project/Friend"), TEXT("/Project/Friend/Sub"), TEXT("/Project/Other") })
			{
				Registry->Add({.Path = Path(Module), .Kind = EPathKind::Module, .ReadAccess = EVerseAccessLevel::Scoped, .ReadGrants = {Path(TEXT("/Project"))}});
			}
			for (const TCHAR* const User : { TEXT("/Project/Lib/Detail/user"), TEXT("/Project/Friend/user"), TEXT("/Project/Friend/Sub/user"), TEXT("/Project/Other/user") })
			{
				Registry->Add({.Path = Path(User), .Kind = EPathKind::Class});
			}
			Registry->Add({.Path = Path(TEXT("/Project/Lib/holder")), .Kind = EPathKind::Class,
				.ReadAccess = EVerseAccessLevel::Scoped, .ReadGrants = {Path(TEXT("/Project/Friend"))}});
			Registry->Add({.Path = Path(TEXT("/Project/Lib/Inner")), .Kind = EPathKind::Module,
				.ReadAccess = EVerseAccessLevel::Scoped, .ReadGrants = {Path(TEXT("/Project/Friend"))}});
			Registry->Add({.Path = Path(TEXT("/Project/Lib/open_holder")), .Kind = EPathKind::Class});
			Registry->Add({.Path = Path(TEXT("/Project/Lib/open_holder/Count")), .Kind = EPathKind::Data,
				.ReadAccess = EVerseAccessLevel::Scoped, .ReadGrants = {Path(TEXT("/Project/Friend"))}});
			Registry->Add({.Path = Path(TEXT("/Project/Lib/maker")), .Kind = EPathKind::Class,
				.ConstructorAccess = EVerseAccessLevel::Scoped, .ConstructorGrants = {Path(TEXT("/Project/Friend"))}});
			Registry->Add({.Path = Path(TEXT("/Project/Lib/hidden")), .Kind = EPathKind::Class, .ReadAccess = EVerseAccessLevel::Internal});
		}

		/** Fails unless the provider answered Expected, with any denial by access level. */
		bool TestDecision(const TCHAR* What, const FVerseAccessResult& Result, EExpectRead Expected)
		{
			if (!Result.HasValue())
			{
				AddError(FString::Printf(TEXT("%s: the access provider couldn't answer."), What));
				return false;
			}
			const FVerseAccessDecision& Decision = Result.GetValue();
			if (Expected == EExpectRead::Allowed)
			{
				return TestTrue(What, Decision.bAllowed);
			}
			return TestFalse(What, Decision.bAllowed)
				&& TestTrue(*FString::Printf(TEXT("%s, by its access level"), What), Decision.Denial.Reason == EVerseAccessDenial::AccessLevel);
		}

		/** Asks the access provider whether ScopeRow can read TargetRow. Fails unless the answer is Expected and any denial is by access level. */
		bool TestRead(const TCHAR* What, FTedsRowHandle ScopeRow, FTedsRowHandle TargetRow, EExpectRead Expected)
		{
			const IVerseAccessSpecifierProvider* Provider = GetVerseAccessSpecifierProvider();
			if (!TestNotNull(TEXT("The access provider is registered"), Provider))
			{
				return false;
			}
			return TestDecision(What, Provider->CanRead(*Storage, ScopeRow, TargetRow), Expected);
		}

		/** Asks the access provider whether ScopeRow can construct TargetRow. Fails unless the answer is Expected and any denial is by access level. */
		bool TestConstruct(const TCHAR* What, FTedsRowHandle ScopeRow, FTedsRowHandle TargetRow, EExpectRead Expected)
		{
			const IVerseAccessSpecifierProvider* Provider = GetVerseAccessSpecifierProvider();
			if (!TestNotNull(TEXT("The access provider is registered"), Provider))
			{
				return false;
			}
			return TestDecision(What, Provider->CanConstruct(*Storage, ScopeRow, TargetRow), Expected);
		}

	END_DEFINE_SPEC(FTedsVersePathSyncSpec)

	void FTedsVersePathSyncSpec::Define()
	{
		BeforeEach([this]()
		{
			Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
			if (!TestNotNull(TEXT("TEDS is available"), Storage))
			{
				return;
			}

			ChildOfRelation = Storage->FindRelationType(VersePathChildOfRelationName);
			SubClassRelation = Storage->FindRelationType(VersePathSubClassRelationName);
			ImplementsRelation = Storage->FindRelationType(VersePathImplementsRelationName);
			GrantsReadRelation = Storage->FindRelationType(VersePathGrantsReadAccessRelationName);
			GrantsWriteRelation = Storage->FindRelationType(VersePathGrantsWriteAccessRelationName);
			GrantsConstructionRelation = Storage->FindRelationType(VersePathGrantsConstructionAccessRelationName);

			Registry = MakeUnique<FFakeVersePathRegistry>();
			const FWriterImpl::FInit Init{
				.VersePathTable = Storage->FindTable(VersePathTableName),
				.VersePathDomainTable = Storage->FindTable(VersePathDomainTableName),
				.VersePathModuleTable = Storage->FindTable(VersePathModuleTableName),
				.VersePathClassTable = Storage->FindTable(VersePathClassTableName),
				.VersePathInterfaceTable = Storage->FindTable(VersePathInterfaceTableName),
				.VersePathFunctionTable = Storage->FindTable(VersePathFunctionTableName),
				.VersePathFieldTable = Storage->FindTable(VersePathFieldTableName),
				.VersePathAliasTable = Storage->FindTable(VersePathAliasTableName),
				.VersePathChildOfRelation = ChildOfRelation,
				.VersePathSubClassRelation = SubClassRelation,
				.VersePathImplementsRelation = ImplementsRelation,
				.VersePathGrantsReadAccessRelation = GrantsReadRelation,
				.VersePathGrantsWriteAccessRelation = GrantsWriteRelation,
				.VersePathGrantsConstructionAccessRelation = GrantsConstructionRelation,
				.Registry = Registry.Get(),
			};

			const TableHandle Tables[] = {
				Init.VersePathTable, Init.VersePathDomainTable, Init.VersePathModuleTable, Init.VersePathClassTable,
				Init.VersePathInterfaceTable, Init.VersePathFunctionTable, Init.VersePathFieldTable, Init.VersePathAliasTable};
			const RelationTypeHandle Relations[] = {
				Init.VersePathChildOfRelation, Init.VersePathSubClassRelation, Init.VersePathImplementsRelation,
				Init.VersePathGrantsReadAccessRelation, Init.VersePathGrantsWriteAccessRelation, Init.VersePathGrantsConstructionAccessRelation};
			for (const TableHandle Table : Tables)
			{
				if (Table == InvalidTableHandle)
				{
					AddError(TEXT("Expecting every Verse path table to be registered."));
					return;
				}
			}
			for (const RelationTypeHandle Relation : Relations)
			{
				if (Relation == InvalidRelationTypeHandle)
				{
					AddError(TEXT("Expecting every Verse path relation type to be registered."));
					return;
				}
			}

			// Hex digits only, lowercase because the registry lowercases the domain segment.
			Root = FString::Printf(TEXT("/tedsvprsynctests%s@epicgames.com"), *FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower());
			Writer = MakeUnique<FWriterImpl>(Init);
		});

		AfterEach([this]()
		{
			if (Storage && Registry)
			{
				RemoveEverythingUnderRoot();
			}
			Writer.Reset();
			Registry.Reset();
		});

		Describe("InitialSync", [this]()
		{
			It("MirrorsEveryKindWithItsAccessFlagsHandleAndRelations", [this]()
			{
				const FPathHandle Mod = Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module, .ReadAccess = EVerseAccessLevel::Internal, .Flags = EFlags::EpicInternalScope});
				const FPathHandle Base = Registry->Add({.Path = Path(TEXT("/Mod/Base")), .Kind = EPathKind::Class, .ConstructorAccess = EVerseAccessLevel::Protected, .Flags = EFlags::Abstract});
				const FPathHandle Derived = Registry->Add({.Path = Path(TEXT("/Mod/Derived")), .Kind = EPathKind::Class, .Flags = EFlags::Final, .ClassSuper = Path(TEXT("/Mod/Base"))});
				const FPathHandle Shape = Registry->Add({.Path = Path(TEXT("/Mod/Shape")), .Kind = EPathKind::Interface, .ReadAccess = EVerseAccessLevel::Internal});
				const FPathHandle Count = Registry->Add({.Path = Path(TEXT("/Mod/Derived/Count")), .Kind = EPathKind::Data, .WriteAccess = EVerseAccessLevel::Protected, .Flags = EFlags::Var | EFlags::IgnoreAccessSpecifiers});
				const FPathHandle Name = Registry->Add({.Path = Path(TEXT("/Mod/Derived/Name")), .Kind = EPathKind::Data, .ReadAccess = EVerseAccessLevel::Private});
				const FPathHandle Nickname = Registry->Add({.Path = Path(TEXT("/Mod/Nickname")), .Kind = EPathKind::Alias});
				InitialSync();

				const FTedsRowHandle RootRow = RowAt(Root);
				const FTedsRowHandle ModRow = RowAt(Path(TEXT("/Mod")));
				const FTedsRowHandle BaseRow = RowAt(Path(TEXT("/Mod/Base")));
				const FTedsRowHandle DerivedRow = RowAt(Path(TEXT("/Mod/Derived")));
				const FTedsRowHandle ShapeRow = RowAt(Path(TEXT("/Mod/Shape")));
				const FTedsRowHandle CountRow = RowAt(Path(TEXT("/Mod/Derived/Count")));
				const FTedsRowHandle NameRow = RowAt(Path(TEXT("/Mod/Derived/Name")));
				const FTedsRowHandle NicknameRow = RowAt(Path(TEXT("/Mod/Nickname")));
				const FTedsRowHandle AllRows[] = {RootRow, ModRow, BaseRow, DerivedRow, ShapeRow, CountRow, NameRow, NicknameRow};
				for (const FTedsRowHandle Row : AllRows)
				{
					if (!TestTrue(TEXT("Every declared path and the root domain have a live row"), Storage->IsRowAvailable(Row)))
					{
						return;
					}
				}

				TestKindTag(TEXT("Root domain kind"), RootRow, FVersePathKindDomainTag::StaticStruct());
				TestKindTag(TEXT("Module kind"), ModRow, FVersePathKindModuleTag::StaticStruct());
				TestKindTag(TEXT("Base class kind"), BaseRow, FVersePathKindClassTag::StaticStruct());
				TestKindTag(TEXT("Derived class kind"), DerivedRow, FVersePathKindClassTag::StaticStruct());
				TestKindTag(TEXT("Interface kind"), ShapeRow, FVersePathKindInterfaceTag::StaticStruct());
				TestKindTag(TEXT("Var field kind"), CountRow, FVersePathKindFieldTag::StaticStruct());
				TestKindTag(TEXT("Non-var field kind"), NameRow, FVersePathKindFieldTag::StaticStruct());
				TestKindTag(TEXT("Alias kind"), NicknameRow, FVersePathKindAliasTag::StaticStruct());

				if (const FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(ModRow); TestNotNull(TEXT("Module read column"), ReadColumn))
				{
					TestAccessLevel(TEXT("Module read access"), ReadColumn->ReadAccess, EVerseAccessLevel::Internal);
				}
				if (const FVersePathConstructorAccessColumn* ConstructorColumn = Storage->GetColumn<FVersePathConstructorAccessColumn>(BaseRow); TestNotNull(TEXT("Class constructor column"), ConstructorColumn))
				{
					TestAccessLevel(TEXT("Class constructor access"), ConstructorColumn->ConstructorAccess, EVerseAccessLevel::Protected);
				}
				if (const FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(ShapeRow); TestNotNull(TEXT("Interface read column"), ReadColumn))
				{
					TestAccessLevel(TEXT("Interface read access"), ReadColumn->ReadAccess, EVerseAccessLevel::Internal);
				}
				TestTrue(TEXT("Interface has a constructor column"), Storage->HasColumns<FVersePathConstructorAccessColumn>(ShapeRow));
				if (const FVersePathWriteAccessColumn* WriteColumn = Storage->GetColumn<FVersePathWriteAccessColumn>(CountRow); TestNotNull(TEXT("Var field write column"), WriteColumn))
				{
					TestAccessLevel(TEXT("Var field write access"), WriteColumn->WriteAccess, EVerseAccessLevel::Protected);
				}
				if (const FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(NameRow); TestNotNull(TEXT("Non-var field read column"), ReadColumn))
				{
					TestAccessLevel(TEXT("Non-var field read access"), ReadColumn->ReadAccess, EVerseAccessLevel::Private);
				}
				TestFalse(TEXT("Non-var field has no write column"), Storage->HasColumns<FVersePathWriteAccessColumn>(NameRow));
				TestFalse(TEXT("Alias has no read column"), Storage->HasColumns<FVersePathReadAccessColumn>(NicknameRow));

				TestTrue(TEXT("EpicInternalScope flag tags the module"), Storage->HasColumns<FVersePathEpicInternalTag>(ModRow));
				TestTrue(TEXT("Abstract flag tags the base class"), Storage->HasColumns<FVersePathIsAbstractTag>(BaseRow));
				TestFalse(TEXT("Base class is not final"), Storage->HasColumns<FVersePathIsFinalTag>(BaseRow));
				TestTrue(TEXT("Final flag tags the derived class"), Storage->HasColumns<FVersePathIsFinalTag>(DerivedRow));
				TestFalse(TEXT("Derived class is not abstract"), Storage->HasColumns<FVersePathIsAbstractTag>(DerivedRow));
				TestTrue(TEXT("Var flag tags the var field"), Storage->HasColumns<FVersePathIsVarTag>(CountRow));
				TestTrue(TEXT("IgnoreAccessSpecifiers flag tags the var field"), Storage->HasColumns<FVersePathIgnoreAccessSpecifiersTag>(CountRow));
				TestFalse(TEXT("Non-var field has no var tag"), Storage->HasColumns<FVersePathIsVarTag>(NameRow));
				TestFalse(TEXT("Non-var field has no IgnoreAccessSpecifiers tag"), Storage->HasColumns<FVersePathIgnoreAccessSpecifiersTag>(NameRow));

				TestHandleColumn(TEXT("Module handle column"), ModRow, Mod);
				TestHandleColumn(TEXT("Base handle column"), BaseRow, Base);
				TestHandleColumn(TEXT("Derived handle column"), DerivedRow, Derived);
				TestHandleColumn(TEXT("Interface handle column"), ShapeRow, Shape);
				TestHandleColumn(TEXT("Var field handle column"), CountRow, Count);
				TestHandleColumn(TEXT("Non-var field handle column"), NameRow, Name);
				TestHandleColumn(TEXT("Alias handle column"), NicknameRow, Nickname);

				TestEqual(TEXT("Var field is a child of its class"), Storage->GetRelationObject(ChildOfRelation, CountRow), DerivedRow);
				TestEqual(TEXT("Non-var field is a child of its class"), Storage->GetRelationObject(ChildOfRelation, NameRow), DerivedRow);
				TestEqual(TEXT("Class is a child of its module"), Storage->GetRelationObject(ChildOfRelation, DerivedRow), ModRow);
				TestEqual(TEXT("Interface is a child of its module"), Storage->GetRelationObject(ChildOfRelation, ShapeRow), ModRow);
				TestEqual(TEXT("Alias is a child of its module"), Storage->GetRelationObject(ChildOfRelation, NicknameRow), ModRow);
				TestEqual(TEXT("Module is a child of the root domain"), Storage->GetRelationObject(ChildOfRelation, ModRow), RootRow);
				TestEqual(TEXT("Root domain is a child of the Verse path root"), Storage->GetRelationObject(ChildOfRelation, RootRow),
					GetVersePathRootRow(*Storage).GetValueOr(FTedsRowHandle{}));

				TestEqual(TEXT("Derived class is a subclass of its super"), Storage->GetRelationObject(SubClassRelation, DerivedRow), BaseRow);
				TestEqual(TEXT("Base class has no super"), Storage->GetRelationObject(SubClassRelation, BaseRow), FTedsRowHandle{});
			});
		});

		Describe("AddedPaths", [this]()
		{
			It("AddsANewClassAsAChildOfItsExistingModule", [this]()
			{
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Fire();
				const FTedsRowHandle ModRow = RowAt(Path(TEXT("/Mod")));
				if (!TestTrue(TEXT("The module row exists before the class arrives"), Storage->IsRowAvailable(ModRow)))
				{
					return;
				}

				const FPathHandle Holder = Registry->Add({.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class, .ReadAccess = EVerseAccessLevel::Internal});
				Fire();

				const FTedsRowHandle HolderRow = RowAt(Path(TEXT("/Mod/Holder")));
				if (!TestTrue(TEXT("The added class has a row"), Storage->IsRowAvailable(HolderRow)))
				{
					return;
				}
				TestKindTag(TEXT("Added class kind"), HolderRow, FVersePathKindClassTag::StaticStruct());
				TestHandleColumn(TEXT("Added class handle column"), HolderRow, Holder);
				TestEqual(TEXT("The added class is a child of the module row"), Storage->GetRelationObject(ChildOfRelation, HolderRow), ModRow);
				TestEqual(TEXT("The module row is unchanged"), RowAt(Path(TEXT("/Mod"))), ModRow);
			});
		});

		Describe("UpdatedPaths", [this]()
		{
			It("RefreshesTheRowWhenTheUpdatedHandleIsStable", [this]()
			{
				const FFakeVersePathDesc Holder{.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class};
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				const FPathHandle Handle = Registry->Add(Holder);
				Fire();
				const FTedsRowHandle Row = RowAt(Holder.Path);

				FFakeVersePathDesc Changed = Holder;
				Changed.ReadAccess = EVerseAccessLevel::Protected;
				Changed.ConstructorAccess = EVerseAccessLevel::Internal;
				Registry->Update(Changed);
				Fire();

				TestEqual(TEXT("The path keeps its TEDS row"), RowAt(Holder.Path), Row);
				if (const FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(Row); TestNotNull(TEXT("Read column"), ReadColumn))
				{
					TestAccessLevel(TEXT("Updated read access"), ReadColumn->ReadAccess, EVerseAccessLevel::Protected);
				}
				if (const FVersePathConstructorAccessColumn* ConstructorColumn = Storage->GetColumn<FVersePathConstructorAccessColumn>(Row); TestNotNull(TEXT("Constructor column"), ConstructorColumn))
				{
					TestAccessLevel(TEXT("Updated constructor access"), ConstructorColumn->ConstructorAccess, EVerseAccessLevel::Internal);
				}
				TestHandleColumn(TEXT("The handle column keeps the stable handle"), Row, Handle);
			});

			It("LeavesTheRowStaleWhenAChangeIsNotReported", [this]()
			{
				// The writer only reads paths named by the event, so a change outside it is invisible until reported.
				const FFakeVersePathDesc Holder{.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class};
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				const FPathHandle Handle = Registry->Add(Holder);
				Fire();
				const FTedsRowHandle Row = RowAt(Holder.Path);

				FFakeVersePathDesc Changed = Holder;
				Changed.ReadAccess = EVerseAccessLevel::Private;
				Registry->ChangeWithoutEvent(Changed);
				Registry->Add({.Path = Path(TEXT("/Mod/Bystander")), .Kind = EPathKind::Class});
				Fire();

				if (const FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(Row); TestNotNull(TEXT("Read column"), ReadColumn))
				{
					TestAccessLevel(TEXT("Unreported change leaves the old read access"), ReadColumn->ReadAccess, EVerseAccessLevel::Public);
				}
				TestHandleColumn(TEXT("Unreported change leaves the handle column"), Row, Handle);
				TestTrue(TEXT("The reported path in the same batch was written"), Storage->IsRowAvailable(RowAt(Path(TEXT("/Mod/Bystander")))));
			});
		});

		Describe("Grants", [this]()
		{
			It("CreatesAndClearsReadGrants", [this]()
			{
				const FFakeVersePathDesc Holder{.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class, .ReadAccess = EVerseAccessLevel::Scoped, .ReadGrants = {Path(TEXT("/Friend"))}};
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Friend")), .Kind = EPathKind::Module});
				Registry->Add(Holder);
				Fire();
				const FTedsRowHandle Row = RowAt(Holder.Path);
				const FTedsRowHandle FriendRow = RowAt(Path(TEXT("/Friend")));
				TestTrue(TEXT("A scoped read grant creates the relation"), Storage->HasRelation(GrantsReadRelation, Row, FriendRow));

				FFakeVersePathDesc Dropped = Holder;
				Dropped.ReadAccess = EVerseAccessLevel::Public;
				Dropped.ReadGrants.Reset();
				Registry->Update(Dropped);
				Fire();
				TestFalse(TEXT("An update without the grant clears the relation"), Storage->HasRelation(GrantsReadRelation, Row, FriendRow));
			});

			It("CreatesAndClearsWriteGrantsOnAVarField", [this]()
			{
				const FFakeVersePathDesc Count{.Path = Path(TEXT("/Mod/Holder/Count")), .Kind = EPathKind::Data, .WriteAccess = EVerseAccessLevel::Scoped, .Flags = EFlags::Var, .WriteGrants = {Path(TEXT("/Friend"))}};
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Friend")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class});
				Registry->Add(Count);
				Fire();
				const FTedsRowHandle Row = RowAt(Count.Path);
				const FTedsRowHandle FriendRow = RowAt(Path(TEXT("/Friend")));
				TestTrue(TEXT("A scoped write grant creates the relation"), Storage->HasRelation(GrantsWriteRelation, Row, FriendRow));

				FFakeVersePathDesc Dropped = Count;
				Dropped.WriteAccess = EVerseAccessLevel::Public;
				Dropped.WriteGrants.Reset();
				Registry->Update(Dropped);
				Fire();
				TestFalse(TEXT("An update without the grant clears the relation"), Storage->HasRelation(GrantsWriteRelation, Row, FriendRow));
			});

			It("CreatesAndClearsConstructionGrantsOnAClass", [this]()
			{
				const FFakeVersePathDesc Holder{.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class, .ConstructorAccess = EVerseAccessLevel::Scoped, .ConstructorGrants = {Path(TEXT("/Friend"))}};
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Friend")), .Kind = EPathKind::Module});
				Registry->Add(Holder);
				Fire();
				const FTedsRowHandle Row = RowAt(Holder.Path);
				const FTedsRowHandle FriendRow = RowAt(Path(TEXT("/Friend")));
				TestTrue(TEXT("A scoped construction grant creates the relation"), Storage->HasRelation(GrantsConstructionRelation, Row, FriendRow));

				FFakeVersePathDesc Dropped = Holder;
				Dropped.ConstructorAccess = EVerseAccessLevel::Public;
				Dropped.ConstructorGrants.Reset();
				Registry->Update(Dropped);
				Fire();
				TestFalse(TEXT("An update without the grant clears the relation"), Storage->HasRelation(GrantsConstructionRelation, Row, FriendRow));
			});

			It("SkipsAReadGrantFromAModuleAtADomainPathToItself", [this]()
			{
				Registry->Add({.Path = Root, .Kind = EPathKind::Module, .ReadAccess = EVerseAccessLevel::Scoped, .ReadGrants = {Root}});
				Fire();
				const FTedsRowHandle Row = RowAt(Root);
				if (!TestTrue(TEXT("The module at the domain path has a row"), Storage->IsRowAvailable(Row)))
				{
					return;
				}
				TestKindTag(TEXT("Module at a domain path kind"), Row, FVersePathKindModuleTag::StaticStruct());
				if (const FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(Row); TestNotNull(TEXT("Read column"), ReadColumn))
				{
					TestAccessLevel(TEXT("Read access"), ReadColumn->ReadAccess, EVerseAccessLevel::Scoped);
				}
				TArray<RowHandle> Grantees;
				Storage->GetRelationObjects(GrantsReadRelation, Row, Grantees);
				TestEqual(TEXT("A module scoped to itself gets no read grant"), Grantees.Num(), 0);
			});
		});

		Describe("Implements", [this]()
		{
			It("LinksAClassToEachInterfaceItImplementsOnInitialSync", [this]()
			{
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Mod/Shape")), .Kind = EPathKind::Interface});
				Registry->Add({.Path = Path(TEXT("/Mod/Named")), .Kind = EPathKind::Interface});
				Registry->Add({.Path = Path(TEXT("/Mod/Square")), .Kind = EPathKind::Class,
					.Interfaces = {Path(TEXT("/Mod/Shape")), Path(TEXT("/Mod/Named"))}});
				InitialSync();

				const FTedsRowHandle SquareRow = RowAt(Path(TEXT("/Mod/Square")));
				const FTedsRowHandle ShapeRow = RowAt(Path(TEXT("/Mod/Shape")));
				const FTedsRowHandle NamedRow = RowAt(Path(TEXT("/Mod/Named")));
				TestTrue(TEXT("The class implements its first interface"), Storage->HasRelation(ImplementsRelation, SquareRow, ShapeRow));
				TestTrue(TEXT("The class implements its second interface"), Storage->HasRelation(ImplementsRelation, SquareRow, NamedRow));
				TArray<RowHandle> ShapeImplements;
				Storage->GetRelationObjects(ImplementsRelation, ShapeRow, ShapeImplements);
				TestEqual(TEXT("An interface that extends nothing has no implements edge"), ShapeImplements.Num(), 0);
			});

			It("LinksAnInterfaceToEachInterfaceItExtends", [this]()
			{
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Mod/Shape")), .Kind = EPathKind::Interface});
				Registry->Add({.Path = Path(TEXT("/Mod/Polygon")), .Kind = EPathKind::Interface, .Interfaces = {Path(TEXT("/Mod/Shape"))}});
				Fire();

				TestTrue(TEXT("The interface extends its super interface"),
					Storage->HasRelation(ImplementsRelation, RowAt(Path(TEXT("/Mod/Polygon"))), RowAt(Path(TEXT("/Mod/Shape")))));
			});

			It("ReplacesTheEdgesWhenAnUpdateChangesTheInterfaces", [this]()
			{
				const FFakeVersePathDesc Square{
					.Path = Path(TEXT("/Mod/Square")), .Kind = EPathKind::Class, .Interfaces = {Path(TEXT("/Mod/Shape"))}};
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Mod/Shape")), .Kind = EPathKind::Interface});
				Registry->Add({.Path = Path(TEXT("/Mod/Named")), .Kind = EPathKind::Interface});
				Registry->Add(Square);
				Fire();
				const FTedsRowHandle SquareRow = RowAt(Square.Path);
				const FTedsRowHandle ShapeRow = RowAt(Path(TEXT("/Mod/Shape")));
				const FTedsRowHandle NamedRow = RowAt(Path(TEXT("/Mod/Named")));
				if (!TestTrue(TEXT("The class implements its interface before the update"),
					Storage->HasRelation(ImplementsRelation, SquareRow, ShapeRow)))
				{
					return;
				}

				FFakeVersePathDesc Swapped = Square;
				Swapped.Interfaces = {Path(TEXT("/Mod/Named"))};
				Registry->Update(Swapped);
				Fire();
				TestFalse(TEXT("An update without the interface clears its edge"), Storage->HasRelation(ImplementsRelation, SquareRow, ShapeRow));
				TestTrue(TEXT("An update with a new interface adds its edge"), Storage->HasRelation(ImplementsRelation, SquareRow, NamedRow));
			});

			It("ClearsTheEdgesWhenAClassBecomesAModule", [this]()
			{
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Mod/Shape")), .Kind = EPathKind::Interface});
				Registry->Add({.Path = Path(TEXT("/Mod/Square")), .Kind = EPathKind::Class, .Interfaces = {Path(TEXT("/Mod/Shape"))}});
				Fire();
				const FTedsRowHandle SquareRow = RowAt(Path(TEXT("/Mod/Square")));
				const FTedsRowHandle ShapeRow = RowAt(Path(TEXT("/Mod/Shape")));
				if (!TestTrue(TEXT("The class implements its interface before the update"),
					Storage->HasRelation(ImplementsRelation, SquareRow, ShapeRow)))
				{
					return;
				}

				Registry->Update({.Path = Path(TEXT("/Mod/Square")), .Kind = EPathKind::Module});
				Fire();
				const FTedsRowHandle ModuleRow = RowAt(Path(TEXT("/Mod/Square")));
				if (!TestTrue(TEXT("The path is now a module row"), Storage->HasColumns<FVersePathKindModuleTag>(ModuleRow)))
				{
					return;
				}
				TestFalse(TEXT("A module has no implements edge"), Storage->HasRelation(ImplementsRelation, ModuleRow, ShapeRow));
			});

			It("TakesCompiledEdgesOnAnAuthoredRow", [this]()
			{
				const FFakeVersePathDesc Square{
					.Path = Path(TEXT("/Mod/Square")), .Kind = EPathKind::Class, .Interfaces = {Path(TEXT("/Mod/Shape"))}};
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Mod/Shape")), .Kind = EPathKind::Interface});
				Registry->Add({.Path = Path(TEXT("/Mod/Named")), .Kind = EPathKind::Interface});
				Registry->Add(Square);
				Fire();
				const FTedsRowHandle SquareRow = RowAt(Square.Path);
				Storage->AddColumn<FVersePathAccessAuthoredTag>(SquareRow);

				// Implements edges are structural, so the compile owns them even on a row the author owns.
				FFakeVersePathDesc Swapped = Square;
				Swapped.Interfaces = {Path(TEXT("/Mod/Named"))};
				Registry->Update(Swapped);
				Fire();
				TestFalse(TEXT("The authored row loses the interface the compile dropped"),
					Storage->HasRelation(ImplementsRelation, SquareRow, RowAt(Path(TEXT("/Mod/Shape")))));
				TestTrue(TEXT("The authored row gains the interface the compile added"),
					Storage->HasRelation(ImplementsRelation, SquareRow, RowAt(Path(TEXT("/Mod/Named")))));
			});
		});

		// A Verse compile reaches the writer, then the editor asks the access provider what each class can read. Every class is in a
		// different module from the interface, so only the Protected rule can let it read Sides.
		Describe("ProtectedInterfaceFields", [this]()
		{
			It("ReachImplementersAndTheirSubclassesAfterTheInitialSync", [this]()
			{
				DeclareShapes();
				InitialSync();

				const FTedsRowHandle SidesRow = RowAt(Path(TEXT("/Shapes/shape/Sides")));
				TestRead(TEXT("A class that implements the interface reads the field"),
					RowAt(Path(TEXT("/Game/square"))), SidesRow, EExpectRead::Allowed);
				// A prefab made from square is in the same position: it reaches the interface only through its parent.
				TestRead(TEXT("A subclass of an implementing class reads the field"),
					RowAt(Path(TEXT("/Game/fancy_square"))), SidesRow, EExpectRead::Allowed);
				TestRead(TEXT("An unrelated class can't read the field"), RowAt(Path(TEXT("/Game/unrelated"))), SidesRow, EExpectRead::Denied);
			});

			It("ReachAClassThatImplementsAnExtendingInterface", [this]()
			{
				DeclareShapes();
				Fire();

				TestRead(TEXT("A class that implements an interface extending the declaring one reads the field"),
					RowAt(Path(TEXT("/Game/hexagon"))), RowAt(Path(TEXT("/Shapes/shape/Sides"))), EExpectRead::Allowed);
			});

			It("StopReachingClassesOnceARecompileDropsTheInterface", [this]()
			{
				DeclareShapes();
				Fire();
				const FTedsRowHandle SidesRow = RowAt(Path(TEXT("/Shapes/shape/Sides")));
				const FTedsRowHandle SquareRow = RowAt(Path(TEXT("/Game/square")));
				const FTedsRowHandle FancySquareRow = RowAt(Path(TEXT("/Game/fancy_square")));
				if (!TestRead(TEXT("The subclass reads the field before the recompile"), FancySquareRow, SidesRow, EExpectRead::Allowed))
				{
					return;
				}

				Registry->Update({.Path = Path(TEXT("/Game/square")), .Kind = EPathKind::Class});
				Fire();
				TestRead(TEXT("The class can't read the field once it no longer implements the interface"), SquareRow, SidesRow, EExpectRead::Denied);
				TestRead(TEXT("Nor can its subclass, though the recompile didn't report it"), FancySquareRow, SidesRow, EExpectRead::Denied);
			});
		});

		// An enclosing definition's scoped grant doesn't reach the definitions inside it, as in the compiler.
		Describe("ScopedEnclosures", [this]()
		{
			It("KeepAnEnclosingModulesGrantFromReachingAScopedClass", [this]()
			{
				DeclareScopedFolderModules();
				InitialSync();

				const FTedsRowHandle HolderRow = RowAt(Path(TEXT("/Project/Lib/holder")));
				const FTedsRowHandle OtherRow = RowAt(Path(TEXT("/Project/Other/user")));
				TestRead(TEXT("The granted module reads the class"), RowAt(Path(TEXT("/Project/Friend/user"))), HolderRow, EExpectRead::Allowed);
				TestRead(TEXT("Another module can't, though the class's module grants the project"), OtherRow, HolderRow, EExpectRead::Denied);
				TestRead(TEXT("Another module reads the class's module"), OtherRow, RowAt(Path(TEXT("/Project/Lib"))), EExpectRead::Allowed);
			});

			It("LetTheDeclaringAndGrantedModulesSubmodulesReadAScopedClass", [this]()
			{
				DeclareScopedFolderModules();
				InitialSync();

				const FTedsRowHandle HolderRow = RowAt(Path(TEXT("/Project/Lib/holder")));
				TestRead(TEXT("A module nested in the class's module reads the class"), RowAt(Path(TEXT("/Project/Lib/Detail/user"))), HolderRow, EExpectRead::Allowed);
				TestRead(TEXT("A module nested in the granted module reads the class"), RowAt(Path(TEXT("/Project/Friend/Sub/user"))), HolderRow, EExpectRead::Allowed);
			});

			It("KeepAnEnclosingModulesGrantFromReachingAScopedModule", [this]()
			{
				DeclareScopedFolderModules();
				InitialSync();

				const FTedsRowHandle InnerRow = RowAt(Path(TEXT("/Project/Lib/Inner")));
				const FTedsRowHandle OtherRow = RowAt(Path(TEXT("/Project/Other/user")));
				TestRead(TEXT("The granted module reads the module"), RowAt(Path(TEXT("/Project/Friend/user"))), InnerRow, EExpectRead::Allowed);
				TestRead(TEXT("Another module can't, though the module around it grants the project"), OtherRow, InnerRow, EExpectRead::Denied);
				TestRead(TEXT("Another module reads the module around it"), OtherRow, RowAt(Path(TEXT("/Project/Lib"))), EExpectRead::Allowed);
			});

			It("KeepAnEnclosingModulesGrantFromReachingAScopedField", [this]()
			{
				DeclareScopedFolderModules();
				InitialSync();

				const FTedsRowHandle CountRow = RowAt(Path(TEXT("/Project/Lib/open_holder/Count")));
				TestRead(TEXT("The granted module reads the field"), RowAt(Path(TEXT("/Project/Friend/user"))), CountRow, EExpectRead::Allowed);
				TestRead(TEXT("Another module can't, though it reads the class and the class's module grants the project"),
					RowAt(Path(TEXT("/Project/Other/user"))), CountRow, EExpectRead::Denied);
			});

			It("KeepAnEnclosingModulesGrantFromReachingAScopedConstructor", [this]()
			{
				DeclareScopedFolderModules();
				InitialSync();

				const FTedsRowHandle MakerRow = RowAt(Path(TEXT("/Project/Lib/maker")));
				TestConstruct(TEXT("The granted module constructs the class"), RowAt(Path(TEXT("/Project/Friend/user"))), MakerRow, EExpectRead::Allowed);
				TestConstruct(TEXT("Another module can't, though it reads the class"), RowAt(Path(TEXT("/Project/Other/user"))), MakerRow, EExpectRead::Denied);
			});

			It("KeepAnInternalClassFromOtherModules", [this]()
			{
				DeclareScopedFolderModules();
				InitialSync();

				TestRead(TEXT("Another module can't read an internal class, though the class's module grants the project"),
					RowAt(Path(TEXT("/Project/Other/user"))), RowAt(Path(TEXT("/Project/Lib/hidden"))), EExpectRead::Denied);
			});

			It("NameOnlyTheClassesOwnGrantsWhenReadingItIsDenied", [this]()
			{
				DeclareScopedFolderModules();
				InitialSync();
				const IVerseAccessSpecifierProvider* Provider = GetVerseAccessSpecifierProvider();
				if (!TestNotNull(TEXT("The access provider is registered"), Provider))
				{
					return;
				}

				const FVerseAccessResult Result = Provider->CanRead(*Storage, RowAt(Path(TEXT("/Project/Other/user"))), RowAt(Path(TEXT("/Project/Lib/holder"))));
				if (!TestTrue(TEXT("Another module is denied reading the class"), Result.HasValue() && !Result.GetValue().bAllowed))
				{
					return;
				}
				const FString Reason = Provider->DescribeDenial(*Storage, Result.GetValue().Denial).ToString();
				const FString Lib = GetVersePathStringForRow(*Storage, RowAt(Path(TEXT("/Project/Lib")))).GetValueOr(FString());
				const FString Friend = GetVersePathStringForRow(*Storage, RowAt(Path(TEXT("/Project/Friend")))).GetValueOr(FString());
				TestTrue(TEXT("The reason names the class's module and the module it grants"), Reason.Contains(FString::Printf(TEXT("%s, %s"), *Lib, *Friend)));
				TestFalse(TEXT("The reason names no grant of the modules around the class"), Reason.Contains(Friend + TEXT(", ")));
			});
		});

		Describe("RemovedPaths", [this]()
		{
			It("RemovesTheRowAndItsMapping", [this]()
			{
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class});
				Fire();
				const FTedsRowHandle Row = RowAt(Path(TEXT("/Mod/Holder")));
				if (!TestTrue(TEXT("The class row exists before the removal"), Storage->IsRowAvailable(Row)))
				{
					return;
				}

				Registry->Remove(Path(TEXT("/Mod/Holder")));
				Fire();

				TestFalse(TEXT("The removed path's row is gone"), Storage->IsRowAvailable(Row));
				TestEqual(TEXT("The removed path no longer maps to a row"), RowAt(Path(TEXT("/Mod/Holder"))), FTedsRowHandle{});
				TestTrue(TEXT("The module row is untouched"), Storage->IsRowAvailable(RowAt(Path(TEXT("/Mod")))));
			});
		});

		Describe("Kinds", [this]()
		{
			It("SwapsTheKindTagWhenAClassBecomesAnInterface", [this]()
			{
				const FFakeVersePathDesc Holder{.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class};
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add(Holder);
				Fire();
				const FTedsRowHandle Row = RowAt(Holder.Path);

				FFakeVersePathDesc Changed = Holder;
				Changed.Kind = EPathKind::Interface;
				Registry->Update(Changed);
				Fire();

				const FTedsRowHandle UpdatedRow = RowAt(Holder.Path);
				if (TestTrue(TEXT("The path still has a row"), Storage->IsRowAvailable(UpdatedRow)))
				{
					TestKindTag(TEXT("Interface after the kind swap"), UpdatedRow, FVersePathKindInterfaceTag::StaticStruct());
				}
				TestEqual(TEXT("The path keeps its TEDS row"), UpdatedRow, Row);
			});

			It("LeavesNoNonFunctionRowWhenAPathBecomesAFunction", [this]()
			{
				const FFakeVersePathDesc Holder{.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class};
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add(Holder);
				Fire();

				FFakeVersePathDesc Changed = Holder;
				Changed.Kind = EPathKind::Function;
				Registry->Update(Changed);
				Fire();

				// The writer never mirrors functions, so either no row or a function-only row is correct.
				const FTedsRowHandle Row = RowAt(Holder.Path);
				if (Storage->IsRowAvailable(Row))
				{
					TestKindTag(TEXT("A row left at a function path"), Row, FVersePathKindFunctionTag::StaticStruct());
				}
			});

			It("SkipsAPathWhoseParentIsAFunction", [this]()
			{
				Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module});
				Registry->Add({.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class});
				Registry->Add({.Path = Path(TEXT("/Mod/Holder/Run")), .Kind = EPathKind::Function});
				Registry->Add({.Path = Path(TEXT("/Mod/Holder/Run/Local")), .Kind = EPathKind::Data});
				Fire();

				TestTrue(TEXT("The class row is written"), Storage->IsRowAvailable(RowAt(Path(TEXT("/Mod/Holder")))));
				TestEqual(TEXT("The function has no row"), RowAt(Path(TEXT("/Mod/Holder/Run"))), FTedsRowHandle{});
				TestEqual(TEXT("The path under the function has no row"), RowAt(Path(TEXT("/Mod/Holder/Run/Local"))), FTedsRowHandle{});
			});

			It("PromotesAnAncestorStubWhenItsModuleArrives", [this]()
			{
				Registry->Add({.Path = Path(TEXT("/Mod/Holder")), .Kind = EPathKind::Class});
				Fire();
				const FTedsRowHandle StubRow = RowAt(Path(TEXT("/Mod")));
				if (!TestTrue(TEXT("The class's undeclared module gets a stub row"), Storage->IsRowAvailable(StubRow)))
				{
					return;
				}
				// A nested stub starts as a module.
				TestKindTag(TEXT("Stub kind"), StubRow, FVersePathKindModuleTag::StaticStruct());
				const FVersePathReadAccessColumn* StubReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(StubRow);
				if (TestNotNull(TEXT("Stub read column"), StubReadColumn))
				{
					TestAccessLevel(TEXT("Stub read access"), StubReadColumn->ReadAccess, EVerseAccessLevel::Public);
				}

				const FPathHandle Mod = Registry->Add({.Path = Path(TEXT("/Mod")), .Kind = EPathKind::Module, .ReadAccess = EVerseAccessLevel::Internal});
				Fire();

				TestEqual(TEXT("The module path keeps the stub's row"), RowAt(Path(TEXT("/Mod"))), StubRow);
				TestKindTag(TEXT("Promoted stub kind"), StubRow, FVersePathKindModuleTag::StaticStruct());
				if (const FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(StubRow); TestNotNull(TEXT("Promoted stub read column"), ReadColumn))
				{
					TestAccessLevel(TEXT("Promoted stub read access"), ReadColumn->ReadAccess, EVerseAccessLevel::Internal);
				}
				TestHandleColumn(TEXT("Promoted stub handle column"), StubRow, Mod);
				TestEqual(TEXT("The class is still a child of the promoted row"), Storage->GetRelationObject(ChildOfRelation, RowAt(Path(TEXT("/Mod/Holder")))), StubRow);
			});
		});

		// One assertion per It: access columns and grant relations are written by different writer steps, so bundling them
		// would hide whichever loss came second.
		Describe("AuthoredAccess", [this]()
		{
			It("KeepsAuthoredReadAccessAcrossACompileThatDisagrees", [this]()
			{
				FPrecedenceRows Rows;
				if (!SeedRowThenSendDisagreeingCompile(/*bAuthored*/ true, Rows))
				{
					return;
				}
				if (const FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(Rows.Granter); TestNotNull(TEXT("Read column"), ReadColumn))
				{
					TestAccessLevel(TEXT("The authored read access survives the update"), ReadColumn->ReadAccess, EVerseAccessLevel::Scoped);
				}
			});

			It("KeepsAuthoredConstructorAccessAcrossACompileThatDisagrees", [this]()
			{
				FPrecedenceRows Rows;
				if (!SeedRowThenSendDisagreeingCompile(/*bAuthored*/ true, Rows))
				{
					return;
				}
				if (const FVersePathConstructorAccessColumn* ConstructorColumn = Storage->GetColumn<FVersePathConstructorAccessColumn>(Rows.Granter); TestNotNull(TEXT("Constructor column"), ConstructorColumn))
				{
					TestAccessLevel(TEXT("The authored constructor access survives the update"), ConstructorColumn->ConstructorAccess, EVerseAccessLevel::Internal);
				}
			});

			It("KeepsAuthoredReadGrantsAcrossACompileThatDisagrees", [this]()
			{
				FPrecedenceRows Rows;
				if (!SeedRowThenSendDisagreeingCompile(/*bAuthored*/ true, Rows))
				{
					return;
				}
				TestTrue(TEXT("The authored read grant edge survives the update"), Storage->HasRelation(GrantsReadRelation, Rows.Granter, Rows.Grantee));
			});

			It("KeepsTheRowAndItsMappingAcrossACompileThatDisagrees", [this]()
			{
				FPrecedenceRows Rows;
				if (!SeedRowThenSendDisagreeingCompile(/*bAuthored*/ true, Rows))
				{
					return;
				}
				TestTrue(TEXT("The row is still available"), Storage->IsRowAvailable(Rows.Granter));
				TestEqual(TEXT("The path still resolves to the same row"), RowAt(Rows.GranterPath), Rows.Granter);
				TestTrue(TEXT("The authored tag is still present"), Storage->HasColumns<FVersePathAccessAuthoredTag>(Rows.Granter));
			});

			It("TakesCompiledAccessOnARowThatWasNeverAuthored", [this]()
			{
				// The other half of the precedence rule: without the authored tag the compile stays authoritative.
				FPrecedenceRows Rows;
				if (!SeedRowThenSendDisagreeingCompile(/*bAuthored*/ false, Rows))
				{
					return;
				}
				if (const FVersePathReadAccessColumn* ReadColumn = Storage->GetColumn<FVersePathReadAccessColumn>(Rows.Granter); TestNotNull(TEXT("Read column"), ReadColumn))
				{
					TestAccessLevel(TEXT("The compiled read access wins on an untagged row"), ReadColumn->ReadAccess, EVerseAccessLevel::Public);
				}
				TestFalse(TEXT("The untagged row's grant edge is cleared by the update"), Storage->HasRelation(GrantsReadRelation, Rows.Granter, Rows.Grantee));
			});
		});
	}
} // namespace UE::Editor::DataStorage::VersePathSync::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
