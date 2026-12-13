// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Helpers/LambdaStep.h"
#include "Helpers/UserFile/AsyncUserFileCopyFile.h"
#include "Helpers/UserFile/AsyncUserFileDeleteFile.h"
#include "Helpers/UserFile/AsyncUserFileEnumerateFiles.h"
#include "Helpers/UserFile/AsyncUserFileReadFile.h"
#include "Helpers/UserFile/AsyncUserFileWriteFile.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Online/UserFile.h"
#include "OnlineCatchHelper.h"

// [userfile] is the UserFile suite tag; [userfilenull] selects only these Null-only cases.
// Null only. [userfile] keeps these off OnlineServicesNullTests (which disables that suite); on other services the [userfile] interface gate runs before the SKIP, as it already does for UserFileTests.cpp.
#define USER_FILE_NULL_TAGS "[userfile][userfilenull]"
#define USER_FILE_NULL_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, USER_FILE_NULL_TAGS __VA_ARGS__)

using namespace UE::Online;

namespace UserFileNullTestsPrivate
{
	FUserFileContents MakeContents(const char* Text)
	{
		return FUserFileContents(reinterpret_cast<const uint8*>(Text), FCStringAnsi::Strlen(Text));
	}

	FUserFileReadFile::Result MakeReadResult(const char* Text)
	{
		return FUserFileReadFile::Result{ MakeShared<const FUserFileContents>(MakeContents(Text)) };
	}

	void AddWriteStep(FTestPipeline& Pipe, FAccountId AccountId, const FString& Filename, const char* Text)
	{
		FUserFileWriteFile::Params Params;
		Params.LocalAccountId = AccountId;
		Params.Filename = Filename;
		Params.FileContents = MakeContents(Text);
		Pipe.EmplaceStep<FAsyncUserFileWriteFile>(MoveTemp(Params));
	}

	void AddReadStep(FTestPipeline& Pipe, FAccountId AccountId, const FString& Filename, const char* ExpectedText)
	{
		FUserFileReadFile::Params Params;
		Params.LocalAccountId = AccountId;
		Params.Filename = Filename;
		Pipe.EmplaceStep<FAsyncUserFileReadFile>(MoveTemp(Params), MakeReadResult(ExpectedText));
	}

	void AddReadNotFoundStep(FTestPipeline& Pipe, FAccountId AccountId, const FString& Filename)
	{
		FUserFileReadFile::Params Params;
		Params.LocalAccountId = AccountId;
		Params.Filename = Filename;
		Pipe.EmplaceStep<FAsyncUserFileReadFile>(MoveTemp(Params), Errors::NotFound());
	}

	void AddEnumerateStep(FTestPipeline& Pipe, FAccountId AccountId)
	{
		FUserFileEnumerateFiles::Params Params;
		Params.LocalAccountId = AccountId;
		Pipe.EmplaceStep<FAsyncUserFileEnumerateFiles>(MoveTemp(Params));
	}

	// Cleanup: the file may already be gone (e.g. deleted by the case itself), so NotFound is accepted too.
	void AddCleanupStep(FTestPipeline& Pipe, FAccountId AccountId, const FString& Filename)
	{
		FUserFileDeleteFile::Params Params;
		Params.LocalAccountId = AccountId;
		Params.Filename = Filename;

		TArray<TOnlineResult<FUserFileDeleteFile>> ExpectedResults;
		ExpectedResults.Emplace(FUserFileDeleteFile::Result());
		ExpectedResults.Emplace(Errors::NotFound());
		Pipe.EmplaceStep<FAsyncUserFileDeleteFile>(MoveTemp(Params), MoveTemp(ExpectedResults));
	}

	TSet<FString> GetEnumeratedFilenames(const IOnlineServicesPtr& Services, FAccountId AccountId)
	{
		IUserFilePtr UserFile = Services->GetUserFileInterface();
		REQUIRE(UserFile);
		FUserFileGetEnumeratedFiles::Params Params;
		Params.LocalAccountId = AccountId;
		TOnlineResult<FUserFileGetEnumeratedFiles> Result = UserFile->GetEnumeratedFiles(MoveTemp(Params));
		REQUIRE(Result.IsOk());
		return TSet<FString>(Result.GetOkValue().Filenames);
	}
}

