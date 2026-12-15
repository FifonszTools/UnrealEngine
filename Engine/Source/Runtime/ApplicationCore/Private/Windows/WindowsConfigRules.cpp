// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Windows/WindowsConfigRules.h"

#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/StringConv.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformMisc.h"
#include "Misc/Optional.h"
#include "Misc/StringBuilder.h"

// Also built with WITH_TESTS, so the automation tests can run in Windows builds without config rules, such as the editor.
#if WITH_WINDOWS_CONFIGRULES || WITH_TESTS
namespace UE::WindowsConfigRules::Private
{
	/** Bucket in [0, 9999] for an A/B experiment: big-endian uint64 of the first 8 bytes of SHA-256(UTF-8(Salt + "." + LoginId)), mod 10000. */
	static TOptional<uint32> ComputeABBucket(FStringView Salt, FStringView LoginId)
	{
		TStringBuilder<128> Input;
		Input << Salt << TEXT('.') << LoginId;
		const FTCHARToUTF8 Utf8Input(Input.GetData(), Input.Len());

		FSHA256Signature Digest;
		if (!FPlatformMisc::GetSHA256Signature(Utf8Input.Get(), static_cast<uint32>(Utf8Input.Length()), Digest))
		{
			return {};
		}

		// Assemble one byte at a time; a plain load would read the bytes in little-endian order on x86
		uint64 Value = 0;
		for (int32 ByteIndex = 0; ByteIndex < 8; ++ByteIndex)
		{
			Value = (Value << 8) | Digest.Signature[ByteIndex];
		}
		return static_cast<uint32>(Value % 10000);
	}

	/**
	 * Adds an SRC_ABBucket_<Experiment> variable to OutVars for each such name that appears anywhere in RulesBytes.
	 * The salt is the lowercased experiment name, because rule variable lookups ignore case. Adds nothing if LoginId is
	 * empty, and skips any experiment whose hash fails, so conditions on those variables are false.
	 *
	 * NOTE: This text scan is a deliberate stopgap that gives the rules per-experiment buckets without changing the shared
	 * parser. It also matches names in comments, which only costs an unused hash. The cleaner design is a resolver callback
	 * in FGenericConfigRules::ParseConfigRules for missing variables (covering SourceType, $() expansion and [EXIST]).
	 * Move to that once the parser can change, or when a second family of computed variables is needed.
	 */
	void AddABBucketVars(TConstArrayView<uint8> RulesBytes, FStringView LoginId, TMap<FString, FString>& OutVars)
	{
		if (LoginId.IsEmpty())
		{
			return;
		}

		// Names end where the parser's do: at ',' or ')' (condition values and $() expansion), at '=' (key/value split),
		// at a quote, or at whitespace (values are trimmed). A name starts a value, so it follows '(' or one of those.
		// A name the parser reads differently (inner whitespace, escapes, a quoted ',' or ')', a ',' inside $(), a '$' or
		// '(', or non-ASCII characters, which the parser's ANSI conversion replaces) is left unset. Stopping at '$' and '('
		// lets the scan find a reference nested in such a name, such as "$(SRC_ABBucket_Other)".
		auto EndsName = [](UTF8CHAR Char)
		{
			return Char == ',' || Char == ')' || Char == '=' || Char == '"' || Char == ' ' || Char == '\t' || Char == '\r' || Char == '\n'
				|| Char == '$' || Char == '(';
		};
		auto StartsName = [&EndsName](UTF8CHAR PrevChar)
		{
			return PrevChar == '(' || EndsName(PrevChar);
		};

		const FUtf8StringView Rules(reinterpret_cast<const UTF8CHAR*>(RulesBytes.GetData()), RulesBytes.Num());
		constexpr FUtf8StringView Prefix = UTF8TEXTVIEW("SRC_ABBucket_");

		TSet<FString> Salts;
		for (int32 Index = Rules.Find(Prefix, 0, ESearchCase::IgnoreCase); Index != INDEX_NONE; Index = Rules.Find(Prefix, Index, ESearchCase::IgnoreCase))
		{
			const bool bStartsToken = Index == 0 || StartsName(Rules[Index - 1]);
			Index += Prefix.Len();

			int32 NameEnd = Index;
			bool bIsAscii = true;
			while (NameEnd < Rules.Len() && !EndsName(Rules[NameEnd]))
			{
				bIsAscii = bIsAscii && static_cast<uint8>(Rules[NameEnd]) < 0x80;
				++NameEnd;
			}

			const bool bEndsAtNested = NameEnd < Rules.Len() && (Rules[NameEnd] == '$' || Rules[NameEnd] == '(');
			if (bStartsToken && bIsAscii && !bEndsAtNested && NameEnd > Index)
			{
				Salts.Add(FString(Rules.Mid(Index, NameEnd - Index)).ToLower());
			}
			Index = NameEnd;
		}

		for (const FString& Salt : Salts)
		{
			if (const TOptional<uint32> Bucket = ComputeABBucket(Salt, LoginId))
			{
				OutVars.Emplace(FString(Prefix) + Salt, FString::FromInt(*Bucket));
			}
		}
	}
}
#endif // WITH_WINDOWS_CONFIGRULES || WITH_TESTS

