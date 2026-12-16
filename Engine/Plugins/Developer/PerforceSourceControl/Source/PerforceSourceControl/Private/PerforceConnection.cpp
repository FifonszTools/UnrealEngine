// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PerforceConnection.h"

#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "ISourceControlModule.h"
#include "Logging/MessageLog.h"
#include "Memory/SharedBuffer.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/PathViews.h"
#include "Misc/ScopeExit.h"
#include "PerforceMessageLog.h"
#include "PerforceSourceControlProvider.h"
#include "PerforceSourceControlSettings.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/MemoryWriter.h"
#include "SourceControlOperations.h"

#include <atomic>

THIRD_PARTY_INCLUDES_START
#if PLATFORM_WINDOWS
// p4api is built with OS_NT, which isn't defined here, so stdhdrs.h gives P4MT the non-Windows definition
#pragma push_macro("P4MT")
#undef P4MT
#define P4MT __declspec(thread)
#endif
#include <p4/debug.h>
#if PLATFORM_WINDOWS
#pragma pop_macro("P4MT")
#endif
THIRD_PARTY_INCLUDES_END

#if PLATFORM_MAC || PLATFORM_LINUX
#include <sys/stat.h>
#endif

#define LOCTEXT_NAMESPACE "PerforceConnection"

#define FROM_TCHAR(InText, bIsUnicodeServer) (bIsUnicodeServer ? TCHAR_TO_UTF8(InText) : TCHAR_TO_ANSI(InText))
#define TO_TCHAR(InText, bIsUnicodeServer) (bIsUnicodeServer ? UTF8_TO_TCHAR(InText) : ANSI_TO_TCHAR(InText))

const FString FP4Record::EmptyStr;

namespace
{

bool bDebugBreakConnection = false;
static FAutoConsoleVariableRef CVarDebugBreakConnection(
	TEXT("SourceControl.Perforce.Debug.BreakConnection"),
	bDebugBreakConnection,
	TEXT("Fails any attempt to run a Perforce command."),
	ECVF_Default);

static TAutoConsoleVariable<float> CVarPooledConnectionRevalidateAfterSeconds(
	TEXT("SourceControl.Perforce.PooledConnectionRevalidateAfterSeconds"),
	5.0f,
	TEXT("A pooled connection that has not communicated with the server for longer than this is checked with a lightweight command before it is reused, ")
	TEXT("as the server may have closed it while it sat idle. Connections that fail the check are discarded. 0 checks every reused connection."),
	ECVF_Default);

static TAutoConsoleVariable<bool> CVarTreatWarningsAsErrors(
	TEXT("SourceControl.Perforce.TreatWarningsAsErrors"),
	true,
	TEXT("When true, warnings returned by Perforce commands, or when connecting to or disconnecting from the server, are reported as errors and fail them. ")
	TEXT("When false, a warning does not fail a command or connection, and is reported as a warning when it succeeds. One that fails for ")
	TEXT("another reason, such as returning no results, still reports its warnings as errors, as they may explain the failure. ")
	TEXT("Warnings the plugin already handles are unaffected."),
	ECVF_Default);

/** Perforce does not document which messages it raises as warnings, so whether they should fail is left for each project to decide. */
bool IsP4Failure(const Error& P4Error, bool bTreatWarningsAsErrors)
{
	return P4Error.IsError() || (P4Error.IsWarning() && bTreatWarningsAsErrors);
}

enum class EP4ClientUserFlags
{
	None = 0,
	/** The server uses unicode */
	UnicodeServer = 1 << 0,
	/** Binary data returned by commands should be collected in the DataBuffer member */
	CollectData = 1 << 1,
};

ENUM_CLASS_FLAGS(EP4ClientUserFlags);

/**
 * A utility class to make it easier to gather a depot file from perforce when running
 * p4 print.
 */
class FP4DepotFile
{
public:
	FP4DepotFile() = default;
	~FP4DepotFile() = default;

	/** 
	 * Start gathering the file in the given record. If the record is missing data
	 * then the gather will not begin. The calling code should check for this and
	 * raise errors or warnings accordingly.
	 * The gather does not begin for a deleted revision either, as it has no content.
	 * This class does not actually do any perforce work itself, and relies on a
	 * ClientUser to actually provide the data as it is downloaded.
	 */
	void Initialize(const FP4Record& Record)
	{
		if (UE::PerforceSourceControl::IsDeleteAction(Record(TEXT("action"))))
		{
			// Perforce reports the size of the content from before the delete but never sends any data for it,
			// so a gather started here would never finish. Reset also drops a previous gather that never
			// finished, which the caller has already reported.
			Reset();
			return;
		}

		const FString& SizeAsString = Record(TEXT("fileSize"));
		DepotFilePath = Record(TEXT("depotFile"));

		if (!SizeAsString.IsEmpty() && !DepotFilePath.IsEmpty())
		{
			int64 FileSize = FCString::Atoi64(*SizeAsString);

			Data = FUniqueBuffer::Alloc(FileSize);
			Offset = 0;
		}
	}

	/** Returns true if the FP4DepotFile was set up correctly and can gather a file. */
	bool IsValid() const
	{
		return !Data.IsNull();
	}

	/** Returns true if all of the files data has been acquired. */
	bool IsFileComplete() const
	{
		return Offset == (int64)Data.GetSize();
	}

	/** Returns the number of bytes in the file that have not yet been acquired. */
	int64 GetRemainingBytes() const
	{
		return (int64)Data.GetSize() - Offset;
	}

	/** Returns the depot path of the file we are gathering */
	const FString& GetDepotPath() const
	{
		return DepotFilePath;
	}

	/** 
	 * Returns the currently acquired file data and then invalidates the FP4DepotFile.
	 * It is up to the caller to ensure that the entire file has been acquired or to
	 * decide if a partially acquired file is okay.
	 */
	FSharedBuffer Release()
	{
		Offset = INDEX_NONE;

		DepotFilePath.Reset();

		return Data.MoveToShared();
	}

	/* Used to reset the FP4DepotFile if an error is encountered */
	void Reset()
	{
		Offset = INDEX_NONE;

		DepotFilePath.Reset();

		Data.Reset();
	}

	/** 
	 * Called when new data for the file has been downloaded and we can add it to the
	 * data that we have already required.
	 * 
	 * @param DataPtr		The pointer to the downloaded data
	 * @param DataLength	The size of the downloaded data in bytes
	 * @return				True if the FP4DepotFile is valid and there was enough space
	 *						for the downloaded data. False if the FP4DepotFile is invalid
	 *						or if there is not enough space.		
	 */
	bool OnDataDownloaded(const char* DataPtr, int DataLength)
	{
		if (DataLength <= GetRemainingBytes())
		{
			FMemory::Memcpy((char*)Data.GetData() + Offset, DataPtr, DataLength);
			Offset += DataLength;

			return true;
		}
		else
		{
			return false;
		}
	}

private:

	/** The path of the file in the perforce depot */
	FString DepotFilePath;

	/** The buffer containing the file data, allocated up front. */
	FUniqueBuffer Data;
	/** Tracks where the next set on downloaded data should be placed in the buffer. */
	int64 Offset = INDEX_NONE;
};

} //namespace

namespace UE::PerforceSourceControl
{

bool ShouldTreatWarningsAsErrors()
{
	return CVarTreatWarningsAsErrors.GetValueOnAnyThread();
}

int32 FTextIdentitySet::Add(const FText& InText)
{
	const int32 Index = Texts.Add(InText);
	IndicesByHash.Add(GetTypeHash(InText.ToString()), Index);
	return Index;
}

int32 FTextIdentitySet::Find(const FText& InText) const
{
	for (TMultiMap<uint32, int32>::TConstKeyIterator It(IndicesByHash, GetTypeHash(InText.ToString())); It; ++It)
	{
		if (Texts[It.Value()].IdenticalTo(InText))
		{
			return It.Value();
		}
	}
	return INDEX_NONE;
}

static bool IsWarningPolicyActive(const UE::PerforceSourceControl::FTextIdentitySet& RecordedWarnings, bool bTreatWarningsAsErrors)
{
	return !bTreatWarningsAsErrors && !RecordedWarnings.IsEmpty();
}

bool HasBlockingErrors(const FSourceControlResultInfo& ResultInfo, const UE::PerforceSourceControl::FTextIdentitySet& RecordedWarnings, bool bTreatWarningsAsErrors)
{
	if (!IsWarningPolicyActive(RecordedWarnings, bTreatWarningsAsErrors))
	{
		return ResultInfo.HasErrors();
	}

	return ResultInfo.ErrorMessages.ContainsByPredicate([&RecordedWarnings](const FText& Error) { return !RecordedWarnings.Contains(Error); });
}

TArray<FText> GetBlockingErrors(const FSourceControlResultInfo& ResultInfo, const UE::PerforceSourceControl::FTextIdentitySet& RecordedWarnings, bool bTreatWarningsAsErrors)
{
	if (!IsWarningPolicyActive(RecordedWarnings, bTreatWarningsAsErrors))
	{
		return ResultInfo.ErrorMessages;
	}

	return ResultInfo.ErrorMessages.FilterByPredicate([&RecordedWarnings](const FText& Error) { return !RecordedWarnings.Contains(Error); });
}

void ApplyWarningPolicy(FSourceControlResultInfo& ResultInfo, const UE::PerforceSourceControl::FTextIdentitySet& RecordedWarnings, bool bTreatWarningsAsErrors)
{
	if (!IsWarningPolicyActive(RecordedWarnings, bTreatWarningsAsErrors))
	{
		return;
	}

	// Recorded warnings that are no longer errors were already handled by the command, so they are not reported again
	ResultInfo.ErrorMessages.RemoveAll([&RecordedWarnings, &ResultInfo](const FText& Error)
		{
			if (RecordedWarnings.Contains(Error))
			{
				ResultInfo.WarningMessages.Add(Error);
				return true;
			}
			return false;
		});
}

void ApplyMessageRewrites(FSourceControlResultInfo& ResultInfo, TConstArrayView<FMessageRewrite> Rewrites)
{
	if (Rewrites.IsEmpty())
	{
		return;
	}

	FTextIdentitySet RewrittenMessages;
	for (const FMessageRewrite& Rewrite : Rewrites)
	{
		RewrittenMessages.Add(Rewrite.Message);
	}

	auto RewriteMessages = [&RewrittenMessages, Rewrites](TArray<FText>& Messages)
		{
			for (FText& Message : Messages)
			{
				const int32 RewriteIndex = RewrittenMessages.Find(Message);
				if (RewriteIndex == INDEX_NONE)
				{
					continue;
				}

				const FMessageRewrite& Rewrite = Rewrites[RewriteIndex];
				const FString& MessageString = Message.ToString();
				const int32 Pos = MessageString.Find(Rewrite.MisleadingText);
				if (Pos != INDEX_NONE)
				{
					TStringBuilder<128> NewMessage;
					NewMessage << FStringView(MessageString).Left(Pos) << Rewrite.CorrectedText << TEXT("\n");
					Message = FText::FromString(NewMessage.ToString());
				}
			}
		};

	RewriteMessages(ResultInfo.InfoMessages);
	RewriteMessages(ResultInfo.WarningMessages);
	RewriteMessages(ResultInfo.ErrorMessages);
}

} // namespace UE::PerforceSourceControl

/** Custom ClientUser class for handling results and errors from Perforce commands */
class FP4ClientUser : public ClientUser
{
public:

	FP4ClientUser(FP4RecordSet& InRecords, EP4ClientUserFlags InFlags, FSourceControlResultInfo& OutResultInfo)
		: ClientUser()
		, Flags(InFlags)
		, Records(InRecords)
		, ResultInfo(OutResultInfo)
	{

	}

	/**  Called by P4API when the results from running a command are ready. */
	virtual void OutputStat(StrDict* VarList) override
	{
		FP4Record Record;
		StrRef Var, Value;

		// Iterate over each variable and add to records
		for (int32 Index = 0; VarList->GetVar(Index, Var, Value); Index++)
		{
			Record.Add(TO_TCHAR(Var.Text(), IsUnicodeServer()), TO_TCHAR(Value.Text(), IsUnicodeServer()));
		}

		if (IsCollectingData())
		{
			if (File.IsValid())
			{
				FText Message = FText::Format(LOCTEXT("P4Client_GatheringUnfinished", "Started gathering depot file '{0}' before the previous file finished!"),
					FText::FromString(File.GetDepotPath()));

				ResultInfo.ErrorMessages.Add(MoveTemp(Message));
			}

			File.Initialize(Record);
		}

		Records.Add(Record);
	}

	/** Called by P4API when it output a chunk of text data from a file (commonly via P4 Print) */
	virtual void OutputText(const char* DataPtr, int DataLength) override
	{
		if (IsCollectingData())
		{
			if (File.OnDataDownloaded(DataPtr, DataLength))
			{
				if (File.IsFileComplete())
				{
					Files.Add(File.Release());
				}
			}
			else
			{
				FText Message = FText::Format(	
					LOCTEXT("P4Client_TextCollectionFailed", "Collecting text data requires {0} bytes but the buffer only has {1} bytes remaining: {2}"),
					DataLength,
					File.GetRemainingBytes(),
					FText::FromString(File.GetDepotPath()));

				ResultInfo.ErrorMessages.Add(MoveTemp(Message));

				File.Reset();
			}
		}
		else
		{
			ClientUser::OutputText(DataPtr, DataLength);
		}
	}

	/**  Called by P4API when it output a chunk of binary data from a file (commonly via P4 Print) */
	void OutputBinary(const char* DataPtr, int DataLength) override
	{
		if (IsCollectingData())
		{
			// For binary files we get a zero size call once the file is completed so we wait for that
			// rather than checking FP4DepotFile::isFileComplete after every transfer
			if (DataLength == 0)
			{
				if (File.IsFileComplete())
				{
					Files.Add(File.Release());
				}
				else
				{
					FText Message = FText::Format(
						LOCTEXT("P4Client_IncompleteFIle", "Collecting binary data completed but missing {0} bytes: {1}"),
						File.GetRemainingBytes(),
						FText::FromString(File.GetDepotPath()));

					ResultInfo.ErrorMessages.Add(MoveTemp(Message));

					File.Reset();
				}
			}
			else if (!File.OnDataDownloaded(DataPtr, DataLength))
			{
				FText Message = FText::Format(
					LOCTEXT("P4Client_BinaryCollectionFailed", "Collecting binary data requires {0} bytes but the buffer only has {1} bytes remaining: {2}"),
					DataLength,
					File.GetRemainingBytes(),
					FText::FromString(File.GetDepotPath()));

				ResultInfo.ErrorMessages.Add(MoveTemp(Message));

				File.Reset();
			}
		}
		else
		{
			ClientUser::OutputText(DataPtr, DataLength);
		}
	}

	virtual void Message(Error* err) override
	{
		StrBuf Buffer;
		err->Fmt(Buffer, EF_PLAIN);

		FString Message(TO_TCHAR(Buffer.Text(), IsUnicodeServer()));

		// Previously we used ::HandleError which would have \n at the end of each line.
		// For now we should add that to maintain compatibility with existing code.
		if (!Message.EndsWith(TEXT("\n")))
		{
			Message.Append(TEXT("\n"));
		}

		FText MessageText = FText::FromString(MoveTemp(Message));
		if (err->GetSeverity() <= ErrorSeverity::E_INFO)
		{
			ResultInfo.InfoMessages.Add(MoveTemp(MessageText));
		}
		else
		{
			if (RecordedWarnings != nullptr && err->IsWarning())
			{
				RecordedWarnings->Add(MessageText);
			}
			ResultInfo.ErrorMessages.Add(MoveTemp(MessageText));
		}
	}

	virtual void OutputInfo(char Indent, const char* InInfo) override
	{
		// We don't expect this to ever be called (info messages should come
		// via ClientUser::Message) but implemented just to be safe.

		ResultInfo.InfoMessages.Add(FText::FromString(FString(TO_TCHAR(InInfo, IsUnicodeServer()))));
	}

