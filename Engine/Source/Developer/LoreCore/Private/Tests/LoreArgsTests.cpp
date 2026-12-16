// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "LoreArgs.h"
#include "LoreTestCommon.h"

#include <type_traits>

#if WITH_DEV_AUTOMATION_TESTS

namespace
{

/**
 * Whether SetLocal() is callable on an expression of type T.
 *
 * The setters are &-ref-qualified so a temporary cannot be configured and then silently die while
 * Lore still holds spans into it. Nothing observable at runtime distinguishes that from a working
 * setter, so it is pinned here instead.
 */
template <typename T, typename = void>
constexpr bool bIsSettable = false;

template <typename T>
constexpr bool bIsSettable<T, std::void_t<decltype(DeclVal<T>().SetLocal(true))>> = true;

/** The same property for FLoreLockFileQueryArgs, whose setters all take strings. */
template <typename T, typename = void>
constexpr bool bIsBranchSettable = false;

template <typename T>
constexpr bool bIsBranchSettable<T, std::void_t<decltype(DeclVal<T>().SetBranch(FStringView()))>> = true;

} // namespace

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreGlobalArgsDefaultsTest,
	"LoreCore.LoreArgs.Defaults",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreGlobalArgsDefaultsTest::RunTest(const FString& Parameters)
{
	// Lore's defaults are the zero value; anything else is caller policy and does not belong here.
	const FLoreGlobalArgs    Args;
	const lore_global_args_t Native = Args;

	TestNull(TEXT("Leaves repository_path unset"), Native.repository_path.string);
	TestNull(TEXT("Leaves working_directory unset"), Native.working_directory.string);
	TestNull(TEXT("Leaves correlation_id unset"), Native.correlation_id.string);
	TestNull(TEXT("Leaves identity unset"), Native.identity.string);
	TestNull(TEXT("Leaves identity_token unset"), Native.identity_token.string);
	TestNull(TEXT("Leaves access_token unset"), Native.access_token.string);

	TestTrue(TEXT("Leaves the string lengths at zero"),
		Native.repository_path.length == 0 && Native.working_directory.length == 0
		&& Native.correlation_id.length == 0 && Native.identity.length == 0
		&& Native.identity_token.length == 0 && Native.access_token.length == 0);

	TestEqual(TEXT("Defaults force to zero"), StaticCast<int32>(Native.force), 0);
	TestEqual(TEXT("Defaults offline to zero"), StaticCast<int32>(Native.offline), 0);
	TestEqual(TEXT("Defaults local to zero"), StaticCast<int32>(Native.local), 0);
	TestEqual(TEXT("Defaults remote to zero"), StaticCast<int32>(Native.remote), 0);
	TestEqual(TEXT("Defaults dry_run to zero"), StaticCast<int32>(Native.dry_run), 0);
	TestEqual(TEXT("Defaults max_connections to zero"), StaticCast<int32>(Native.max_connections), 0);
	TestEqual(TEXT("Defaults search_limit to zero"), StaticCast<int32>(Native.search_limit), 0);
	TestEqual(TEXT("Defaults search_nearest to zero"), StaticCast<int32>(Native.search_nearest), 0);
	TestEqual(TEXT("Defaults no_gc to zero"), StaticCast<int32>(Native.no_gc), 0);
	TestEqual(TEXT("Defaults in_memory to zero"), StaticCast<int32>(Native.in_memory), 0);
	TestEqual(TEXT("Defaults file_count_limit to zero"), StaticCast<int32>(Native.file_count_limit), 0);
	TestEqual(TEXT("Defaults file_size_limit to zero"), StaticCast<int32>(Native.file_size_limit), 0);
	TestEqual(TEXT("Defaults compress_task_limit to zero"), StaticCast<int32>(Native.compress_task_limit), 0);
	TestEqual(TEXT("Defaults store_keep_alive to zero"), StaticCast<int32>(Native.store_keep_alive), 0);
	TestEqual(TEXT("Defaults store_keep_alive_seconds to zero"), StaticCast<int32>(Native.store_keep_alive_seconds), 0);
	TestEqual(TEXT("Defaults sync_data to zero"), StaticCast<int32>(Native.sync_data), 0);
	TestEqual(TEXT("Defaults cache to zero"), StaticCast<int32>(Native.cache), 0);
	TestEqual(TEXT("Defaults stats to zero"), StaticCast<int32>(Native.stats), 0);
	TestEqual(TEXT("Defaults event_interval_ms to zero"), StaticCast<int32>(Native.event_interval_ms), 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreGlobalArgsSetterTest,
	"LoreCore.LoreArgs.Setters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreGlobalArgsSetterTest::RunTest(const FString& Parameters)
{
	// Every field, in one chain, each to a value it could not have arrived at by default. A setter
	// wired to the wrong member shows up as a mismatch below; a missing one does not compile.
	FLoreGlobalArgs Args;
	Args.SetRepositoryPath(TEXT("C:/repo"))
		.SetWorkingDirectory(TEXT("D:/work"))
		.SetCorrelationId(TEXT("correlation"))
		.SetIdentity(TEXT("identity"))
		.SetIdentityToken(TEXT("identity-token"))
		.SetAccessToken(TEXT("access-token"))
		.SetForce(true)
		.SetOffline(true)
		.SetLocal(true)
		.SetRemote(true)
		.SetDryRun(true)
		.SetMaxConnections(7u)
		.SetSearchLimit(11u)
		.SetSearchNearest(true)
		.SetNoGc(true)
		.SetInMemory(true)
		.SetFileCountLimit(13ull)
		.SetFileSizeLimit(17ull)
		.SetCompressTaskLimit(19ull)
		.SetStoreKeepAlive(true)
		.SetStoreKeepAliveSeconds(23ull)
		.SetSyncData(true)
		.SetCache(true)
		.SetStats(2u)
		.SetEventIntervalMs(29ull);

	const lore_global_args_t Native = Args;

	TestEqual(TEXT("Carries repository_path"), FLoreStringView(Native.repository_path).ToString(), FString(TEXT("C:/repo")));
	TestEqual(TEXT("Carries working_directory"), FLoreStringView(Native.working_directory).ToString(), FString(TEXT("D:/work")));
	TestEqual(TEXT("Carries correlation_id"), FLoreStringView(Native.correlation_id).ToString(), FString(TEXT("correlation")));
	TestEqual(TEXT("Carries identity"), FLoreStringView(Native.identity).ToString(), FString(TEXT("identity")));
	TestEqual(TEXT("Carries identity_token"), FLoreStringView(Native.identity_token).ToString(), FString(TEXT("identity-token")));
	TestEqual(TEXT("Carries access_token"), FLoreStringView(Native.access_token).ToString(), FString(TEXT("access-token")));

	TestEqual(TEXT("Carries force"), StaticCast<int32>(Native.force), 1);
	TestEqual(TEXT("Carries offline"), StaticCast<int32>(Native.offline), 1);
	TestEqual(TEXT("Carries local"), StaticCast<int32>(Native.local), 1);
	TestEqual(TEXT("Carries remote"), StaticCast<int32>(Native.remote), 1);
	TestEqual(TEXT("Carries dry_run"), StaticCast<int32>(Native.dry_run), 1);
	TestEqual(TEXT("Carries max_connections"), StaticCast<int32>(Native.max_connections), 7);
	TestEqual(TEXT("Carries search_limit"), StaticCast<int32>(Native.search_limit), 11);
	TestEqual(TEXT("Carries search_nearest"), StaticCast<int32>(Native.search_nearest), 1);
	TestEqual(TEXT("Carries no_gc"), StaticCast<int32>(Native.no_gc), 1);
	TestEqual(TEXT("Carries in_memory"), StaticCast<int32>(Native.in_memory), 1);
	TestEqual(TEXT("Carries file_count_limit"), StaticCast<int32>(Native.file_count_limit), 13);
	TestEqual(TEXT("Carries file_size_limit"), StaticCast<int32>(Native.file_size_limit), 17);
	TestEqual(TEXT("Carries compress_task_limit"), StaticCast<int32>(Native.compress_task_limit), 19);
	TestEqual(TEXT("Carries store_keep_alive"), StaticCast<int32>(Native.store_keep_alive), 1);
	TestEqual(TEXT("Carries store_keep_alive_seconds"), StaticCast<int32>(Native.store_keep_alive_seconds), 23);
	TestEqual(TEXT("Carries sync_data"), StaticCast<int32>(Native.sync_data), 1);
	TestEqual(TEXT("Carries cache"), StaticCast<int32>(Native.cache), 1);
	TestEqual(TEXT("Carries stats"), StaticCast<int32>(Native.stats), 2);
	TestEqual(TEXT("Carries event_interval_ms"), StaticCast<int32>(Native.event_interval_ms), 29);

	// A flag set back to false clears rather than latches.
	Args.SetLocal(false).SetForce(false);
	const lore_global_args_t Cleared = Args;

	TestEqual(TEXT("Clears local when set false"), StaticCast<int32>(Cleared.local), 0);
	TestEqual(TEXT("Clears force when set false"), StaticCast<int32>(Cleared.force), 0);
	TestEqual(TEXT("Leaves the other flags alone"), StaticCast<int32>(Cleared.dry_run), 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreGlobalArgsStringTest,
	"LoreCore.LoreArgs.Strings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreGlobalArgsStringTest::RunTest(const FString& Parameters)
{
	// The conversion happens on set, so the span Lore sees is UTF-8 and its length is a byte count.
	FLoreGlobalArgs Args;
	Args.SetRepositoryPath(LoreTestCommon::MultiByteText);

	{
		const lore_global_args_t Native = Args;

		TestEqual(TEXT("Measures repository_path in UTF-8 bytes, not characters"),
			StaticCast<int32>(Native.repository_path.length), LoreTestCommon::MultiByteBytes);
		TestEqual(TEXT("Round trips multi-byte text through repository_path"),
			FLoreStringView(Native.repository_path).ToString(), FString(LoreTestCommon::MultiByteText));
	}

	// Setting a field again replaces it; the old bytes go with it.
	Args.SetRepositoryPath(TEXT("C:/second"));

	{
		const lore_global_args_t Native = Args;

		TestEqual(TEXT("Replaces repository_path on a second set"),
			FLoreStringView(Native.repository_path).ToString(), FString(TEXT("C:/second")));
	}

	// Empty is the unset value, not a zero-length allocation.
	Args.SetRepositoryPath(FStringView());

	{
		const lore_global_args_t Native = Args;

		TestNull(TEXT("Unsets repository_path when set empty"), Native.repository_path.string);
		TestTrue(TEXT("Empties repository_path when set empty"), Native.repository_path.length == 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreGlobalArgsLifetimeTest,
	"LoreCore.LoreArgs.Lifetime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreGlobalArgsLifetimeTest::RunTest(const FString& Parameters)
{
	// Converting a temporary would hand Lore spans into bytes that die at the semicolon, and
	// configuring one would be pointless for the same reason. Both are compile errors.
	static_assert(std::is_convertible_v<const FLoreGlobalArgs&, lore_global_args_t>,
		"An lvalue must convert; that is the whole point of the type.");
	static_assert(!std::is_convertible_v<FLoreGlobalArgs&&, lore_global_args_t>,
		"A temporary must not convert -- its spans would dangle immediately.");
	static_assert(bIsSettable<FLoreGlobalArgs&>,
		"An lvalue must be settable.");
	static_assert(!bIsSettable<FLoreGlobalArgs&&>,
		"A temporary must not be settable -- the chain would outlive nothing.");

	FLoreGlobalArgs Original;
	Original.SetRepositoryPath(TEXT("C:/repo")).SetLocal(true).SetMaxConnections(7u);

	const lore_global_args_t FromOriginal = Original;

	// A copy owns its own bytes. If the spans were cached at set time instead of filled here, the
	// copy would still be pointing into the original -- which outlives it in this test, and would
	// not in the ones that matter.
	{
		FLoreGlobalArgs Copy = Original;
		const lore_global_args_t FromCopy = Copy;

		TestTrue(TEXT("A copy points at its own repository_path bytes"),
			FromCopy.repository_path.string != FromOriginal.repository_path.string);
		TestEqual(TEXT("A copy carries the same repository_path text"),
			FLoreStringView(FromCopy.repository_path).ToString(), FString(TEXT("C:/repo")));
		TestEqual(TEXT("A copy carries the scalars"), StaticCast<int32>(FromCopy.max_connections), 7);
		TestEqual(TEXT("A copy carries the flags"), StaticCast<int32>(FromCopy.local), 1);
	}

	// A move takes the bytes rather than copying them, and the source is left usable and empty.
	{
		FLoreGlobalArgs Source;
		Source.SetIdentity(TEXT("identity")).SetDryRun(true);

		const lore_global_args_t BeforeMove = Source;
		const char* const        MovedBytes = BeforeMove.identity.string;

		FLoreGlobalArgs Moved = MoveTemp(Source);
		const lore_global_args_t FromMoved = Moved;

		TestTrue(TEXT("A move takes the identity bytes rather than reallocating"),
			FromMoved.identity.string == MovedBytes);
		TestEqual(TEXT("A move carries the flags"), StaticCast<int32>(FromMoved.dry_run), 1);

		const lore_global_args_t FromMovedFrom = Source;
		TestNull(TEXT("A moved-from instance no longer owns the identity bytes"),
			FromMovedFrom.identity.string);
	}

	// The original is untouched by either.
	const lore_global_args_t Afterwards = Original;

	TestEqual(TEXT("Leaves the original intact"),
		FLoreStringView(Afterwards.repository_path).ToString(), FString(TEXT("C:/repo")));
	TestTrue(TEXT("Leaves the original pointing at the same bytes"),
		Afterwards.repository_path.string == FromOriginal.repository_path.string);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreLockFileQueryArgsTest,
	"LoreCore.LoreArgs.LockFileQuery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreLockFileQueryArgsTest::RunTest(const FString& Parameters)
{
	static_assert(std::is_convertible_v<const FLoreLockFileQueryArgs&, lore_lock_file_query_args_t>,
		"An lvalue must convert; that is the whole point of the type.");
	static_assert(!std::is_convertible_v<FLoreLockFileQueryArgs&&, lore_lock_file_query_args_t>,
		"A temporary must not convert -- its spans would dangle immediately.");
	static_assert(bIsBranchSettable<FLoreLockFileQueryArgs&>,
		"An lvalue must be settable.");
	static_assert(!bIsBranchSettable<FLoreLockFileQueryArgs&&>,
		"A temporary must not be settable -- the chain would outlive nothing.");

	// Unset is Lore's "match anything", which is the all-zero struct.
	{
		const FLoreLockFileQueryArgs      Args;
		const lore_lock_file_query_args_t Native = Args;

		TestNull(TEXT("Leaves branch unset"), Native.branch.string);
		TestNull(TEXT("Leaves owner unset"), Native.owner.string);
		TestNull(TEXT("Leaves path unset"), Native.path.string);

		TestTrue(TEXT("Leaves the string lengths at zero"),
			Native.branch.length == 0 && Native.owner.length == 0 && Native.path.length == 0);
	}

	// Every field, in one chain, each to a value it could not have arrived at by default. A setter
	// wired to the wrong member shows up as a mismatch below; a missing one does not compile.
	{
		FLoreLockFileQueryArgs Args;
		Args.SetBranch(TEXT("main"))
			.SetOwner(TEXT("jane.doe"))
			.SetPath(TEXT("Content/Maps"));

		const lore_lock_file_query_args_t Native = Args;

		TestEqual(TEXT("Carries branch"), FLoreStringView(Native.branch).ToString(), FString(TEXT("main")));
		TestEqual(TEXT("Carries owner"), FLoreStringView(Native.owner).ToString(), FString(TEXT("jane.doe")));
		TestEqual(TEXT("Carries path"), FLoreStringView(Native.path).ToString(), FString(TEXT("Content/Maps")));
	}

	// The conversion happens on set, so the span Lore sees is UTF-8 and its length is a byte count.
	{
		FLoreLockFileQueryArgs Args;
		Args.SetPath(LoreTestCommon::MultiByteText);

		{
			const lore_lock_file_query_args_t Native = Args;

			TestEqual(TEXT("Measures path in UTF-8 bytes, not characters"),
				StaticCast<int32>(Native.path.length), LoreTestCommon::MultiByteBytes);
			TestEqual(TEXT("Round trips multi-byte text through path"),
				FLoreStringView(Native.path).ToString(), FString(LoreTestCommon::MultiByteText));
		}

		// Setting a field again replaces it; the old bytes go with it.
		Args.SetPath(TEXT("Content/Second"));

		{
			const lore_lock_file_query_args_t Native = Args;

			TestEqual(TEXT("Replaces path on a second set"),
				FLoreStringView(Native.path).ToString(), FString(TEXT("Content/Second")));
		}

		// Empty is the unset value -- "match any path" -- not a zero-length allocation.
		Args.SetPath(FStringView());

		{
			const lore_lock_file_query_args_t Native = Args;

			TestNull(TEXT("Unsets path when set empty"), Native.path.string);
			TestTrue(TEXT("Empties path when set empty"), Native.path.length == 0);
		}
	}

	// A copy owns its own bytes. If the spans were cached at set time instead of filled on
	// conversion, the copy would still be pointing into the original.
	{
		FLoreLockFileQueryArgs Original;
		Original.SetBranch(TEXT("main")).SetOwner(TEXT("jane.doe"));

		const lore_lock_file_query_args_t FromOriginal = Original;

		FLoreLockFileQueryArgs Copy = Original;
		const lore_lock_file_query_args_t FromCopy = Copy;

		TestTrue(TEXT("A copy points at its own branch bytes"),
			FromCopy.branch.string != FromOriginal.branch.string);
		TestEqual(TEXT("A copy carries the same branch text"),
			FLoreStringView(FromCopy.branch).ToString(), FString(TEXT("main")));
		TestEqual(TEXT("A copy carries the same owner text"),
			FLoreStringView(FromCopy.owner).ToString(), FString(TEXT("jane.doe")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreAuthLocalUserInfoArgsTest,
	"LoreCore.LoreArgs.AuthLocalUserInfo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreAuthLocalUserInfoArgsTest::RunTest(const FString& Parameters)
{
	{
		const FLoreAuthLocalUserInfoArgs       Args;
		const lore_auth_local_user_info_args_t Native = Args;

		TestEqual(TEXT("Defaults with_identity_token to zero"), StaticCast<int32>(Native.with_identity_token), 0);
		TestEqual(TEXT("Defaults with_access_token to zero"), StaticCast<int32>(Native.with_access_token), 0);
	}

	// The two tokens are separate flags; a setter wired to its sibling would set both or the wrong one.
	{
		FLoreAuthLocalUserInfoArgs Args;
		Args.SetWithIdentityToken(true);
		const lore_auth_local_user_info_args_t Native = Args;

		TestEqual(TEXT("Carries with_identity_token"), StaticCast<int32>(Native.with_identity_token), 1);
		TestEqual(TEXT("Leaves with_access_token alone"), StaticCast<int32>(Native.with_access_token), 0);
	}

	{
		FLoreAuthLocalUserInfoArgs Args;
		Args.SetWithAccessToken(true);
		const lore_auth_local_user_info_args_t Native = Args;

		TestEqual(TEXT("Carries with_access_token"), StaticCast<int32>(Native.with_access_token), 1);
		TestEqual(TEXT("Leaves with_identity_token alone"), StaticCast<int32>(Native.with_identity_token), 0);
	}

	{
		FLoreAuthLocalUserInfoArgs Args;
		Args.SetWithClaims(true);
		const lore_auth_local_user_info_args_t Native = Args;

		TestEqual(TEXT("Carries with_claims"), StaticCast<int32>(Native.with_claims), 1);
		TestEqual(TEXT("Leaves with_access_token alone for claims"), StaticCast<int32>(Native.with_access_token), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreFileResetToLastMergedArgsTest,
	"LoreCore.LoreArgs.FileResetToLastMerged",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreFileResetToLastMergedArgsTest::RunTest(const FString& Parameters)
{
	// Lore's defaults are the zero value, and a merge side of zero is the resolved merge revision.
	{
		const FLoreFileResetToLastMergedArgs       Args;
		const lore_file_reset_to_last_merged_args_t Native = Args;

		TestNull(TEXT("Leaves branch unset by default"), Native.branch.string);
		TestEqual(TEXT("Leaves paths empty by default"), StaticCast<int32>(Native.paths.count), 0);
		TestEqual(TEXT("Defaults purge to zero"), StaticCast<int32>(Native.purge), 0);
		TestEqual(TEXT("Defaults merge_side to zero, the resolved merge revision"),
			StaticCast<int32>(Native.merge_side), 0);
	}

	// Every field, each to a value it could not have arrived at by default.
	{
		const TArray<FString> Paths = { TEXT("a.txt"), TEXT("dir/b.txt") };

		FLoreFileResetToLastMergedArgs Args;
		Args.SetBranch(TEXT("main")).SetPaths(Paths).SetPurge(true).SetMergeSide(2u);

		const lore_file_reset_to_last_merged_args_t Native = Args;

		TestEqual(TEXT("Carries branch"), FLoreStringView(Native.branch).ToString(), FString(TEXT("main")));
		TestTrue(TEXT("Carries paths"), FLoreStringArrayView(Native.paths).ToArray() == Paths);
		TestEqual(TEXT("Carries purge"), StaticCast<int32>(Native.purge), 1);
		TestEqual(TEXT("Carries merge_side"), StaticCast<int32>(Native.merge_side), 2);
	}

	// Each side Lore defines comes through as given: 0 resolved, 1 self ("mine"), 2 other ("theirs").
	for (const uint32 MergeSide : { 0u, 1u, 2u })
	{
		FLoreFileResetToLastMergedArgs Args;
		Args.SetMergeSide(MergeSide);

		const lore_file_reset_to_last_merged_args_t Native = Args;

		TestEqual(FString::Printf(TEXT("Carries merge side %u"), MergeSide),
			StaticCast<int32>(Native.merge_side), StaticCast<int32>(MergeSide));
		TestEqual(FString::Printf(TEXT("Merge side %u leaves purge alone"), MergeSide),
			StaticCast<int32>(Native.purge), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreRevisionSyncArgsViewTest,
	"LoreCore.LoreArgs.RevisionSyncView",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreRevisionSyncArgsViewTest::RunTest(const FString& Parameters)
{
	FLoreRevisionSyncArgs Args;

	{
		const lore_revision_sync_args_t Native = Args;

		TestNull(TEXT("Leaves view unset by default"), Native.view.string);
		TestTrue(TEXT("Leaves the view length at zero by default"), Native.view.length == 0);
	}

	Args.SetView(LoreTestCommon::MultiByteText);

	{
		const lore_revision_sync_args_t Native = Args;

		TestEqual(TEXT("Measures view in UTF-8 bytes, not characters"),
			StaticCast<int32>(Native.view.length), LoreTestCommon::MultiByteBytes);
		TestEqual(TEXT("Round trips multi-byte text through view"),
			FLoreStringView(Native.view).ToString(), FString(LoreTestCommon::MultiByteText));
	}

	// Empty is the unset value -- "keep the current view" -- not a zero-length allocation.
	Args.SetView(FStringView());

	{
		const lore_revision_sync_args_t Native = Args;

		TestNull(TEXT("Unsets view when set empty"), Native.view.string);
		TestTrue(TEXT("Empties view when set empty"), Native.view.length == 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreStorageOpenArgsSkipVerifyTest,
	"LoreCore.LoreArgs.StorageOpenSkipVerify",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreStorageOpenArgsSkipVerifyTest::RunTest(const FString& Parameters)
{
	FLoreStorageOpenArgs Args;

	{
		const lore_storage_open_args_t Native = Args;
		TestEqual(TEXT("Defaults skip_verify to zero"), StaticCast<int32>(Native.skip_verify), 0);
	}

	Args.SetSkipVerify(true);

	{
		const lore_storage_open_args_t Native = Args;
		TestEqual(TEXT("Carries skip_verify"), StaticCast<int32>(Native.skip_verify), 1);
	}

	Args.SetSkipVerify(false);

	{
		const lore_storage_open_args_t Native = Args;
		TestEqual(TEXT("Clears skip_verify when set false"), StaticCast<int32>(Native.skip_verify), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreGlobalArgsTrustRemoteTest,
	"LoreCore.LoreArgs.GlobalTrustRemote",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreGlobalArgsTrustRemoteTest::RunTest(const FString& Parameters)
{
	FLoreGlobalArgs Args;

	{
		const lore_global_args_t Native = Args;
		TestEqual(TEXT("Defaults trust_remote to zero"), StaticCast<int32>(Native.trust_remote), 0);
	}

	Args.SetTrustRemote(true);

	{
		const lore_global_args_t Native = Args;
		TestEqual(TEXT("Carries trust_remote"), StaticCast<int32>(Native.trust_remote), 1);
	}

	Args.SetTrustRemote(false);

	{
		const lore_global_args_t Native = Args;
		TestEqual(TEXT("Clears trust_remote when set false"), StaticCast<int32>(Native.trust_remote), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreFileAuditArgsTest,
	"LoreCore.LoreArgs.FileAudit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreFileAuditArgsTest::RunTest(const FString& Parameters)
{
	// Lore's defaults are the zero value.
	{
		const FLoreFileAuditArgs     Args;
		const lore_file_audit_args_t Native = Args;

		TestNull(TEXT("Leaves path unset by default"), Native.path.string);
		TestNull(TEXT("Leaves revision unset by default"), Native.revision.string);
		TestEqual(TEXT("Defaults max_revisions to zero"), StaticCast<int32>(Native.max_revisions), 0);
		TestEqual(TEXT("Defaults no_ignore_space_at_eol to zero"), StaticCast<int32>(Native.no_ignore_space_at_eol), 0);
		TestEqual(TEXT("Defaults ignore_space_change to zero"), StaticCast<int32>(Native.ignore_space_change), 0);
	}

	// Every field, each to a value it could not have arrived at by default.
	{
		FLoreFileAuditArgs Args;
		Args.SetPath(TEXT("dir/a.txt"))
			.SetRevision(TEXT("main@LATEST"))
			.SetMaxRevisions(7u)
			.SetNoIgnoreSpaceAtEol(true)
			.SetIgnoreSpaceChange(true);

		const lore_file_audit_args_t Native = Args;

		TestEqual(TEXT("Carries path"), FLoreStringView(Native.path).ToString(), FString(TEXT("dir/a.txt")));
		TestEqual(TEXT("Carries revision"), FLoreStringView(Native.revision).ToString(), FString(TEXT("main@LATEST")));
		TestEqual(TEXT("Carries max_revisions"), StaticCast<int32>(Native.max_revisions), 7);
		TestEqual(TEXT("Carries no_ignore_space_at_eol"), StaticCast<int32>(Native.no_ignore_space_at_eol), 1);
		TestEqual(TEXT("Carries ignore_space_change"), StaticCast<int32>(Native.ignore_space_change), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreRepositoryInstanceMoveArgsTest,
	"LoreCore.LoreArgs.RepositoryInstanceMove",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreRepositoryInstanceMoveArgsTest::RunTest(const FString& Parameters)
{
	FLoreRepositoryInstanceMoveArgs Args;

	{
		const lore_repository_instance_move_args_t Native = Args;

		TestNull(TEXT("Leaves target_path unset by default"), Native.target_path.string);
		TestTrue(TEXT("Leaves the target_path length at zero by default"), Native.target_path.length == 0);
	}

	Args.SetTargetPath(TEXT("D:/moved"));

	{
		const lore_repository_instance_move_args_t Native = Args;

		TestEqual(TEXT("Carries target_path"), FLoreStringView(Native.target_path).ToString(), FString(TEXT("D:/moved")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreAuthLoginWithTokenArgsClientTest,
	"LoreCore.LoreArgs.AuthLoginWithTokenClient",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreAuthLoginWithTokenArgsClientTest::RunTest(const FString& Parameters)
{
	{
		const FLoreAuthLoginWithTokenArgs       Args;
		const lore_auth_login_with_token_args_t Native = Args;

		TestNull(TEXT("Leaves client_id unset by default"), Native.client_id.string);
		TestNull(TEXT("Leaves client_secret unset by default"), Native.client_secret.string);
	}

	// The two are separate strings; a setter wired to its sibling would show up as a mismatch.
	{
		FLoreAuthLoginWithTokenArgs Args;
		Args.SetClientId(TEXT("client")).SetClientSecret(TEXT("secret"));

		const lore_auth_login_with_token_args_t Native = Args;

		TestEqual(TEXT("Carries client_id"), FLoreStringView(Native.client_id).ToString(), FString(TEXT("client")));
		TestEqual(TEXT("Carries client_secret"), FLoreStringView(Native.client_secret).ToString(), FString(TEXT("secret")));
		TestNull(TEXT("Leaves token unset"), Native.token.string);
		TestNull(TEXT("Leaves token_type unset"), Native.token_type.string);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreStoragePutArgsMoveTest,
	"LoreCore.LoreArgs.StoragePutMovesPayload",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreStoragePutArgsMoveTest::RunTest(const FString& Parameters)
{
	// The payload moves from the caller through the item and into the args, so the span LoreLib
	// receives points at the caller's original allocation: one buffer, no copies.
	{
		TArray<uint8> Bytes = { 1, 2, 3, 4 };
		const uint8* const Original = Bytes.GetData();

		FLoreStoragePutItem Item;
		Item.SetData(MoveTemp(Bytes));

		TArray<FLoreStoragePutItem> Items;
		Items.Add(MoveTemp(Item));

		FLoreStoragePutArgs Args;
		Args.SetItems(MoveTemp(Items));

		const lore_storage_put_args_t Native = Args;

		TestTrue(TEXT("Put: the caller's buffer is handed over"), Bytes.IsEmpty());
		TestEqual(TEXT("Put: carries one item"), StaticCast<int32>(Native.items.count), 1);
		TestTrue(TEXT("Put: the span points at the original allocation"), Native.items.ptr[0].data.ptr == Original);
		TestEqual(TEXT("Put: the span covers the whole payload"), StaticCast<int32>(Native.items.ptr[0].data.len), 4);
	}

	{
		TArray<uint8> Bytes = { 1, 2, 3, 4 };
		const uint8* const Original = Bytes.GetData();

		FLoreStoragePutResolvedItem Item;
		Item.SetData(MoveTemp(Bytes));

		TArray<FLoreStoragePutResolvedItem> Items;
		Items.Add(MoveTemp(Item));

		FLoreStoragePutResolvedArgs Args;
		Args.SetItems(MoveTemp(Items));

		const lore_storage_put_resolved_args_t Native = Args;

		TestTrue(TEXT("PutResolved: the caller's buffer is handed over"), Bytes.IsEmpty());
		TestEqual(TEXT("PutResolved: carries one item"), StaticCast<int32>(Native.items.count), 1);
		TestTrue(TEXT("PutResolved: the span points at the original allocation"), Native.items.ptr[0].data.ptr == Original);
		TestEqual(TEXT("PutResolved: the span covers the whole payload"), StaticCast<int32>(Native.items.ptr[0].data.len), 4);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreGlobalArgsFastFlushTest,
	"LoreCore.LoreArgs.GlobalFastFlush",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreGlobalArgsFastFlushTest::RunTest(const FString& Parameters)
{
	FLoreGlobalArgs Args;

	{
		const lore_global_args_t Native = Args;
		TestEqual(TEXT("Defaults fast_flush to zero"), StaticCast<int32>(Native.fast_flush), 0);
	}

	Args.SetFastFlush(true);

	{
		const lore_global_args_t Native = Args;
		TestEqual(TEXT("Carries fast_flush"), StaticCast<int32>(Native.fast_flush), 1);
		TestEqual(TEXT("Leaves trust_remote alone"), StaticCast<int32>(Native.trust_remote), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreFlushOptionsArgsTest,
	"LoreCore.LoreArgs.FlushOptions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreFlushOptionsArgsTest::RunTest(const FString& Parameters)
{
	{
		FLoreStorageCloseArgs Args;
		Args.SetHandle(FLoreStore(7)).SetSkipFlush(true);
		const lore_storage_close_args_t Native = Args;

		TestEqual(TEXT("StorageClose: carries handle"), StaticCast<int32>(Native.handle.handle_id), 7);
		TestEqual(TEXT("StorageClose: carries skip_flush"), StaticCast<int32>(Native.skip_flush), 1);
	}

	{
		FLoreRevisionTreeCloseArgs Args;
		Args.SetHandle(FLoreRevisionTree(9)).SetSkipFlush(true);
		const lore_revision_tree_close_args_t Native = Args;

		TestEqual(TEXT("RevisionTreeClose: carries handle"), StaticCast<int32>(Native.handle.handle_id), 9);
		TestEqual(TEXT("RevisionTreeClose: carries skip_flush"), StaticCast<int32>(Native.skip_flush), 1);
	}

	{
		const FLoreSharedStoreCreateArgs       Args;
		const lore_shared_store_create_args_t Native = Args;

		TestEqual(TEXT("SharedStoreCreate: defaults max_size to zero"), StaticCast<int32>(Native.max_size), 0);
		TestEqual(TEXT("SharedStoreCreate: defaults max_capacity to zero"), StaticCast<int32>(Native.max_capacity), 0);
	}

	// Distinct values, so a setter wired to its sibling cannot pass.
	{
		FLoreSharedStoreCreateArgs Args;
		Args.SetMaxSize(1024ull).SetMaxCapacity(2048ull);
		const lore_shared_store_create_args_t Native = Args;

		TestEqual(TEXT("SharedStoreCreate: carries max_size"), StaticCast<int32>(Native.max_size), 1024);
		TestEqual(TEXT("SharedStoreCreate: carries max_capacity"), StaticCast<int32>(Native.max_capacity), 2048);
	}

	{
		const FLoreHash ParentOther(TEXT("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"));

		FLoreRevisionTreeCommitArgs Args;
		Args.SetRemoteWrite(true).SetParentOther(ParentOther);
		const lore_revision_tree_commit_args_t Native = Args;

		TestTrue(TEXT("RevisionTreeCommit: carries parent_other"),
			FLoreHash(TConstArrayView<uint8>(Native.options.parent_other.data, FLoreHash::NumBytes)) == ParentOther);
		TestEqual(TEXT("RevisionTreeCommit: keeps remote_write"), StaticCast<int32>(Native.options.remote_write), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreRepositoryInstanceCloneArgsTest,
	"LoreCore.LoreArgs.RepositoryInstanceClone",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreRepositoryInstanceCloneArgsTest::RunTest(const FString& Parameters)
{
	FLoreRepositoryInstanceCloneArgs Args;

	{
		const lore_repository_instance_clone_args_t Native = Args;

		TestNull(TEXT("Leaves target_path unset by default"), Native.target_path.string);
		TestEqual(TEXT("Defaults allow_copy to zero"), StaticCast<int32>(Native.allow_copy), 0);
	}

	Args.SetTargetPath(TEXT("D:/cloned")).SetAllowCopy(true);

	{
		const lore_repository_instance_clone_args_t Native = Args;

		TestEqual(TEXT("Carries target_path"), FLoreStringView(Native.target_path).ToString(), FString(TEXT("D:/cloned")));
		TestEqual(TEXT("Carries allow_copy"), StaticCast<int32>(Native.allow_copy), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreServiceSetExternalDirectoryArgsTest,
	"LoreCore.LoreArgs.ServiceSetExternalDirectory",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreServiceSetExternalDirectoryArgsTest::RunTest(const FString& Parameters)
{
	{
		const FLoreServiceSetExternalDirectoryArgs       Args;
		const lore_service_set_external_directory_args_t Native = Args;

		TestNull(TEXT("Leaves path unset by default"), Native.path.string);
		TestEqual(TEXT("Defaults adopt to zero"), StaticCast<int32>(Native.adopt), 0);
		TestEqual(TEXT("Defaults abandon to zero"), StaticCast<int32>(Native.abandon), 0);
	}

	// Adopt and abandon are separate flags; a setter wired to its sibling would set the wrong one.
	{
		FLoreServiceSetExternalDirectoryArgs Args;
		Args.SetPath(TEXT("E:/external")).SetAdopt(true);
		const lore_service_set_external_directory_args_t Native = Args;

		TestEqual(TEXT("Carries path"), FLoreStringView(Native.path).ToString(), FString(TEXT("E:/external")));
		TestEqual(TEXT("Carries adopt"), StaticCast<int32>(Native.adopt), 1);
		TestEqual(TEXT("Leaves abandon alone"), StaticCast<int32>(Native.abandon), 0);
	}

	{
		FLoreServiceSetExternalDirectoryArgs Args;
		Args.SetAbandon(true);
		const lore_service_set_external_directory_args_t Native = Args;

		TestEqual(TEXT("Carries abandon"), StaticCast<int32>(Native.abandon), 1);
		TestEqual(TEXT("Leaves adopt alone"), StaticCast<int32>(Native.adopt), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreRevisionGraphBranchArgsTest,
	"LoreCore.LoreArgs.RevisionGraphBranch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreRevisionGraphBranchArgsTest::RunTest(const FString& Parameters)
{
	const FLoreHash      Hash(TEXT("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"));
	const FLoreBranchId  Branch(TEXT("0123456789abcdeffedcba9876543210"));
	const FLorePartition Repository(TEXT("fedcba98765432100123456789abcdef"));
	const FLoreScopeId   Scope(TEXT("00112233445566778899aabbccddeeff"));

	// A zero scope names none, so the remote has the branch inherit its scope.
	{
		const FLoreRevisionGraphBranchCreateArgs       Args;
		const lore_revision_graph_branch_create_args_t Native = Args;

		TestTrue(TEXT("Create: leaves scope zero by default"),
			FLoreScopeId(TConstArrayView<uint8>(Native.scope.data, FLoreScopeId::NumBytes)).IsZero());
	}

	{
		FLoreRevisionGraphBranchCreateArgs Args;
		Args.SetId(3)
			.SetStore(FLoreStore(5))
			.SetRepository(Repository)
			.SetName(TEXT("feature"))
			.SetCategory(TEXT("users"))
			.SetFrom(FLoreRevisionIdentifier::MakeBranch(Branch, 4))
			.SetScope(Scope);
		const lore_revision_graph_branch_create_args_t Native = Args;

		TestEqual(TEXT("Create: carries id"), StaticCast<int32>(Native.id), 3);
		TestEqual(TEXT("Create: carries store"), StaticCast<int32>(Native.store.handle_id), 5);
		TestTrue(TEXT("Create: carries repository"),
			FLorePartition(TConstArrayView<uint8>(Native.repository.data, FLorePartition::NumBytes)) == Repository);
		TestEqual(TEXT("Create: carries name"), FLoreStringView(Native.name).ToString(), FString(TEXT("feature")));
		TestEqual(TEXT("Create: carries category"), FLoreStringView(Native.category).ToString(), FString(TEXT("users")));
		TestTrue(TEXT("Create: carries the from branch"),
			FLoreBranchId(TConstArrayView<uint8>(Native.from.branch.data, FLoreBranchId::NumBytes)) == Branch);
		TestEqual(TEXT("Create: carries the from revision number"), StaticCast<int32>(Native.from.revision_number), 4);
		TestTrue(TEXT("Create: leaves the from hash zero"),
			FLoreHash(TConstArrayView<uint8>(Native.from.hash.data, FLoreHash::NumBytes)).IsZero());
		TestTrue(TEXT("Create: carries scope"),
			FLoreScopeId(TConstArrayView<uint8>(Native.scope.data, FLoreScopeId::NumBytes)) == Scope);
	}

	// The options struct is folded into the args' own setters, so each one has to land in it.
	{
		FLoreRevisionGraphBranchSyncArgs Args;
		Args.SetBranch(Branch)
			.SetTarget(FLoreRevisionIdentifier::MakeHash(Hash))
			.SetForce(true)
			.SetExpectedLocalLatest(Hash);
		const lore_revision_graph_branch_sync_args_t Native = Args;

		TestTrue(TEXT("Sync: carries branch"),
			FLoreBranchId(TConstArrayView<uint8>(Native.branch.data, FLoreBranchId::NumBytes)) == Branch);
		TestTrue(TEXT("Sync: carries the target hash"),
			FLoreHash(TConstArrayView<uint8>(Native.target.hash.data, FLoreHash::NumBytes)) == Hash);
		TestEqual(TEXT("Sync: carries force"), StaticCast<int32>(Native.options.force), 1);
		TestTrue(TEXT("Sync: carries expected_local_latest"),
			FLoreHash(TConstArrayView<uint8>(Native.options.expected_local_latest.data, FLoreHash::NumBytes)) == Hash);
	}

	{
		FLoreRevisionGraphBranchPushArgs Args;
		Args.SetBranch(Branch).SetFastForwardMerge(true);
		const lore_revision_graph_branch_push_args_t Native = Args;

		TestTrue(TEXT("Push: carries branch"),
			FLoreBranchId(TConstArrayView<uint8>(Native.branch.data, FLoreBranchId::NumBytes)) == Branch);
		TestEqual(TEXT("Push: carries fast_forward_merge"), StaticCast<int32>(Native.options.fast_forward_merge), 1);
		TestEqual(TEXT("Push: leaves force alone"), StaticCast<int32>(Native.options.force), 0);
	}

	{
		FLoreRevisionGraphBranchListArgs Args;
		Args.SetIncludeArchived(true).SetCreator(TEXT("someone"));
		const lore_revision_graph_branch_list_args_t Native = Args;

		TestEqual(TEXT("List: carries include_archived"), StaticCast<int32>(Native.include_archived), 1);
		TestEqual(TEXT("List: carries creator"), FLoreStringView(Native.creator).ToString(), FString(TEXT("someone")));
	}

	{
		FLoreRevisionGraphBranchMetadataEntry Entry;
		Entry.SetKey(TEXT("protect")).SetValue(FLoreMetadata::MakeBoolean(true));

		const TArray<FString> RemoveKeys = { TEXT("stale") };

		FLoreRevisionGraphBranchMetadataSetArgs Args;
		Args.SetBranch(Branch).SetEntries(MakeArrayView(&Entry, 1)).SetRemoveKeys(RemoveKeys);
		const lore_revision_graph_branch_metadata_set_args_t Native = Args;

		TestEqual(TEXT("MetadataSet: carries one entry"), StaticCast<int32>(Native.entries.count), 1);
		TestEqual(TEXT("MetadataSet: carries the entry key"), FLoreStringView(Native.entries.ptr[0].key).ToString(), FString(TEXT("protect")));
		TestEqual(TEXT("MetadataSet: carries the entry value's kind"),
			StaticCast<int32>(Native.entries.ptr[0].value.tag), StaticCast<int32>(LORE_METADATA_TYPE_BOOLEAN));
		TestEqual(TEXT("MetadataSet: carries one key to remove"), StaticCast<int32>(Native.remove.count), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreGlobalArgsNoBackgroundFlushNoBlockTest,
	"LoreCore.LoreArgs.GlobalNoBackgroundFlushNoBlock",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreGlobalArgsNoBackgroundFlushNoBlockTest::RunTest(const FString& Parameters)
{
	{
		const FLoreGlobalArgs    Args;
		const lore_global_args_t Native = Args;

		TestEqual(TEXT("Defaults no_background_flush to zero"), StaticCast<int32>(Native.no_background_flush), 0);
		TestEqual(TEXT("Defaults no_block to zero"), StaticCast<int32>(Native.no_block), 0);
	}

	// Each set alone, so a setter wired to its sibling would set the wrong one.
	{
		FLoreGlobalArgs Args;
		Args.SetNoBackgroundFlush(true);
		const lore_global_args_t Native = Args;

		TestEqual(TEXT("Carries no_background_flush"), StaticCast<int32>(Native.no_background_flush), 1);
		TestEqual(TEXT("Leaves no_block alone"), StaticCast<int32>(Native.no_block), 0);
		TestEqual(TEXT("Leaves fast_flush alone"), StaticCast<int32>(Native.fast_flush), 0);
	}

	{
		FLoreGlobalArgs Args;
		Args.SetNoBlock(true);
		const lore_global_args_t Native = Args;

		TestEqual(TEXT("Carries no_block"), StaticCast<int32>(Native.no_block), 1);
		TestEqual(TEXT("Leaves no_background_flush alone"), StaticCast<int32>(Native.no_background_flush), 0);
	}

	// A flag set back to false clears rather than latches.
	{
		FLoreGlobalArgs Args;
		Args.SetNoBackgroundFlush(true).SetNoBlock(true);
		Args.SetNoBackgroundFlush(false).SetNoBlock(false);
		const lore_global_args_t Native = Args;

		TestEqual(TEXT("Clears no_background_flush when set false"), StaticCast<int32>(Native.no_background_flush), 0);
		TestEqual(TEXT("Clears no_block when set false"), StaticCast<int32>(Native.no_block), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreBranchCreateArgsScopeTest,
	"LoreCore.LoreArgs.BranchCreateScope",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreBranchCreateArgsScopeTest::RunTest(const FString& Parameters)
{
	// Empty is Lore's default: the branch takes the scope it inherits from its parent.
	{
		const FLoreBranchCreateArgs     Args;
		const lore_branch_create_args_t Native = Args;

		TestNull(TEXT("Leaves scope unset by default"), Native.scope.string);
		TestTrue(TEXT("Leaves the scope length at zero by default"), Native.scope.length == 0);
	}

	// Four separate strings; a setter wired to a sibling would show up as a mismatch.
	{
		FLoreBranchCreateArgs Args;
		Args.SetBranch(TEXT("feature"))
			.SetCategory(TEXT("users"))
			.SetId(TEXT("0123456789abcdeffedcba9876543210"))
			.SetScope(TEXT("team"));
		const lore_branch_create_args_t Native = Args;

		TestEqual(TEXT("Carries scope"), FLoreStringView(Native.scope).ToString(), FString(TEXT("team")));
		TestEqual(TEXT("Carries branch"), FLoreStringView(Native.branch).ToString(), FString(TEXT("feature")));
		TestEqual(TEXT("Carries category"), FLoreStringView(Native.category).ToString(), FString(TEXT("users")));
		TestEqual(TEXT("Carries id"), FLoreStringView(Native.id).ToString(),
			FString(TEXT("0123456789abcdeffedcba9876543210")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreFileDirtyArgsCheckDirtyTest,
	"LoreCore.LoreArgs.FileDirtyCheckDirty",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreFileDirtyArgsCheckDirtyTest::RunTest(const FString& Parameters)
{
	{
		const FLoreFileDirtyArgs     Args;
		const lore_file_dirty_args_t Native = Args;

		TestEqual(TEXT("Defaults check_dirty to zero"), StaticCast<int32>(Native.check_dirty), 0);
		TestEqual(TEXT("Carries no paths by default"), StaticCast<int32>(Native.paths.count), 0);
	}

	// The flag rides alongside the owned paths, so both have to survive the conversion.
	{
		const TArray<FString> Paths = { TEXT("dir/a.txt"), TEXT("dir/b.txt") };

		FLoreFileDirtyArgs Args;
		Args.SetPaths(Paths).SetCheckDirty(true);
		const lore_file_dirty_args_t Native = Args;

		TestEqual(TEXT("Carries check_dirty"), StaticCast<int32>(Native.check_dirty), 1);
		TestEqual(TEXT("Keeps the paths"), StaticCast<int32>(Native.paths.count), 2);
	}

	// A flag set back to false clears rather than latches.
	{
		FLoreFileDirtyArgs Args;
		Args.SetCheckDirty(true).SetCheckDirty(false);
		const lore_file_dirty_args_t Native = Args;

		TestEqual(TEXT("Clears check_dirty when set false"), StaticCast<int32>(Native.check_dirty), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreRepositoryCloneArgsStoreLimitsTest,
	"LoreCore.LoreArgs.RepositoryCloneStoreLimits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreRepositoryCloneArgsStoreLimitsTest::RunTest(const FString& Parameters)
{
	// Zero takes Lore's own defaults.
	{
		const FLoreRepositoryCloneArgs     Args;
		const lore_repository_clone_args_t Native = Args;

		TestEqual(TEXT("Defaults max_capacity to zero"), StaticCast<uint64>(Native.max_capacity), 0ull);
		TestEqual(TEXT("Defaults max_size to zero"), StaticCast<uint64>(Native.max_size), 0ull);
	}

	// Distinct values above 32 bits, so neither a setter wired to its sibling nor a narrowing one passes.
	{
		FLoreRepositoryCloneArgs Args;
		Args.SetMaxCapacity(0x100000001ull).SetMaxSize(0x200000002ull).SetDependencyDepthLimit(3u);
		const lore_repository_clone_args_t Native = Args;

		TestEqual(TEXT("Carries max_capacity"), StaticCast<uint64>(Native.max_capacity), 0x100000001ull);
		TestEqual(TEXT("Carries max_size"), StaticCast<uint64>(Native.max_size), 0x200000002ull);
		TestEqual(TEXT("Leaves dependency_depth_limit as set"), StaticCast<int32>(Native.dependency_depth_limit), 3);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreRepositoryRenameArgsTest,
	"LoreCore.LoreArgs.RepositoryRename",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreRepositoryRenameArgsTest::RunTest(const FString& Parameters)
{
	// An empty repository_url is Lore's default: the repository of the instance at the global path.
	{
		const FLoreRepositoryRenameArgs     Args;
		const lore_repository_rename_args_t Native = Args;

		TestNull(TEXT("Leaves repository_url unset by default"), Native.repository_url.string);
		TestNull(TEXT("Leaves name unset by default"), Native.name.string);
	}

	// Two separate strings; a setter wired to its sibling would show up as a mismatch.
	{
		FLoreRepositoryRenameArgs Args;
		Args.SetRepositoryUrl(TEXT("lore://remote/old")).SetName(TEXT("new"));
		const lore_repository_rename_args_t Native = Args;

		TestEqual(TEXT("Carries repository_url"), FLoreStringView(Native.repository_url).ToString(),
			FString(TEXT("lore://remote/old")));
		TestEqual(TEXT("Carries name"), FLoreStringView(Native.name).ToString(), FString(TEXT("new")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreScopeArgsTest,
	"LoreCore.LoreArgs.Scope",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreScopeArgsTest::RunTest(const FString& Parameters)
{
	const FString Id = TEXT("00112233445566778899aabbccddeeff");

	{
		const FLoreScopeCreateArgs     Args;
		const lore_scope_create_args_t Native = Args;

		TestNull(TEXT("Create: leaves name unset by default"), Native.name.string);
		TestNull(TEXT("Create: leaves id unset by default, which takes a new ID"), Native.id.string);
	}

	// Two separate strings per struct; a setter wired to its sibling would show up as a mismatch.
	{
		FLoreScopeCreateArgs Args;
		Args.SetName(TEXT("team")).SetId(Id);
		const lore_scope_create_args_t Native = Args;

		TestEqual(TEXT("Create: carries name"), FLoreStringView(Native.name).ToString(), FString(TEXT("team")));
		TestEqual(TEXT("Create: carries id"), FLoreStringView(Native.id).ToString(), Id);
	}

	{
		const FLoreScopeInfoArgs     Args;
		const lore_scope_info_args_t Native = Args;

		TestNull(TEXT("Info: leaves scope unset by default"), Native.scope.string);
	}

	{
		FLoreScopeInfoArgs Args;
		Args.SetScope(TEXT("team"));
		const lore_scope_info_args_t Native = Args;

		TestEqual(TEXT("Info: carries scope"), FLoreStringView(Native.scope).ToString(), FString(TEXT("team")));
	}

	{
		const FLoreScopeRenameArgs     Args;
		const lore_scope_rename_args_t Native = Args;

		TestNull(TEXT("Rename: leaves id unset by default"), Native.id.string);
		TestNull(TEXT("Rename: leaves name unset by default"), Native.name.string);
	}

	{
		FLoreScopeRenameArgs Args;
		Args.SetId(Id).SetName(TEXT("renamed"));
		const lore_scope_rename_args_t Native = Args;

		TestEqual(TEXT("Rename: carries id"), FLoreStringView(Native.id).ToString(), Id);
		TestEqual(TEXT("Rename: carries name"), FLoreStringView(Native.name).ToString(), FString(TEXT("renamed")));
	}

	{
		const FLoreScopeArchiveArgs     Args;
		const lore_scope_archive_args_t Native = Args;

		TestNull(TEXT("Archive: leaves id unset by default"), Native.id.string);
	}

	{
		FLoreScopeArchiveArgs Args;
		Args.SetId(Id);
		const lore_scope_archive_args_t Native = Args;

		TestEqual(TEXT("Archive: carries id"), FLoreStringView(Native.id).ToString(), Id);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreGlobalArgsCancelTokenTest,
	"LoreCore.LoreArgs.GlobalCancelToken",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreGlobalArgsCancelTokenTest::RunTest(const FString& Parameters)
{
	// Zero names no token: only lore_shutdown cancels the call.
	{
		const FLoreGlobalArgs    Args;
		const lore_global_args_t Native = Args;

		TestEqual(TEXT("Defaults cancel_token to zero"), StaticCast<uint32>(Native.cancel_token), 0u);
	}

	// A value above 16 bits, so a narrowing setter would not pass.
	{
		FLoreGlobalArgs Args;
		Args.SetCancelToken(0x10002u).SetNoBlock(true);
		const lore_global_args_t Native = Args;

		TestEqual(TEXT("Carries cancel_token"), StaticCast<uint32>(Native.cancel_token), 0x10002u);
		TestEqual(TEXT("Leaves no_block as set"), StaticCast<int32>(Native.no_block), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreFileUnmergeableArgsTest,
	"LoreCore.LoreArgs.FileUnmergeable",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreFileUnmergeableArgsTest::RunTest(const FString& Parameters)
{
	const TArray<FString> Paths = { TEXT("dir/a.uasset"), TEXT("dir") };

	// The decision has no zero value: a fresh instance has chosen none.
	{
		const FLoreFileUnmergeableSetArgs     Args;
		const lore_file_unmergeable_set_args_t Native = Args;

		TestEqual(TEXT("Set: defaults decision to zero"), StaticCast<int32>(Native.decision), 0);
		TestEqual(TEXT("Set: carries no paths by default"), StaticCast<int32>(Native.paths.count), 0);
	}

	// The decision rides alongside the owned paths, so both have to survive the conversion.
	{
		FLoreFileUnmergeableSetArgs Args;
		Args.SetPaths(Paths).SetDecision(LORE_UNMERGEABLE_DECISION_MERGEABLE);
		const lore_file_unmergeable_set_args_t Native = Args;

		TestEqual(TEXT("Set: carries decision"), StaticCast<int32>(Native.decision),
			StaticCast<int32>(LORE_UNMERGEABLE_DECISION_MERGEABLE));
		TestEqual(TEXT("Set: keeps the paths"), StaticCast<int32>(Native.paths.count), 2);
		TestEqual(TEXT("Set: keeps the first path"), FLoreStringView(Native.paths.ptr[0]).ToString(), Paths[0]);
	}

	{
		const FLoreFileUnmergeableShowArgs     Args;
		const lore_file_unmergeable_show_args_t Native = Args;

		TestEqual(TEXT("Show: carries no paths by default"), StaticCast<int32>(Native.paths.count), 0);
	}

	{
		FLoreFileUnmergeableShowArgs Args;
		Args.SetPaths(Paths);
		const lore_file_unmergeable_show_args_t Native = Args;

		TestEqual(TEXT("Show: keeps the paths"), StaticCast<int32>(Native.paths.count), 2);
		TestEqual(TEXT("Show: keeps the second path"), FLoreStringView(Native.paths.ptr[1]).ToString(), Paths[1]);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreDiffArgsFileDiffTest,
	"LoreCore.LoreArgs.DiffFileDiff",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreDiffArgsFileDiffTest::RunTest(const FString& Parameters)
{
	{
		const FLoreBranchDiffArgs     Args;
		const lore_branch_diff_args_t Native = Args;

		TestEqual(TEXT("Branch: defaults file_diff to zero"), StaticCast<int32>(Native.file_diff), 0);
		TestEqual(TEXT("Branch: defaults context_lines to zero"), StaticCast<uint32>(Native.context_lines), 0u);
		TestEqual(TEXT("Branch: defaults ignore_whitespace_eol to zero"), StaticCast<int32>(Native.ignore_whitespace_eol), 0);
		TestEqual(TEXT("Branch: defaults ignore_whitespace_inline to zero"), StaticCast<int32>(Native.ignore_whitespace_inline), 0);
	}

	// One whitespace flag alone, so a setter wired to its sibling would set the wrong one.
	{
		FLoreBranchDiffArgs Args;
		Args.SetSource(TEXT("feature")).SetFileDiff(true).SetContextLines(7u).SetIgnoreWhitespaceEol(true);
		const lore_branch_diff_args_t Native = Args;

		TestEqual(TEXT("Branch: carries file_diff"), StaticCast<int32>(Native.file_diff), 1);
		TestEqual(TEXT("Branch: carries context_lines"), StaticCast<uint32>(Native.context_lines), 7u);
		TestEqual(TEXT("Branch: carries ignore_whitespace_eol"), StaticCast<int32>(Native.ignore_whitespace_eol), 1);
		TestEqual(TEXT("Branch: leaves ignore_whitespace_inline alone"), StaticCast<int32>(Native.ignore_whitespace_inline), 0);
		TestEqual(TEXT("Branch: keeps source"), FLoreStringView(Native.source).ToString(), FString(TEXT("feature")));
	}

	{
		const FLoreRevisionDiffArgs     Args;
		const lore_revision_diff_args_t Native = Args;

		TestEqual(TEXT("Revision: defaults file_diff to zero"), StaticCast<int32>(Native.file_diff), 0);
		TestEqual(TEXT("Revision: defaults context_lines to zero"), StaticCast<uint32>(Native.context_lines), 0u);
	}

	// Revision diff args gained a value block, so its strings have to survive alongside it.
	{
		FLoreRevisionDiffArgs Args;
		Args.SetRevisionSource(TEXT("1")).SetFileDiff(true).SetContextLines(5u).SetIgnoreWhitespaceInline(true);
		const lore_revision_diff_args_t Native = Args;

		TestEqual(TEXT("Revision: carries file_diff"), StaticCast<int32>(Native.file_diff), 1);
		TestEqual(TEXT("Revision: carries context_lines"), StaticCast<uint32>(Native.context_lines), 5u);
		TestEqual(TEXT("Revision: carries ignore_whitespace_inline"), StaticCast<int32>(Native.ignore_whitespace_inline), 1);
		TestEqual(TEXT("Revision: leaves ignore_whitespace_eol alone"), StaticCast<int32>(Native.ignore_whitespace_eol), 0);
		TestEqual(TEXT("Revision: keeps revision_source"), FLoreStringView(Native.revision_source).ToString(), FString(TEXT("1")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLoreRevisionInfoArgsRepositoryTest,
	"LoreCore.LoreArgs.RevisionInfoRepository",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLoreRevisionInfoArgsRepositoryTest::RunTest(const FString& Parameters)
{
	// Zero reads this instance's repository.
	{
		const FLoreRevisionInfoArgs     Args;
		const lore_revision_info_args_t Native = Args;

		TestTrue(TEXT("Defaults repository to zero"),
			FLorePartition(TConstArrayView<uint8>(Native.repository.data, FLorePartition::NumBytes)) == FLorePartition());
	}

	{
		const FLorePartition Repository(TEXT("00112233445566778899aabbccddeeff"));

		FLoreRevisionInfoArgs Args;
		Args.SetRevision(TEXT("main")).SetRepository(Repository).SetDelta(true);
		const lore_revision_info_args_t Native = Args;

		TestTrue(TEXT("Carries repository"),
			FLorePartition(TConstArrayView<uint8>(Native.repository.data, FLorePartition::NumBytes)) == Repository);
		TestEqual(TEXT("Keeps revision"), FLoreStringView(Native.revision).ToString(), FString(TEXT("main")));
		TestEqual(TEXT("Keeps delta"), StaticCast<int32>(Native.delta), 1);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