#if WITH_WINDOWS_CONFIGRULES
#include "GenericPlatform/GenericPlatformCrashContext.h"
#include "GenericPlatform/GenericPlatformDriver.h"

/** URL to download ConfigRules file from. Must be a WIDE string starting with http: or https: */
#ifndef WINDOWS_CONFIGRULES_URL
#define WINDOWS_CONFIGRULES_URL TEXT("")
#endif

/** Secret used to derive AES key. Must be an ASCII string or char array. */
#ifndef WINDOWS_CONFIGRULES_KEY
#define WINDOWS_CONFIGRULES_KEY ""
#endif

/** Max miliseconds to spend waiting for download. Otherwise just proceed with bundled file */
#ifndef WINDOWS_CONFIGRULES_DOWNLOAD_TIMEOUT
#define WINDOWS_CONFIGRULES_DOWNLOAD_TIMEOUT (3000)
#endif

/** Path to save downloaded binary rules file */
#ifndef WINDOWS_CONFIGRULES_DOWNLOAD_PATH
#define WINDOWS_CONFIGRULES_DOWNLOAD_PATH FPaths::ProjectPersistentDownloadDir() / TEXT("ConfigRules") / TEXT("configrules.bin")
#endif

/** Path to find bundled config rules file */
#ifndef WINDOWS_CONFIGRULES_BUNDLED_PATH
#define WINDOWS_CONFIGRULES_BUNDLED_PATH TEXT("configrules.bin")
#endif

#include "Windows/WindowsHWrapper.h"
#include "RHIGlobals.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/Compression.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/Crc.h"
#include "Misc/ScopeExit.h"
#include "Windows/WindowsD3D.h"
#include "Windows/WineHostInfo.h"

#pragma comment(lib, "wininet.lib")
#pragma comment(lib, "bcrypt.lib")
#include <wininet.h>
#include <bcrypt.h>
#include <atomic>

#define CONFIGRULES_FILE_SIGNATURE (0x39d8)
#define CONFIGRULES_KEY_SALT { 0x23, 0x71, 0xd3, 0xa3, 0x30, 0x71, 0x63, 0xe3 }
#define CONFIGRULES_KEY_ROUNDS (1000)

#pragma pack(push, 1)
union FConfigRuleFileHeader // NOTE: Packed to match layout on disk
{
	uint8 Bytes[10];
	struct
	{
		uint16 Signature;
		int32 Version;
		int32 UncompressedSize;
	};
};
#pragma pack(pop)

/** Which copy of the rules a file is */
enum class EConfigRulesSource : uint8
{
	Cdn,
	Disk,
	Bundled,
	Debug
};

static constexpr const TCHAR* LexToString(EConfigRulesSource Source)
{
	switch (Source)
	{
	case EConfigRulesSource::Cdn:		return TEXT("cdn");
	case EConfigRulesSource::Disk:		return TEXT("disk");
	case EConfigRulesSource::Bundled:	return TEXT("bundled");
	case EConfigRulesSource::Debug:		return TEXT("debug");
	}
	checkNoEntry();
	return TEXT("");
}

struct FConfigRuleFile
{
	TArray<uint8> FileBytes;
	TArray<uint8> RulesBytes;
	FConfigRuleFileHeader Header;
	const TCHAR *FilePath;
	EConfigRulesSource Source = EConfigRulesSource::Disk;

	void ParseHeader();
	bool Decrypt(TArray<uint8>& DecryptedBytes) const;

	/** Parses, decrypts and inflates FileBytes into RulesBytes. Only a file that fully decodes is a candidate. */
	bool Decode();

	FORCEINLINE TConstArrayView<uint8> GetContent() const
	{
		// Exclude header as actual content
		const uint8* Ptr = FileBytes.GetData() + sizeof(FConfigRuleFileHeader);
		const int32 Num = FMath::Max<int32>(0, FileBytes.Num() - sizeof(FConfigRuleFileHeader));
		return MakeConstArrayView(Ptr, Num);
	}
};

void FConfigRuleFile::ParseHeader()
{
	Header = {};
	Header.Version = INDEX_NONE;

	if (FileBytes.Num() >= sizeof(FConfigRuleFileHeader))
	{
		FConfigRuleFileHeader ReadHeader;
		FMemory::Memcpy(ReadHeader.Bytes, FileBytes.GetData(), sizeof(FConfigRuleFileHeader));

		// NOTE: Header is stored in big endian
#if PLATFORM_LITTLE_ENDIAN
		uint16 Signature = ByteSwap(ReadHeader.Signature);
		int32 Version = ByteSwap(ReadHeader.Version);
		int32 UncompressedSize = ByteSwap(ReadHeader.UncompressedSize);
#else
		uint16 Signature = ReadHeader.Signature;
		int32 Version = ReadHeader.Version;
		int32 UncompressedSize = ReadHeader.UncompressedSize;
#endif

		if (Signature == CONFIGRULES_FILE_SIGNATURE)
		{
			Header.Signature = Signature;
			Header.Version = Version;
			Header.UncompressedSize = UncompressedSize;
		}
	}
}

