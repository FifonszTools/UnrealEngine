// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IO/IoStoreOnDemand.h"

#include "Containers/StringView.h"
#include "Features/IModularFeatures.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "IO/IoStatus.h"
#include "IO/Serialization/OnDemandContainerToc.h"
#include "Misc/Paths.h"
#include "Misc/PathViews.h"
#include "Misc/Parse.h"
#include "Misc/StringBuilder.h"
#include "Modules/ModuleManager.h"
#include "String/Numeric.h"

#if !UE_BUILD_SHIPPING
#include "Misc/PackageName.h"
#endif //!UE_BUILD_SHIPPING

DEFINE_LOG_CATEGORY(LogIoStoreOnDemand);
DEFINE_LOG_CATEGORY(LogIas);

///////////////////////////////////////////////////////////////////////////////
const TCHAR* LexToString(UE::IoStore::EOnDemandInstallCasType CacheType)
{
	using namespace UE::IoStore;

	switch (CacheType)
	{
	case EOnDemandInstallCasType::General:
		return TEXT("General");
	case EOnDemandInstallCasType::MMap:
		return TEXT("MMap");
	case EOnDemandInstallCasType::GfpCache:
		return TEXT("GfpCache");
	case EOnDemandInstallCasType::GfpSharedCache:
		return TEXT("GfpSharedCache");
	}

	return TEXT("None");
	static_assert(EOnDemandInstallCasType::Count == 4); // Does not include 'None'
}

const TCHAR* LexToString(UE::IoStore::EOnDemandInstallPressure Pressure)
{
	using namespace UE::IoStore;

	switch (Pressure)
	{
	case EOnDemandInstallPressure::Normal:	return TEXT("Normal");
	case EOnDemandInstallPressure::Elevated:return TEXT("Elevated");
	case EOnDemandInstallPressure::Critical:return TEXT("Critical");
	}

	return TEXT("Unknown");
}

const TCHAR* LexToString(UE::IoStore::EOnDemandHostGroupConnectionState State)
{
	using namespace UE::IoStore;

	switch (State)
	{
	case EOnDemandHostGroupConnectionState::Connected:
		return TEXT("Connected");
	case EOnDemandHostGroupConnectionState::Failed:
		return TEXT("Failed");
	case EOnDemandHostGroupConnectionState::Untested:
		return TEXT("Untested");
	}

	return TEXT("Unknown");
}

const TCHAR* LexToString(UE::IoStore::EOnDemandHostGroupConnectionErrorType Type)
{
	using namespace UE::IoStore;

	switch (Type)
	{
	case EOnDemandHostGroupConnectionErrorType::None:
		return TEXT("None");
	case EOnDemandHostGroupConnectionErrorType::Http:
		return TEXT("Http");
	case EOnDemandHostGroupConnectionErrorType::Resolve:
		return TEXT("Resolve");
	case EOnDemandHostGroupConnectionErrorType::Timeout:
		return TEXT("Timeout");
	case EOnDemandHostGroupConnectionErrorType::Socket:
		return TEXT("Socket");
	case EOnDemandHostGroupConnectionErrorType::Transport:
		return TEXT("Transport");
	}

	return TEXT("Unknown");
}

void LexFromString(UE::IoStore::EOnDemandInstallCasType& CacheType, FStringView String)
{
	using namespace UE::IoStore;

	CacheType = EOnDemandInstallCasType::None;
	for (EOnDemandInstallCasType Val : TEnumRange<EOnDemandInstallCasType>())
	{
		if (String == LexToString(Val))
		{
			CacheType = Val;
			return;
		}
	}
}

void LexFromString(UE::IoStore::EOnDemandInstallPressure& Pressure, FStringView String)
{
	using namespace UE::IoStore;

	Pressure = EOnDemandInstallPressure::Normal;
	for (EOnDemandInstallPressure Val : TEnumRange<EOnDemandInstallPressure>())
	{
		if (String == LexToString(Val))
		{
			Pressure = Val;
			return;
		}
	}
}