USER_FILE_NULL_TEST_CASE("UserFile Null WriteFile with empty contents fails InvalidParams and stores nothing")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins the FUserFileNull::WriteFile empty-contents check");
	}

	// The rejected write and the NotFound read are expected failures.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineServices, ELogVerbosity::Error);

	using namespace UserFileNullTestsPrivate;
	const FString EmptyFilename = TEXT("UserFileNull_EmptyContents");
	const FString ControlFilename = TEXT("UserFileNull_EmptyContentsControl");

	FAccountId AccountId;
	FTestPipeline& Pipe = GetLoginPipeline({ AccountId });

	// Positive control: a non-empty write succeeds and reads back.
	AddWriteStep(Pipe, AccountId, ControlFilename, "UserFileNull control contents");
	AddReadStep(Pipe, AccountId, ControlFilename, "UserFileNull control contents");

	// Pins current FUserFileNull::WriteFile behaviour: empty FileContents is rejected with InvalidParams. Update this case if Null changes it.
	FUserFileWriteFile::Params EmptyWriteParams;
	EmptyWriteParams.LocalAccountId = AccountId;
	EmptyWriteParams.Filename = EmptyFilename;
	Pipe.EmplaceStep<FAsyncUserFileWriteFile>(MoveTemp(EmptyWriteParams), Errors::InvalidParams());

	// The rejected write stored nothing under that name.
	AddReadNotFoundStep(Pipe, AccountId, EmptyFilename);

	AddCleanupStep(Pipe, AccountId, ControlFilename);
	AddCleanupStep(Pipe, AccountId, EmptyFilename);

	RunToCompletion();
}

USER_FILE_NULL_TEST_CASE("UserFile Null WriteFile to an existing name replaces its contents")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins FUserFileNull::WriteFile replacing the stored contents by name");
	}

	using namespace UserFileNullTestsPrivate;
	const FString Filename = TEXT("UserFileNull_Overwrite");

	FAccountId AccountId;
	FTestPipeline& Pipe = GetLoginPipeline({ AccountId });

	// Same length, different bytes: the read must return the second write exactly.
	AddWriteStep(Pipe, AccountId, Filename, "UserFileNull contents 1");
	AddReadStep(Pipe, AccountId, Filename, "UserFileNull contents 1");
	// Pins current FUserFileNull::WriteFile behaviour: a write to an existing name replaces its contents. Update this case if Null changes it.
	AddWriteStep(Pipe, AccountId, Filename, "UserFileNull contents 2");
	AddReadStep(Pipe, AccountId, Filename, "UserFileNull contents 2");

	AddCleanupStep(Pipe, AccountId, Filename);

	RunToCompletion();
}

USER_FILE_NULL_TEST_CASE("UserFile Null GetEnumeratedFiles lists the user's current files")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins FUserFileNull::GetEnumeratedFiles returning the live file names");
	}

	using namespace UserFileNullTestsPrivate;
	const FString FilenameX = TEXT("UserFileNull_EnumerateX");
	const FString FilenameY = TEXT("UserFileNull_EnumerateY");

	FAccountId AccountId;
	FTestPipeline& Pipe = GetLoginPipeline({ AccountId });

	AddWriteStep(Pipe, AccountId, FilenameX, "UserFileNull enumerate X");
	AddWriteStep(Pipe, AccountId, FilenameY, "UserFileNull enumerate Y");
	AddEnumerateStep(Pipe, AccountId);

	Pipe.EmplaceLambda([&AccountId, &FilenameX, &FilenameY](const IOnlineServicesPtr& Services)
	{
		// Compared as a set: the interface does not promise an order, and other files may exist.
		const TSet<FString> Filenames = GetEnumeratedFilenames(Services, AccountId);
		CHECK(Filenames.Contains(FilenameX));
		CHECK(Filenames.Contains(FilenameY));
	});

	FUserFileDeleteFile::Params DeleteParams;
	DeleteParams.LocalAccountId = AccountId;
	DeleteParams.Filename = FilenameX;
	Pipe.EmplaceStep<FAsyncUserFileDeleteFile>(MoveTemp(DeleteParams));

	// No EnumerateFiles after the delete.
	Pipe.EmplaceLambda([&AccountId, &FilenameX, &FilenameY](const IOnlineServicesPtr& Services)
	{
		// Pins current FUserFileNull::GetEnumeratedFiles behaviour: it reads the live file map, so a delete shows without a new EnumerateFiles. Update this case if Null changes it.
		const TSet<FString> Filenames = GetEnumeratedFilenames(Services, AccountId);
		CHECK_FALSE(Filenames.Contains(FilenameX));
		CHECK(Filenames.Contains(FilenameY));
	});

	AddCleanupStep(Pipe, AccountId, FilenameX);
	AddCleanupStep(Pipe, AccountId, FilenameY);

	RunToCompletion();
}