bool FConfigRuleFile::Decrypt(TArray<uint8>& DecryptedBytes) const
{
	TConstArrayView<uint8> BytesToDecrypt = GetContent();
	DecryptedBytes.SetNumUninitialized(BytesToDecrypt.Num());

	const uint8 Secret[] = WINDOWS_CONFIGRULES_KEY;
	const uint8 Salt[] = CONFIGRULES_KEY_SALT;
	const uint32 Rounds = CONFIGRULES_KEY_ROUNDS;

	uint8 GeneratedKey[16] = {};

	const NTSTATUS DeriveStatus = ::BCryptDeriveKeyPBKDF2(BCRYPT_HMAC_SHA1_ALG_HANDLE,
		(PUCHAR)Secret,
		sizeof(Secret) - 1,
		(PUCHAR)Salt,
		sizeof(Salt),
		Rounds,
		(PUCHAR)GeneratedKey,
		sizeof(GeneratedKey),
		0
	);

	if (BCRYPT_SUCCESS(DeriveStatus))
	{
		BCRYPT_KEY_HANDLE KeyHandle = NULL;
		const NTSTATUS KeyStatus = ::BCryptGenerateSymmetricKey(BCRYPT_AES_ECB_ALG_HANDLE, &KeyHandle, NULL, 0, GeneratedKey, sizeof(GeneratedKey), 0);

		if (BCRYPT_SUCCESS(KeyStatus))
		{
			ON_SCOPE_EXIT
			{
				::BCryptDestroyKey(KeyHandle);
			};

			ULONG DecryptedBytesNum = 0;
			NTSTATUS DecryptStatus = ::BCryptDecrypt(
				KeyHandle,
				(PUCHAR)BytesToDecrypt.GetData(),
				BytesToDecrypt.Num(),
				NULL,
				NULL,
				0,
				(PUCHAR)DecryptedBytes.GetData(),
				DecryptedBytes.Num(),
				&DecryptedBytesNum,
				BCRYPT_BLOCK_PADDING
			);
			
			if (BCRYPT_SUCCESS(DecryptStatus))
			{
				DecryptedBytes.SetNum(DecryptedBytesNum);
				return true;
			}
		}
	}

	return false;
}

bool FConfigRuleFile::Decode()
{
	RulesBytes.Reset();
	ParseHeader();

	// Bound decompression allocations from the file header
	constexpr int32 MaxUncompressedSize = 16 << 20;
	if (Header.Version < 0 || Header.UncompressedSize <= 0 || Header.UncompressedSize > MaxUncompressedSize)
	{
		UE_LOGF(LogConfigRules, Error, "Invalid header in %ls", FilePath);
		return false;
	}

	TArray<uint8> DecryptedBytes;
	if (!Decrypt(DecryptedBytes))
	{
		UE_LOGF(LogConfigRules, Error, "Failed to Decrypt %ls", FilePath);
		return false;
	}

	RulesBytes.SetNumUninitialized(Header.UncompressedSize);
	if (!FCompression::UncompressMemory(NAME_Zlib, RulesBytes.GetData(), RulesBytes.Num(), DecryptedBytes.GetData(), DecryptedBytes.Num()))
	{
		UE_LOGF(LogConfigRules, Error, "Failed to Uncompress %ls", FilePath);
		RulesBytes.Reset();
		return false;
	}

	return true;
}

/**
 * Who owns a finished download. The thread moves Pending to Completed when the content is final; Init moves whatever it
 * finds to Abandoned when it stops waiting. The side that observes the other's state owns the result, so it is consumed
 * exactly once: by Init for this session, or by the thread as a save for the next launch.
 */
enum class EDownloadHandoff : int32
{
	Pending,
	Completed,
	Abandoned
};

struct FWindowsConfigRulesDownload
{
	HANDLE HDownloadThread;
	TArray<uint8> DownloadContent;
	std::atomic<EDownloadHandoff> Handoff { EDownloadHandoff::Pending };

	FWindowsConfigRulesDownload();
	~FWindowsConfigRulesDownload();

	void SaveDownloadedFile(TConstArrayView<uint8> Bytes);
	void SaveLateDownload();
};

// NOTE: static boots up the download thread ASAP, and allows us to register with GetPreMainInitDelegate()
static FWindowsConfigRulesDownload GWindowsConfigRulesDownload;