namespace UE::IoStore
{

IOnDemandIoStore* GOnDemandIoStore = nullptr;

///////////////////////////////////////////////////////////////////////////////
#if !UE_BUILD_SHIPPING
namespace Commands
{

////////////////////////////////////////////////////////////////////////////////
/** Registers the host of the url as a host group named after the host and returns the name. */
static TIoStatusOr<FName> RegisterHostAndSplitTocUrl(UE::IoStore::IOnDemandIoStore& IoStore, FStringView Url, FStringView& OutTocRelativUrl)
{
	if (Url.StartsWith(TEXTVIEW("http")) == false)
	{
		return FIoStatus(EIoErrorCode::InvalidParameter, TEXT("Invalid URL protocol"));
	}

	int32 Delim = INDEX_NONE;
	if (Url.FindChar(':', Delim) == false)
	{
		return FIoStatus(EIoErrorCode::InvalidParameter, TEXT("Invalid URL"));
	}

	const int32 ProtocolDelim = Delim + 3;
	if (Url.RightChop(ProtocolDelim).FindChar('/', Delim) == false)
	{
		return FIoStatus(EIoErrorCode::InvalidParameter, TEXT("Failed to find host and TOC path delimiter"));
	}

	const FStringView Host	= Url.Left(ProtocolDelim + Delim);
	OutTocRelativUrl		= Url.RightChop(Host.Len());

	static constexpr FStringView HostGroupNamePrefix = TEXTVIEW("Console:");
	if (HostGroupNamePrefix.Len() + Host.Len() >= NAME_SIZE)
	{
		return FIoStatus(EIoErrorCode::InvalidParameter, FString::Printf(TEXT("URL host is longer than %d characters"), NAME_SIZE - HostGroupNamePrefix.Len() - 1));
	}

	TStringBuilder<256> HostGroupNameText = WriteToString<256>(HostGroupNamePrefix, Host);
	check(HostGroupNameText.Len() < NAME_SIZE);
	const FName HostGroupName(HostGroupNameText.ToString());
	if (const UE::IoStore::FOnDemandRegisterHostGroupResult Result = IoStore.RegisterHostGroup(UE::IoStore::FOnDemandRegisterHostGroupArgs
		{
			.HostGroupName = HostGroupName,
			.Urls = { FString(Host) },
		}); Result.IsOk() == false)
	{
		return FIoStatus(EIoErrorCode::InvalidParameter, LexToString(Result.Error.GetValue()));
	}

	return HostGroupName;
}

////////////////////////////////////////////////////////////////////////////////
static void PurgeInstallCache(const TArray<FString>& Args)
{
	if (UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore())
	{
		FOnDemandPurgeArgs PurgeArgs;
		for (const FString& Arg : Args)
		{
			EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;

			if (Arg == TEXTVIEW("defrag"))
			{
				PurgeArgs.Options |= EOnDemandPurgeOptions::Defrag;
			}
			else if (LexFromString(CasType, Arg); CasType != EOnDemandInstallCasType::None)
			{
				PurgeArgs.CasType = CasType;
			}
			else if (!PurgeArgs.BytesToPurge && UE::String::IsNumericOnlyDigits(Arg))
			{
				uint64 BytesToPurge = 0;
				if (LexTryParseString(BytesToPurge, *Arg))
				{
					PurgeArgs.BytesToPurge = BytesToPurge;
				}
			}
		}

		UE_LOGF(LogIoStoreOnDemand, Display, "Purging on demand install cache %ls", LexToString(PurgeArgs.CasType));
		IoStore->Purge(MoveTemp(PurgeArgs), [](const FOnDemandPurgeResult& Result)
		{
			if (Result.IsOk())
			{
				UE_LOGF(LogIoStoreOnDemand, Display, "Purged on demand install cache");
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed Purged on demand install cache: %ls", *LexToString(Result.Error.GetValue()));
			}
		});
	}
	else
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Purge install cache failed, reason 'I/O store on-demand module not initialized'");
	}
}

////////////////////////////////////////////////////////////////////////////////
static void DefragInstallCache(const TArray<FString>& Args)
{
	if (UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore())
	{
		FOnDemandDefragArgs DefragArgs;
		for (const FString& Arg : Args)
		{
			EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
			if (LexFromString(CasType, Arg); CasType != EOnDemandInstallCasType::None)
			{
				DefragArgs.CasType = CasType;
			}
			else if (UE::String::IsNumericOnlyDigits(Arg))
			{
				uint64 BytesToFree = 0;
				if (LexTryParseString(BytesToFree, *Arg))
				{
					DefragArgs.BytesToFree = BytesToFree;
					break;
				}
			}
		}

		UE_LOGF(LogIoStoreOnDemand, Display, "Defragging on demand install cache %ls", LexToString(DefragArgs.CasType));
		IoStore->Defrag(MoveTemp(DefragArgs), [](const FOnDemandDefragResult& Result)
		{
			if (Result.IsOk())
			{
				UE_LOGF(LogIoStoreOnDemand, Display, "Defragmented on demand install cache");
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to defragment on demand install cache: %ls", *LexToString(Result.Error.GetValue()));
			}
		});
	}
	else
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Defrag install cache failed, reason 'I/O store on-demand module not initialized'");
	}
}

////////////////////////////////////////////////////////////////////////////////
static void ResizeInstallCacheWithArgs(FOnDemandResizeArgs&& ResizeArgs)
{
	if (UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore())
	{
		const EOnDemandInstallCasType CasType = ResizeArgs.CasType;
		UE_LOGF(LogIoStoreOnDemand, Display, "Resizing on demand install cache %ls", LexToString(CasType));
		IoStore->Resize(MoveTemp(ResizeArgs), [CasType](const FOnDemandResizeResult& Result)
		{
			if (Result.IsOk())
			{
				UE_LOGF(LogIoStoreOnDemand, Display, "Resized on demand install cache %ls from %.2lf MiB to %.2lf MiB",
					LexToString(CasType), double(Result.OldDiskQuota) / 1024.0 / 1024.0, double(Result.NewDiskQuota) / 1024.0 / 1024.0);
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to resize on demand install cache %ls, disk quota is %.2lf MiB (was %.2lf MiB): %ls",
					LexToString(CasType), double(Result.NewDiskQuota) / 1024.0 / 1024.0, double(Result.OldDiskQuota) / 1024.0 / 1024.0, *LexToString(Result.Error.GetValue()));
			}
		});
	}
	else
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Resize install cache failed, reason 'I/O store on-demand module not initialized'");
	}
}

