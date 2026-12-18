// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "HAL/Platform.h"

#if PLATFORM_WINDOWS

#include "Containers/Array.h"
#include "Containers/Queue.h"
#include "HAL/CriticalSection.h"
#include "HAL/Runnable.h"
#include "Misc/PathViews.h"
#include "Misc/StringBuilder.h"

// TraceServices
#include "Common/PagedArray.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Modules.h"

#include <atomic>

DECLARE_LOG_CATEGORY_EXTERN(LogDbgHelp, Log, All);

namespace TraceServices
{

class FDbgHelpResolver : public FRunnable
{
public:
	typedef TArray<TTuple<uint64, FResolvedSymbol*>> SymbolArray;

	FDbgHelpResolver(IAnalysisSession& InSession, IResolvedSymbolFilter& InSymbolFilter);
	UE_NONCOPYABLE(FDbgHelpResolver)
	virtual ~FDbgHelpResolver();

	void Start();

	//////////////////////////////////////////////////
	// API used by the ModuleProvider

	void QueueModuleLoad(const uint8* ImageId, uint32 ImageIdSize, FModule* Module);
	void QueueModuleReload(FModule* Module, const TCHAR* Path, TFunction<void(SymbolArray&)> ResolveOnSuccess);
	void QueueSymbolResolve(uint64 Address, FResolvedSymbol* Symbol);
	void OnAnalysisComplete();
	void GetStats(IModuleProvider::FStats* OutStats) const;
	bool HasFinishedResolving() const;
	void EnumerateSymbolSearchPaths(TFunctionRef<void(FStringView Path)> Callback) const;
	bool GetSourceFileChecksum(const FResolvedSymbol& Symbol, FSourceFileChecksum& OutChecksum) const
	{
		return false;
	}
	void EnumerateSourceFileChecksums(TFunctionRef<void(const TCHAR* Module, const TCHAR* File, const FSourceFileChecksum& Checksum)> Callback) const
	{
	}
	bool GetModuleFiles(const FModule& Module, TConstArrayView<uint8>& OutImageId, FString& OutBinaryPath) const
	{
		return false;
	}
	const FModule* GetModuleForAddress(uint64 Address) const;

	//////////////////////////////////////////////////

private:
	struct FModuleEntry
	{
		FModule* Module;
		TArray<uint8> ImageId;
	};

	struct FQueuedAddress
	{
		uint64 Address;
		FResolvedSymbol* Target;
	};

	struct FQueuedModule
	{
		FModule* Module;
		const TCHAR* Path;
		TArrayView<const uint8> ImageId;
	};

	enum : uint32 {
		MaxNameLen = 512,
	};

	bool SetupSyms();
	void FreeSyms() const;
	virtual uint32 Run() override;
	virtual void Stop() override;

	FModuleEntry* GetModuleEntry(const FModule* Module) const;
	FModuleEntry* GetModuleEntryForAddress(uint64 Address) const;

	void LoadModuleSymbols(FModule* Module, const TCHAR* Path, const TArrayView<const uint8> ImageId);

	void UpdateResolvedSymbol(FResolvedSymbol& Symbol, ESymbolQueryResult Result, const TCHAR* Module, const TCHAR* Name, const TCHAR* File, uint32 Line);

	void ResolveSymbolTracked(uint64 Address, FResolvedSymbol& Target);
	bool ResolveSymbol(uint64 Address, FResolvedSymbol& Target, const FModuleEntry* Entry);

private:
	IAnalysisSession& Session;
	IResolvedSymbolFilter& SymbolFilter;

	mutable FRWLock CustomSymbolSearchPathsLock;
	TArray<FString> CustomSymbolSearchPaths; // search paths added by user from UI in the current session
	TArray<FString> ConfigSymbolSearchPaths; // search paths specified in environment variables and config files

	mutable FRWLock ModulesLock;
	TPagedArray<FModuleEntry> Modules;
	TArray<FModuleEntry*> SortedModules;
	TMap<FModule*, FModuleEntry*> ModuleMap;

	TQueue<FQueuedModule, EQueueMode::Mpsc> LoadSymbolsQueue;
	TQueue<FQueuedAddress, EQueueMode::Mpsc> ResolveQueue;

	bool bRunWorkerThread = false;
	bool bDrainThenStop = false;
	FRunnableThread* Thread = nullptr;

	UPTRINT Handle = 0;

	std::atomic<uint32> ModulesDiscovered = 0;
	std::atomic<uint32> ModulesFailed = 0;
	std::atomic<uint32> ModulesLoaded = 0;
	std::atomic<uint32> AlreadyResolvedSymbols = 0;
	std::atomic<uint32> NoModuleSymbols = 0;
};

} // namespace TraceServices

#endif // PLATFORM_WINDOWS