TMap<FString, FString> FWindowsConfigRules::PredefinedConfigRuleVars;
TMap<FString, FString> FWindowsConfigRules::ConfigRuleVariablesMap;
TArray<uint8> FWindowsConfigRules::ConfigRulesBytes;

void FWindowsConfigRules::Init()
{
	// Exposed as a predefined variable so game code can read it through FPlatformMisc::GetConfigRulesVariable.
	// Like other SRC_ variables it is set by the engine; rules should not assign it.
	auto RecordSource = [](EConfigRulesSource Source)
	{
		const TCHAR* SourceName = LexToString(Source);
		PredefinedConfigRuleVars.Emplace(TEXT("SRC_ConfigRulesSource"), SourceName);
		FGenericCrashContext::SetEngineData(TEXT("ConfigRules.Source"), SourceName);
	};

#if !UE_BUILD_SHIPPING
	// Use a raw .txt file for quickly testing rule behavior.
	// Does not consider any other config rule file, nor does it check version.
	FString TestRawConfigRulesPath = TEXT("");
	if (FParse::Value(FCommandLine::Get(), TEXT("-TestRawConfigRulesPath="), TestRawConfigRulesPath))
	{
		bool bResult = FFileHelper::LoadFileToArray(ConfigRulesBytes, *TestRawConfigRulesPath);
		if (!bResult)
		{
			ConfigRulesBytes.Reset();
			UE_LOGF(LogConfigRules, Error, "Failed to load Testing file: %ls", *TestRawConfigRulesPath);
		}
		else
		{
			RecordSource(EConfigRulesSource::Debug);
		}
		return;
	}
#endif

	const FString& DownloadPath = WINDOWS_CONFIGRULES_DOWNLOAD_PATH;
	// Path and source of each local candidate
	TArray<TPair<FString, EConfigRulesSource>> FilePaths = {
		{ DownloadPath, EConfigRulesSource::Disk }, /* Previously downloaded file */
		{ WINDOWS_CONFIGRULES_BUNDLED_PATH, EConfigRulesSource::Bundled }
	};

#if !UE_BUILD_SHIPPING
	FString DebugConfigRulesPath = TEXT("");
	if (FParse::Value(FCommandLine::Get(), TEXT("-DebugConfigRulesPath="), DebugConfigRulesPath))
	{
		FilePaths.Emplace(DebugConfigRulesPath, EConfigRulesSource::Debug);
	}
#endif // !UE_BUILD_SHIPPING

	TArray<FConfigRuleFile> Files;
	Files.Reserve(FilePaths.Num() + 1);

	int32 LatestFileIndex = INDEX_NONE;
	int32 LatestVersion = INDEX_NONE;

	// Only a file that fully decodes counts, so a truncated copy on disk can neither be selected nor block its own replacement
	auto ConsiderFile = [&Files, &LatestFileIndex, &LatestVersion](int32 Index) -> bool
	{
		FConfigRuleFile& File = Files[Index];
		if (File.Decode() && File.Header.Version > LatestVersion)
		{
			LatestFileIndex = Index;
			LatestVersion = File.Header.Version;
			return true;
		}
		return false;
	};

	// Load file in to memory and find the one with highest version
	for (const TPair<FString, EConfigRulesSource>& Candidate : FilePaths)
	{
		const FString& FilePath = Candidate.Key;
		const EConfigRulesSource Source = Candidate.Value;
		const bool bExists = FPaths::FileExists(*FilePath);
		if (bExists)
		{
			const int32 Index = Files.AddDefaulted();
			FConfigRuleFile& File = Files[Index];
			File.FilePath = *FilePath;
			File.Source = Source;

			bool bLoadFileResult = FFileHelper::LoadFileToArray(File.FileBytes, *FilePath);
			if (bLoadFileResult)
			{
				ConsiderFile(Index);
			}
			else
			{
				UE_LOGF(LogConfigRules, Error, "Could not LoadFileToArray: %ls", *FilePath);
			}
		}
		else
		{
			UE_LOGF(LogConfigRules, Log, "Could not find file: %ls", *FilePath);
		}
	}

	bool bDownloadMatchesUsedVersion = false;

	// The wait result is irrelevant; the exchange below decides who owns the download
	::WaitForSingleObject(GWindowsConfigRulesDownload.HDownloadThread, WINDOWS_CONFIGRULES_DOWNLOAD_TIMEOUT);

	if (GWindowsConfigRulesDownload.Handoff.exchange(EDownloadHandoff::Abandoned) == EDownloadHandoff::Completed)
	{
		// If download was successful check if it has a higher version
		const int32 Index = Files.AddDefaulted();
		FConfigRuleFile& File = Files[Index];
		File.FilePath = *DownloadPath;
		File.Source = EConfigRulesSource::Cdn;
		File.FileBytes = MoveTemp(GWindowsConfigRulesDownload.DownloadContent);

		if (ConsiderFile(Index))
		{
			// Only a newer download may replace the saved file, so a stale copy from a cache cannot roll the client back.
			// NOTE: Performing the save here since paths/cmdline might not be initialized on the download thread yet
			GWindowsConfigRulesDownload.SaveDownloadedFile(File.FileBytes);
		}
		else
		{
			UE_LOGF(LogConfigRules, Log, "Downloaded file (version %d) not used, keeping version %d", File.Header.Version, LatestVersion);
		}

		// Decode() leaves RulesBytes empty unless the file fully decodes
		bDownloadMatchesUsedVersion = !File.RulesBytes.IsEmpty() && File.Header.Version == LatestVersion;
	}
	else
	{
		UE_LOGF(LogConfigRules, Warning, "Download did not finish in time or failed, only using local files");
	}

	if (LatestFileIndex != INDEX_NONE)
	{
		FConfigRuleFile& File = Files[LatestFileIndex];

		// cdn means this launch's download confirmed the version in use, whichever copy was read; a debug override still reports debug
		const bool bIsDebugOverride = File.Source == EConfigRulesSource::Debug;
		const EConfigRulesSource Source = (bDownloadMatchesUsedVersion && !bIsDebugOverride) ? EConfigRulesSource::Cdn : File.Source;

		UE_LOGF(LogConfigRules, Log, "Using file %ls with version %d (source: %ls)", File.FilePath, LatestVersion, LexToString(Source));
		ConfigRulesBytes = MoveTemp(File.RulesBytes);
		RecordSource(Source);
	}
	else
	{
		UE_LOGF(LogConfigRules, Error, "Unable to find a file with valid version");
	}
}