static void ResizeInstallCache(const TArray<FString>& Args)
{
	// The quota persists, so reject anything unrecognized rather than resize the default CAS
	FOnDemandResizeArgs ResizeArgs;
	for (const FString& Arg : Args)
	{
		EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
		uint64 DiskQuota = 0;
		if (LexFromString(CasType, Arg); CasType != EOnDemandInstallCasType::None)
		{
			ResizeArgs.CasType = CasType;
		}
		else if (UE::String::IsNumericOnlyDigits(Arg) && LexTryParseString(DiskQuota, *Arg))
		{
			ResizeArgs.DiskQuota = DiskQuota;
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Unrecognized argument '%ls'. Usage: iostore.ResizeInstallCache [CasType] <DiskQuotaBytes>", *Arg);
			return;
		}
	}

	if (ResizeArgs.DiskQuota.IsSet() == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Usage: iostore.ResizeInstallCache [CasType] <DiskQuotaBytes>");
		return;
	}

	ResizeInstallCacheWithArgs(MoveTemp(ResizeArgs));
}

static void ResetInstallCacheSize(const TArray<FString>& Args)
{
	FOnDemandResizeArgs ResizeArgs;
	for (const FString& Arg : Args)
	{
		EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
		if (LexFromString(CasType, Arg); CasType != EOnDemandInstallCasType::None)
		{
			ResizeArgs.CasType = CasType;
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Unrecognized argument '%ls'. Usage: iostore.ResetInstallCacheSize [CasType]", *Arg);
			return;
		}
	}

	ResizeInstallCacheWithArgs(MoveTemp(ResizeArgs));
}

////////////////////////////////////////////////////////////////////////////////
static void PruneInstallCache(const TArray<FString>& Args)
{
	// Pruning drops everything else, so name the CAS and the content to keep rather than default to either
	FOnDemandPruneArgs PruneArgs;
	EOnDemandInstallCasType CasType = EOnDemandInstallCasType::None;
	if (Args.Num() > 0)
	{
		LexFromString(CasType, Args[0]);
	}

	if (CasType == EOnDemandInstallCasType::None || Args.Num() < 2)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Usage: iostore.PruneInstallCache <CasType> <MountId> [MountId...]");
		return;
	}

	PruneArgs.CasType = CasType;
	for (int32 Index = 1; Index < Args.Num(); ++Index)
	{
		PruneArgs.MountIds.Add(Args[Index].TrimQuotes());
	}

	UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore();
	if (IoStore == nullptr)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Prune install cache failed, reason 'I/O store on-demand module not initialized'");
		return;
	}

	UE_LOGF(LogIoStoreOnDemand, Display, "Pruning on demand install cache %ls, PrunePending=%ls",
		LexToString(CasType), IoStore->IsInstallCachePrunePending(CasType) ? TEXT("True") : TEXT("False"));
	IoStore->Prune(MoveTemp(PruneArgs), [CasType](const FOnDemandPruneResult& Result)
	{
		if (Result.IsOk())
		{
			UE_LOGF(LogIoStoreOnDemand, Display, "Pruned %.2lf MiB from on demand install cache %ls, rewrote %.2lf MiB",
				double(Result.PrunedSize) / 1024.0 / 1024.0, LexToString(CasType), double(Result.RewrittenSize) / 1024.0 / 1024.0);
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Failed to prune on demand install cache %ls after freeing %.2lf MiB: %ls",
				LexToString(CasType), double(Result.PrunedSize) / 1024.0 / 1024.0, *LexToString(Result.Error.GetValue()));
		}
	});
}

////////////////////////////////////////////////////////////////////////////////
static void PrintCacheUsage(const TArray<FString>& InArgs)
{
	if (UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore())
	{
		FOnDemandGetCacheUsageArgs UsageArgs;
		UsageArgs.Options = EOnDemandGetCacheUsageOptions::DumpHandlesToLog;

		TIoStatusOr<FOnDemandCacheUsage> MaybeUsage = IoStore->GetCacheUsage(UsageArgs);
		if (!MaybeUsage.IsOk())
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "iostore.CacheUsage failed: %ls", *MaybeUsage.Status().ToString());
			return;
		}

		const FOnDemandCacheUsage CacheUsage = MaybeUsage.ConsumeValueOrDie();

		UE_LOGF(LogIoStoreOnDemand, Display, "iostore.CacheUsage");

		TUtf8StringBuilder<256> Sb;
		Sb << UTF8TEXTVIEW("InstallCache: ") << CacheUsage.InstallCache;
		UE_LOGF(LogIoStoreOnDemand, Display, "%s", Sb.ToString());

		Sb.Reset();
		Sb << UTF8TEXTVIEW("PrunePending:");
		for (const FOnDemandInstallCacheUsage::FCasUsage& CasUsage : CacheUsage.InstallCache.CasUsage)
		{
			if (CasUsage.IsValid())
			{
				Sb.Appendf(" %ls=%s", LexToString(CasUsage.CasType), IoStore->IsInstallCachePrunePending(CasUsage.CasType) ? "True" : "False");
			}
		}
		UE_LOGF(LogIoStoreOnDemand, Display, "%s", Sb.ToString());

		Sb.Reset();
		Sb << UTF8TEXTVIEW("StreamingCache: ") << CacheUsage.StreamingCache;
		UE_LOGF(LogIoStoreOnDemand, Display, "%s", Sb.ToString());

		IoStore->DumpMountedContainersToLog();
	}
	else
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Print cache usage failed, reason 'I/O store on-demand module not initialized'");
	}
}