	virtual void HandleError(Error* err) override
	{
		// Older servers, and some errors raised by the p4 cpp api, come here instead of ::Message. The default implementation
		// passes them to ::OutputError without a severity, so warnings are recorded here.
		const int32 NumErrorsBefore = ResultInfo.ErrorMessages.Num();
		ClientUser::HandleError(err);

		if (RecordedWarnings != nullptr && err->IsWarning())
		{
			for (int32 Index = NumErrorsBefore; Index < ResultInfo.ErrorMessages.Num(); ++Index)
			{
				RecordedWarnings->Add(ResultInfo.ErrorMessages[Index]);
			}
		}
	}

	virtual void OutputError(const char* errBuf) override
	{
		// In general we expect errors to be passed to use via ClientUser::Message but some
		// errors raised by the p4 cpp api can call ::HandleError or ::OutputError directly.
		// Since the default implementation of ::HandleError calls ::OutputError we only need
		// to implement this method to make sure we capture all of the errors being passed in
		// this way.

		ResultInfo.ErrorMessages.Add(FText::FromString(FString(TO_TCHAR(errBuf, IsUnicodeServer()))));
	}

	inline bool IsUnicodeServer() const
	{
		return EnumHasAnyFlags(Flags, EP4ClientUserFlags::UnicodeServer);
	}

	inline bool IsCollectingData() const
	{
		return EnumHasAnyFlags(Flags, EP4ClientUserFlags::CollectData);
	}

	/** Returns DataBuffer as a FSharedBuffer, note that once called DataBuffer will be empty */
	inline TArray<FSharedBuffer> ReleaseData()
	{
		return MoveTemp(Files);
	}

	EP4ClientUserFlags Flags;
	FP4RecordSet& Records;
	FSourceControlResultInfo& ResultInfo;

	/**
	 * Also adds each warning to OutRecordedWarnings, as the same FText, so UE::PerforceSourceControl::ApplyWarningPolicy can recognize it
	 * however the command moves it. Set when SourceControl.Perforce.TreatWarningsAsErrors is false for the command.
	 */
	void RecordWarningsIn(UE::PerforceSourceControl::FTextIdentitySet* OutRecordedWarnings)
	{
		RecordedWarnings = OutRecordedWarnings;
	}

private:
	UE::PerforceSourceControl::FTextIdentitySet* RecordedWarnings = nullptr;

	TArray<FSharedBuffer> Files;

	FP4DepotFile File;
};

/** A class used instead of FP4ClientUser for handling changelist create command */
class FP4CreateChangelistClientUser : public FP4ClientUser
{
public:
	FP4CreateChangelistClientUser(FP4RecordSet& InRecords, EP4ClientUserFlags InFlags, FSourceControlResultInfo& OutResultInfo, const FText& InDescription, const TArray<FString>& InFiles, ClientApi &InP4Client)
		:	FP4ClientUser(InRecords, InFlags, OutResultInfo)
		,	Description(InDescription)
		,	ChangelistNumber(0)
		,	Files(InFiles)
		,	P4Client(InP4Client)
	{}

	/** Called by P4API on "change" command. FileSys is a file pointer to the input contents that p4 change will use. This comes with a default template for the server (see p4 change)*/
	virtual void Edit(FileSys* f1, Error* e) override
	{
		StrBuf ReadBuffer;
		f1->ReadFile(&ReadBuffer, e);

		FString TemplateContents = TO_TCHAR(ReadBuffer.Value(), IsUnicodeServer());
		TArray<FString> Lines;
		TemplateContents.ParseIntoArrayLines(Lines, false);

		TStringBuilder<2048> FinalContents;
		bool bFileSectionPresent= false;

		for (size_t i = 0; i < Lines.Num(); ++i)
		{
			const FString& Line = Lines[i];

			// Ignore comments in the template and keep everything else
			if (!Line.StartsWith(TEXT("#")))
			{
				// When we find the Description, replace it with our own.
				if (Line.StartsWith(TEXT("Description:")))
				{
					FinalContents << Line << TEXT("\n");

					TArray<FString> DescLines;
					Description.ToString().ParseIntoArray(DescLines, TEXT("\n"), false);
					for (const FString& DescLine : DescLines)
					{
						FinalContents << TEXT("\t") << DescLine << TEXT("\n");
					}

					// Skip the next line after "Description:" which will be "<enter description here>"
					++i;
				}
				// When we find the File section, remove it completely to create an empty CL
				// Or replace them with our own files if we were provided any
				else if (Line.StartsWith(TEXT("Files:")))
				{
					bFileSectionPresent = true;

					if (Files.Num() != 0)
					{
						FinalContents << Line << TEXT("\n");

						for (const FString& FileName : Files)
						{
							FinalContents << TEXT("\t") << FileName << TEXT("\n");
						}

						FinalContents << TEXT("\n");
					}

					// Skip the default files up to empty line
					// Sections in the p4 change command are separated by empty lines
					do
					{
						++i;
					}
					while (i < Lines.Num() && !Lines[i].IsEmpty());
				}
				else
				{
					FinalContents << Line << TEXT("\n");
				}
			}
		}

		if (!bFileSectionPresent && Files.Num() != 0)
		{
			FinalContents << TEXT("Files:\n");

			for (const FString& FileName : Files)
			{
				FinalContents << TEXT("\t") << FileName << TEXT("\n");
			}

			FinalContents << TEXT("\n");
		}

		StrBuf WriteBuffer(FROM_TCHAR(*FinalContents, IsUnicodeServer()));
		f1->WriteFile(&WriteBuffer, e);
	}

	/** Called by P4API when the changelist is created. */
	virtual void Message(Error* err) override
	{
		if (err->GetSeverity() <= ErrorSeverity::E_INFO)
		{
			StrBuf Buffer;
			err->Fmt(Buffer, EF_PLAIN);

			FString Message(TO_TCHAR(Buffer.Text(), IsUnicodeServer()));

			const int32 ChangeTextLen = FCString::Strlen(TEXT("Change "));
			if (Message.StartsWith(TEXT("Change ")))
			{
				ChangelistNumber = FCString::Atoi(*Message + ChangeTextLen);
			}
		}

		// Pass the message on as we will still want to record it
		FP4ClientUser::Message(err);
	}

	FText Description;
	int32 ChangelistNumber;
	TArray<FString> Files;
	ClientApi& P4Client;
};

/** A class used instead of FP4ClientUser for handling changelist edit command */
class FP4EditChangelistClientUser : public FP4ClientUser
{
public:
	FP4EditChangelistClientUser(FP4RecordSet& OutRecords, EP4ClientUserFlags InFlags, FSourceControlResultInfo& OutResultInfo, const FText& InDescription, int32 InChangelistNumber, const FP4RecordSet& InRecords, ClientApi& InP4Client)
		: FP4ClientUser(OutRecords, InFlags, OutResultInfo)
		, Description(InDescription)
		, ChangelistNumber(InChangelistNumber)
		, P4Client(InP4Client)
		, PreviousRecords(InRecords)
	{
	}

	/** Called by P4API when the changelist is updated. */
	virtual void Message(Error* err) override
	{
		if (err->GetSeverity() <= ErrorSeverity::E_INFO)
		{
			StrBuf Buffer;
			err->Fmt(Buffer, EF_PLAIN);

			FString Message(TO_TCHAR(Buffer.Text(), IsUnicodeServer()));

			const int32 ChangeTextLen = FCString::Strlen(TEXT("Change "));
			if (Message.StartsWith(TEXT("Change ")))
			{
				ChangelistNumber = FCString::Atoi(*Message + ChangeTextLen);
			}
		}

		// Pass the message on as we will still want to record it
		FP4ClientUser::Message(err);
	}

	/** Called by P4API on "change -i" command. OutBuffer is filled with changelist specification text. */
	virtual void InputData(StrBuf* OutBuffer, Error* OutError) override
	{
		FString OutputDesc;
		const FP4Record& Record = PreviousRecords[0];

		for (const auto& Field : Record)
		{
			// Skip some fields that aren't required (as evidenced by the CreateChangelist before
			if (Field.Key == TEXT("Date") ||
				Field.Key == TEXT("Type") ||
				Field.Key == TEXT("specFormatted") ||
				Field.Key == TEXT("func"))
			{
				continue;
			}
			else if (Field.Key == TEXT("extraTag0"))
			{
				// Changelists with shelved files will have additional tags which will be rejected in the edit
				break;
			}

			if (Field.Key == TEXT("Description"))
			{
				// Description case: we will replace the current description by the new one provided
				OutputDesc += TEXT("Description:\n");
				{
					TArray<FString> DescLines;
					Description.ToString().ParseIntoArray(DescLines, TEXT("\n"), false);
					for (const FString& DescLine : DescLines)
					{
						OutputDesc += TEXT("\t");
						OutputDesc += DescLine;
						OutputDesc += TEXT("\n");
					}
				}
				OutputDesc += TEXT("\n");
			}
			else if (Field.Key.Contains(TEXT("Files")))
			{
				if (Field.Key == TEXT("Files0"))
				{
					OutputDesc += TEXT("Files:\n");
				}

				OutputDesc += TEXT("\t");
				OutputDesc += Field.Value;
				OutputDesc += TEXT("\n\n");
			}
			else
			{
				// General case: just put back what is already present in the record
				OutputDesc += Field.Key;
				OutputDesc += TEXT(":\t");
				OutputDesc += Field.Value;
				OutputDesc += TEXT("\n\n");
			}
		}

		OutBuffer->Append(FROM_TCHAR(*OutputDesc, IsUnicodeServer()));
	}

	FText Description;
	int32 ChangelistNumber;
	ClientApi& P4Client;
	FP4RecordSet PreviousRecords;
};

/** An extended version of FP4ClientUser that allows the standard input stream to be overriden */
class FP4CommandWithStdInputClientUser : public FP4ClientUser
{
public:
	FP4CommandWithStdInputClientUser(FStringView InStdInput, FP4RecordSet& InRecords, EP4ClientUserFlags InFlags, FSourceControlResultInfo& OutResultInfo, ClientApi& InP4Client)
		: FP4ClientUser(InRecords, InFlags, OutResultInfo)
		, P4Client(InP4Client)
		, StdInput(InStdInput)
	{
	}


	virtual void InputData(StrBuf* OutBuffer, Error* OutError) override
	{	
		OutBuffer->Append(FROM_TCHAR(*StdInput, IsUnicodeServer()));
	}

protected:
	ClientApi& P4Client;
	FString StdInput;
};

/** Custom ClientUser class for handling login commands */
class FP4LoginClientUser : public FP4ClientUser
{
public:
	FP4LoginClientUser(const FString& InPassword, FP4RecordSet& InRecords, EP4ClientUserFlags InFlags, FSourceControlResultInfo& OutResultInfo)
		:	FP4ClientUser(InRecords, InFlags, OutResultInfo)
		,	Password(InPassword)
	{
	}

	/** Called when we are prompted for a password */
	virtual void Prompt( const StrPtr& InMessage, StrBuf& OutPrompt, int NoEcho, Error* InError ) override
	{
		OutPrompt.Set(FROM_TCHAR(*Password, IsUnicodeServer()));
	}

	/** Password to use when logging in */
	FString Password;
};

enum class EP4LineEnd : uint8
{
	LF,
	CRLF,
	CR,
};

static EP4LineEnd GetLineEnd(const FString& InClientLineEnd)
{
	if (InClientLineEnd == TEXT("unix") || InClientLineEnd == TEXT("share"))
	{
		return EP4LineEnd::LF;
	}
	else if (InClientLineEnd == TEXT("mac"))
	{
		return EP4LineEnd::CR;
	}
	else if (InClientLineEnd == TEXT("win"))
	{
		return EP4LineEnd::CRLF;
	}

	// "local", which is also what Perforce uses without a workspace
	return PLATFORM_WINDOWS ? EP4LineEnd::CRLF : EP4LineEnd::LF;
}

static FStringView GetBaseFileType(FStringView InFileType)
{
	int32 ModifiersIndex = INDEX_NONE;
	return InFileType.FindChar(TEXT('+'), ModifiersIndex) ? InFileType.Left(ModifiersIndex) : InFileType;
}

#if PLATFORM_MAC || PLATFORM_LINUX
static bool IsExecutableFileType(FStringView InFileType)
{
	int32 Index = INDEX_NONE;
	if (InFileType.FindChar(TEXT('+'), Index) && InFileType.RightChop(Index + 1).FindChar(TEXT('x'), Index))
	{
		return true;
	}

	const FStringView BaseFileType = GetBaseFileType(InFileType);
	for (const TCHAR* ExecutableType : { TEXT("xtext"), TEXT("kxtext"), TEXT("cxtext"), TEXT("xltext"), TEXT("xbinary"), TEXT("uxbinary"), TEXT("xtempobj"), TEXT("xunicode"), TEXT("xutf8"), TEXT("xutf16") })
	{
		if (BaseFileType == ExecutableType)
		{
			return true;
		}
	}
	return false;
}

/** Adds an execute bit for each read bit of a file, as 'p4 print -o' does for executable file types */
static bool SetExecutable(const FString& InFilePath)
{
	const FTCHARToUTF8 FilePathUtf8(*IFileManager::Get().ConvertToAbsolutePathForExternalAppForWrite(*InFilePath));
	struct stat FileInfo;
	if (stat(FilePathUtf8.Get(), &FileInfo) != 0)
	{
		return false;
	}
	const mode_t ExeFlags = (FileInfo.st_mode & (S_IRUSR | S_IRGRP | S_IROTH)) >> 2;
	return chmod(FilePathUtf8.Get(), FileInfo.st_mode | ExeFlags) == 0;
}
#endif

/**
 * Custom ClientUser class for 'p4 print', writing the contents of the printed file to a local file as they are received.
 * The server sends text as UTF-8 with LF line endings, which is converted the way 'p4 print -o' writes the file locally.
 */
static bool ShouldWriteUTF8BOM()
{
	const int32 UTF8BOM = p4tunable.GetLevel("filesys.utf8bom");
	return UTF8BOM == 1 || (UTF8BOM == 2 && PLATFORM_WINDOWS);
}

class FP4PrintToFileClientUser : public FP4ClientUser
{
public:
	FP4PrintToFileClientUser(FArchive& InFileWriter, EP4LineEnd InLineEnd, FP4RecordSet& InRecords, EP4ClientUserFlags InFlags, FSourceControlResultInfo& OutResultInfo)
		: FP4ClientUser(InRecords, InFlags, OutResultInfo)
		, FileWriter(InFileWriter)
		, LineEnd(InLineEnd)
	{
	}

	virtual void OutputText(const char* DataPtr, int DataLength) override
	{
		if (IsFirstFileData(DataLength))
		{
			ServerBytesReceived += DataLength;
			WriteText(DataPtr, DataLength);
		}
	}

	virtual void OutputBinary(const char* DataPtr, int DataLength) override
	{
		if (IsFirstFileData(DataLength))
		{
			ServerBytesReceived += DataLength;
			FileWriter.Serialize(const_cast<char*>(DataPtr), DataLength);
		}
	}

	void WritePendingText()
	{
		if (PendingUTF8.IsEmpty())
		{
			// An empty file is left empty, without a BOM, as 'p4 print -o' writes it
			return;
		}

		if (Encoding == ETextEncoding::UTF8WithBOM)
		{
			WriteUTF8Start();
		}
		else
		{
			WriteUTF16(PendingUTF8.GetData(), PendingUTF8.Num());
			PendingUTF8.Reset();
		}
	}

	int64 GetServerBytesReceived() const
	{
		return ServerBytesReceived;
	}

private:
	enum class ETextEncoding : uint8
	{
		Unchanged,
		UTF8WithBOM,
		UTF16WithBOM,
	};

	bool IsFirstFileData(int DataLength) const
	{
		return Records.Num() == 1 && DataLength > 0;
	}