void FWindowsConfigRules::Parse()
{
	if (ConfigRulesBytes.Num())
	{
		TMap<FString, FString> PredefinedVars = PredefinedConfigRuleVars;
		ConfigRuleVariablesMap = FGenericConfigRules::ParseConfigRules(ConfigRulesBytes, MoveTemp(PredefinedVars));

		if (const FString* ConfigRulesVersion = ConfigRuleVariablesMap.Find(TEXT("configRulesVersion")))
		{
			FGenericCrashContext::SetEngineData(TEXT("ConfigRules.Version"), *ConfigRulesVersion);
		}
	}

	// Set on every parse, even when empty (which removes the field), so crash reports match the latest parse. Capped so a
	// long list can't crowd other data out of the crash context's fixed-size buffer.
	constexpr int32 MaxCrashCohortsLen = 1024;
	bool bCohortsTruncated = false;
	FGenericCrashContext::SetEngineData(TEXT("ConfigRules.Cohorts"), FormatCohorts(ConfigRuleVariablesMap, MaxCrashCohortsLen, bCohortsTruncated));
	FGenericCrashContext::SetEngineData(TEXT("ConfigRules.CohortsTruncated"), bCohortsTruncated ? TEXT("true") : TEXT(""));
}

void FWindowsConfigRules::SetStandardPredefinedVars()
{
	FString CPUVendor = FWindowsPlatformMisc::GetCPUVendor();
	FString CPUBrand = FWindowsPlatformMisc::GetCPUBrand();
	FString OSVersion = FWindowsPlatformMisc::GetOSVersion();
	FString Cores = FString::FromInt(FWindowsPlatformMisc::NumberOfCores());
	FString HostArch = FWindowsPlatformMisc::GetHostArchitecture();
	FString MakeAndModel = FPlatformMisc::GetDeviceMakeAndModel();
	FString BranchName = FApp::GetBranchName();
	FString BuildVersion = FApp::GetBuildVersion();
	FString BuildConfig = LexToString(FApp::GetBuildConfiguration());
	FString BuildTarget = LexToString(FApp::GetBuildTargetType());
#ifdef UE_BUILD_FLAVOR
	const FString BuildFlavor(UE_BUILD_FLAVOR);
#else
	const FString BuildFlavor;
#endif
	FString TotalPhysicalGB = FString::FromInt(static_cast<int32>(FPlatformMemory::GetConstants().TotalPhysicalGB));
	FString TotalVirtualGB = FString::FromInt(static_cast<int32>(FPlatformMemory::GetConstants().TotalVirtual / 1024 / 1024 / 1024));

	PredefinedConfigRuleVars.Emplace(TEXT("SRC_BranchName"), BranchName);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_BuildVersion"), BuildVersion);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_BuildConfig"), BuildConfig);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_BuildTarget"), BuildTarget);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_BuildFlavor"), BuildFlavor);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_MakeAndModel"), MakeAndModel);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_CPUVendor"), CPUVendor);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_CPUBrand"), CPUBrand);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_HostArch"), HostArch);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_NumberOfCores"), Cores);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_OSVersion"), OSVersion);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_TotalPhysicalGB"), TotalPhysicalGB);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_TotalVirtualGB"), TotalVirtualGB);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_IsHandheld"), FWindowsPlatformMisc::IsDeviceGamingHandheld() ? TEXT("1") : TEXT("0"));
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_IsWine"), FWindowsPlatformMisc::IsWine() ? TEXT("1") : TEXT("0"));

	// Raw strings, e.g. "9.0" and "GE-Proton10-12", left unset when unknown so conditions on them fail closed.
	// Match with CMP_Regex; a captured number can then be compared through SRC_PreviousRegexMatch.
	if (const FWineHostInfo* WineHostInfo = FWindowsPlatformMisc::GetWineHostInfo())
	{
		if (!WineHostInfo->WineVersion.IsEmpty())
		{
			PredefinedConfigRuleVars.Emplace(TEXT("SRC_WineVersion"), WineHostInfo->WineVersion);
		}
		if (!WineHostInfo->ProtonVersion.IsEmpty())
		{
			PredefinedConfigRuleVars.Emplace(TEXT("SRC_ProtonVersion"), WineHostInfo->ProtonVersion);
		}
	}

	// Stable per-device bucket in [0..9999] for percentage rollouts, e.g. CMP_Less "500" = first 5% of devices.
	// Unset when no persistent machine id is available so bucket conditions fail closed.
	const FString LoginId = FPlatformMisc::GetLoginId();
	if (!LoginId.IsEmpty())
	{
		PredefinedConfigRuleVars.Emplace(TEXT("SRC_DeviceBucket"), FString::FromInt(FCrc::StrCrc32(*LoginId) % 10000));
	}

	// Per-experiment buckets for the SRC_ABBucket_* names used by the rules. Relies on Init() having loaded ConfigRulesBytes.
	UE::WindowsConfigRules::Private::AddABBucketVars(ConfigRulesBytes, LoginId, PredefinedConfigRuleVars);
}