////////////////////////////////////////////////////////////////////////////////
static void MountUrl(const TArray<FString>& Args)
{
	UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore();
	if (IoStore == nullptr)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to load I/O store on-demand module.");
		return;
	}

	if (Args.Num() < 1)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Not enough arguments.");
		return;
	}

	FString Url = Args[0];
	Url.TrimQuotesInline();

	FStringView TocRelativeUrl;
	TIoStatusOr<FName> HostGroupName = RegisterHostAndSplitTocUrl(*IoStore, Url, TocRelativeUrl);
	if (HostGroupName.IsOk() == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "%ls", *HostGroupName.Status().ToString());
		return;
	}

	const FString& MountId = Args.Num() > 1 ? Args[1] : Url; 

	IoStore->Mount(
		FOnDemandMountArgs
		{
			.MountId = MountId,
			.TocRelativeUrl = FString(TocRelativeUrl),
			.HostGroupName = HostGroupName.ConsumeValueOrDie()
		},
		[](FOnDemandMountResult MountResult)
		{
			MountResult.LogResult();
		});
}

////////////////////////////////////////////////////////////////////////////////
static void MountFile(const TArray<FString>& Args)
{
	UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore();
	if (IoStore == nullptr)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to load I/O store on-demand module.");
		return;
	}

	if (Args.Num() < 2)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Not enough arguments.");
		return;
	}

	TArray<FOnDemandMountArgs> AllMountArgs;
	FString FilenameOrWildcard = Args[0];
	FilenameOrWildcard.TrimQuotesInline();
	TArray<FString> FilePaths;

	const FString ContentDir = FString::Printf(TEXT("%sPaks/"), *FPaths::ProjectContentDir());
	IFileManager& Ifm = IFileManager::Get();
	Ifm.IterateDirectoryRecursively(
		*ContentDir,
		[&FilenameOrWildcard, &FilePaths, &ContentDir](const TCHAR* FilenameOrDirectory, bool bIsDirectory)
		{
			if (bIsDirectory == false)
			{
				FString FilePath(FilenameOrDirectory);
				if (FPathViews::GetExtension(FilePath) == TEXT("uondemandtoc"))
				{
					FStringView Filename = FPathViews::GetBaseFilename(FilePath);
					if (Filename == FilenameOrWildcard || FString(Filename).MatchesWildcard(FilenameOrWildcard))
					{
						FilePaths.Add(FilenameOrDirectory);
					}
				}
			}
			return true;
		});

	if (FilePaths.IsEmpty())
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to find any on-demand TOC file(s) matching '%ls'", *FilenameOrWildcard);
		return;
	}

	FString HostPath = Args[1];
	HostPath.TrimQuotesInline();
	FStringView TocRelativeUrl;
	TIoStatusOr<FName> HostResult = RegisterHostAndSplitTocUrl(*IoStore, HostPath, TocRelativeUrl);
	if (HostResult.IsOk() == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "%ls", *HostResult.Status().ToString());
		return;
	}

	const FName HostGroupName = HostResult.ConsumeValueOrDie();

	const FString& MountId = Args.Num() > 2 ? Args[2] : FilePaths[0];
	for (const FString& FilePath : FilePaths)
	{
		FOnDemandMountArgs& MountArgs	= AllMountArgs.AddDefaulted_GetRef();
		MountArgs.FilePath				= FilePath;
		MountArgs.HostGroupName			= HostGroupName;
		MountArgs.TocRelativeUrl		= TocRelativeUrl;
		MountArgs.MountId				= MountId;
	}

	if (AllMountArgs.IsEmpty())
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to parse mount arguments");
		return;
	}

	for (FOnDemandMountArgs& MountArgs : AllMountArgs)
	{
		IoStore->Mount(
			MoveTemp(MountArgs),
			[](FOnDemandMountResult MountResult)
			{
				MountResult.LogResult();
			});
	}
}