	void WriteText(const char* DataPtr, int DataLength)
	{
		if (!bStartedText)
		{
			bStartedText = true;

			const FStringView BaseFileType = GetBaseFileType(Records[0](TEXT("type")));
			if (BaseFileType.EndsWith(TEXT("utf16")))
			{
				Encoding = ETextEncoding::UTF16WithBOM;
				const uint8 BOM[] = { 0xFF, 0xFE };
				FileWriter.Serialize(const_cast<uint8*>(BOM), sizeof(BOM));
			}
			else if (BaseFileType.EndsWith(TEXT("utf8")) && ShouldWriteUTF8BOM())
			{
				Encoding = ETextEncoding::UTF8WithBOM;
			}
		}

		if (Encoding == ETextEncoding::UTF16WithBOM)
		{
			// A chunk can end part way through a character, which is held back until the next chunk completes it
			PendingUTF8.Append(reinterpret_cast<const uint8*>(DataPtr), DataLength);
			const int32 CompleteLength = GetCompleteUTF8Length(PendingUTF8);
			WriteUTF16(PendingUTF8.GetData(), CompleteLength);
			PendingUTF8.RemoveAt(0, CompleteLength, EAllowShrinking::No);
		}
		else if (Encoding == ETextEncoding::UTF8WithBOM && !bWroteUTF8Start)
		{
			// Telling whether the file already starts with a BOM takes its first 3 bytes, which can arrive over several chunks
			PendingUTF8.Append(reinterpret_cast<const uint8*>(DataPtr), DataLength);
			if (PendingUTF8.Num() >= 3)
			{
				WriteUTF8Start();
			}
		}
		else
		{
			WriteLines(DataPtr, DataLength);
		}
	}

	/** Writes the BOM of a utf8 file, unless its content already starts with one, followed by the content held back to check */
	void WriteUTF8Start()
	{
		bWroteUTF8Start = true;

		const uint8 BOM[] = { 0xEF, 0xBB, 0xBF };
		const bool bHasBOM = PendingUTF8.Num() >= UE_ARRAY_COUNT(BOM) && FMemory::Memcmp(PendingUTF8.GetData(), BOM, sizeof(BOM)) == 0;
		if (!bHasBOM)
		{
			FileWriter.Serialize(const_cast<uint8*>(BOM), sizeof(BOM));
		}

		WriteLines(reinterpret_cast<const char*>(PendingUTF8.GetData()), PendingUTF8.Num());
		PendingUTF8.Reset();
	}

	void WriteUTF16(const uint8* DataPtr, int32 DataLength)
	{
		if (DataLength > 0)
		{
			const auto UTF16 = StringCast<UTF16CHAR>(reinterpret_cast<const UTF8CHAR*>(DataPtr), DataLength);
			WriteLines(UTF16.Get(), UTF16.Length());
		}
	}

	static int32 GetCompleteUTF8Length(const TArray<uint8>& Bytes)
	{
		const int32 Num = Bytes.Num();
		for (int32 Back = 1; Back <= FMath::Min(Num, 4); ++Back)
		{
			const uint8 Byte = Bytes[Num - Back];
			const bool bIsContinuationByte = (Byte & 0xC0) == 0x80;
			if (!bIsContinuationByte)
			{
				const int32 CharLength = Byte >= 0xF0 ? 4 : Byte >= 0xE0 ? 3 : Byte >= 0xC0 ? 2 : 1;
				return CharLength > Back ? Num - Back : Num;
			}
		}
		return Num;
	}

	template<typename CharType>
	void WriteLines(const CharType* Chars, int32 NumChars)
	{
		if (LineEnd == EP4LineEnd::LF)
		{
			FileWriter.Serialize(const_cast<CharType*>(Chars), NumChars * sizeof(CharType));
			return;
		}

		TArray<CharType> Converted;
		Converted.Reserve(NumChars + NumChars / 16);
		for (int32 Index = 0; Index < NumChars; ++Index)
		{
			if (Chars[Index] == CharType('\n'))
			{
				Converted.Add(CharType('\r'));
				if (LineEnd == EP4LineEnd::CRLF)
				{
					Converted.Add(CharType('\n'));
				}
			}
			else
			{
				Converted.Add(Chars[Index]);
			}
		}
		FileWriter.Serialize(Converted.GetData(), Converted.Num() * sizeof(CharType));
	}

	FArchive& FileWriter;

	EP4LineEnd LineEnd;

	ETextEncoding Encoding = ETextEncoding::Unchanged;
	bool bStartedText = false;

	TArray<uint8> PendingUTF8;

	bool bWroteUTF8Start = false;

	int64 ServerBytesReceived = 0;
};


class FP4KeepAlive : public KeepAlive
{
public:
	FP4KeepAlive(FOnIsCancelled InIsCancelled)
		: IsCancelled(InIsCancelled)
	{
	}

	/** Called when the perforce connection wants to know if it should stay connected */
	virtual int IsAlive() override
	{
		if(IsCancelled.IsBound() && IsCancelled.Execute())
		{
			return 0;
		}

		return 1;
	}

	FOnIsCancelled IsCancelled;
};

/**
 * Splits the errors from a step of connecting into OutErrorMessages and the warnings that SourceControl.Perforce.TreatWarningsAsErrors
 * tolerates. The tolerated warnings are reported once the whole connection is known to have succeeded or failed.
 */
static void TakeConnectionCheckMessages(const FSourceControlResultInfo& ResultInfo, const UE::PerforceSourceControl::FTextIdentitySet& RecordedWarnings, bool bTreatWarningsAsErrors, TArray<FText>& OutErrorMessages, TArray<FText>& OutToleratedWarnings)
{
	for (const FText& Error : ResultInfo.ErrorMessages)
	{
		if (!bTreatWarningsAsErrors && RecordedWarnings.Contains(Error))
		{
			OutToleratedWarnings.Add(Error);
		}
		else
		{
			OutErrorMessages.Add(Error);
		}
	}
}

static bool TestLoginConnection(ClientApi& P4Client, bool bIsUnicodeServer, bool bTreatWarningsAsErrors, TArray<FText>& OutErrorMessages, TArray<FText>& OutToleratedWarnings)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPerforce::TestLoginConnection);

	OutErrorMessages.Reset();

	FSourceControlResultInfo ResultInfo;
	FP4RecordSet Records;
	EP4ClientUserFlags Flags = bIsUnicodeServer ? EP4ClientUserFlags::UnicodeServer : EP4ClientUserFlags::None;
	FP4ClientUser User(Records, Flags, ResultInfo);
	UE::PerforceSourceControl::FTextIdentitySet RecordedWarnings;
	User.RecordWarningsIn(bTreatWarningsAsErrors ? nullptr : &RecordedWarnings);

	const char* ArgV[] = { "-s" };

	P4Client.SetArgv(1, const_cast<char* const*>(ArgV));
	P4Client.Run("login", &User);

	TakeConnectionCheckMessages(ResultInfo, RecordedWarnings, bTreatWarningsAsErrors, OutErrorMessages, OutToleratedWarnings);

	return OutErrorMessages.IsEmpty();
}

/**
 * Runs "client" command to test if the connection is actually OK. ClientApi::Init() only checks
 * if it can connect to server, doesn't verify user name nor workspace name.
 */
static bool TestClientConnection(ClientApi& P4Client, const FString& ClientSpecName, bool bIsUnicodeServer, bool bTreatWarningsAsErrors, TArray<FText>& OutErrorMessages, TArray<FText>& OutToleratedWarnings)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPerforce::TestClientConnection);
	
	OutErrorMessages.Reset();

	FSourceControlResultInfo ResultInfo;
	FP4RecordSet Records;
	EP4ClientUserFlags Flags = bIsUnicodeServer ? EP4ClientUserFlags::UnicodeServer : EP4ClientUserFlags::None;
	FP4ClientUser User(Records, Flags, ResultInfo);
	UE::PerforceSourceControl::FTextIdentitySet RecordedWarnings;
	User.RecordWarningsIn(bTreatWarningsAsErrors ? nullptr : &RecordedWarnings);

	UTF8CHAR* ClientSpecUTF8Name = nullptr;
	if(bIsUnicodeServer)
	{
		FTCHARToUTF8 UTF8String(*ClientSpecName);
		ClientSpecUTF8Name = new UTF8CHAR[UTF8String.Length() + 1];
		FMemory::Memcpy(ClientSpecUTF8Name, UTF8String.Get(), UTF8String.Length() + 1);
	}
	else
	{		
		ClientSpecUTF8Name = new UTF8CHAR[ClientSpecName.Len() + 1];
		FMemory::Memcpy(ClientSpecUTF8Name, TCHAR_TO_ANSI(*ClientSpecName), ClientSpecName.Len() + 1);
	}

	const char *ArgV[] = { "-o", (char*)ClientSpecUTF8Name };

	P4Client.SetArgv(2, const_cast<char*const*>(ArgV));
	P4Client.Run("client", &User);

	// clean up args
	delete [] ClientSpecUTF8Name;

	const int32 NumToleratedWarningsBefore = OutToleratedWarnings.Num();
	TakeConnectionCheckMessages(ResultInfo, RecordedWarnings, bTreatWarningsAsErrors, OutErrorMessages, OutToleratedWarnings);

	// If there are error messages, user name is most likely invalid. Otherwise, make sure workspace actually
	// exists on server by checking if we have it's update date. A warning from the server explains a failure better than the generic error.
	bool bConnectionOK = OutErrorMessages.Num() == 0 && Records.Num() > 0 && Records[0].Contains(TEXT("Update"));
	if (!bConnectionOK && OutErrorMessages.Num() == 0 && OutToleratedWarnings.Num() == NumToleratedWarningsBefore)
	{
		OutErrorMessages.Add(LOCTEXT("InvalidWorkspace", "Invalid Workspace"));
	}

	return bConnectionOK;
}

static bool CheckUnicodeStatus(ClientApi& P4Client, bool& bIsUnicodeServer, bool bTreatWarningsAsErrors, TArray<FText>& OutErrorMessages, TArray<FText>& OutToleratedWarnings)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPerforce::CheckUnicodeStatus);

	OutErrorMessages.Reset();

	FSourceControlResultInfo ResultInfo;
	FP4RecordSet Records;
	FP4ClientUser User(Records, EP4ClientUserFlags::None, ResultInfo);
	UE::PerforceSourceControl::FTextIdentitySet RecordedWarnings;
	User.RecordWarningsIn(bTreatWarningsAsErrors ? nullptr : &RecordedWarnings);

	P4Client.Run("info", &User);

	TakeConnectionCheckMessages(ResultInfo, RecordedWarnings, bTreatWarningsAsErrors, OutErrorMessages, OutToleratedWarnings);

	if(Records.Num() > 0)
	{
		bIsUnicodeServer = Records[0].Find(TEXT("unicode")) != nullptr;
	}
	else
	{
		bIsUnicodeServer = false;
	}

	return OutErrorMessages.Num() == 0;
}

static void FinalizeErrors(const FPerforceSourceControlProvider& SCCProvider, const FPerforceConnectionInfo& Settings, ISourceControlProvider::FInitResult::FConnectionErrors& OutConnectionErrors)
{
	if (OutConnectionErrors.AdditionalErrors.IsEmpty())
	{
		OutConnectionErrors.AdditionalErrors.Add(LOCTEXT("P4_UnknownError", "Unknown error"));
	}
	else
	{
		// Some perforce errors end with newline characters which can cause odd formatting
		// when we display/log the errors, so take this opportunity to trim them if needed.
		for (FText& MsgText : OutConnectionErrors.AdditionalErrors)
		{
			const FString Msg = MsgText.ToString();
			if (!Msg.IsEmpty() && FChar::IsWhitespace(Msg[Msg.Len() - 1]))
			{
				MsgText = FText::FromString(Msg.TrimEnd());
			}	
		}
	}

	// Not really an error message but when we do have errors it is useful to print out a summary of the current settings.

	TArray<FText> Components;
	Components.Add(FText::Format(LOCTEXT("P4_OwningSystem", "OwningSystem={0}"), FText::FromString(SCCProvider.GetOwnerName())));

	if (!Settings.Port.IsEmpty())
	{
		Components.Add(FText::Format(LOCTEXT("P4_Port", "Port={0}"), FText::FromString(Settings.Port)));
	}

	if (!Settings.UserName.IsEmpty())
	{
		Components.Add(FText::Format(LOCTEXT("P4_User", "User={0}"), FText::FromString(Settings.UserName)));
	}

	if (!Settings.Workspace.IsEmpty())
	{
		Components.Add(FText::Format(LOCTEXT("P4_ClientSpec", "ClientSpec={0}"), FText::FromString(Settings.Workspace)));
	}

	OutConnectionErrors.AdditionalErrors.Add(FText::Join(LOCTEXT("P4_Delim", ", "), Components));
}

/**
 * Reports a warning that SourceControl.Perforce.TreatWarningsAsErrors let a connection test pass. It goes to the SourceControl
 * message log so the user can see it, as Info and to the output log as Display so that it does not count as a warning.
 */
static void LogToleratedConnectionWarning(EConnectionOptions Options, const FText& Format, const TCHAR* P4Warning)
{
	const FText Message = FText::Format(Format, FText::FromString(FString(P4Warning).TrimEnd()));

	UE_LOGF(LogSourceControl, Display, "%ls", *Message.ToString());

	if (!EnumHasAllFlags(Options, EConnectionOptions::SuppressErrorLogging))
	{
		FTSMessageLog SourceControlLog("SourceControl");
		SourceControlLog.Info(Message);
	}
}

FPerforceConnection::FPerforceConnection(const FPerforceConnectionInfo& InConnectionInfo, FPerforceSourceControlProvider& InSCCProvider, FSourceControlResultInfo* OutResultInfo,
	bool bInTreatWarningsAsErrors)
	: bEstablishedConnection(false)
	, bIsUnicode(false)
	, LatestCommunicateTime(0.0)
	, CommandCount(0)
	, SCCProvider(InSCCProvider)
{
	static std::atomic<uint64> NextId = 1;
	Id = NextId++;
	bTreatConnectionWarningsAsErrors = bInTreatWarningsAsErrors;
	EstablishConnection(InConnectionInfo, OutResultInfo);
}

FPerforceConnection::~FPerforceConnection()
{
	Disconnect();
}

bool FPerforceConnection::AutoDetectWorkspace(const FPerforceConnectionInfo& InConnectionInfo, FPerforceSourceControlProvider& SCCProvider, bool bTreatWarningsAsErrors, FString& OutWorkspaceName,
	TArray<FText>& OutErrorMessages, TArray<FText>& OutToleratedWarnings)
{
	//before even trying to summon the window, try to "smart" connect with the default server/username

	OutErrorMessages.Reset();

	// Finding the workspace is part of connecting, so warnings are handled as the rest of the connection test handles them
	FPerforceConnection Connection(InConnectionInfo, SCCProvider, nullptr, bTreatWarningsAsErrors);
	TArray<FString> ClientSpecList;
	FSourceControlResultInfo ResultInfo;

	UE::PerforceSourceControl::FTextIdentitySet RecordedWarnings;
	FWarningPolicy WarningPolicy;
	WarningPolicy.RecordedWarnings = bTreatWarningsAsErrors ? nullptr : &RecordedWarnings;
	WarningPolicy.bTreatWarningsAsErrors = bTreatWarningsAsErrors;
	Connection.SetWarningPolicy(WarningPolicy);

	Connection.GetProjectWorkspaces(InConnectionInfo, FOnIsCancelled(), ClientSpecList, ResultInfo);

	TakeConnectionCheckMessages(ResultInfo, RecordedWarnings, bTreatWarningsAsErrors, OutErrorMessages, OutToleratedWarnings);

	if (!OutErrorMessages.IsEmpty())
	{
		return false;
	}

	if (ClientSpecList.Num() == 1)
	{
		OutWorkspaceName = ClientSpecList[0];

		FTSMessageLog SourceControlLog("SourceControl");

		FFormatNamedArguments Arguments;
		Arguments.Add( TEXT("WorkspaceName"), FText::FromString(OutWorkspaceName) );

		SourceControlLog.Info(FText::Format(LOCTEXT("ClientSpecAutoDetect", "Auto-detected Perforce client spec: '{WorkspaceName}'"), Arguments));
		
		return true;
	}
	else if (ClientSpecList.Num() > 0)
	{
		FTSMessageLog SourceControlLog("SourceControl");
		SourceControlLog.Warning(LOCTEXT("AmbiguousClientSpecLine1", "Revision Control unable to auto-login due to ambiguous client specs"));
		SourceControlLog.Warning(LOCTEXT("AmbiguousClientSpecLine2", "  Please select a client spec in the Perforce settings dialog"));
		SourceControlLog.Warning(LOCTEXT("AmbiguousClientSpecLine3", "  If you are unable to work with revision control, consider checking out the files by hand temporarily"));

		// List out the clientspecs that were found to be ambiguous
		SourceControlLog.Info(LOCTEXT("AmbiguousClientSpecListTitle", "Ambiguous client specs..."));
		for (int32 Index = 0; Index < ClientSpecList.Num(); Index++)
		{
			FFormatNamedArguments Arguments;
			Arguments.Add( TEXT("ClientSpecName"), FText::FromString(ClientSpecList[Index]) );
			SourceControlLog.Info(FText::Format(LOCTEXT("AmbiguousClientSpecListItem", "...{ClientSpecName}"), Arguments));
		}

		return false;
	}
	else
	{
		// No clients
		FTSMessageLog SourceControlLog("SourceControl");
		SourceControlLog.Warning(LOCTEXT("NoClientSpec", "Revision Control unable to auto-login as no client specs were found"));
		
		return false;
	}
}