void FWindowsConfigRules::SetExpectedGPUPredefinedVars()
{
	const FWindowsGPUInfo GPUInfo = FWindowsD3D::GetExpectedGPUInfo();
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_ExpectedGPUVendorId"), FString::Printf(TEXT("%u"), GPUInfo.VendorId));
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_ExpectedGPUDeviceId"), FString::Printf(TEXT("%u"), GPUInfo.DeviceId));
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_ExpectedDedicatedVideoMemoryMB"), FString::Printf(TEXT("%f"), static_cast<double>(GPUInfo.DedicatedVideoMemory) / 1048576.));
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_ExpectedGPUAdapterName"), GPUInfo.AdapterName.IsEmpty() ? FPlatformMisc::GetPrimaryGPUBrand() : GPUInfo.AdapterName);
}

void FWindowsConfigRules::SetRHIPredefinedVars(const FString& DynamicRHIModuleName, const FString& RequestedFeatureLevel)
{
	FGPUDriverInfo GPUDriverInfo = {};
	if (!GRHIAdapterName.IsEmpty())
	{
		GPUDriverInfo = FPlatformMisc::GetGPUDriverInfo(GRHIAdapterName);
	}

	PredefinedConfigRuleVars.Emplace(TEXT("SRC_DynamicRHIModuleName"), DynamicRHIModuleName);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_DynamicRHIFeatureLevel"), RequestedFeatureLevel);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_GRHIDeviceId"), FString::Printf(TEXT("%u"), GRHIDeviceId));
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_GRHIVendorId"), FString::Printf(TEXT("%u"), GRHIVendorId));
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_RHIDedicatedVideoMemoryMB"), FString::Printf(TEXT("%f"), static_cast<double>(GRHIGlobals.GpuInfo.DedicatedVideoMemory) / 1048576.));
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_GRHIAdapterName"), GRHIAdapterName);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_GRHIAdapterUserDriverVersion"), GPUDriverInfo.UserDriverVersion);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_GRHIAdapterInternalDriverVersion"), GPUDriverInfo.InternalDriverVersion);
	PredefinedConfigRuleVars.Emplace(TEXT("SRC_GRHIAdapterDriverDate"), GPUDriverInfo.DriverDate);

	TArray<FString> DriverDateComponents;
	GPUDriverInfo.DriverDate.ParseIntoArray(DriverDateComponents, TEXT("-"), true);
	if (DriverDateComponents.Num() == 3)
	{
		PredefinedConfigRuleVars.Emplace(TEXT("SRC_GRHIAdapterDriverDateMonth"), DriverDateComponents[0]);
		PredefinedConfigRuleVars.Emplace(TEXT("SRC_GRHIAdapterDriverDateDay"),   DriverDateComponents[1]);
		PredefinedConfigRuleVars.Emplace(TEXT("SRC_GRHIAdapterDriverDateYear"),  DriverDateComponents[2]);
	}

	// Split the driver version(s) into a field for each component, usually integers (but some vendors have strings like AMD with 'Adrenalin').
	// Since the number of components varies by vendor, collect components from the LAST (component 1) to the FIRST (component N),
	// to make it easier to build match rules.
	TArray<FString> UserDriverVersionComponents;
	GPUDriverInfo.UserDriverVersion.ParseIntoArray(UserDriverVersionComponents, TEXT("."), true);
	if (!UserDriverVersionComponents.IsEmpty())
	{
		uint32 ComponentNumFromLast = 1;
		for (int32 Idx = UserDriverVersionComponents.Num() - 1; Idx >= 0; --Idx)
		{
			FString NameStr = FString(TEXT("SRC_GRHIAdapterUserDriverVersionComponent")) + FString::FromInt(ComponentNumFromLast);
			PredefinedConfigRuleVars.Emplace(NameStr, UserDriverVersionComponents[Idx]);
			ComponentNumFromLast++;
		}
	}

	TArray<FString> InternalDriverVersionComponents;
	GPUDriverInfo.InternalDriverVersion.ParseIntoArray(InternalDriverVersionComponents, TEXT("."), true);
	if (!InternalDriverVersionComponents.IsEmpty())
	{
		uint32 ComponentNumFromLast = 1;
		for (int32 Idx = InternalDriverVersionComponents.Num() - 1; Idx >= 0; --Idx)
		{
			FString NameStr = FString(TEXT("SRC_GRHIAdapterInternalDriverVersionComponent")) + FString::FromInt(ComponentNumFromLast);
			PredefinedConfigRuleVars.Emplace(NameStr, InternalDriverVersionComponents[Idx]);
			ComponentNumFromLast++;
		}
	}
}