////////////////////////////////////////////////////////////////////////////////
static void InstallPackage(const TArray<FString>& Args)
{
	UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore();
	if (IoStore == nullptr)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to load I/O store on-demand module.");
		return;
	}

	if (Args.Num() < 1)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Not enough arguments.");
		return;
	}

	EOnDemandInstallOptions Options = EOnDemandInstallOptions::InstallSoftReferences;
	for (int32 Idx = 1; Idx < Args.Num(); ++Idx)
	{
		if (Args[Idx] == TEXT("-CountIdenticalChunksOnce"))
		{
			Options |= EOnDemandInstallOptions::CountIdenticalChunksOnce;
		}
		else if (Args[Idx] == TEXT("-AllowBackgroundDownload"))
		{
			Options |= EOnDemandInstallOptions::AllowBackgroundDownload;
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Unrecognized argument '%ls'. Usage: iostore.InstallPackage <PackageName> [-CountIdenticalChunksOnce] [-AllowBackgroundDownload]", *Args[Idx]);
			return;
		}
	}

	FString PackageName = Args[0];
	PackageName.TrimQuotesInline();
	FPackageId PackageId;
	if (FPackageName::IsValidLongPackageName(PackageName))
	{
		PackageId = FPackageId::FromName(FName(*PackageName));
	}

	if (PackageId.IsValid() == false)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Invalid package name '%ls'", *PackageName);
		return;
	}

	static FOnDemandContentHandle DefaultContentHandle = FOnDemandContentHandle::Create(UE::FSharedString(TEXT("ConsoleCommand")));

	FOnDemandInstallArgs InstallArgs;
	InstallArgs.PackageIds.Add(PackageId);
	InstallArgs.ContentHandle = DefaultContentHandle;
	InstallArgs.Options = Options;

	IoStore->Install(
		MoveTemp(InstallArgs),
		[PackageName = MoveTemp(PackageName)](FOnDemandInstallResult InstallResult)
		{
			if (InstallResult.IsOk())
			{
				UE_LOGF(LogIoStoreOnDemand, Log, "Successfully installed package '%ls', ContentSize=%.2lf MiB, InstallSize=%.2lf MiB", *PackageName,
					double(InstallResult.Progress.TotalContentSize) / 1024.0 / 1024.0, double(InstallResult.Progress.TotalInstallSize) / 1024.0 / 1024.0);
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to install package '%ls', reason '%ls'",
					*PackageName, *LexToString(InstallResult.Error.GetValue()));
			}
		});
}

////////////////////////////////////////////////////////////////////////////////
static void InstallTags(const TArray<FString>& Args)
{
	UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore();
	if (IoStore == nullptr)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to load I/O store on-demand module.");
		return;
	}

	FOnDemandInstallArgs InstallArgs;
	InstallArgs.Options = EOnDemandInstallOptions::InstallSoftReferences;
	for (const FString& Arg : Args)
	{
		if (FString MountId; FParse::Value(*Arg, TEXT("MountId="), MountId))
		{
			InstallArgs.MountId = MoveTemp(MountId);
		}
		else if (Arg == TEXT("-CountIdenticalChunksOnce"))
		{
			InstallArgs.Options |= EOnDemandInstallOptions::CountIdenticalChunksOnce;
		}
		else if (Arg == TEXT("-AllowBackgroundDownload"))
		{
			InstallArgs.Options |= EOnDemandInstallOptions::AllowBackgroundDownload;
		}
		else
		{
			InstallArgs.TagSets.Add(Arg.TrimQuotes());
		}
	}

	if (InstallArgs.TagSets.IsEmpty())
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Usage: iostore.InstallTags [MountId=<MountId>] [-CountIdenticalChunksOnce] [-AllowBackgroundDownload] <Tag> [Tag...]");
		return;
	}

	static FOnDemandContentHandle DefaultContentHandle = FOnDemandContentHandle::Create(UE::FSharedString(TEXT("ConsoleCommand")));

	FString Tags = FString::Join(InstallArgs.TagSets, TEXT(" "));
	InstallArgs.ContentHandle = DefaultContentHandle;

	IoStore->Install(
		MoveTemp(InstallArgs),
		[Tags = MoveTemp(Tags)](FOnDemandInstallResult InstallResult)
		{
			if (InstallResult.IsOk())
			{
				UE_LOGF(LogIoStoreOnDemand, Log, "Successfully installed tags '%ls', ContentSize=%.2lf MiB, InstallSize=%.2lf MiB", *Tags,
					double(InstallResult.Progress.TotalContentSize) / 1024.0 / 1024.0, double(InstallResult.Progress.TotalInstallSize) / 1024.0 / 1024.0);
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Failed to install tags '%ls', reason '%ls'",
					*Tags, *LexToString(InstallResult.Error.GetValue()));
			}
		});
}