USER_FILE_NULL_TEST_CASE("UserFile Null CopyFile target keeps the copied contents after the source is rewritten")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins a CopyFile target keeping its contents after the source is rewritten");
	}

	using namespace UserFileNullTestsPrivate;
	const FString SourceFilename = TEXT("UserFileNull_CopySource");
	const FString TargetFilename = TEXT("UserFileNull_CopyTarget");

	FAccountId AccountId;
	FTestPipeline& Pipe = GetLoginPipeline({ AccountId });

	AddWriteStep(Pipe, AccountId, SourceFilename, "UserFileNull copy contents 1");

	FUserFileCopyFile::Params CopyParams;
	CopyParams.LocalAccountId = AccountId;
	CopyParams.SourceFilename = SourceFilename;
	CopyParams.TargetFilename = TargetFilename;
	Pipe.EmplaceStep<FAsyncUserFileCopyFile>(MoveTemp(CopyParams));

	AddReadStep(Pipe, AccountId, TargetFilename, "UserFileNull copy contents 1");

	// Pins current FUserFileNull behaviour: WriteFile replaces the stored contents ref instead of editing it in place (CopyFile stores the source ref), so the target keeps the old contents. Update this case if Null changes it.
	AddWriteStep(Pipe, AccountId, SourceFilename, "UserFileNull copy contents 2");
	AddReadStep(Pipe, AccountId, SourceFilename, "UserFileNull copy contents 2");
	AddReadStep(Pipe, AccountId, TargetFilename, "UserFileNull copy contents 1");

	AddCleanupStep(Pipe, AccountId, SourceFilename);
	AddCleanupStep(Pipe, AccountId, TargetFilename);

	RunToCompletion();
}

USER_FILE_NULL_TEST_CASE("UserFile Null files are per account", "[MultiAccount]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pins FUserFileNull::GetUserState keeping a separate file map per account");
	}

	// User B's NotFound read is an expected failure.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineServices, ELogVerbosity::Error);

	using namespace UserFileNullTestsPrivate;
	const FString Filename = TEXT("UserFileNull_PerAccount");

	FAccountId AccountIdA;
	FAccountId AccountIdB;
	FTestPipeline& Pipe = GetLoginPipeline({ AccountIdA, AccountIdB });

	AddWriteStep(Pipe, AccountIdA, Filename, "UserFileNull per-account contents");

	// Pins current FUserFileNull::GetUserState behaviour: each account has its own file map. Update this case if Null changes it.
	AddReadNotFoundStep(Pipe, AccountIdB, Filename);
	AddEnumerateStep(Pipe, AccountIdB);
	Pipe.EmplaceLambda([&AccountIdA, &AccountIdB, &Filename](const IOnlineServicesPtr& Services)
	{
		REQUIRE(AccountIdA != AccountIdB);
		CHECK_FALSE(GetEnumeratedFilenames(Services, AccountIdB).Contains(Filename));
	});

	// Positive control: user A still has the file.
	AddReadStep(Pipe, AccountIdA, Filename, "UserFileNull per-account contents");

	AddCleanupStep(Pipe, AccountIdA, Filename);

	RunToCompletion();
}

#undef USER_FILE_NULL_TEST_CASE
#undef USER_FILE_NULL_TAGS