bool FPerforceConnection::Login(const FPerforceConnectionInfo& InConnectionInfo)
{
	FSourceControlResultInfo ResultInfo;

	FP4RecordSet Records;
	FP4LoginClientUser User(InConnectionInfo.Password, Records, EP4ClientUserFlags::None, ResultInfo);
	UE::PerforceSourceControl::FTextIdentitySet RecordedWarnings;
	User.RecordWarningsIn(bTreatConnectionWarningsAsErrors ? nullptr : &RecordedWarnings);

	const char *ArgV[] = { "-a" };
	P4Client.SetArgv(1, const_cast<char*const*>(ArgV));
	P4Client.Run("login", &User);

	// A failed login reports its warnings as errors, as they may be the reason it failed
	const bool bLoginFailed = UE::PerforceSourceControl::HasBlockingErrors(ResultInfo, RecordedWarnings, bTreatConnectionWarningsAsErrors);
	if (bLoginFailed)
	{
		UE_LOGF(LogSourceControl, Error, "Login failed");
		for (const FText& ErrorMessage : ResultInfo.ErrorMessages)
		{
			UE_LOGF(LogSourceControl, Error, "%ls", *ErrorMessage.ToString());
		}
	}
	else
	{
		for (const FText& Warning : ResultInfo.ErrorMessages)
		{
			UE_LOGF(LogSourceControl, Display, "P4WARNING: Logged in with a warning: %ls", *Warning.ToString().TrimEnd());
		}
	}

	return !bLoginFailed;
}

bool EnsureValidConnectionInternal(const FPerforceConnectionInfo& InSettings, FPerforceSourceControlProvider& SCCProvider, EConnectionOptions Options,
	FPerforceConnectionInfo& OutSettings, ISourceControlProvider::FInitResult::FConnectionErrors& OutConnectionErrors)
{
	const bool bRequireWorkspace = !EnumHasAllFlags(Options, EConnectionOptions::WorkspaceOptional);

	ClientApi TestP4;
	TestP4.SetProg("UE");
	TestP4.SetProtocol("tag", "");
	TestP4.SetProtocol("enableStreams", "");

	if (!InSettings.Port.IsEmpty())
	{
		TestP4.SetPort(TCHAR_TO_ANSI(*InSettings.Port));
	}

	if (!InSettings.HostOverride.IsEmpty())
	{
		TestP4.SetHost(TCHAR_TO_ANSI(*InSettings.HostOverride));
	}

	Error P4Error;
	TestP4.Init(&P4Error);

	// Read once so every step of the test is judged the same even if the cvar changes while it runs
	const bool bTreatWarningsAsErrors = UE::PerforceSourceControl::ShouldTreatWarningsAsErrors();

	// Warnings the cvar tolerates are collected from every step and reported once the outcome is known: logged as warnings if the
	// connection succeeds, or added to the errors if it fails, as they may be the reason it failed
	TArray<FText> ToleratedWarnings;
	bool bConnectionSucceeded = false;
	ON_SCOPE_EXIT
	{
		if (bConnectionSucceeded)
		{
			for (const FText& Warning : ToleratedWarnings)
			{
				LogToleratedConnectionWarning(Options, LOCTEXT("P4_ToleratedWarning", "P4WARNING: {0}"), *Warning.ToString());
			}
		}
		else
		{
			OutConnectionErrors.AdditionalErrors.Append(ToleratedWarnings);
		}
	};

	const bool bConnectionResult = !IsP4Failure(P4Error, bTreatWarningsAsErrors);
	if (bConnectionResult && P4Error.IsWarning())
	{
		StrBuf WarningMessage;
		P4Error.Fmt(&WarningMessage);
		ToleratedWarnings.Add(FText::Format(LOCTEXT("P4_ConnectedWithWarning", "Connected to revision control server with a warning: {0}"),
			FText::FromString(FString(UTF8_TO_TCHAR(WarningMessage.Text())).TrimEnd())));

		// P4Error is reused for Final below, which does not reset it
		P4Error.Clear();
	}

	// Assume UTF8 for the Port and potential errors as encoding of the port is not affected by the server settings
	OutSettings.Port = UTF8_TO_TCHAR(TestP4.GetPort().Text()); // Record the PORT that we attempted to connect to

	if (!bConnectionResult)
	{
		OutConnectionErrors.ErrorMessage = LOCTEXT("P4_FailedToConnect", "P4ERROR: Failed to connect to revision control server.");

		StrBuf ErrorMessage;
		P4Error.Fmt(&ErrorMessage);

		OutConnectionErrors.AdditionalErrors.Add(FText::FromString(UTF8_TO_TCHAR(ErrorMessage.Text())));
		return false;
	}

	bool bIsUnicodeServer = false;
	const bool bUnicodeStatusResult = CheckUnicodeStatus(TestP4, bIsUnicodeServer, bTreatWarningsAsErrors, OutConnectionErrors.AdditionalErrors, ToleratedWarnings);

	if (!bUnicodeStatusResult)
	{
		OutConnectionErrors.ErrorMessage = LOCTEXT("P4ErrorConnection_CouldNotDetermineUnicodeStatus", "P4ERROR: Could not determine server unicode status.");
		return false;
	}

	if (bIsUnicodeServer)
	{
		// set translation mode. From here onwards we need to use UTF8 when using text args
		TestP4.SetTrans(CharSetApi::UTF_8);
	}

	// now we have determined unicode status, we can set the values that can be specified in non-ansi characters
	TestP4.SetCwd(FROM_TCHAR(*FPaths::RootDir(), bIsUnicodeServer));
	TestP4.SetUser(FROM_TCHAR(*InSettings.UserName, bIsUnicodeServer));
	TestP4.SetClient(FROM_TCHAR(*InSettings.Workspace, bIsUnicodeServer));
	TestP4.SetPassword(FROM_TCHAR(*InSettings.Ticket, bIsUnicodeServer));

	const bool LogInResult = TestLoginConnection(TestP4, bIsUnicodeServer, bTreatWarningsAsErrors, OutConnectionErrors.AdditionalErrors, ToleratedWarnings);

	OutSettings.UserName = TO_TCHAR(TestP4.GetUser().Text(), bIsUnicodeServer);

	if (!LogInResult)
	{
		OutConnectionErrors.ErrorMessage = LOCTEXT("P4_InvalidToken", "Unable to log into revision control server");
		return false;
	}

	// Try to auto detect the client if none were specified and we require one
	if (bRequireWorkspace)
	{
		FString ClientSpecName = InSettings.Workspace;
		if (ClientSpecName.IsEmpty())
		{
			FPerforceConnectionInfo AutoCredentials = InSettings;
			AutoCredentials.Port = OutSettings.Port;
			AutoCredentials.UserName = OutSettings.UserName;

			// AutoDetectWorkspace takes care of the error reporting
			if (!FPerforceConnection::AutoDetectWorkspace(AutoCredentials, SCCProvider, bTreatWarningsAsErrors, ClientSpecName, OutConnectionErrors.AdditionalErrors, ToleratedWarnings))
			{
				return false;
			}

			TestP4.SetClient(FROM_TCHAR(*ClientSpecName, bIsUnicodeServer));
		}

		// Test that we found a valid client if we require one
		
		const bool bValidClientSpec = TestClientConnection(TestP4, ClientSpecName, bIsUnicodeServer, bTreatWarningsAsErrors, OutConnectionErrors.AdditionalErrors, ToleratedWarnings);

		OutSettings.Workspace = TO_TCHAR(TestP4.GetClient().Text(), bIsUnicodeServer);
		if (!bValidClientSpec)
		{
			OutConnectionErrors.ErrorMessage = LOCTEXT("P4ErrorConnection_InvalidWorkspace", "Invalid workspace");
			return false;
		}

		// If the workspace name autodetected and is the same as the host we should assume that no valid workspace was found.
		// TODO: Note that in this case the above call to ::TestClientConnection should have already failed so we could consider removing this check
		if (InSettings.Workspace.IsEmpty() && OutSettings.Workspace == TO_TCHAR(TestP4.GetHost().Text(), bIsUnicodeServer))
		{
			OutConnectionErrors.ErrorMessage = LOCTEXT("P4ErrorConnection_MissingWorkspace", "Missing workspace");
			OutConnectionErrors.AdditionalErrors.Add(LOCTEXT("P4ErrorConnection_NoWorkspaceFound", "No workspace was found for the current user"));
			return false;
		}
	}
	else
	{
		OutSettings.Workspace = InSettings.Workspace;
	}

	//whether successful or not, disconnect to clean up
	TestP4.Final(&P4Error);
	
	if (IsP4Failure(P4Error, bTreatWarningsAsErrors))
	{
		OutConnectionErrors.ErrorMessage = LOCTEXT("P4_FailedDisconnect", "P4ERROR: Failed to disconnect from revision control server.");

		StrBuf ErrorMessage;
		P4Error.Fmt(&ErrorMessage);

		OutConnectionErrors.AdditionalErrors.Add(FText::FromString(TO_TCHAR(ErrorMessage.Text(), bIsUnicodeServer)));
		return false;
	}
	else if (P4Error.IsWarning())
	{
		StrBuf WarningMessage;
		P4Error.Fmt(&WarningMessage);
		ToleratedWarnings.Add(FText::Format(LOCTEXT("P4_DisconnectedWithWarning", "Disconnected from revision control server with a warning: {0}"),
			FText::FromString(FString(TO_TCHAR(WarningMessage.Text(), bIsUnicodeServer)).TrimEnd())));
	}

	bConnectionSucceeded = true;
	return true;
}

bool FPerforceConnection::EnsureValidConnection(const FPerforceConnectionInfo& InSettings, FPerforceSourceControlProvider& SCCProvider, EConnectionOptions Options,
	FPerforceConnectionInfo& OutSettings, ISourceControlProvider::FInitResult::FConnectionErrors& OutConnectionErrors)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPerforceConnection::EnsureValidConnection);

	bool bResult = EnsureValidConnectionInternal(InSettings, SCCProvider, Options, OutSettings, OutConnectionErrors);

	if (!bResult)
	{
		FinalizeErrors(SCCProvider, OutSettings, OutConnectionErrors);

		if (!EnumHasAllFlags(Options, EConnectionOptions::SuppressErrorLogging))
		{
			FTSMessageLog SourceControlLog("SourceControl");

			SourceControlLog.Error(OutConnectionErrors.ErrorMessage);
			for (const FText& ErrorMsg : OutConnectionErrors.AdditionalErrors)
			{
				SourceControlLog.Error(ErrorMsg);
			}
		}

		SCCProvider.SetLastErrors(OutConnectionErrors.AdditionalErrors);
	}

	return bResult;
}

bool FPerforceConnection::GetWorkspaces(const FPerforceConnectionInfo& InConnectionInfo, FOnIsCancelled InOnIsCancelled, TArray<FScWorkspaceInfo>& OutWorkspaceInfos, FSourceControlResultInfo& OutResultInfo)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPerforceConnection::GetWorkspaces)

	if (bEstablishedConnection)
	{
		TArray<FString> Params;
		bool bAllowWildHosts = !GIsBuildMachine;
		Params.Add(TEXT("-u"));
		Params.Add(InConnectionInfo.UserName);

		FP4RecordSet Records;
		bool bConnectionDropped = false;
		bool bCommandOK = RunCommand(TEXT("clients"), Params, Records, OutResultInfo, InOnIsCancelled, bConnectionDropped);

		if (bCommandOK)
		{
			FString LocalHostName = InConnectionInfo.HostOverride;
			if (LocalHostName.Len() == 0)
			{
				// No host override, check environment variable
				LocalHostName = FPlatformMisc::GetEnvironmentVariable(TEXT("P4HOST"));
			}

			if (LocalHostName.Len() == 0)
			{
				// no host name, use local machine name
				LocalHostName = FString(FPlatformProcess::ComputerName()).ToLower();
			}
			else
			{
				LocalHostName = LocalHostName.ToLower();
			}

			for (const FP4Record& ClientRecord : Records)
			{
				const FString& ClientName = ClientRecord(TEXT("client"));
				const FString& HostName = ClientRecord(TEXT("Host"));
				const FString& RootDir = ClientRecord(TEXT("Root"));

				//this clientspec has to be meant for this machine ( "" hostnames mean any host can use ths clientspec in p4 land)
				bool bHostNameMatches = (LocalHostName == HostName.ToLower());
				bool bHostNameWild = (HostName.Len() == 0);

				if (bHostNameMatches || (bHostNameWild && bAllowWildHosts))
				{
					FScWorkspaceInfo& WorkspaceInfo = OutWorkspaceInfos.Emplace_GetRef();
					WorkspaceInfo.Name = ClientName;
					WorkspaceInfo.RootDir = RootDir;
				}
				else
				{
					UE_LOGF(LogSourceControl, Verbose, " %ls client specs rejected due to host name mismatch (%ls)", *ClientName, *HostName);
				}
			}
		}

		return bCommandOK;
	}

	return false;
}

bool FPerforceConnection::GetProjectWorkspaces(const FPerforceConnectionInfo& InConnectionInfo, FOnIsCancelled InOnIsCancelled, TArray<FString>& OutWorkspaceNames, FSourceControlResultInfo& OutResultInfo)
{
	TArray<FScWorkspaceInfo> WorkspaceInfos;
	if (GetWorkspaces(InConnectionInfo, MoveTemp(InOnIsCancelled), WorkspaceInfos, OutResultInfo))
	{
		FString ProjectDir = IFileManager::Get().ConvertToAbsolutePathForExternalAppForRead(*ISourceControlModule::Get().GetSourceControlProjectDir()).ToLower();
		ProjectDir = ProjectDir.Replace(TEXT("\\"), TEXT("/"), ESearchCase::CaseSensitive);

		for (FScWorkspaceInfo& WorkspaceInfo : WorkspaceInfos)
		{
			WorkspaceInfo.RootDir.ReplaceInline(TEXT("\\"), TEXT("/"), ESearchCase::CaseSensitive);

			// A workspace root could be "null" which allows the user to map depot locations to different drives.
			// Allow these workspaces since we already allow workspaces mapped to drive letters.
			const bool bIsNullClientRootPath = (WorkspaceInfo.RootDir == TEXT("null"));

			if (!WorkspaceInfo.RootDir.EndsWith(TEXT("/")))
			{
				WorkspaceInfo.RootDir += TEXT("/");
			}

			// Only allow paths that are ACTUALLY legit for this application
			if (bIsNullClientRootPath || FPathViews::IsParentPathOf(WorkspaceInfo.RootDir, ProjectDir))
			{
				OutWorkspaceNames.Emplace(MoveTemp(WorkspaceInfo.Name));
			}
			else
			{
				UE_LOGF(LogSourceControl, Verbose, " %ls client specs rejected due to root directory mismatch (%ls)", *WorkspaceInfo.Name, *WorkspaceInfo.RootDir);
			}
		}

		return true;
	}
	return false;
}