////////////////////////////////////////////////////////////////////////////////
static void DryRunInstall(const TArray<FString>& Args)
{
	UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore();
	if (IoStore == nullptr)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to load I/O store on-demand module.");
		return;
	}

	FOnDemandInstallArgs InstallArgs;
	bool bKeepPinned = false;
	for (const FString& Arg : Args)
	{
		const FString Value = Arg.TrimQuotes();
		if (FString MountId; FParse::Value(*Value, TEXT("MountId="), MountId))
		{
			InstallArgs.MountId = MoveTemp(MountId);
		}
		else if (Value == TEXT("-KeepPinned"))
		{
			bKeepPinned = true;
		}
		else if (Value.StartsWith(TEXT("/")))
		{
			if (FPackageName::IsValidLongPackageName(Value) == false)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Invalid package name '%ls'", *Value);
				return;
			}
			InstallArgs.PackageIds.Add(FPackageId::FromName(FName(*Value)));
		}
		else
		{
			InstallArgs.TagSets.Add(Value);
		}
	}

	if (InstallArgs.TagSets.IsEmpty() && InstallArgs.PackageIds.IsEmpty())
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Usage: iostore.DryRunInstall [MountId=<MountId>] [-KeepPinned] <Tag | /Package/Name> [...]");
		return;
	}

	// With -KeepPinned the cached part of the content stays pinned by this handle, as it would for a caller that dry
	// runs and installs with the same handle
	if (bKeepPinned)
	{
		static FOnDemandContentHandle KeepPinnedHandle = FOnDemandContentHandle::Create(UE::FSharedString(TEXT("DryRunConsoleCommand")));
		InstallArgs.ContentHandle = KeepPinnedHandle;
	}

	InstallArgs.Options = EOnDemandInstallOptions::InstallSoftReferences | EOnDemandInstallOptions::CallbackOnGameThread;

	IoStore->DryRunInstall(
		MoveTemp(InstallArgs),
		[Content = FString::Join(Args, TEXT(" "))](FOnDemandDryRunResult Result)
		{
			if (Result.IsOk() == false)
			{
				UE_LOGF(LogIoStoreOnDemand, Error, "Dry run install of '%ls' failed, reason '%ls'", *Content, *LexToString(Result.Error.GetValue()));
				return;
			}

			UE_LOGF(LogIoStoreOnDemand, Display, "Dry run install of '%ls': ContentSize=%.2lf MiB, DownloadSize=%.2lf MiB",
				*Content, double(Result.Progress.TotalContentSize) / 1024.0 / 1024.0, double(Result.Progress.TotalInstallSize) / 1024.0 / 1024.0);

			for (const FOnDemandInstallCacheEstimate& Estimate : Result.InstallCaches)
			{
				if (Estimate.CasType != EOnDemandInstallCasType::None)
				{
					UE_LOGF(LogIoStoreOnDemand, Display, "  CAS=%ls, DownloadSize=%.2lf MiB, EvictSize=%.2lf MiB, WouldFail=%ls",
						LexToString(Estimate.CasType),
						double(Estimate.DownloadSize) / 1024.0 / 1024.0,
						double(Estimate.EvictSize) / 1024.0 / 1024.0,
						Estimate.bWouldFail ? TEXT("True") : TEXT("False"));
				}
			}
		});
}

////////////////////////////////////////////////////////////////////////////////
static void VerifyCache()
{
	UE::IoStore::IOnDemandIoStore* IoStore = UE::IoStore::TryGetOnDemandIoStore();
	if (IoStore == nullptr)
	{
		UE_LOGF(LogIoStoreOnDemand, Error, "Failed to load I/O store on-demand module.");
		return;
	}

	IoStore->Verify([](FOnDemandVerifyCacheResult&& VerifyResult)
	{
		if (VerifyResult.IsOk())
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "Install cache verified OK!");
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Verify install cache failed, reason '%ls'",
				*LexToString(VerifyResult.Error.GetValue()));
		}
	});
}

////////////////////////////////////////////////////////////////////////////////
static FAutoConsoleCommand PurgeCacheCommand(
	TEXT("iostore.PurgeInstallCache"),
	TEXT("Purge On Demand Install Cache"),
	FConsoleCommandWithArgsDelegate::CreateStatic(PurgeInstallCache),
	ECVF_Cheat);

static FAutoConsoleCommand DefragCacheCommand(
	TEXT("iostore.DefragInstallCache"),
	TEXT("Defragment On Demand Install Cache"),
	FConsoleCommandWithArgsDelegate::CreateStatic(DefragInstallCache),
	ECVF_Cheat);

static FAutoConsoleCommand ResizeCacheCommand(
	TEXT("iostore.ResizeInstallCache"),
	TEXT("[CasType] <DiskQuotaBytes> - Set and persist the disk quota of an On Demand Install Cache, at least the MinDiskQuota iostore.CacheUsage reports. Replaces the configured DiskQuota, including -Iad.<Cache>.DiskQuota=, until iostore.ResetInstallCacheSize"),
	FConsoleCommandWithArgsDelegate::CreateStatic(ResizeInstallCache),
	ECVF_Cheat);

static FAutoConsoleCommand ResetCacheSizeCommand(
	TEXT("iostore.ResetInstallCacheSize"),
	TEXT("[CasType] - Return an On Demand Install Cache to its configured disk quota (MinDiskQuota in iostore.CacheUsage) and persist it"),
	FConsoleCommandWithArgsDelegate::CreateStatic(ResetInstallCacheSize),
	ECVF_Cheat);

static FAutoConsoleCommand PruneCacheCommand(
	TEXT("iostore.PruneInstallCache"),
	TEXT("<CasType> <MountId> [MountId...] - Drop every chunk of an On Demand Install Cache that is neither in a container mounted with one of the MountIds nor referenced, and compact what is left in order. Every MountId must be mounted, or waiting on an encryption key or host group to finish mounting. Clears PrunePending in iostore.CacheUsage"),
	FConsoleCommandWithArgsDelegate::CreateStatic(PruneInstallCache),
	ECVF_Cheat);

static FAutoConsoleCommand PrintCacheUsageCommand(
	TEXT("iostore.CacheUsage"),
	TEXT("print cache usage"),
	FConsoleCommandWithArgsDelegate::CreateStatic(PrintCacheUsage),
	ECVF_Cheat);

