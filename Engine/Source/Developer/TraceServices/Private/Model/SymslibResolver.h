// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "HAL/Platform.h"

// We currently only have symslib available on selected platforms.
#if PLATFORM_DESKTOP
	#define UE_SYMSLIB_AVAILABLE 1
#else
	#define UE_SYMSLIB_AVAILABLE 0
#endif

#if UE_SYMSLIB_AVAILABLE

#include "Async/MappedFileHandle.h"
#include "Async/TaskGraphInterfaces.h"
#include "HAL/CriticalSection.h"
#include "symslib.h"

// TraceServices
#include "Common/PagedArray.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Modules.h"

#include <atomic>

DECLARE_LOG_CATEGORY_EXTERN(LogSymslib, Log, All);

namespace TraceServices
{

class FSymslibResolver
{
public:
	typedef TArray<TTuple<uint64, FResolvedSymbol*>> SymbolArray;

	FSymslibResolver(IAnalysisSession& InSession, IResolvedSymbolFilter& InSymbolFilter);
	UE_NONCOPYABLE(FSymslibResolver)
	~FSymslibResolver();

	//////////////////////////////////////////////////
	// API used by the ModuleProvider

	void QueueModuleLoad(const uint8* ImageId, uint32 ImageIdSize, FModule* Module);
	void QueueModuleReload(FModule* Module, const TCHAR* Path, TFunction<void(SymbolArray&)> ResolveOnSuccess);
	void QueueSymbolResolve(uint64 Address, FResolvedSymbol* Symbol);
	void OnAnalysisComplete();
	void GetStats(IModuleProvider::FStats* OutStats) const;
	bool HasFinishedResolving() const;
	void EnumerateSymbolSearchPaths(TFunctionRef<void(FStringView Path)> Callback) const;
	bool GetSourceFileChecksum(const FResolvedSymbol& Symbol, FSourceFileChecksum& OutChecksum) const;
	void EnumerateSourceFileChecksums(TFunctionRef<void(const TCHAR* Module, const TCHAR* File, const FSourceFileChecksum& Checksum)> Callback) const;
	bool GetModuleFiles(const FModule& Module, TConstArrayView<uint8>& OutImageId, FString& OutBinaryPath) const;
	const FModule* GetModuleForAddress(uint64 Address) const;

	//////////////////////////////////////////////////

private:
	struct FSymsSymbol
	{
		const char* Name;
	};

	struct FSymsUnit
	{
		SYMS_SpatialMap1D ProcMap;
		SYMS_String8Array FileTable;
		SYMS_LineTable    LineTable;
		SYMS_SpatialMap1D LineMap;
		FSourceFileChecksum* FileChecksums;
	};

	struct FSymsInstance
	{
		TArray<SYMS_Arena*> Arenas;
		TArray<FSymsUnit>   Units;
		SYMS_SpatialMap1D   UnitMap;
		SYMS_SpatialMap1D   StrippedMap;
		FSymsSymbol*        StrippedSymbols;
		uint64              DefaultBase;
	};

	struct FModuleEntry
	{
		FModule* Module;
		TArray<uint8> ImageId;
		FSymsInstance Instance;
		mutable FRWLock FilesLock;
		// Keys view the null-terminated file names of resolved symbols, which are stored for the whole session.
		TMap<FStringView, FSourceFileChecksum> FileChecksums;
		// The binary matched with the debug info; set before the status becomes Loaded.
		FString BinaryPath;
	};

	struct FQueuedAddress
	{
		uint64 Address;
		FResolvedSymbol* Target;
	};

	enum : uint32 {
		MaxNameLen = 512,
		QueuedAddressLength = 2048,
		SymbolTasksInParallel = 8
	};

	/**
	 * Checks if there are no modules in flight and that the queue has reached
	 * the threshold for dispatching. Note that is up to the caller to synchronize.
	 */
	void MaybeDispatchQueuedAddresses();
	/**
	 * Dispatches the currently queued addresses to be resolved. Note that is up to the caller to synchronize.
	 */
	void DispatchQueuedAddresses();

	FModuleEntry* GetModuleEntry(const FModule* Module) const;
	FModuleEntry* GetModuleEntryForAddress(uint64 Address) const;

	void ResolveSymbols(TArrayView<FQueuedAddress>& QueuedWork);

	void LoadModuleTracked(FModuleEntry* Entry, FStringView OverrideSearchPath);
	EModuleStatus LoadModule(FModuleEntry* Entry, FStringView SearchPathView, FStringBuilderBase& OutStatusMessage) const;

	void UpdateResolvedSymbol(FResolvedSymbol& Symbol, ESymbolQueryResult Result, const TCHAR* Module, const TCHAR* Name, const TCHAR* File, uint32 Line);

	void ResolveSymbolTracked(uint64 Address, FResolvedSymbol& Target, class FSymbolStringAllocator& StringAllocator);
	bool ResolveSymbol(uint64 Address, FResolvedSymbol& Target, FSymbolStringAllocator& StringAllocator, FModuleEntry* Entry);

	static void RecordFileChecksum(FModuleEntry& Entry, const TCHAR* File, const FSourceFileChecksum& Checksum);
	void WaitForTasks();
	void UpdateSessionInfo() const;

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

	FCriticalSection SymbolsQueueLock;
	TArray<FQueuedAddress, TInlineAllocator<QueuedAddressLength>> ResolveQueue;
	std::atomic<uint32> TasksInFlight = 0;
	FCriticalSection CleanupLock;
	FGraphEventRef CleanupTask;
	FGraphEventRef ModuleReloadTask;
	std::atomic<bool> CancelTasks = false;

	mutable FString Platform;
	mutable FString AppName;

	std::atomic<uint32> ModulesDiscovered = 0;
	std::atomic<uint32> ModulesFailed = 0;
	std::atomic<uint32> ModulesLoaded = 0;
	std::atomic<uint32> AlreadyResolvedSymbols = 0;
	std::atomic<uint32> NoModuleSymbols = 0;
	std::atomic<uint64> SymbolBytesAllocated = 0;
	std::atomic<uint64> SymbolBytesWasted = 0;
};

} // namespace TraceServices

#endif //UE_SYMSLIB_AVAILABLE