bool FPerforceConnection::IsValidConnection()
{
	return bEstablishedConnection && !P4Client.Dropped();
}

bool FPerforceConnection::IsIgnored(const FString& InFile)
{
	if (Ignore* P4Ignore = P4Client.GetIgnore())
	{
		const StrPtr& IgnoreFile = P4Client.GetIgnoreFile();
		const StrBuf File(FROM_TCHAR(*InFile, bIsUnicode));

		return P4Ignore->Reject(File, IgnoreFile, nullptr) != 0;
	}

	return false;
}

void FPerforceConnection::Disconnect()
{
	Error P4Error;

	P4Client.Final(&P4Error);

	if (IsP4Failure(P4Error, bTreatConnectionWarningsAsErrors))
	{
		StrBuf ErrorMessage;
		P4Error.Fmt(&ErrorMessage);
		UE_LOGF(LogSourceControl, Error, "P4ERROR: Failed to disconnect from Server.");
		UE_LOGF(LogSourceControl, Error, "%ls", TO_TCHAR(ErrorMessage.Text(), bIsUnicode));
	}
	else if (P4Error.IsWarning())
	{
		StrBuf WarningMessage;
		P4Error.Fmt(&WarningMessage);
		UE_LOGF(LogSourceControl, Display, "P4WARNING: Disconnected from Server with a warning: %ls", TO_TCHAR(WarningMessage.Text(), bIsUnicode));
	}
}

double FPerforceConnection::GetLatestCommuncationTime() const
{
	return LatestCommunicateTime;
}

FPerforceConnection::FWarningPolicy FPerforceConnection::SetWarningPolicy(const FWarningPolicy& InWarningPolicy)
{
	const FWarningPolicy PreviousWarningPolicy = WarningPolicy;
	WarningPolicy = InWarningPolicy;
	return PreviousWarningPolicy;
}

bool FPerforceConnection::HasBlockingErrors(const FSourceControlResultInfo& InResultInfo) const
{
	if (WarningPolicy.RecordedWarnings == nullptr)
	{
		return InResultInfo.HasErrors();
	}
	return UE::PerforceSourceControl::HasBlockingErrors(InResultInfo, *WarningPolicy.RecordedWarnings, WarningPolicy.bTreatWarningsAsErrors);
}
bool FPerforceConnection::RunCommand(	const FString& InCommand, const TArray<FString>& InParameters, FP4RecordSet& OutRecordSet, 
                                        TArray<FSharedBuffer>* OutData, FSourceControlResultInfo& OutResultInfo,
                                        FOnIsCancelled InIsCancelled, bool& OutConnectionDropped, ERunCommandFlags RunFlags)
{
	EP4ClientUserFlags ClientUserFlags = EP4ClientUserFlags::None;
	ClientUserFlags |= bIsUnicode ? EP4ClientUserFlags::UnicodeServer : EP4ClientUserFlags::None;
	ClientUserFlags |= OutData != nullptr ? EP4ClientUserFlags::CollectData : EP4ClientUserFlags::None;

	FP4ClientUser User(OutRecordSet, ClientUserFlags, OutResultInfo);

	const bool bResult = RunCommandWithClientUser(InCommand, InParameters, User, InIsCancelled, OutConnectionDropped, RunFlags);

	if (OutData != nullptr)
	{
		*OutData = User.ReleaseData();
	}

	return bResult;
}

bool FPerforceConnection::PrintToFile(	const FString& InDepotFile, const FString& InLocalFilePath, FP4RecordSet& OutRecordSet,
										FSourceControlResultInfo& OutResultInfo, FOnIsCancelled InIsCancelled, bool& OutConnectionDropped, ERunCommandFlags RunFlags)
{
	FSourceControlResultInfo PrintResultInfo;
	ON_SCOPE_EXIT
	{
		OutResultInfo.Append(PrintResultInfo);
	};

	const EP4LineEnd LineEnd = GetLineEnd(GetClientLineEnd(PrintResultInfo, InIsCancelled, OutConnectionDropped));
	if (OutConnectionDropped)
	{
		return false;
	}

	const FString TempFilePath = FPaths::CreateTempFilename(*FPaths::GetPath(InLocalFilePath), *FPaths::GetBaseFilename(InLocalFilePath).Left(8));
	TUniquePtr<FArchive> FileWriter(IFileManager::Get().CreateFileWriter(*TempFilePath));
	if (!FileWriter.IsValid())
	{
		PrintResultInfo.ErrorMessages.Add(FText::Format(LOCTEXT("P4Client_PrintToFileOpenFailed", "Failed to open '{0}' for writing"), FText::FromString(TempFilePath)));
		return false;
	}

	TArray<FString> Parameters;
	Parameters.Add(TEXT("-q")); // Do not print the header, we only want the actual file contents
	Parameters.Add(InDepotFile);

	const EP4ClientUserFlags ClientUserFlags = bIsUnicode ? EP4ClientUserFlags::UnicodeServer : EP4ClientUserFlags::None;
	FP4PrintToFileClientUser User(*FileWriter, LineEnd, OutRecordSet, ClientUserFlags, PrintResultInfo);

	bool bSuccess = RunCommandWithClientUser(TEXT("print"), Parameters, User, InIsCancelled, OutConnectionDropped, RunFlags);
	User.WritePendingText();

	// A print that was cut short still returns its record, and not every record has a fileSize to check the length against
	if (OutConnectionDropped || (InIsCancelled.IsBound() && InIsCancelled.Execute()))
	{
		PrintResultInfo.ErrorMessages.Add(FText::Format(LOCTEXT("P4Client_PrintToFileInterrupted", "Printing '{0}' was cancelled or lost its connection"), FText::FromString(InDepotFile)));
		bSuccess = false;
	}

	if (!FileWriter->Close())
	{
		PrintResultInfo.ErrorMessages.Add(FText::Format(LOCTEXT("P4Client_PrintToFileWriteFailed", "Failed to write '{0}'"), FText::FromString(TempFilePath)));
		bSuccess = false;
	}
	FileWriter.Reset();

	if (bSuccess)
	{
		if (OutRecordSet.Num() != 1)
		{
			PrintResultInfo.ErrorMessages.Add(FText::Format(LOCTEXT("P4Client_PrintToFileMultipleFiles", "Expected one file to write to '{0}' but '{1}' matched {2} files"),
				FText::FromString(InLocalFilePath), FText::FromString(InDepotFile), OutRecordSet.Num()));
			bSuccess = false;
		}
		else
		{
			// The size is checked to catch a print that was cancelled or cut short part way through the file.
			// fileSize is the number of bytes the server sends, after keyword expansion: text in unicode, utf8 and
			// utf16 files is sent as UTF-8, as a unicode server connection is set to UTF-8.
			const FString& SizeAsString = OutRecordSet[0](TEXT("fileSize"));
			const int64 ExpectedSize = FCString::Atoi64(*SizeAsString);
			if (!SizeAsString.IsEmpty() && User.GetServerBytesReceived() != ExpectedSize)
			{
				PrintResultInfo.ErrorMessages.Add(FText::Format(LOCTEXT("P4Client_PrintToFileIncomplete", "Received {0} of {1} bytes of '{2}'"),
					User.GetServerBytesReceived(), ExpectedSize, FText::FromString(OutRecordSet[0](TEXT("depotFile")))));
				bSuccess = false;
			}
		}
	}

#if PLATFORM_MAC || PLATFORM_LINUX
	if (bSuccess && IsExecutableFileType(OutRecordSet[0](TEXT("type"))) && !SetExecutable(TempFilePath))
	{
		PrintResultInfo.ErrorMessages.Add(FText::Format(LOCTEXT("P4Client_PrintToFileExecutableFailed", "Failed to make '{0}' executable"), FText::FromString(TempFilePath)));
		bSuccess = false;
	}
#endif

	if (bSuccess && HasBlockingErrors(PrintResultInfo))
	{
		bSuccess = false;
	}

	if (bSuccess)
	{
		bSuccess = ReplaceFile(InLocalFilePath, TempFilePath, PrintResultInfo);
	}

	if (!bSuccess)
	{
		IFileManager::Get().Delete(*TempFilePath, false, false, true);
	}

	return bSuccess;
}

bool FPerforceConnection::ReplaceFile(const FString& InFilePath, const FString& InNewFilePath, FSourceControlResultInfo& OutResultInfo)
{
	IFileManager& FileManager = IFileManager::Get();

	// IFileManager::Move's own retries take seconds and log errors, which callers that disabled error logging don't want.
	// A short quiet retry still covers a file briefly held open by a virus scanner or indexer.
	auto MoveQuietly = [&FileManager](const FString& InTo, const FString& InFrom)
	{
		const bool bReplace = false;
		const bool bEvenIfReadOnly = false;
		const bool bAttributes = false;
		const bool bDoNotRetryOrError = true;
		static constexpr float RetryDelaysSeconds[] = { 0.0f, 0.01f, 0.03f, 0.06f, 0.15f };
		for (float RetryDelaySeconds : RetryDelaysSeconds)
		{
			FPlatformProcess::Sleep(RetryDelaySeconds);
			if (FileManager.Move(*InTo, *InFrom, bReplace, bEvenIfReadOnly, bAttributes, bDoNotRetryOrError))
			{
				return true;
			}
		}
		return false;
	};

	// IFileManager::Move deletes the existing file before moving, which loses it if the move then fails, and can't delete a read-only file.
	// The existing file is renamed aside instead, which works on a read-only file too, so that it can be put back as it was.
	FString AsideFilePath;
	if (FileManager.FileExists(*InFilePath))
	{
		AsideFilePath = FPaths::CreateTempFilename(*FPaths::GetPath(InFilePath), *FPaths::GetBaseFilename(InFilePath).Left(8));
		if (!MoveQuietly(AsideFilePath, InFilePath))
		{
			OutResultInfo.ErrorMessages.Add(FText::Format(LOCTEXT("P4Client_ReplaceFileAsideFailed", "Failed to replace '{0}', it could not be renamed"), FText::FromString(InFilePath)));
			return false;
		}
	}

	if (!MoveQuietly(InFilePath, InNewFilePath))
	{
		OutResultInfo.ErrorMessages.Add(FText::Format(LOCTEXT("P4Client_ReplaceFileMoveFailed", "Failed to move '{0}' to '{1}'"), FText::FromString(InNewFilePath), FText::FromString(InFilePath)));
		if (!AsideFilePath.IsEmpty() && !MoveQuietly(InFilePath, AsideFilePath))
		{
			OutResultInfo.ErrorMessages.Add(FText::Format(LOCTEXT("P4Client_ReplaceFileRestoreFailed", "The previous '{0}' was left at '{1}'"), FText::FromString(InFilePath), FText::FromString(AsideFilePath)));
		}
		return false;
	}

	if (!AsideFilePath.IsEmpty())
	{
		const bool bRequireExists = false;
		const bool bEvenReadOnly = true;
		const bool bQuiet = true;
		FileManager.Delete(*AsideFilePath, bRequireExists, bEvenReadOnly, bQuiet);
	}
	return true;
}

const FString& FPerforceConnection::GetClientLineEnd(FSourceControlResultInfo& OutResultInfo, FOnIsCancelled InIsCancelled, bool& OutConnectionDropped)
{
	if (!ClientLineEnd.IsSet())
	{
		TArray<FString> Parameters;
		Parameters.Add(TEXT("-o"));

		FP4RecordSet Records;
		FSourceControlResultInfo ResultInfo;
		const bool bGotSpec = RunCommand(TEXT("client"), Parameters, Records, nullptr, ResultInfo, InIsCancelled, OutConnectionDropped, ERunCommandFlags::DisableCommandLogging);
		if (!bGotSpec || OutConnectionDropped || Records[0](TEXT("LineEnd")).IsEmpty())
		{
			if (OutConnectionDropped)
			{
				OutResultInfo.Append(ResultInfo);
			}

			// Not kept, so that a failure such as an expired ticket doesn't decide the line endings of later prints
			static const FString DefaultLineEnd = TEXT("local");
			return DefaultLineEnd;
		}

		ClientLineEnd = Records[0](TEXT("LineEnd"));
	}

	return ClientLineEnd.GetValue();
}

bool FPerforceConnection::RunCommandWithClientUser(	const FString& InCommand, const TArray<FString>& InParameters, FP4ClientUser& InUser,
													FOnIsCancelled InIsCancelled, bool& OutConnectionDropped, ERunCommandFlags RunFlags)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_TEXT(*FString::Printf(TEXT("FPerforceConnection::RunCommand_%s"), *InCommand));

	if (!bEstablishedConnection || bDebugBreakConnection)
	{
		return false;
	}

	const bool bLogCommandDetails = !EnumHasAllFlags(RunFlags, ERunCommandFlags::DisableCommandLogging);

	FString FullCommand = InCommand;

	// Prepare arguments
	int32 ArgC = InParameters.Num();
	UTF8CHAR** ArgV = new UTF8CHAR*[ArgC];
	for (int32 Index = 0; Index < ArgC; Index++)
	{
		if(bIsUnicode)
		{
			FTCHARToUTF8 UTF8String(*InParameters[Index]);
			ArgV[Index] = new UTF8CHAR[UTF8String.Length() + 1];
			FMemory::Memcpy(ArgV[Index], UTF8String.Get(), UTF8String.Length() + 1);
		}
		else
		{
			ArgV[Index] = new UTF8CHAR[InParameters[Index].Len() + 1];
			FMemory::Memcpy(ArgV[Index], TCHAR_TO_ANSI(*InParameters[Index]), InParameters[Index].Len() + 1);
		}
		
		if (bLogCommandDetails)
		{
			FullCommand += TEXT(" ");
			FullCommand += InParameters[Index];
		}
	}

	if (bLogCommandDetails)
	{
		UE_LOGF( LogSourceControl, Log, "Attempting 'p4 %ls'", *FullCommand );
	}

	double SCCStartTime = FPlatformTime::Seconds();

	P4Client.SetArgv(ArgC, (char**)ArgV);

	FP4KeepAlive KeepAlive(InIsCancelled);
	P4Client.SetBreak(&KeepAlive);

	InUser.Records.Reset();

	InUser.RecordWarningsIn(WarningPolicy.RecordedWarnings);

	if (EnumHasAllFlags(RunFlags, ERunCommandFlags::Quiet))
	{
		InUser.SetQuiet();
	}

	RunClientCommand(FROM_TCHAR(*InCommand, bIsUnicode), &InUser);
	if ( P4Client.Dropped() )
	{
		OutConnectionDropped = true;
	}

	P4Client.SetBreak(nullptr);

	// Free arguments
	for (int32 Index = 0; Index < ArgC; Index++)
	{
		delete [] ArgV[Index];
	}
	delete [] ArgV;

	// Only report connection related errors to avoid clearing of connection related error messages
	if (InCommand != TEXT("info"))
	{
		if (WarningPolicy.RecordedWarnings == nullptr || WarningPolicy.RecordedWarnings->IsEmpty())
		{
			SCCProvider.SetLastErrors(InUser.ResultInfo.ErrorMessages);
		}
		else
		{
			// Warnings the command tolerates are not errors of the connection
			SCCProvider.SetLastErrors(UE::PerforceSourceControl::GetBlockingErrors(InUser.ResultInfo, *WarningPolicy.RecordedWarnings, WarningPolicy.bTreatWarningsAsErrors));
		}
	}

	if (bLogCommandDetails)
	{
		const double ExecutionTime = FPlatformTime::Seconds() - SCCStartTime;
		if (ExecutionTime >= 0.1)
		{
			UE_LOGF(LogSourceControl, Log, "P4 execution time: %0.4f seconds. Command: %ls", ExecutionTime, *FullCommand);
		}
		else
		{
			UE_LOGF(LogSourceControl, VeryVerbose, "P4 execution time: %0.4f seconds. Command: %ls", ExecutionTime, *FullCommand);
		}
	}

	return InUser.Records.Num() > 0;
}