static FAutoConsoleCommand MountUrlCommand(
	TEXT("iostore.MountUrl"),
	TEXT("<URL> [MountId] - MountId defaults to the URL"),
	FConsoleCommandWithArgsDelegate::CreateStatic(MountUrl));

static FAutoConsoleCommand MountFileCommand(
	TEXT("iostore.MountFile"),
	TEXT("<Filename|Wildcard> <HostPath> [MountId] - MountId defaults to the first matching file path"),
	FConsoleCommandWithArgsDelegate::CreateStatic(MountFile));

static FAutoConsoleCommand InstallPackageCommand(
	TEXT("iostore.InstallPackage"),
	TEXT("<PackageName> [-CountIdenticalChunksOnce] [-AllowBackgroundDownload]"),
	FConsoleCommandWithArgsDelegate::CreateStatic(InstallPackage));

static FAutoConsoleCommand InstallTagsCommand(
	TEXT("iostore.InstallTags"),
	TEXT("[MountId=<MountId>] [-CountIdenticalChunksOnce] [-AllowBackgroundDownload] <Tag> [Tag...] - Install the packages in these tag sets of the mounted containers, or of the containers mounted with MountId"),
	FConsoleCommandWithArgsDelegate::CreateStatic(InstallTags));

static FAutoConsoleCommand DryRunInstallCommand(
	TEXT("iostore.DryRunInstall"),
	TEXT("[MountId=<MountId>] [-KeepPinned] <Tag | /Package/Name> [...] - Log what installing the content would download into each install cache, evict, and whether it would fail. -KeepPinned keeps the cached part pinned by a console handle"),
	FConsoleCommandWithArgsDelegate::CreateStatic(DryRunInstall));

static FAutoConsoleCommand VerifyCacheCommand(
	TEXT("iostore.VerifyCache"),
	TEXT("Verifies the cache chunks against the mounted container TOCs"),
	FConsoleCommandDelegate::CreateStatic(VerifyCache),
	ECVF_Cheat);

} // namespace Commands
#endif // !UE_BUILD_SHIPPING

////////////////////////////////////////////////////////////////////////////////
FUtf8StringBuilderBase& operator<<(FUtf8StringBuilderBase& Sb, const FOnDemandInstallCacheUsage::FCasUsage& CasUsage)
{
	if (!CasUsage.IsValid())
	{
		return Sb;
	}

	Sb.Appendf("CAS=%ls, MaxSize=%.2lf MiB, TotalSize=%.2lf MiB, ReferencedBlockSize=%.2lf MiB, ReferencedSize=%.2lf MiB, FragmentedChunksSize=%.2lf MiB, DiskQuota=%.2lf MiB, MinDiskQuota=%.2lf MiB",
		LexToString(CasUsage.CasType),
		double(CasUsage.MaxSize) / 1024.0 / 1024.0,
		double(CasUsage.TotalSize) / 1024.0 / 1024.0,
		double(CasUsage.ReferencedBlockSize) / 1024.0 / 1024.0,
		double(CasUsage.ReferencedSize) / 1024.0 / 1024.0,
		double(CasUsage.FragmentedChunksSize) / 1024.0 / 1024.0,
		double(CasUsage.DiskQuota) / 1024.0 / 1024.0,
		double(CasUsage.MinDiskQuota) / 1024.0 / 1024.0);

	return Sb;
}

FUtf8StringBuilderBase& operator<<(FUtf8StringBuilderBase& Sb, const FOnDemandInstallCacheUsage& CacheUsage)
{
	for (const FOnDemandInstallCacheUsage::FCasUsage& CasUsage : CacheUsage.CasUsage)
	{
		Sb << CasUsage << TEXTVIEW("\n");
	}

	return Sb;
}

////////////////////////////////////////////////////////////////////////////////
FUtf8StringBuilderBase& operator<<(FUtf8StringBuilderBase& Sb, const FOnDemandStreamingCacheUsage& CacheUsage)
{
	Sb.Appendf("MaxSize=%.2lf MiB, TotalSize=%.2lf MiB",
		double(CacheUsage.MaxSize) / 1024.0 / 1024.0, double(CacheUsage.TotalSize) / 1024.0 / 1024.0);
	return Sb;
}

////////////////////////////////////////////////////////////////////////////////
class FIoStoreOnDemandCoreModule final
	: public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	void HandleModularFeatureRegistered(const FName& Type, IModularFeature* ModularFeature);
};
IMPLEMENT_MODULE(UE::IoStore::FIoStoreOnDemandCoreModule, IoStoreOnDemandCore);