void FWindowsConfigRules::SetAdditionalPredefinedVars(TMap<FString, FString>&& AdditionalPredefinedVars)
{
	PredefinedConfigRuleVars.Append(MoveTemp(AdditionalPredefinedVars));
}

static DWORD ReportInternetError(const TCHAR* Str)
{
	DWORD LastError = ::GetLastError();

	if (LastError == ERROR_INTERNET_EXTENDED_ERROR)
	{
		DWORD IError = 0;
		WCHAR IErrorStr[1024] = {};
		DWORD IErrorStrLen = UE_ARRAY_COUNT(IErrorStr);
		BOOL IErrorResult = ::InternetGetLastResponseInfoW(&IError, (LPWSTR)&IErrorStr, &IErrorStrLen);
		UE_LOGF(LogConfigRules, Log, "%ls, LastError %d, Response (%d: %ls)",
			Str, (uint32)LastError, (uint32)IError, IErrorStr);
	}
	else
	{
		UE_LOGF(LogConfigRules, Log, "%ls, LastError: %d", Str, (uint32)LastError);
	}

	return LastError;
}

static DWORD WINAPI WinConfigRulesDownloadProc(void* Arg)
{
#if !UE_BUILD_SHIPPING
	if (FParse::Param(::GetCommandLineW(), TEXT("NoConfigRulesDownload")))
	{
		return 0;
	}
#endif // !UE_BUILD_SHIPPING

	FWindowsConfigRulesDownload* This = (FWindowsConfigRulesDownload *)Arg;
	DWORD ExitStatus = 0;

	HINTERNET HInternet = ::InternetOpenW(L"WinConfigRulesDownloadProc", INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
	if (HInternet)
	{
		FString DownloadUrl;
#if !UE_BUILD_SHIPPING
		if (!FParse::Value(::GetCommandLineW(), TEXT("-DebugConfigRulesUrl="), DownloadUrl))
#endif // !UE_BUILD_SHIPPING
		{
			DownloadUrl = WINDOWS_CONFIGRULES_URL;
		}

		// This actually sends the request (blocking). Bypass caches because rules can change at the same URL.
		const DWORD OpenFlags = INTERNET_FLAG_SECURE | INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_PRAGMA_NOCACHE;
		HINTERNET HFile = ::InternetOpenUrlW(HInternet, *DownloadUrl, NULL, 0, OpenFlags, NULL);
		if (HFile)
		{
			DWORD StatusCode = 0;
			DWORD StatusCodeSize = sizeof(StatusCode);
			if (!::HttpQueryInfoW(HFile, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &StatusCode, &StatusCodeSize, NULL))
			{
				ExitStatus = ReportInternetError(TEXT("Failed to query status code"));
			}
			else if (StatusCode != HTTP_STATUS_OK)
			{
				UE_LOGF(LogConfigRules, Log, "Download rejected, HTTP status %u", (uint32)StatusCode);
				ExitStatus = StatusCode;
			}
			else
			{
				TArray<uint8>& DownloadContent = This->DownloadContent;

				uint8 Buffer[4096];
				DWORD ReadBytes = 0;
				BOOL ReadResult = 0;
				do
				{
					ReadResult = ::InternetReadFile(HFile, Buffer, UE_ARRAY_COUNT(Buffer), &ReadBytes);
					if (ReadResult)
					{
						DownloadContent.Append(Buffer, (int32)ReadBytes);
					}
					else
					{
						ExitStatus = ReportInternetError(TEXT("Failed to read response"));
					}
				} while (ReadResult && ReadBytes != 0);
			}

			::InternetCloseHandle(HFile);
			HFile = NULL;
		}
		else
		{
			ExitStatus = ReportInternetError(TEXT("Failed to open url"));
		}

		::InternetCloseHandle(HInternet);
		HInternet = NULL;
	}
	else
	{
		ExitStatus = ReportInternetError(TEXT("Failed to open connection"));
	}

	if (ExitStatus == 0 && This->Handoff.exchange(EDownloadHandoff::Completed) == EDownloadHandoff::Abandoned)
	{
		This->SaveLateDownload();
	}

	return ExitStatus;
}

FWindowsConfigRulesDownload::FWindowsConfigRulesDownload()
{
	HDownloadThread = ::CreateThread(NULL, 32 << 10, WinConfigRulesDownloadProc, (void*)this, 0, NULL);
}

FWindowsConfigRulesDownload::~FWindowsConfigRulesDownload()
{
	if (HDownloadThread)
	{
		if (::WaitForSingleObject(HDownloadThread, 1000) == WAIT_OBJECT_0)
		{
			::CloseHandle(HDownloadThread);
		}
		HDownloadThread = NULL;
	}
}

void FWindowsConfigRulesDownload::SaveDownloadedFile(TConstArrayView<uint8> Bytes)
{
	const FString& FilePath = WINDOWS_CONFIGRULES_DOWNLOAD_PATH;
	const FString TempFilePath = FilePath + TEXT(".tmp");
	const FString& DirectoryPath = FPaths::GetPath(FilePath);

	IPlatformFile& PlatformFile = IPlatformFile::GetPlatformPhysical();
	if (PlatformFile.CreateDirectoryTree(*DirectoryPath))
	{
		// Write a temporary file and move it into place so a crash mid-write cannot leave a truncated rules file behind
		bool bWriteResult = false;
		if (IFileHandle* Handle = PlatformFile.OpenWrite(*TempFilePath, false, true))
		{
			bWriteResult = Handle->Write(Bytes.GetData(), Bytes.Num());
			delete Handle;

			if (!bWriteResult)
			{
				UE_LOGF(LogConfigRules, Error, "Failed to write to %ls", *TempFilePath);
				PlatformFile.DeleteFile(*TempFilePath);
			}
		}
		else
		{
			UE_LOGF(LogConfigRules, Error, "Failed to OpenWrite %ls", *TempFilePath);
		}

		if (bWriteResult)
		{
			if (::MoveFileExW(*TempFilePath, *FilePath, MOVEFILE_REPLACE_EXISTING))
			{
				UE_LOGF(LogConfigRules, Log, "Wrote %d bytes to %ls", Bytes.Num(), *FilePath);
			}
			else
			{
				UE_LOGF(LogConfigRules, Error, "Failed to replace %ls, LastError: %u", *FilePath, (uint32)::GetLastError());
				PlatformFile.DeleteFile(*TempFilePath);
			}
		}
	}
	else
	{
		UE_LOGF(LogConfigRules, Error, "Failed to CreateDirectoryTree %ls", *DirectoryPath);
	}
}

void FWindowsConfigRulesDownload::SaveLateDownload()
{
	const FString DownloadPath = WINDOWS_CONFIGRULES_DOWNLOAD_PATH;

	FConfigRuleFile Downloaded;
	Downloaded.FilePath = *DownloadPath;
	Downloaded.FileBytes = MoveTemp(DownloadContent);
	if (!Downloaded.Decode())
	{
		return;
	}

	// Replace the saved file only when the download is newer or the saved file is invalid
	int32 SavedVersion = INDEX_NONE;
	if (FPaths::FileExists(DownloadPath))
	{
		FConfigRuleFile Saved;
		Saved.FilePath = *DownloadPath;
		if (FFileHelper::LoadFileToArray(Saved.FileBytes, *DownloadPath) && Saved.Decode())
		{
			SavedVersion = Saved.Header.Version;
		}
	}

	if (Downloaded.Header.Version > SavedVersion)
	{
		UE_LOGF(LogConfigRules, Log, "Late download version %d saved for the next launch", Downloaded.Header.Version);
		SaveDownloadedFile(Downloaded.FileBytes);
	}
}

void FWindowsConfigRules::Release()
{
	PredefinedConfigRuleVars.Empty();
	ConfigRulesBytes.Empty();
}

/** Cleanup resources not needed after engine init */
static FDelayedAutoRegisterHelper GWindowsConfigRulesEndOfInit(
	EDelayedRegisterRunPhase::EndOfEngineInit, []
	{
		FWindowsConfigRules::Release();
	});

#endif // WITH_WINDOWS_CONFIGRULES
