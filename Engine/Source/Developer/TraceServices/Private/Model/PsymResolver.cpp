// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PsymResolver.h"

// TraceServices
#include "Common/SymbolHelper.h"

#include "Algo/ForEach.h"
#include "Algo/Sort.h"
#include "Containers/Queue.h"
#include "Containers/StringFwd.h"
#include "Containers/StringView.h"
#include "HAL/PlatformProcess.h"
#include "HAL/RunnableThread.h"
#include "Logging/LogMacros.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Misc/PathViews.h"
#include "Misc/ScopeLock.h"
#include "Misc/ScopeRWLock.h"
#include "Misc/StringBuilder.h"

// TraceServices
#include "Common/SymbolStringAllocator.h"
#include "TraceServices/Model/AnalysisSession.h"

#include <atomic>

////////////////////////////////////////////////////////////////////////////////////////////////////

DEFINE_LOG_CATEGORY(LogPsymResolver);

namespace TraceServices
{

static const TCHAR* GUnknownModuleTextPsym = TEXT("Unknown");
static const TCHAR* GUnknownSymbolTextPsym = TEXT("Unknown");
static const TCHAR* GUnknownSourceFileTextPsym = TEXT("Unknown");

////////////////////////////////////////////////////////////////////////////////////////////////////

FPsymResolver::FPsymResolver(IAnalysisSession& InSession, IResolvedSymbolFilter& InSymbolFilter)
	: Session(InSession)
	, SymbolFilter(InSymbolFilter)
	, Modules(InSession.GetLinearAllocator(), 128)
{
	// Setup search paths. Paths are searched in the following order:
	// 1. Any new path entered by the user this session
	// 2. Path of the executable (if available)
	// 3. Paths from UE_INSIGHTS_SYMBOL_PATH environment variable
	// 4. Paths from _NT_SYMBOL_PATH environment variable
	// 5. Paths from the user configuration file

	// Get the pre-configured symbol search paths (environment variables + user configuration file).
	FSymbolHelper::GetSymbolSearchPaths(LogPsymResolver, ConfigSymbolSearchPaths);

	Start();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FPsymResolver::~FPsymResolver()
{
	bRunWorkerThread = false;
	if (Thread)
	{
		Thread->WaitForCompletion();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::QueueModuleLoad(const uint8* ImageId, uint32 ImageIdSize, FModule* Module)
{
	check(Module != nullptr);
	ensure(GetModuleEntry(Module) == nullptr);

	FWriteScopeLock _(ModulesLock);

	const FStringView ModuleName = FPathViews::GetCleanFilename(Module->FullName);

	// Add the new module entry.
	FModuleEntry* Entry = &Modules.PushBack();
	Entry->Module = Module;
	Entry->Base = Module->Base;
	Entry->Size = Module->Size;
	Entry->Name = Session.StoreString(ModuleName);
	Entry->Path = Session.StoreString(Module->FullName);
	Entry->ImageId = TArray<uint8>(ImageId, ImageIdSize);

	// Sort list according to base address.
	SortedModules.Add(Entry);
	Algo::Sort(SortedModules, [](const FModuleEntry* Lhs, const FModuleEntry* Rhs) { return Lhs->Base < Rhs->Base; });

	ModuleMap.Add(Module, Entry);

	// Reset stats for module.
	Module->Stats.Discovered.store(0u);
	Module->Stats.Resolved.store(0u);
	Module->Stats.Failed.store(0u);
	Module->Stats.Available.store(0u);

#if 0
	// TODO: search for psym file in the symbols search paths
	const TCHAR* PsymPath = nullptr;

	Module->Status.store(EModuleStatus::Pending);

	// Queue up module to have symbols loaded.
	LoadSymbolsQueue.Enqueue(FQueuedModule{ Module, PsymPath, TArrayView<const uint8>(Entry->ImageId) });
#endif

	++ModulesDiscovered;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::QueueModuleReload(FModule* Module, const TCHAR* InPath, TFunction<void(SymbolArray&)> ResolveOnSuccess)
{
	check(Module != nullptr);

	// Held until the module and its addresses are queued and the restart check is done,
	// so the worker thread cannot decide to stop in between.
	FScopeLock _(&ReloadLock);

	// Find the entry
	const FModuleEntry* Entry = GetModuleEntry(Module);
	if (!Entry)
	{
		return;
	}
	check(Entry->Module == Module);

	// No use in trying to reload a module that is already loaded, or one whose reload is still queued or loading
	// (its psym file would be parsed a second time into the same symbol arrays).
	const EModuleStatus ModuleStatus = Module->Status.load();
	if (ModuleStatus == EModuleStatus::Loaded || ModuleStatus == EModuleStatus::Pending)
	{
		return;
	}

	// Reset stats for reloaded module.
	Module->Stats.Discovered.store(0u);
	Module->Stats.Resolved.store(0u);
	Module->Stats.Failed.store(0u);
	Module->Stats.Available.store(0u);

	Module->Status.store(EModuleStatus::Pending);

	// Queue up module to have symbols re-loaded
	LoadSymbolsQueue.Enqueue(FQueuedModule{ Module, Session.StoreString(InPath), TArrayView<const uint8>(Entry->ImageId) });

	SymbolArray SymbolsToResolve;
	ResolveOnSuccess(SymbolsToResolve);
	for(TTuple<uint64, FResolvedSymbol*> Pair : SymbolsToResolve)
	{
		QueueSymbolResolve(Pair.Get<0>(), Pair.Get<1>());
	}

	if (!bRunWorkerThread && Thread)
	{
		// Restart the worker thread if it has stopped. A worker that has decided to stop can still be in its last sleep
		// and would keep running once the flag is set again, so wait for it to exit before starting a new one.
		Thread->WaitForCompletion();
		delete Thread;
		Start();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::QueueSymbolResolve(uint64 Address, FResolvedSymbol* Symbol)
{
	ResolveQueue.Enqueue(FQueuedAddress{ Address, Symbol });
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::OnAnalysisComplete()
{
	// At this point no more module loads or symbol requests will be queued,
	// we drain the current queue, then release resources and file locks.
	bDrainThenStop = true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::GetStats(IModuleProvider::FStats* OutStats) const
{
	FReadScopeLock _(ModulesLock);
	FMemory::Memzero(*OutStats);
	for (const FModuleEntry* Entry : SortedModules)
	{
		const FModule::SymbolStats& ModuleStats = Entry->Module->Stats;
		OutStats->SymbolsDiscovered += ModuleStats.Discovered.load();
		OutStats->SymbolsCached += ModuleStats.Cached.load();
		OutStats->SymbolsResolved += ModuleStats.Resolved.load();
		OutStats->SymbolsFailed += ModuleStats.Failed.load();
	}
	OutStats->SymbolsFailed += NoModuleSymbols;
	OutStats->ModulesDiscovered = ModulesDiscovered.load();
	OutStats->ModulesFailed = ModulesFailed.load();
	OutStats->ModulesLoaded = ModulesLoaded.load();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FPsymResolver::HasFinishedResolving() const
{
	return LoadSymbolsQueue.IsEmpty() && ResolveQueue.IsEmpty();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::EnumerateSymbolSearchPaths(TFunctionRef<void(FStringView Path)> Callback) const
{
	{
		FReadScopeLock _(CustomSymbolSearchPathsLock);
		Algo::ForEach(CustomSymbolSearchPaths, Callback);
	}

	Algo::ForEach(ConfigSymbolSearchPaths, Callback);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

uint32 FPsymResolver::Run()
{
	while (bRunWorkerThread)
	{
		// Prioritize queued module loads
		while (!LoadSymbolsQueue.IsEmpty() && bRunWorkerThread)
		{
			FQueuedModule Item;
			if (LoadSymbolsQueue.Dequeue(Item))
			{
				LoadModuleSymbols(Item.Module, Item.Path, Item.ImageId);
			}
		}

		// Resolve one symbol at a time to give way for modules
		while (!ResolveQueue.IsEmpty() && LoadSymbolsQueue.IsEmpty() && bRunWorkerThread)
		{
			FQueuedAddress Item;
			if (ResolveQueue.Dequeue(Item))
			{
				ResolveSymbolTracked(Item.Address, *Item.Target);
			}
		}

		if (bDrainThenStop)
		{
			// Not while a reload is queuing its module and addresses (see QueueModuleReload).
			FScopeLock _(&ReloadLock);
			if (ResolveQueue.IsEmpty() && LoadSymbolsQueue.IsEmpty())
			{
				bRunWorkerThread = false;
			}
		}

		// ...and breathe...
		FPlatformProcess::Sleep(0.2f);
	}

	return 0;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::Start()
{
	// Start the worker thread
	bRunWorkerThread = true;
	Thread = FRunnableThread::Create(this, TEXT("PSymHelpWorker"), 0, TPri_Normal);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::Stop()
{
	bRunWorkerThread = false;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FPsymResolver::FModuleEntry* FPsymResolver::GetModuleEntry(const FModule* Module) const
{
	FReadScopeLock _(ModulesLock);
	return ModuleMap.FindRef(Module);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FPsymResolver::FModuleEntry* FPsymResolver::GetModuleEntryForAddress(uint64 Address) const
{
	FReadScopeLock _(ModulesLock);

	// The closest module that starts at or below the address.
	const int32 ClosestIdx = Algo::UpperBoundBy(SortedModules, Address, [](const FModuleEntry* Entry) { return Entry->Base; }) - 1;
	if (ClosestIdx < 0)
	{
		return nullptr;
	}

	// Images do not overlap in memory, so only the closest loaded module can own the address.
	// A module further down is not tried: the traced size is an upper bound (it also counts the data segments, which
	// the dyld shared cache maps away from the code), so its range can reach the address when its code does not.
	// Unloaded modules are stepped over, because their address range can be reused by a module that starts below them.
	const FModuleEntry* UnloadedEntry = nullptr;
	for (int32 EntryIdx = ClosestIdx; EntryIdx >= 0; --EntryIdx)
	{
		const FModuleEntry* Entry = SortedModules[EntryIdx];
		const uint64 Offset = Address - Entry->Base;
		if (Offset > MAX_uint32)
		{
			// The size of a module is a 32-bit value, so no module further down can contain the address.
			break;
		}
		const bool bInRange = Offset < Entry->Size;
		if (!Entry->Module->bIsUnloaded)
		{
			// The closest loaded module decides.
			return bInRange ? Entry : UnloadedEntry;
		}
		if (bInRange && !UnloadedEntry)
		{
			UnloadedEntry = Entry;
		}
	}

	// No loaded module owns the address: use the closest unloaded module that contains it, if any.
	return UnloadedEntry;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

const FModule* FPsymResolver::GetModuleForAddress(uint64 Address) const
{
	const FModuleEntry* ModuleEntry = GetModuleEntryForAddress(Address);
	return ModuleEntry ? ModuleEntry->Module : nullptr;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static inline bool IsWhiteSpace(TCHAR Value)
{
	return Value == TCHAR(' ') || Value == TCHAR('\n') || Value == TCHAR('\r');
}

////////////////////////////////////////////////////////////////////////////////////////////////////

static FString NextToken(const FStringView& InStringView, int32& InIndex)
{
	FString Result;

	// prevent reallocs
	Result.Empty(32);

	// find first non-whitespace char
	while (InIndex < InStringView.Len() && IsWhiteSpace(InStringView[InIndex]))
	{
		InIndex++;
	}

	// copy non-whitespace chars
	while (InIndex < InStringView.Len() && (!IsWhiteSpace(InStringView[InIndex])))
	{
		Result += InStringView[InIndex];
		InIndex++;
	}

	return Result;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

// The longest symbol name or file name kept from a psym file; a longer name is cut.
// A resolved symbol is saved in the symbol cache of the trace, which cannot store a longer string
// (TCachedStringStore keeps a string, with its terminator, in one block of 8 KiB).
static constexpr int32 GMaxNameLengthPsym = 4095;

////////////////////////////////////////////////////////////////////////////////////////////////////

// Gets the name that ends a record: the rest of the line, from the first non-whitespace character at or after InIndex.
// A name can contain spaces (ex.: the parameters of a C++ function, a path), so it is not a token.
static FStringView NameToEndOfLine(const FStringView& InStringView, int32 InIndex)
{
	// find first non-whitespace char
	while (InIndex < InStringView.Len() && IsWhiteSpace(InStringView[InIndex]))
	{
		InIndex++;
	}

	// find last non-whitespace char
	int32 EndIndex = InStringView.Len();
	while (EndIndex > InIndex && IsWhiteSpace(InStringView[EndIndex - 1]))
	{
		EndIndex--;
	}

	return InStringView.Mid(InIndex, FMath::Min(EndIndex - InIndex, GMaxNameLengthPsym));
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::LoadModuleSymbols(const FModule* Module, const TCHAR* Path, const TArrayView<const uint8> ImageId)
{
	check(Module);

	if (!Path)
	{
		const_cast<FModule*>(Module)->Status.store(EModuleStatus::NotFound);
		return;
	}

	// Find the module entry
	const FModuleEntry* EntryPtr = GetModuleEntry(Module);
	check(EntryPtr && EntryPtr->Module == Module);
	const FModuleEntry& Entry = *EntryPtr;

	Entry.Module->Stats.Available.store(0u);

	uint64 BaseAddress = Module->Base;

	FSymbolStringAllocator StringAllocator(Session.GetLinearAllocator(), (64 << 10) / sizeof(TCHAR)); // using 64 KiB page size

	// https://github.com/google/breakpad/blob/master/docs/symbol_files.md
	//
	// Prefix   : Info                                 : Number of spaces
	// ------------------------------------------------------------------
	// MODULE   : operatingsystem architecture id name : 4
	// FILE     : number name                          : 2
	// FUNC m   : address size parameter_size name     : 5
	// FUNC     : address size parameter_size name     : 4
	// address  : size line filenum                    : 3
	// PUBLIC m : address parameter_size name          : 4
	// PUBLIC   : address parameter_size name          : 3
	// STACK    :                                      : 0 // Ignore
	// INFO     :                                      : 0 // Ignore

	constexpr uint32 BuildIdSize = 16;
	uint8 BuildId[BuildIdSize] = { 0 };
	auto LineVisitor = [this, BaseAddress, &BuildId, BuildIdSize, Entry, &StringAllocator](FStringView Line)
		{
			int32 Index = 0;
			FString Command = NextToken(Line, Index);
			if (Command == TEXT("MODULE"))
			{
				FString OS = NextToken(Line, Index);
				FString Architecture = NextToken(Line, Index);
				FString BuildIdStr = NextToken(Line, Index);
				int i = 0;
				for (const TCHAR* Ptr = *BuildIdStr; *Ptr && *(Ptr+1) && i < BuildIdSize; Ptr+=2, i++)
				{
					BuildId[i] = (uint8)((FParse::HexDigit(*Ptr) << 4) + (FParse::HexDigit(*(Ptr+1))));
				}
				FString Name = NextToken(Line, Index);
			}
			else if (Command == TEXT("FILE"))
			{
				FString FileIndex = NextToken(Line, Index);
				const FStringView FileName = NameToEndOfLine(Line, Index);

				PsymSourceFiles.Add(FCString::Atoi(*FileIndex), FileName.IsEmpty() ? GUnknownSourceFileTextPsym : StringAllocator.Store(FileName));
			}
			else if (Command == TEXT("FUNC"))
			{
				FString Address = NextToken(Line, Index);
				if (Address == "m")
				{
					Address = NextToken(Line, Index);
				}

				FString Size = NextToken(Line, Index);
				FString ParamSize = NextToken(Line, Index);
				const FStringView Name = NameToEndOfLine(Line, Index);

				++Entry.Module->Stats.Available;
				PsymSymbols.Add(FPsymSymbol(FParse::HexNumber64(*Address) + BaseAddress, FParse::HexNumber(*Size), Name.IsEmpty() ? GUnknownSymbolTextPsym : StringAllocator.Store(Name)));
			}
			else if (Command == TEXT("PUBLIC"))
			{
				FString Address = NextToken(Line, Index);
				if (Address == "m")
				{
					Address = NextToken(Line, Index);
				}
				FString ParamSize = NextToken(Line, Index);
				const FStringView Name = NameToEndOfLine(Line, Index);

				++Entry.Module->Stats.Available;
				PsymSymbols.Add(FPsymSymbol(FParse::HexNumber64(*Address) + BaseAddress, FParse::HexNumber(*ParamSize), Name.IsEmpty() ? GUnknownSymbolTextPsym : StringAllocator.Store(Name)));
			}
			else if (Command == TEXT("STACK"))
			{
				// ignore
			}
			else if (Command == TEXT("INFO"))
			{
				// ignore
			}
			else
			{
				FString Size = NextToken(Line, Index);
				FString LineNumber = NextToken(Line, Index);
				FString FileNumber = NextToken(Line, Index);

				PsymSourceLines.Add(FPsymLine(FParse::HexNumber64(*Command) + BaseAddress, FParse::HexNumber(*Size), FCString::Atoi(*LineNumber), FCString::Atoi(*FileNumber)));
			}
		};

	FFileHelper::LoadFileToStringWithLineVisitor(Path, LineVisitor);

	Algo::Sort(PsymSymbols, [](const FPsymSymbol& Left, const FPsymSymbol& Right)
		{
			return Left.Address < Right.Address;
		});
	Algo::Sort(PsymSourceLines, [](const FPsymLine& Left, const FPsymLine& Right)
		{
			return Left.Address < Right.Address;
		});

	TStringBuilder<256> StatusMessage;
	EModuleStatus Status;

	// Only check the first 16 bytes of the BuildId as the psym generator appears to add a trailing 0.
	if (FMemory::Memcmp(Entry.ImageId.GetData(), BuildId, FMath::Min<int>(Entry.ImageId.Num(), BuildIdSize)) != 0)
	{
		StatusMessage.Appendf(TEXT("Build ID of psym does not match that of trace! Is this the correct psym (%s) for module %s?"), Path, Module->Name);

#if 0 // additional debug info
		auto AppendImageId = [](FStringBuilderBase& OutMessage, const uint8* ImageId, int32 ImageIdSize)
			{
				for (int32 i = 0; i < ImageIdSize; i++)
				{
					OutMessage.Appendf(TEXT("%02X"), ImageId[i]);
				}
				if (ImageIdSize >= 16)
				{
					OutMessage.Append(TEXT(" "));
					OutMessage.Append(((FGuid*)ImageId)->ToString(EGuidFormats::DigitsWithHyphensInBraces));
				}
			};
		StatusMessage.Append(TEXT("\nPsymImageId="));
		AppendImageId(StatusMessage, BuildId, BuildIdSize);
		StatusMessage.Append(TEXT("\nTraceImageId="));
		AppendImageId(StatusMessage, Entry.ImageId.GetData(), Entry.ImageId.Num());
		UE_LOGF(LogPsymResolver, Warning, "%ls", StatusMessage.ToString());
#endif

		Status = EModuleStatus::VersionMismatch;
		++ModulesFailed;
	}
	else
	{
		StatusMessage.Append(Path);
		Status = EModuleStatus::Loaded;
		++ModulesLoaded;
	}

	// Make the status visible to the world
	Entry.Module->StatusMessage = Session.StoreString(StatusMessage.ToView());
	Entry.Module->Status.store(Status);

	uint64 BytesAllocated = StringAllocator.GetAllocatedSize();
	uint64 BytesUsed = StringAllocator.GetUsedSize();
	uint64 BytesWasted = BytesAllocated - BytesUsed;
	UE_LOGF(LogPsymResolver, VeryVerbose, "String allocator: %.02f KiB used (+ %.02f KiB wasted) in %d blocks",
		(double)BytesUsed / 1024.0,
		(double)BytesWasted / 1024.0,
		StringAllocator.GetNumAllocatedBlocks());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::UpdateResolvedSymbol(FResolvedSymbol& Symbol, ESymbolQueryResult Result, const TCHAR* Module, const TCHAR* Name, const TCHAR* File, uint32 Line)
{
	check(Module);
	check(Name);
	check(File);

	Symbol.Module = Module;
	Symbol.Name = Name;
	Symbol.File = File;
	Symbol.Line = Line;
	Symbol.Result.store(Result, std::memory_order_release);

	SymbolFilter.Update(Symbol);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void FPsymResolver::ResolveSymbolTracked(uint64 Address, FResolvedSymbol& Target)
{
	const ESymbolQueryResult PreviousResult = Target.Result.load();
	if (PreviousResult == ESymbolQueryResult::OK)
	{
		++AlreadyResolvedSymbols;
		return;
	}

	const FModuleEntry* Entry = nullptr;
	if (Target.ModulePtr != nullptr)
	{
		Entry = GetModuleEntry(Target.ModulePtr);
	}
	if (!Entry)
	{
		Entry = GetModuleEntryForAddress(Address);
	}
	if (!Entry)
	{
		UE_LOGF(LogPsymResolver, Warning, "No module mapped to address 0x%llX.", Address);
		UpdateResolvedSymbol(Target,
			ESymbolQueryResult::NoModule,
			GUnknownModuleTextPsym,
			GUnknownSymbolTextPsym,
			GUnknownSourceFileTextPsym,
			0);
		++NoModuleSymbols;
		return;
	}

	FModule::SymbolStats& ModuleStats = Entry->Module->Stats;
	++ModuleStats.Discovered;

	if (!ResolveSymbol(Address, Target, Entry))
	{
		++ModuleStats.Failed;
	}
	else
	{
		++ModuleStats.Resolved;
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FPsymResolver::ResolveSymbol(uint64 Address, FResolvedSymbol& Target, const FModuleEntry* Entry)
{
	const FModule* Module = Entry->Module;

	const EModuleStatus ModuleStatus = Module->Status.load();
	if (ModuleStatus != EModuleStatus::Loaded)
	{
		UpdateResolvedSymbol(Target,
			ESymbolQueryResult::NotLoaded,
			Entry->Name,
			GUnknownSymbolTextPsym,
			GUnknownSourceFileTextPsym,
			0);
		return false;
	}

	//////////////////////////////////////////////////
	// Find the symbol name

	const TCHAR* SymbolNamePersistent = GUnknownSymbolTextPsym;

	{
		int32 SymbolIndex = Algo::UpperBoundBy(PsymSymbols, Address, &FPsymSymbol::Address) - 1;
		if (!PsymSymbols.IsValidIndex(SymbolIndex))
		{
			UpdateResolvedSymbol(Target,
				ESymbolQueryResult::NotFound,
				Entry->Name,
				GUnknownSymbolTextPsym,
				GUnknownSourceFileTextPsym,
				0);
			return false;
		}

		SymbolNamePersistent = PsymSymbols[SymbolIndex].Name;
	}

	//////////////////////////////////////////////////
	// Find the source file and line

	const TCHAR* SourceFilePersistent = GUnknownSourceFileTextPsym;
	uint32 SourceFileLine = 0;

	{
		// A line record covers the [Address, Address + Size) range. An address that no line record covers has no
		// source line (ex.: a symbol from a PUBLIC record); the closest line record below it is of another function.
		const int32 LineIndex = Algo::UpperBoundBy(PsymSourceLines, Address, &FPsymLine::Address) - 1;
		if (PsymSourceLines.IsValidIndex(LineIndex) && Address - PsymSourceLines[LineIndex].Address < PsymSourceLines[LineIndex].Size)
		{
			const FPsymLine& Line = PsymSourceLines[LineIndex];
			const TCHAR** FileNamePtr = PsymSourceFiles.Find(Line.FileIndex);
			if (FileNamePtr)
			{
				SourceFilePersistent = *FileNamePtr;
			}
			SourceFileLine = static_cast<uint32>(FMath::Max(Line.LineNumber, 0));
		}
	}

	//////////////////////////////////////////////////

	UpdateResolvedSymbol(Target,
		ESymbolQueryResult::OK,
		Entry->Name,
		SymbolNamePersistent,
		SourceFilePersistent,
		SourceFileLine);
	return true;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace TraceServices