////////////////////////////////////////////////////////////////////////////////
void FIoStoreOnDemandCoreModule::HandleModularFeatureRegistered(const FName& Type, IModularFeature* ModularFeature)
{
	if (Type != IOnDemandIoStoreFactory::FeatureName || GOnDemandIoStore != nullptr)
	{
		return;
	}

	IOnDemandIoStoreFactory* Factory	= static_cast<IOnDemandIoStoreFactory*>(ModularFeature);
	IOnDemandIoStore* IoStore			= Factory->CreateInstance();

	if (IoStore == nullptr)
	{
		UE_LOGF(LogIoStoreOnDemand, Warning, "I/O store on-demand disabled, reason '%ls'", TEXT("Failed to create I/O store"));
		return;
	}

	if (FIoStatus Status = IoStore->Initialize(); !Status.IsOk())
	{
		Factory->DestroyInstance(IoStore);

		if (Status.GetErrorCode() == EIoErrorCode::Disabled || Status.GetErrorCode() == EIoErrorCode::NotFound)
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "I/O store on-demand disabled, reason '%ls'", *Status.ToString());
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "I/O store on-demand disabled, reason '%ls'", *Status.ToString());
		}
		return;
	}
	#if !UE_IAS_CUSTOM_INITIALIZATION
	if (FIoStatus Status = IoStore->InitializePostHotfix(); !Status.IsOk())
	{
		if (Status.GetErrorCode() == EIoErrorCode::Disabled || Status.GetErrorCode() == EIoErrorCode::NotFound)
		{
			UE_LOGF(LogIoStoreOnDemand, Log, "I/O store post hotfix initialization failed, reason '%ls'", *Status.ToString());
		}
		else
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "I/O store post hotfix initialization failed, reason '%ls'", *Status.ToString());
		}
	}
	#endif
	GOnDemandIoStore = IoStore;
	IModularFeatures::Get().OnModularFeatureRegistered().RemoveAll(this);
}

void FIoStoreOnDemandCoreModule::StartupModule()
{
	IModularFeatures& Features = IModularFeatures::Get();
	if (Features.GetModularFeatureImplementationCount(IOnDemandIoStoreFactory::FeatureName) > 0)
	{
		IModularFeature* Feature = Features.GetModularFeatureImplementation(IOnDemandIoStoreFactory::FeatureName, 0);
		HandleModularFeatureRegistered(IOnDemandIoStoreFactory::FeatureName, Feature);
	}
	else
	{
		Features.OnModularFeatureRegistered().AddRaw(this, &FIoStoreOnDemandCoreModule::HandleModularFeatureRegistered);
	}
}

void FIoStoreOnDemandCoreModule::ShutdownModule()
{
	IOnDemandIoStore* ToDestroy = nullptr;
	Swap(ToDestroy, GOnDemandIoStore);

	if (ToDestroy == nullptr)
	{
		return;
	}

	IModularFeatures& Features = IModularFeatures::Get();
	if (Features.GetModularFeatureImplementationCount(IOnDemandIoStoreFactory::FeatureName) > 0)
	{
		IModularFeature* Feature			= Features.GetModularFeatureImplementation(IOnDemandIoStoreFactory::FeatureName, 0);
		IOnDemandIoStoreFactory* Factory	= static_cast<IOnDemandIoStoreFactory*>(Feature);

		Factory->DestroyInstance(ToDestroy);
	}
	IModularFeatures::Get().OnModularFeatureRegistered().RemoveAll(this);
}

////////////////////////////////////////////////////////////////////////////////
IOnDemandIoStore* TryGetOnDemandIoStore()
{
	return GOnDemandIoStore;
}

////////////////////////////////////////////////////////////////////////////////
IOnDemandIoStore& GetOnDemandIoStore()
{
	check(GOnDemandIoStore != nullptr);
	return *GOnDemandIoStore;
}

////////////////////////////////////////////////////////////////////////////////
TIoStatusOr<EOnDemandTocContainerTypes> GetOnDemandTocContainerTypes(const FString& TocPath)
{
	using namespace UE::IoStore::Serialization;
	using namespace UE::IoStore::Serialization::V2;

	TIoStatusOr<FOnDemandTocReader> MaybeReader = FOnDemandTocReader::Read(TocPath);
	if (!MaybeReader.IsOk())
	{
		return MaybeReader.Status();
	}

	EOnDemandTocContainerTypes Types = EOnDemandTocContainerTypes::None;
	for (const FOnDemandContainerEntry& ContainerEntry : MaybeReader.ValueOrDie().Containers())
	{
		const EOnDemandContainerEntryFlags Flags = static_cast<EOnDemandContainerEntryFlags>(ContainerEntry.ContainerFlags);
		if (EnumHasAnyFlags(Flags, EOnDemandContainerEntryFlags::InstallOnDemand))
		{
			Types |= EOnDemandTocContainerTypes::InstallOnDemand;
		}
		else if (EnumHasAnyFlags(Flags, EOnDemandContainerEntryFlags::StreamOnDemand))
		{
			Types |= EOnDemandTocContainerTypes::StreamOnDemand;
		}
	}
	return Types;
}

FName IOnDemandIoStoreFactory::FeatureName = FName("OnDemandIoStoreFactory");

////////////////////////////////////////////////////////////////////////////////
TIoStatusOr<FOnDemandIsOnDemandResult> IOnDemandIoStore::GetIsOnDemand(const FOnDemandIsOnDemandArgs& Args) const
{
	FOnDemandIsOnDemandResult Result;
	FIoStatus Status = GetIsOnDemand(MakeConstArrayView(&Args, 1), MakeArrayView(&Result, 1));
	if (Status.IsOk())
	{
		return TIoStatusOr<FOnDemandIsOnDemandResult>(MoveTemp(Result));
	}

	return Status;
}

} // namespace UE::IoStore

////////////////////////////////////////////////////////////////////////////////