void FPerforceConnection::RunClientCommand(const char* InCommand, ClientUser* InUser)
{
	P4Client.Run(InCommand, InUser);

	if (!P4Client.Dropped())
	{
		LatestCommunicateTime = FPlatformTime::Seconds();
		++CommandCount;
	}
}

int32 FPerforceConnection::CreatePendingChangelist(const FText &Description, const TArray<FString>& Files, FOnIsCancelled InIsCancelled, FSourceControlResultInfo& OutResultInfo)
{
	TArray<FString> Params;
	FP4RecordSet Records;
	EP4ClientUserFlags Flags = bIsUnicode ? EP4ClientUserFlags::UnicodeServer : EP4ClientUserFlags::None;

	FP4KeepAlive KeepAlive(InIsCancelled);
	P4Client.SetBreak(&KeepAlive);

	FP4CreateChangelistClientUser User(Records, Flags, OutResultInfo, Description, Files, P4Client);
	User.RecordWarningsIn(WarningPolicy.RecordedWarnings);
	RunClientCommand("change", &User);

	P4Client.SetBreak(nullptr);

	return User.ChangelistNumber;
}

int32 FPerforceConnection::EditPendingChangelist(const FText& NewDescription, int32 ChangelistNumber, FOnIsCancelled InIsCancelled, FSourceControlResultInfo& OutResultInfo)
{
	FP4RecordSet PreviousRecords;

	// Get changelist current specification
	{
		TArray<FString> Params;
		bool bConnectionDropped = false;
		const ERunCommandFlags RunFlags = ERunCommandFlags::DisableCommandLogging;

		Params.Add(TEXT("-o"));
		// TODO : make this work also for default changelist, but should really be a Create
		Params.Add(FString::Printf(TEXT("%d"), ChangelistNumber));

		if (!RunCommand(TEXT("change"), Params, PreviousRecords, nullptr, OutResultInfo, InIsCancelled, bConnectionDropped, RunFlags))
		{
			return 0;
		}
	}

	// Update description with the new description
	{
		TArray<FString> Params;
		FP4RecordSet Records;
		EP4ClientUserFlags Flags = bIsUnicode ? EP4ClientUserFlags::UnicodeServer : EP4ClientUserFlags::None;

		const char* ArgV[] = { "-i" };
		P4Client.SetArgv(1, const_cast<char* const*>(ArgV));

		FP4KeepAlive KeepAlive(InIsCancelled);
		P4Client.SetBreak(&KeepAlive);

		FP4EditChangelistClientUser User(Records, Flags, OutResultInfo, NewDescription, ChangelistNumber, PreviousRecords, P4Client);
		User.RecordWarningsIn(WarningPolicy.RecordedWarnings);
		RunClientCommand("change", &User);

		P4Client.SetBreak(nullptr);

		return (!HasBlockingErrors(OutResultInfo) ? User.ChangelistNumber : 0);
	}
}

bool FPerforceConnection::CreateWorkspace(FStringView WorkspaceSpec, FOnIsCancelled InIsCancelled, FSourceControlResultInfo& OutResultInfo)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPerforceConnection::CreateWorkspace);

	TArray<FString> Params;
	FP4RecordSet Records;

	EP4ClientUserFlags Flags = bIsUnicode ? EP4ClientUserFlags::UnicodeServer : EP4ClientUserFlags::None;

	const char* ArgV[] = { "-i" };
	P4Client.SetArgv(1, const_cast<char* const*>(ArgV));

	FP4KeepAlive KeepAlive(InIsCancelled);
	P4Client.SetBreak(&KeepAlive);

	FP4CommandWithStdInputClientUser User(WorkspaceSpec, Records, Flags, OutResultInfo, P4Client);
	User.RecordWarningsIn(WarningPolicy.RecordedWarnings);
	User.SetQuiet();	// p4 client does not return tagged output, so any output messages will be
						// printed to stdout. Setting this will prevent that.

	RunClientCommand("client", &User);

	P4Client.SetBreak(nullptr);

	return !HasBlockingErrors(OutResultInfo);
}

void FPerforceConnection::EstablishConnection(const FPerforceConnectionInfo& InConnectionInfo, FSourceControlResultInfo* OutResultInfo)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPerforceConnection::EstablishConnection);

	ConnectionInfo = InConnectionInfo;

	// Verify Input. ServerName and UserName are required
	if ( InConnectionInfo.Port.IsEmpty() || InConnectionInfo.UserName.IsEmpty() )
	{
		return;
	}

	//Connection assumed successful
	bEstablishedConnection = true;

	UE_LOGF(LogSourceControl, Verbose, "Attempting P4 connection: %ls/%ls", *InConnectionInfo.Port, *InConnectionInfo.UserName);

	P4Client.SetProg("UE");
	P4Client.SetProtocol("tag", "");
	P4Client.SetProtocol("enableStreams", "");

	//Set configuration based params
	P4Client.SetPort(TCHAR_TO_ANSI(*InConnectionInfo.Port));

	Error P4Error;
	if(InConnectionInfo.HostOverride.Len() > 0)
	{
		UE_LOGF(LogSourceControl, Verbose, " ... overriding host");
		P4Client.SetHost(TCHAR_TO_ANSI(*InConnectionInfo.HostOverride));
	}

	UE_LOGF(LogSourceControl, Verbose, " ... connecting");

	//execute the connection to perforce using the above settings
	P4Client.Init(&P4Error);

	//ensure the connection is valid
	UE_LOGF(LogSourceControl, Verbose, " ... validating connection");
	const bool bConnectionFailed = IsP4Failure(P4Error, bTreatConnectionWarningsAsErrors);
	if (!bConnectionFailed && P4Error.IsWarning())
	{
		StrBuf WarningMessage;
		P4Error.Fmt(&WarningMessage);
		const FString Warning = FString::Printf(TEXT("P4WARNING: Connected to server with a warning: %s"), UTF8_TO_TCHAR(WarningMessage.Text()));

		if (OutResultInfo != nullptr)
		{
			OutResultInfo->WarningMessages.Add(FText::FromString(Warning));
		}
		else
		{
			UE_LOGF(LogSourceControl, Display, "%ls", *Warning);
		}
	}

	if (bConnectionFailed)
	{
		bEstablishedConnection = false;
		StrBuf ErrorMessage;
		P4Error.Fmt(&ErrorMessage);

		if (OutResultInfo != nullptr)
		{
			OutResultInfo->ErrorMessages.Add(FText::FromString(TEXT("P4ERROR: Invalid connection to server.")));
			OutResultInfo->ErrorMessages.Add(FText::FromString(ANSI_TO_TCHAR(ErrorMessage.Text())));
		}
		else
		{
			UE_LOGF(LogSourceControl, Error, "P4ERROR: Invalid connection to server.");
			UE_LOGF(LogSourceControl, Error, "%s", ErrorMessage.Text());
		}
	}
	else
	{
		TArray<FString> Params;
		FSourceControlResultInfo DummyResultInfo;
		FP4RecordSet Records;
		bool bConnectionDropped = false;
		const ERunCommandFlags RunFlags = ERunCommandFlags::DisableCommandLogging;

		UE_LOGF(LogSourceControl, Verbose, " ... checking unicode status");

		if (RunCommand(TEXT("info"), Params, Records, nullptr, DummyResultInfo, FOnIsCancelled(), bConnectionDropped, RunFlags))
		{
			// Get character encoding
			bIsUnicode = Records[0].Find(TEXT("unicode")) != nullptr;
			if(bIsUnicode)
			{
				P4Client.SetTrans(CharSetApi::UTF_8);
				UE_LOGF(LogSourceControl, Verbose, " server is unicode");
			}

			// Now we know our unicode status we can gather the client root
			P4Client.SetUser(FROM_TCHAR(*InConnectionInfo.UserName, bIsUnicode));

			if (InConnectionInfo.Ticket.Len() > 0)
			{
				P4Client.SetPassword(FROM_TCHAR(*InConnectionInfo.Ticket, bIsUnicode));
			}
			else if (InConnectionInfo.Password.Len() > 0)
			{
				Login(InConnectionInfo);
			}


			if (InConnectionInfo.Workspace.Len())
			{
				P4Client.SetClient(FROM_TCHAR(*InConnectionInfo.Workspace, bIsUnicode));
			}

			P4Client.SetCwd(FROM_TCHAR(*FPaths::RootDir(), bIsUnicode));

			// Gather the client root
			UE_LOGF(LogSourceControl, Verbose, " ... getting info");
			bConnectionDropped = false;
			if (RunCommand(TEXT("info"), Params, Records, nullptr, DummyResultInfo, FOnIsCancelled(), bConnectionDropped, RunFlags))
			{
				UE_LOGF(LogSourceControl, Verbose, " ... getting clientroot");
				SetClientRoot(Records[0](TEXT("clientRoot")));
			}
		}
	}
}

void FPerforceConnection::SetClientRoot(const FString& InClientRoot)
{
	ClientRoot = InClientRoot;

	// Make sure that workspace roots end with a seperator or are null
	if (ClientRoot != TEXT("null"))
	{
		FPaths::NormalizeFilename(ClientRoot);		// Don't use NormalizeDirectoryName, we want to preserve trailing slashes
		FPaths::RemoveDuplicateSlashes(ClientRoot); // Perforce client specs support duplicate slashes

		if (!ClientRoot.EndsWith(TEXT("/")))
		{
			ClientRoot.Append(TEXT("/"));
		}
	}
}

bool FPerforceConnection::Revalidate()
{
	if (!IsValidConnection())
	{
		return false;
	}

	// 'info' is what the connection already uses to find the client root, so it is cheap for the server and the answer is needed anyway
	TArray<FString> Params;
	FSourceControlResultInfo DummyResultInfo;
	FP4RecordSet Records;
	bool bConnectionDropped = false;
	if (!RunCommand(TEXT("info"), Params, Records, nullptr, DummyResultInfo, FOnIsCancelled(), bConnectionDropped, ERunCommandFlags::DisableCommandLogging) || bConnectionDropped)
	{
		return false;
	}

	// The workspace root may have been changed on the server since the connection was formed
	SetClientRoot(Records[0](TEXT("clientRoot")));
	return true;
}

FString FPerforceConnection::GetUser()
{
	if (bEstablishedConnection)
	{
		return TO_TCHAR(P4Client.GetUser().Text(), bIsUnicode);
	}
	else
	{
		return FString();
	}
}

FScopedPerforceConnection::FScopedPerforceConnection( FPerforceSourceControlCommand& InCommand )
	: Connection(nullptr)
	, Provider(&InCommand.Worker->GetSCCProvider())
	, Concurrency(InCommand.Concurrency)
{
	FSourceControlResultInfo* ResultInfo = InCommand.Operation->ShouldLogErrors() ? nullptr : &InCommand.ResultInfo;

	Initialize(InCommand.ConnectionInfo, InCommand.Worker->GetSCCProvider(), ResultInfo);
	if (IsValid())
	{
		InCommand.MarkConnectionAsSuccessful();

		FPerforceConnection::FWarningPolicy WarningPolicy;
		WarningPolicy.RecordedWarnings = InCommand.bTreatWarningsAsErrors ? nullptr : &InCommand.RecordedWarnings;
		WarningPolicy.bTreatWarningsAsErrors = InCommand.bTreatWarningsAsErrors;
		PreviousWarningPolicy = Connection->SetWarningPolicy(WarningPolicy);
	}
}

FScopedPerforceConnection::FScopedPerforceConnection(EConcurrency::Type InConcurrency, FPerforceSourceControlProvider& SCCProvider)
	: Connection(nullptr)
	, Provider(&SCCProvider)
	, Concurrency(InConcurrency)
{
	Initialize(SCCProvider.AccessSettings().GetConnectionInfo(), SCCProvider, nullptr);
}

void FScopedPerforceConnection::Initialize( const FPerforceConnectionInfo& InConnectionInfo, FPerforceSourceControlProvider& SCCProvider, FSourceControlResultInfo* OutResultInfo)
{
	if(Concurrency == EConcurrency::Synchronous)
	{
		// Synchronous commands reuse the same persistent connection to reduce
		// the number of expensive connection attempts.
		if (SCCProvider.EstablishPersistentConnection(OutResultInfo) )
		{
			Connection = SCCProvider.GetPersistentConnection();
			PersistentConnectionId = Connection->GetId();
		}
	}
	else
	{
		// Async commands cannot use the persistent connection because it is not threadsafe. They take
		// an idle connection from the pool of connections used by earlier async commands, or form a new one.
		// The connection is not returned to the pool if the pool is cleared while the command runs.
		PoolGeneration = SCCProvider.GetPoolGeneration();
		while (TUniquePtr<FPerforceConnection> PooledConnection = SCCProvider.AcquirePooledConnection(InConnectionInfo))
		{
			// The server may have closed a connection that sat idle without us finding out, so a connection that
			// has been quiet for a while is checked first and discarded if it is no longer serviceable.
			const double LastCommunication = PooledConnection->GetLatestCommuncationTime();
			const bool bRecentlyUsed = LastCommunication > 0.0
				&& (FPlatformTime::Seconds() - LastCommunication) <= CVarPooledConnectionRevalidateAfterSeconds.GetValueOnAnyThread();
			if (bRecentlyUsed || PooledConnection->Revalidate())
			{
				Connection = PooledConnection.Release();
				return;
			}

			PooledConnection->Disconnect();
		}

		FPerforceConnection* NewConnection = new FPerforceConnection(InConnectionInfo, SCCProvider, OutResultInfo);
		if ( NewConnection->IsValidConnection() )
		{
			Connection = NewConnection;
		}
		else
		{
			delete NewConnection;
		}
	}
}

FScopedPerforceConnection::~FScopedPerforceConnection()
{
	if(Connection != nullptr)
	{
		// A nested scope can replace the persistent connection when it finds it dropped, which frees the one this scope holds. The id is
		// compared rather than the address, as the replacement can be allocated at the same address.
		const FPerforceConnection* PersistentConnection = Concurrency == EConcurrency::Synchronous ? Provider->GetPersistentConnection() : nullptr;
		const bool bConnectionStillExists = Concurrency == EConcurrency::Asynchronous
			|| (PersistentConnection != nullptr && PersistentConnection->GetId() == PersistentConnectionId);
		if (PreviousWarningPolicy.IsSet() && bConnectionStillExists)
		{
			Connection->SetWarningPolicy(PreviousWarningPolicy.GetValue());
		}

		if(Concurrency == EConcurrency::Asynchronous)
		{
			// Keep the connection for the next command unless it can't be reused
			Provider->ReleasePooledConnection(TUniquePtr<FPerforceConnection>(Connection), PoolGeneration);
		}
		
		Connection = nullptr;
	}
}

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPerforceWarningSeverityTest, "System.SourceControl.Perforce.TreatWarningsAsErrors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPerforceWarningSeverityTest::RunTest(const FString& Parameters)
{
	using namespace UE::PerforceSourceControl;

	TestTrue(TEXT("TreatWarningsAsErrors defaults to true"), FCString::ToBool(*CVarTreatWarningsAsErrors->GetDefaultValue()));

	// The flag is passed to each FP4ClientUser and function, so the test never changes the cvar that running commands read
	enum class ERoute { Message, HandleError };

	struct FCase
	{
		ErrorSeverity Severity;
		ERoute Route;
		bool bTreatWarningsAsErrors;
		bool bExpectStoredAsError;
		bool bExpectBlocking;
	};

	const FCase Cases[] =
	{
		{ ErrorSeverity::E_INFO,   ERoute::Message,     true,  false, false },
		{ ErrorSeverity::E_INFO,   ERoute::Message,     false, false, false },
		{ ErrorSeverity::E_WARN,   ERoute::Message,     true,  true,  true  },
		{ ErrorSeverity::E_WARN,   ERoute::Message,     false, true,  false },
		{ ErrorSeverity::E_FAILED, ERoute::Message,     true,  true,  true  },
		{ ErrorSeverity::E_FAILED, ERoute::Message,     false, true,  true  },
		{ ErrorSeverity::E_FATAL,  ERoute::Message,     true,  true,  true  },
		{ ErrorSeverity::E_FATAL,  ERoute::Message,     false, true,  true  },
		// The default ::HandleError has always stored everything as an error, which is kept
		{ ErrorSeverity::E_INFO,   ERoute::HandleError, true,  true,  true  },
		{ ErrorSeverity::E_INFO,   ERoute::HandleError, false, true,  true  },
		{ ErrorSeverity::E_WARN,   ERoute::HandleError, true,  true,  true  },
		{ ErrorSeverity::E_WARN,   ERoute::HandleError, false, true,  false },
		{ ErrorSeverity::E_FAILED, ERoute::HandleError, true,  true,  true  },
		{ ErrorSeverity::E_FAILED, ERoute::HandleError, false, true,  true  },
	};

	for (const FCase& Case : Cases)
	{
		const FString What = FString::Printf(TEXT("Severity %d through %s with TreatWarningsAsErrors %s"), static_cast<int32>(Case.Severity),
			Case.Route == ERoute::Message ? TEXT("Message") : TEXT("HandleError"), Case.bTreatWarningsAsErrors ? TEXT("true") : TEXT("false"));

		Error P4Message;
		P4Message.Set(Case.Severity, "Test message");

		FSourceControlResultInfo ResultInfo;
		FP4RecordSet Records;
		FP4ClientUser User(Records, EP4ClientUserFlags::None, ResultInfo);
		FTextIdentitySet RecordedWarnings;
		User.RecordWarningsIn(Case.bTreatWarningsAsErrors ? nullptr : &RecordedWarnings);
		if (Case.Route == ERoute::Message)
		{
			User.Message(&P4Message);
		}
		else
		{
			User.HandleError(&P4Message);
		}

		// The command sees the message where it always has, whatever the cvar
		TestEqual(FString::Printf(TEXT("%s is stored as an error"), *What), ResultInfo.ErrorMessages.Num(), Case.bExpectStoredAsError ? 1 : 0);
		TestEqual(FString::Printf(TEXT("%s is stored as info"), *What), ResultInfo.InfoMessages.Num(), Case.bExpectStoredAsError ? 0 : 1);
		TestEqual(FString::Printf(TEXT("%s blocks the command"), *What), HasBlockingErrors(ResultInfo, RecordedWarnings, Case.bTreatWarningsAsErrors), Case.bExpectBlocking);

		// The result that leaves the command
		const bool bExpectWarning = Case.bExpectStoredAsError && !Case.bExpectBlocking;
		TestEqual(FString::Printf(TEXT("%s is recorded as a tolerated warning"), *What), RecordedWarnings.Num(), bExpectWarning ? 1 : 0);
		ApplyWarningPolicy(ResultInfo, RecordedWarnings, Case.bTreatWarningsAsErrors);
		TestEqual(FString::Printf(TEXT("%s is reported as an error"), *What), ResultInfo.ErrorMessages.Num(), Case.bExpectBlocking ? 1 : 0);
		TestEqual(FString::Printf(TEXT("%s is reported as a warning"), *What), ResultInfo.WarningMessages.Num(), bExpectWarning ? 1 : 0);

		// The check that connecting and disconnecting use. Their own branches need a server, so they are not run here.
		if (Case.Route == ERoute::Message && Case.Severity != ErrorSeverity::E_INFO)
		{
			TestEqual(FString::Printf(TEXT("%s is a failure for IsP4Failure"), *What), IsP4Failure(P4Message, Case.bTreatWarningsAsErrors), Case.bExpectBlocking);
		}
	}

	auto CaptureWarning = [](FSourceControlResultInfo& OutResultInfo, FTextIdentitySet& OutRecordedWarnings, const char* Text)
		{
			Error P4Warning;
			P4Warning.Set(ErrorSeverity::E_WARN, Text);
			FP4RecordSet Records;
			FP4ClientUser User(Records, EP4ClientUserFlags::None, OutResultInfo);
			User.RecordWarningsIn(&OutRecordedWarnings);
			User.Message(&P4Warning);
		};

	{
		// A warning the command handled, as RemoveRedundantErrors does, is not reported again
		FSourceControlResultInfo ResultInfo;
		FTextIdentitySet RecordedWarnings;
		CaptureWarning(ResultInfo, RecordedWarnings, "//depot/File.uasset - file(s) up-to-date.");
		ResultInfo.InfoMessages.Add(ResultInfo.ErrorMessages[0]);
		ResultInfo.ErrorMessages.Reset();

		ApplyWarningPolicy(ResultInfo, RecordedWarnings, false);
		TestEqual(TEXT("A handled warning is not reported as a warning"), ResultInfo.WarningMessages.Num(), 0);
		TestEqual(TEXT("A handled warning stays where the command put it"), ResultInfo.InfoMessages.Num(), 1);
	}

	{
		// A real error still blocks alongside a tolerated warning, and only the warning moves
		FSourceControlResultInfo ResultInfo;
		FTextIdentitySet RecordedWarnings;
		CaptureWarning(ResultInfo, RecordedWarnings, "Some warning.");
		ResultInfo.ErrorMessages.Add(FText::FromString(TEXT("Some error.\n")));

		TestTrue(TEXT("A real error blocks alongside a tolerated warning"), HasBlockingErrors(ResultInfo, RecordedWarnings, false));
		const TArray<FText> BlockingErrors = GetBlockingErrors(ResultInfo, RecordedWarnings, false);
		if (TestEqual(TEXT("Only the real error is blocking"), BlockingErrors.Num(), 1))
		{
			TestEqual(TEXT("The blocking error is the real error"), BlockingErrors[0].ToString(), FString(TEXT("Some error.\n")));
		}
		ApplyWarningPolicy(ResultInfo, RecordedWarnings, false);
		TestEqual(TEXT("The real error is still an error"), ResultInfo.ErrorMessages.Num(), 1);
		TestEqual(TEXT("The tolerated warning is a warning"), ResultInfo.WarningMessages.Num(), 1);
	}

	{
		// An error with the same text as a tolerated warning is a different message, and still blocks
		FSourceControlResultInfo ResultInfo;
		FTextIdentitySet RecordedWarnings;
		CaptureWarning(ResultInfo, RecordedWarnings, "Same text.");
		ResultInfo.ErrorMessages.Add(FText::FromString(ResultInfo.ErrorMessages[0].ToString()));

		TestTrue(TEXT("An error with a warning's text still blocks"), HasBlockingErrors(ResultInfo, RecordedWarnings, false));
		ApplyWarningPolicy(ResultInfo, RecordedWarnings, false);
		TestEqual(TEXT("Only the recorded warning moves"), ResultInfo.WarningMessages.Num(), 1);
		TestEqual(TEXT("The error with the same text stays an error"), ResultInfo.ErrorMessages.Num(), 1);
	}

	{
		// Warnings already in the result, such as one from connecting, are kept
		FSourceControlResultInfo ResultInfo;
		ResultInfo.WarningMessages.Add(FText::FromString(TEXT("Connection warning.\n")));
		FTextIdentitySet RecordedWarnings;
		CaptureWarning(ResultInfo, RecordedWarnings, "Command warning.");

		ApplyWarningPolicy(ResultInfo, RecordedWarnings, false);
		TestEqual(TEXT("Existing warnings are kept alongside moved ones"), ResultInfo.WarningMessages.Num(), 2);
	}

	{
		// A misleading message keeps the server's text until it is rewritten, so it is still recognized as a warning
		FSourceControlResultInfo ResultInfo;
		FTextIdentitySet RecordedWarnings;
		CaptureWarning(ResultInfo, RecordedWarnings, "//nodepot/File.uasset - must refer to client 'Workspace'.");
		const FMessageRewrite Rewrite{ ResultInfo.ErrorMessages[0], TEXT(" - must refer to client"), TEXT(" - no such depot!") };

		// Another message with the same text that the command did not match is left alone
		const FText Unmatched = FText::FromString(ResultInfo.ErrorMessages[0].ToString());
		ResultInfo.InfoMessages.Add(Unmatched);

		ApplyWarningPolicy(ResultInfo, RecordedWarnings, false);
		ApplyMessageRewrites(ResultInfo, MakeArrayView(&Rewrite, 1));
		if (TestEqual(TEXT("A rewritten warning is still a warning"), ResultInfo.WarningMessages.Num(), 1))
		{
			TestEqual(TEXT("The warning is rewritten"), ResultInfo.WarningMessages[0].ToString(), FString(TEXT("//nodepot/File.uasset - no such depot!\n")));
		}
		if (TestEqual(TEXT("The unmatched message is kept"), ResultInfo.InfoMessages.Num(), 1))
		{
			TestEqual(TEXT("The unmatched message is not rewritten"), ResultInfo.InfoMessages[0].ToString(), Unmatched.ToString());
		}
	}

	{
		// A step of connecting keeps tolerated warnings apart from its errors, so they can be reported once the outcome is known
		FSourceControlResultInfo ResultInfo;
		FTextIdentitySet RecordedWarnings;
		CaptureWarning(ResultInfo, RecordedWarnings, "Connection warning.");
		ResultInfo.ErrorMessages.Add(FText::FromString(TEXT("Connection error.\n")));

		TArray<FText> Errors;
		TArray<FText> ToleratedWarnings;
		TakeConnectionCheckMessages(ResultInfo, RecordedWarnings, false, Errors, ToleratedWarnings);
		TestEqual(TEXT("A connection step keeps its real error"), Errors.Num(), 1);
		TestEqual(TEXT("A connection step sets its tolerated warning apart"), ToleratedWarnings.Num(), 1);

		Errors.Reset();
		ToleratedWarnings.Reset();
		TakeConnectionCheckMessages(ResultInfo, RecordedWarnings, true, Errors, ToleratedWarnings);
		TestEqual(TEXT("With TreatWarningsAsErrors a connection step keeps every message as an error"), Errors.Num(), 2);
		TestEqual(TEXT("With TreatWarningsAsErrors a connection step tolerates nothing"), ToleratedWarnings.Num(), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPerforcePrintToFileTest, "System.SourceControl.Perforce.PrintToFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPerforcePrintToFileTest::RunTest(const FString& Parameters)
{
	ISourceControlProvider& Provider = ISourceControlModule::Get().GetProvider();
	if (Provider.GetName() != FName(TEXT("Perforce")) || !Provider.IsAvailable())
	{
		AddInfo(TEXT("Skipped, the Perforce provider is not enabled and connected"));
		return true;
	}

	FScopedPerforceConnection ScopedConnection(EConcurrency::Synchronous, static_cast<FPerforceSourceControlProvider&>(Provider));
	if (!TestTrue(TEXT("Connected to Perforce"), ScopedConnection.IsValid()))
	{
		return false;
	}
	FPerforceConnection& Connection = ScopedConnection.GetConnection();

	const FString OutputDir = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("PerforcePrintToFile\u00C9mile"));
	IFileManager::Get().DeleteDirectory(*OutputDir, false, true);
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*OutputDir, false, true);
	};

#if PLATFORM_MAC || PLATFORM_LINUX
	auto GetExecuteBits = [](const FString& InFilePath) -> int32
	{
		struct stat FileInfo;
		return stat(TCHAR_TO_UTF8(*InFilePath), &FileInfo) == 0 ? int32(FileInfo.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) : -1;
	};
#endif

	// Each revision the workspace has is printed and compared with the file 'p4 sync' wrote, which gets the same
	// line endings, encoding and permissions as 'p4 print -o'
	struct FEngineFile
	{
		const TCHAR* Path;
		const TCHAR* ExpectedType;
	};
	const FEngineFile EngineFiles[] =
	{
		{ TEXT("Config/BaseEngine.ini"),										TEXT("text") },
		{ TEXT("Build/Android/Prebuilt/bsdsignal/build.bat"),					TEXT("text+x") },
		{ TEXT("Build/BatchFiles/Linux/Build.sh"),								TEXT("binary+Dx") },
		{ TEXT("Build/Android/Java/gradle/gradlew"),							TEXT("binary") },
		{ TEXT("Build/BatchFiles/Linux/dpkg-query.tps"),						TEXT("utf8") },
		{ TEXT("Build/Mac/RadioEffectUnit/English.lproj/Localizable.strings"),	TEXT("utf16") },
	};

	FString FileForReadOnlyCheck;

	for (int32 Index = 0; Index < UE_ARRAY_COUNT(EngineFiles); ++Index)
	{
		const TCHAR* EngineFile = EngineFiles[Index].Path;
		const FString WorkspaceFile = FPaths::ConvertRelativePathToFull(FPaths::EngineDir() / EngineFile);
		if (!IFileManager::Get().FileExists(*WorkspaceFile))
		{
			AddWarning(FString::Printf(TEXT("Skipped %s, which is not in the workspace"), EngineFile));
			continue;
		}

		// The workspace file is only what 'p4 sync' wrote if the workspace has a revision of it, it isn't opened,
		// and it wasn't edited without being opened ('p4 diff -se' returns a record for each such file)
		{
			FP4RecordSet StatRecords;
			FP4RecordSet DiffRecords;
			FSourceControlResultInfo StatResultInfo;
			bool bStatConnectionDropped = false;
			TArray<FString> StatParameters;
			StatParameters.Add(WorkspaceFile);
			Connection.RunCommand(TEXT("fstat"), StatParameters, StatRecords, StatResultInfo, FOnIsCancelled(), bStatConnectionDropped);

			TArray<FString> DiffParameters;
			DiffParameters.Add(TEXT("-se"));
			DiffParameters.Add(WorkspaceFile);
			FSourceControlResultInfo DiffResultInfo;
			Connection.RunCommand(TEXT("diff"), DiffParameters, DiffRecords, DiffResultInfo, FOnIsCancelled(), bStatConnectionDropped);

			// A diff that failed can't tell whether the file was edited, and returns no records either way
			const bool bDiffFailed = bStatConnectionDropped || !DiffResultInfo.ErrorMessages.IsEmpty();

			if (StatRecords.Num() != 1 || StatRecords[0](TEXT("haveRev")).IsEmpty() || !StatRecords[0](TEXT("action")).IsEmpty() || bDiffFailed || DiffRecords.Num() > 0)
			{
				AddInfo(FString::Printf(TEXT("Skipped %s, which is not a synced, unopened and unedited file of the connected workspace"), EngineFile));
				continue;
			}
		}

		const FString PrintedFile = OutputDir / FString::FromInt(Index) / FPaths::GetCleanFilename(EngineFile);
		FP4RecordSet Records;
		FSourceControlResultInfo ResultInfo;
		bool bConnectionDropped = false;
		if (!TestTrue(FString::Printf(TEXT("Printed %s"), EngineFile), Connection.PrintToFile(WorkspaceFile + TEXT("#have"), PrintedFile, Records, ResultInfo, FOnIsCancelled(), bConnectionDropped)))
		{
			for (const FText& ErrorMessage : ResultInfo.ErrorMessages)
			{
				AddError(ErrorMessage.ToString());
			}
			continue;
		}
		const FString& FileType = Records[0](TEXT("type"));
		if (FileType != EngineFiles[Index].ExpectedType)
		{
			AddWarning(FString::Printf(TEXT("%s is now %s, so %s files are no longer covered"), EngineFile, *FileType, EngineFiles[Index].ExpectedType));
		}
		if (FileForReadOnlyCheck.IsEmpty())
		{
			FileForReadOnlyCheck = WorkspaceFile;
		}

		TArray64<uint8> Expected;
		TArray64<uint8> Printed;
		FFileHelper::LoadFileToArray(Expected, *WorkspaceFile);
		FFileHelper::LoadFileToArray(Printed, *PrintedFile);
		TestTrue(FString::Printf(TEXT("%s matches the workspace file"), EngineFile), Printed == Expected);

#if PLATFORM_MAC || PLATFORM_LINUX
		TestEqual(FString::Printf(TEXT("%s has the execute bits of the workspace file"), EngineFile), GetExecuteBits(PrintedFile), GetExecuteBits(WorkspaceFile));
#endif
	}

	// Like 'p4 print -o', a print replaces a read-only file. This only tests something on Windows, where a read-only
	// file can't be deleted; Mac and Linux replace it either way.
	if (!FileForReadOnlyCheck.IsEmpty())
	{
		const FString ReadOnlyFile = OutputDir / TEXT("ReadOnly") / FPaths::GetCleanFilename(FileForReadOnlyCheck);
		FFileHelper::SaveStringToFile(TEXT("Old"), *ReadOnlyFile);
		IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
		PlatformFile.SetReadOnly(*ReadOnlyFile, true);
		ON_SCOPE_EXIT
		{
			// So that the output directory can be deleted if the print left the file read-only
			PlatformFile.SetReadOnly(*ReadOnlyFile, false);
		};

		FP4RecordSet Records;
		FSourceControlResultInfo ResultInfo;
		bool bConnectionDropped = false;
		const bool bPrinted = Connection.PrintToFile(FileForReadOnlyCheck + TEXT("#have"), ReadOnlyFile, Records, ResultInfo, FOnIsCancelled(), bConnectionDropped);
		if (!TestTrue(TEXT("Printing over a read-only file succeeds"), bPrinted))
		{
			for (const FText& ErrorMessage : ResultInfo.ErrorMessages)
			{
				AddError(ErrorMessage.ToString());
			}
		}

		TArray64<uint8> Expected;
		TArray64<uint8> Printed;
		FFileHelper::LoadFileToArray(Expected, *FileForReadOnlyCheck);
		FFileHelper::LoadFileToArray(Printed, *ReadOnlyFile);
		TestTrue(TEXT("The read-only file was replaced by the printed file"), Printed == Expected);
	}

	{
		const FString KeptDir = OutputDir / TEXT("Kept");
		const FString KeptFile = KeptDir / TEXT("Kept.txt");
		FFileHelper::SaveStringToFile(TEXT("Kept"), *KeptFile);

		FP4RecordSet Records;
		FSourceControlResultInfo ResultInfo;
		bool bConnectionDropped = false;
		const FString NoRevision = FPaths::ConvertRelativePathToFull(FPaths::EngineDir() / EngineFiles[0].Path) + TEXT("#0");
		TestFalse(TEXT("Printing a revision that does not exist fails"), Connection.PrintToFile(NoRevision, KeptFile, Records, ResultInfo, FOnIsCancelled(), bConnectionDropped));

		FString KeptContents;
		FFileHelper::LoadFileToString(KeptContents, *KeptFile);
		TestEqual(TEXT("A failed print leaves the existing file as it was"), KeptContents, FString(TEXT("Kept")));

		TArray<FString> FilesLeft;
		IFileManager::Get().FindFiles(FilesLeft, *(KeptDir / TEXT("*")), true, false);
		TestEqual(TEXT("A failed print leaves no temp file behind"), FilesLeft.Num(), 1);
	}

	if (!FileForReadOnlyCheck.IsEmpty())
	{
		const FString PrintedFile = OutputDir / TEXT("EarlierError") / FPaths::GetCleanFilename(FileForReadOnlyCheck);
		FP4RecordSet Records;
		FSourceControlResultInfo ResultInfo;
		ResultInfo.ErrorMessages.Add(FText::FromString(TEXT("An error from an earlier command")));
		bool bConnectionDropped = false;
		TestTrue(TEXT("A print is not failed by errors already in its result"), Connection.PrintToFile(FileForReadOnlyCheck + TEXT("#have"), PrintedFile, Records, ResultInfo, FOnIsCancelled(), bConnectionDropped));
		TestTrue(TEXT("A print after an earlier error writes the file"), IFileManager::Get().FileExists(*PrintedFile));
		TestEqual(TEXT("A print keeps the errors already in its result"), ResultInfo.ErrorMessages.Num(), 1);
	}

	// Last, as cancelling can drop the connection
	if (!FileForReadOnlyCheck.IsEmpty())
	{
		const FString CancelledDir = OutputDir / TEXT("Cancelled");
		const FString CancelledFile = CancelledDir / FPaths::GetCleanFilename(FileForReadOnlyCheck);
		FFileHelper::SaveStringToFile(TEXT("Kept"), *CancelledFile);

		FP4RecordSet Records;
		FSourceControlResultInfo ResultInfo;
		bool bConnectionDropped = false;
		const FOnIsCancelled IsCancelled = FOnIsCancelled::CreateLambda([]() { return true; });
		TestFalse(TEXT("A cancelled print fails"), Connection.PrintToFile(FileForReadOnlyCheck + TEXT("#have"), CancelledFile, Records, ResultInfo, IsCancelled, bConnectionDropped));

		FString KeptContents;
		FFileHelper::LoadFileToString(KeptContents, *CancelledFile);
		TestEqual(TEXT("A cancelled print leaves the existing file as it was"), KeptContents, FString(TEXT("Kept")));

		TArray<FString> FilesLeft;
		IFileManager::Get().FindFiles(FilesLeft, *(CancelledDir / TEXT("*")), true, false);
		TestEqual(TEXT("A cancelled print leaves no temp file behind"), FilesLeft.Num(), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPerforcePrintToFileClientUserTest, "System.SourceControl.Perforce.PrintToFileClientUser",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPerforcePrintToFileClientUserTest::RunTest(const FString& Parameters)
{
	auto Print = [](const TCHAR* InFileType, EP4LineEnd InLineEnd, std::initializer_list<FAnsiStringView> InChunks, int64* OutBytesReceived = nullptr)
	{
		TArray<uint8> Written;
		FMemoryWriter Writer(Written);
		FP4RecordSet Records;
		Records.AddDefaulted_GetRef().Add(TEXT("type"), InFileType);
		FSourceControlResultInfo ResultInfo;
		FP4PrintToFileClientUser User(Writer, InLineEnd, Records, EP4ClientUserFlags::None, ResultInfo);
		for (FAnsiStringView Chunk : InChunks)
		{
			User.OutputText(Chunk.GetData(), Chunk.Len());
		}
		User.WritePendingText();
		if (OutBytesReceived)
		{
			*OutBytesReceived = User.GetServerBytesReceived();
		}
		return Written;
	};
	auto TestBytes = [this](const TCHAR* InWhat, const TArray<uint8>& InActual, std::initializer_list<uint8> InExpected)
	{
		TestTrue(InWhat, InActual == TArray<uint8>(InExpected));
	};

	int64 BytesReceived = 0;
	TestBytes(TEXT("A utf16 character split across chunks is converted whole, with CRLF line endings"),
		Print(TEXT("utf16"), EP4LineEnd::CRLF, { "caf\xC3", "\xA9\nx\n" }, &BytesReceived),
		{ 0xFF, 0xFE, 'c', 0, 'a', 0, 'f', 0, 0xE9, 0, '\r', 0, '\n', 0, 'x', 0, '\r', 0, '\n', 0 });
	TestEqual(TEXT("The bytes received are the bytes the server sent, before conversion"), BytesReceived, int64(8));

	TestBytes(TEXT("A 4-byte utf16 character split after its first byte is converted whole"),
		Print(TEXT("utf16"), EP4LineEnd::LF, { "\xF0", "\x9F\x98\x80" }),
		{ 0xFF, 0xFE, 0x3D, 0xD8, 0x00, 0xDE });

	TestBytes(TEXT("A utf8 file gets a BOM"), Print(TEXT("utf8"), EP4LineEnd::LF, { "ab", "c" }), { 0xEF, 0xBB, 0xBF, 'a', 'b', 'c' });
	TestBytes(TEXT("A utf8 file shorter than a BOM gets a BOM"), Print(TEXT("utf8"), EP4LineEnd::LF, { "a" }), { 0xEF, 0xBB, 0xBF, 'a' });
	TestBytes(TEXT("A utf8 file that starts with a BOM split across chunks gets no second BOM"),
		Print(TEXT("utf8+x"), EP4LineEnd::CRLF, { "\xEF", "\xBB\xBF" "a\n" }), { 0xEF, 0xBB, 0xBF, 'a', '\r', '\n' });
	TestBytes(TEXT("An empty utf8 file stays empty"), Print(TEXT("utf8"), EP4LineEnd::LF, {}), {});
	TestBytes(TEXT("A text file gets mac line endings"), Print(TEXT("text"), EP4LineEnd::CR, { "a\nb\n" }), { 'a', '\r', 'b', '\r' });

	{
		const bool bWasSet = p4tunable.IsSet("filesys.utf8bom") != 0;
		const int32 OriginalLevel = p4tunable.GetLevel("filesys.utf8bom");
		ON_SCOPE_EXIT
		{
			if (bWasSet)
			{
				p4tunable.Set(TCHAR_TO_ANSI(*FString::Printf(TEXT("filesys.utf8bom=%d"), OriginalLevel)));
			}
			else
			{
				p4tunable.Unset("filesys.utf8bom");
			}
		};

		p4tunable.Set("filesys.utf8bom=0");
		TestBytes(TEXT("filesys.utf8bom=0 writes a utf8 file without a BOM"), Print(TEXT("utf8"), EP4LineEnd::LF, { "ab" }), { 'a', 'b' });

		p4tunable.Set("filesys.utf8bom=2");
		if (PLATFORM_WINDOWS)
		{
			TestBytes(TEXT("filesys.utf8bom=2 writes a BOM on Windows"), Print(TEXT("utf8"), EP4LineEnd::LF, { "ab" }), { 0xEF, 0xBB, 0xBF, 'a', 'b' });
		}
		else
		{
			TestBytes(TEXT("filesys.utf8bom=2 writes no BOM outside Windows"), Print(TEXT("utf8"), EP4LineEnd::LF, { "ab" }), { 'a', 'b' });
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPerforceDownloadFileTest, "System.SourceControl.Perforce.DownloadFile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPerforceDownloadFileTest::RunTest(const FString& Parameters)
{
	ISourceControlProvider& Provider = ISourceControlModule::Get().GetProvider();
	if (Provider.GetName() != FName(TEXT("Perforce")) || !Provider.IsAvailable())
	{
		AddInfo(TEXT("Skipped, the Perforce provider is not enabled and connected"));
		return true;
	}

	const FString TargetDir = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / TEXT("PerforceDownloadFile\u00C9mile"));
	IFileManager::Get().DeleteDirectory(*TargetDir, false, true);
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*TargetDir, false, true);
	};

	const FString SyncedFile = FPaths::ConvertRelativePathToFull(FPaths::EngineDir() / TEXT("Config/BaseEngine.ini"));
	{
		TSharedRef<FDownloadFile> Operation = ISourceControlOperation::Create<FDownloadFile>(TargetDir);
		TestEqual(TEXT("Downloading a file succeeds"), Provider.Execute(Operation, TArray<FString>{ SyncedFile }, EConcurrency::Synchronous), ECommandResult::Succeeded);
		TestTrue(TEXT("The downloaded file is in the target directory"), IFileManager::Get().FileSize(*(TargetDir / FPaths::GetCleanFilename(SyncedFile))) > 0);
	}

	const FString MissingFiles[] =
	{
		FPaths::ConvertRelativePathToFull(FPaths::EngineDir() / TEXT("Config/NotInTheDepotForDownloadFileTest.ini")),
		SyncedFile + TEXT("@1"),
	};
	const bool bIsRegex = false;
	AddExpectedError(TEXT("Failed to download '"), EAutomationExpectedErrorFlags::Contains, UE_ARRAY_COUNT(MissingFiles), bIsRegex);
	for (const FString& MissingFile : MissingFiles)
	{
		const FString TargetFile = TargetDir / FPaths::GetCleanFilename(MissingFile);
		FFileHelper::SaveStringToFile(TEXT("Old"), *TargetFile);

		TSharedRef<FDownloadFile> Operation = ISourceControlOperation::Create<FDownloadFile>(TargetDir);
		TestEqual(FString::Printf(TEXT("Downloading %s, which has no such revision, fails"), *MissingFile),
			Provider.Execute(Operation, TArray<FString>{ MissingFile }, EConcurrency::Synchronous), ECommandResult::Failed);

		FString Contents;
		FFileHelper::LoadFileToString(Contents, *TargetFile);
		TestEqual(FString::Printf(TEXT("A failed download of %s leaves the existing file as it was"), *MissingFile), Contents, FString(TEXT("Old")));
		IFileManager::Get().Delete(*TargetFile);
	}

	TArray<FString> FilesLeft;
	IFileManager::Get().FindFiles(FilesLeft, *(TargetDir / TEXT("*")), true, false);
	TestEqual(TEXT("Failed downloads leave no temp file behind"), FilesLeft.Num(), 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPerforceDeletedRevisionGatherTest, "System.SourceControl.Perforce.PrintDeletedRevision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPerforceDeletedRevisionGatherTest::RunTest(const FString& Parameters)
{
	using namespace UE::PerforceSourceControl;

	TestTrue(TEXT("delete is a delete action"), IsDeleteAction(TEXT("delete")));
	TestTrue(TEXT("move/delete is a delete action"), IsDeleteAction(TEXT("move/delete")));
	TestFalse(TEXT("add is not a delete action"), IsDeleteAction(TEXT("add")));
	TestFalse(TEXT("move/add is not a delete action"), IsDeleteAction(TEXT("move/add")));
	TestFalse(TEXT("edit is not a delete action"), IsDeleteAction(TEXT("edit")));
	TestFalse(TEXT("An empty action is not a delete action"), IsDeleteAction(FString()));

	// The record p4 print sends for a revision. A deleted revision reports the size of its last content but sends no data for it.
	const auto MakeRecord = [](const TCHAR* Action, const TCHAR* FileSize)
	{
		FP4Record Record;
		Record.Add(TEXT("depotFile"), TEXT("//depot/File.txt"));
		Record.Add(TEXT("action"), Action);
		Record.Add(TEXT("fileSize"), FileSize);
		return Record;
	};

	// FP4ClientUser reports an unfinished download whenever a record arrives while the previous file is still valid,
	// so a deleted revision must never leave the file valid.
	{
		FP4DepotFile File;
		File.Initialize(MakeRecord(TEXT("delete"), TEXT("880")));
		TestFalse(TEXT("A deleted revision does not start a gather"), File.IsValid());
	}

	{
		FP4DepotFile File;
		File.Initialize(MakeRecord(TEXT("move/delete"), TEXT("880")));
		TestFalse(TEXT("A moved revision does not start a gather"), File.IsValid());
	}

	{
		FP4DepotFile File;
		File.Initialize(MakeRecord(TEXT("edit"), TEXT("5")));
		if (TestTrue(TEXT("A revision with content starts a gather"), File.IsValid()))
		{
			TestFalse(TEXT("The gather is not complete before its data arrives"), File.IsFileComplete());
			TestTrue(TEXT("The data fits"), File.OnDataDownloaded("hello", 5));
			TestTrue(TEXT("The gather is complete once its data arrives"), File.IsFileComplete());

			const FSharedBuffer Data = File.Release();
			TestEqual(TEXT("The gathered data has the size of the revision"), Data.GetSize(), static_cast<uint64>(5));
			TestEqual(TEXT("The gathered data is intact"), FMemory::Memcmp(Data.GetData(), "hello", 5), 0);
		}
	}

	{
		// The caller reports an unfinished download before a new record, so a deleted revision must also drop it
		FP4DepotFile File;
		File.Initialize(MakeRecord(TEXT("edit"), TEXT("5")));
		TestTrue(TEXT("The first revision starts a gather"), File.IsValid());
		File.Initialize(MakeRecord(TEXT("delete"), TEXT("12")));
		TestFalse(TEXT("A deleted revision drops the unfinished gather before it"), File.IsValid());
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS

#undef LOCTEXT_NAMESPACE
