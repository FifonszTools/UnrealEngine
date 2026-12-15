// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "VerseStmLibrary.h"

#include "VerseContentScope.h"
#include "VerseInteropLogCategory.h"
#include "VerseInteropTypes.h"
#include "VerseStm.h"
#include "VerseVM/VVMEngineEnvironment.h"
#include "VerseVM/VVMPersistence.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMUnreachable.h"
#include "VerseVM/VVMVerse.h"
#if WITH_VERSE_VM
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMFailureContext.h"
#include "VerseVM/VVMTransaction.h"
#endif

#include "uLang/Common/Common.h"

#include "Templates/MemoryOps.h"

#include "AutoRTFM.h"

#include <new>

#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
#include "VersePredictsContext.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Templates/SharedPointer.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseStmLibrary)

namespace UE::Verse
{
	bool IsUserVerseCodeDisallowed()
	{
		return GIsClient && !GIsEditor && !WITH_VERSE_COMPILER;
	}
}

#if WITH_VERSE_VM

namespace Verse::Stm
{
	void StmRollbackAll()
	{
		if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
		{
			AutoRTFM::UnreachableIfClosed();
			FRunningContext Context = FRunningContextPromise{};
			if (FNativeFrame* NativeFrame = Context.NativeFrame())
			{
				NativeFrame->RootFailureContext()->Fail<FTransaction::EAbortMode::Default>(Context);
			}
		}
	}

	bool StmActive()
	{
		if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
		{
			AutoRTFM::UnreachableIfClosed();
			FAccessContext Context = FAccessContextPromise{};
			return Context.CurrentTransaction() != nullptr;
		}
		return false;
	}

	bool IsStmEmpty()
	{
		return !StmActive();
	}

	void StmSave(FProperty* Prop, void* Addr, bool bLocal)
	{
		if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
		{
			AutoRTFM::UnreachableIfClosed();
			FAccessContext Context = FAccessContextPromise{};
			if (FTransaction* Transaction = Context.CurrentTransaction())
			{
				check(!bLocal);
				Transaction->LogBeforeWrite(Context, Prop, Addr);
			}
		}
	}

	void OnRollback(TFunction<void()>&& Rollback)
	{
		if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
		{
			AutoRTFM::UnreachableIfClosed();
			FAllocationContext Context = FAllocationContextPromise{};
			Context.OnAbort(MoveTemp(Rollback));
		}
	}

	void OnCommit(TFunction<void()>&& Commit)
	{
		if (AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
		{
			UE_AUTORTFM_ONCOMMIT(Commit = MoveTemp(Commit)) { Commit(); };
		}
		else
		{
			AutoRTFM::UnreachableIfClosed();
			FAllocationContext Context = FAllocationContextPromise{};
			Context.OnCommit(MoveTemp(Commit));
		}
	}
} // namespace Verse::Stm

DEFINE_FUNCTION(UVerseStmLibrary::execStmEnabled)
{
	P_GET_UBOOL(bIsEpicInternal);
	P_FINISH;
	V_DIE("BPVM STM is not used when WITH_VERSE_VM is enabled");
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmBegin)
{
	P_FINISH;
	V_DIE("BPVM STM is not used when WITH_VERSE_VM is enabled");
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmRollback)
{
	P_FINISH;
	V_DIE("BPVM STM is not used when WITH_VERSE_VM is enabled");
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmCommit)
{
	P_FINISH;
	V_DIE("BPVM STM is not used when WITH_VERSE_VM is enabled");
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmEnterFrame)
{
	P_FINISH;
	V_DIE("BPVM STM is not used when WITH_VERSE_VM is enabled");
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmLeaveFrame)
{
	P_FINISH;
	V_DIE("BPVM STM is not used when WITH_VERSE_VM is enabled");
}

DEFINE_FUNCTION(UVerseStmLibrary::execEnforceClientPredictsBudget)
{
	P_FINISH;
}

#else // !WITH_VERSE_VM

namespace
{
	enum class EKind : char 
	{
		CommitCallback,
		RollbackCallback,
		PropertyWrite,
		MapPropertyAdd,
		PersistentVarUpdated,
		Frame
	};

	// The name is slightly false since it's only arrays/maps that are moved, everything else is copied.
	// This is good enough for this implementation of STM.
	void MoveCompleteProperty(const FProperty* Property, void* Destination, void* Source)
	{
		if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
		{
			FScriptArrayHelper ArrayHelper(ArrayProperty, Destination);
			ArrayHelper.MoveAssign(Source);
		}
		else if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
		{
			FScriptMapHelper MapHelper(MapProperty, Destination);
			MapHelper.MoveAssign(Source);
		}
		else
		{
			Property->CopyCompleteValue(Destination, Source);
		}
	}

	void* MoveCompleteProperty(const FProperty* Property, void* Arg)
	{
		void* Result = Property->AllocateAndInitializeValue();
		MoveCompleteProperty(Property, Result, Arg);
		return Result;
	}

	struct FPersistentVarUpdated
	{
		FString _Path;
		FString _RelativePath;
		const FMapProperty* _MapProperty;
		const void* _Map;
		void* _Key;

		FPersistentVarUpdated(FString Path, FString RelativePath, const FMapProperty* MapProperty, const void* Map, void* Key)
			: _Path(::MoveTemp(Path))
			, _RelativePath(::MoveTemp(RelativePath))
			, _MapProperty(MapProperty)
			, _Map(Map)
			, _Key(Key)
		{
		}
	};

	// No need to be scanned by the GC, as the GC will only run on engine ticks - when this list is empty.
	class CStmList
	{
		// Not an optimal data format but it's internal and is easy to change without affecting any other code.
		// Now even worse since we track frames using the same list. Would be better to add a CStmList pointer to the stack frame instead.
		// But this is a minimum fix close to release.
	public:
		int   _Level; // Nest level of transaction >= 0
		EKind _Kind;
		union
		{
			TFunction<void()> _Callback; // Saved callback for native code
			// Verse itself uses _Property, _Address, and _Copy to implement rollback
			struct
			{
				const FProperty* _Property; // The property that is saved
				void*            _Address;  // The address of the property
				void*            _Copy;     // A copy of the before value of the property
				bool             _bLocal;   // True if this is local to a frame (need to forget when leaving frame)
			} _PropertyWrite;
			struct
			{
				const FMapProperty* _MapProperty;
				const void*         _Map;
				void*               _Key;
				bool                _bLocal;
			} _MapPropertyAdd;
			FPersistentVarUpdated _PersistentVarUpdated;
		};
		CStmList* _Previous;  // The previous item in the list

		CStmList(int Level, const FProperty* Property, void* Address, bool bLocal, CStmList* Previous)
			: _Level(Level)
			, _Kind(EKind::PropertyWrite)
			, _PropertyWrite{Property, Address, MoveCompleteProperty(Property, Address), bLocal}
			, _Previous(Previous)
		{
		}

		CStmList(int Level, const FMapProperty* MapProperty, const void* Map, void* Key, bool bLocal, CStmList* Previous)
			: _Level(Level)
			, _Kind(EKind::MapPropertyAdd)
			, _MapPropertyAdd{MapProperty, Map, MoveCompleteProperty(MapProperty->KeyProp, Key), bLocal}
			, _Previous(Previous)
		{
		}

		CStmList(int Level, bool bCommit, TFunction<void()>&& Callback, CStmList* Previous)
			: _Level(Level)
			, _Kind(bCommit ? EKind::CommitCallback : EKind::RollbackCallback)
			, _Callback(::MoveTemp(Callback))
			, _Previous(Previous)
		{
		}

		CStmList(int Level, FString Path, FString RelativePath, const FMapProperty* MapProperty, const void* Map, void* Key, CStmList* Previous)
			: _Level(Level)
			, _Kind(EKind::PersistentVarUpdated)
			, _PersistentVarUpdated(::MoveTemp(Path), ::MoveTemp(RelativePath), MapProperty, Map, Key)
			, _Previous(Previous)
		{
		}

		CStmList(int Level, CStmList* Previous)
			: _Level(Level)
			, _Kind(EKind::Frame)
			, _Previous(Previous)
		{
		}

		CStmList(const CStmList&) = delete;

		CStmList(CStmList&&) = delete;

		CStmList& operator=(const CStmList&) = delete;

		CStmList& operator=(CStmList&&) = delete;

		~CStmList();

		static void* operator new(size_t Size);
		static void operator delete(void* Storage);

		void Rollback()
		{
			switch (_Kind)
			{
			case EKind::RollbackCallback:
				_Callback();
				break;
			case EKind::PropertyWrite:
				MoveCompleteProperty(
					_PropertyWrite._Property,
					_PropertyWrite._Address,
					_PropertyWrite._Copy);
				break;
			case EKind::MapPropertyAdd:
			{
				FScriptMapHelper MapHelper(_MapPropertyAdd._MapProperty, _MapPropertyAdd._Map);
				MapHelper.RemovePair(_MapPropertyAdd._Key);
				break;
			}
			case EKind::CommitCallback:
			case EKind::PersistentVarUpdated:
			case EKind::Frame:
				break;
			}
		}

		static CStmList* AddPropertyWrite(int Level, FProperty* Property, void* Address, bool bLocal, CStmList* Previous);

		static CStmList* AddMapPropertyAdd(
			int Level,
			const FMapProperty*,
			const void* Map,
			void* Key,
			bool bLocal,
			CStmList* Previous);
		// Only used by C++ code, and we don't expect to need stm for local updates in C++ code.
		static CStmList* AddCallback(int Level, bool bCommit, TFunction<void()>&& Callback, CStmList* Previous);

		static CStmList* AddPersistentVarUpdated(int Level, FString Path, FString RelativePath, const FMapProperty*, const void* Map, void* Key, CStmList* Previous);

		static CStmList* AddFrame(int Level, CStmList* Previous);
	};

	class FStmNodePool
	{
		struct FFreeNode
		{
			FFreeNode* Next;
		};

	public:
		static constexpr int32 MaxFreeNodes = 512;
		// CStmList storage, pooled or not, always uses the aligned new and delete, so any alignof(CStmList) is honored
		static constexpr std::align_val_t StorageAlignment{alignof(CStmList)};

		FStmNodePool() = default;
		FStmNodePool(const FStmNodePool&) = delete;
		FStmNodePool& operator=(const FStmNodePool&) = delete;

		~FStmNodePool()
		{
			Empty();
		}

		void* Allocate()
		{
			if (FreeNodes)
			{
				FFreeNode* Node = FreeNodes;
				FreeNodes = Node->Next;
				--NumFreeNodes;
				return Node;
			}

			return ::operator new(sizeof(CStmList), StorageAlignment);
		}

		void Free(void* Storage)
		{
			if (NumFreeNodes < MaxFreeNodes)
			{
				// Only the storage survives here; delete has already destroyed the CStmList payload.
				FreeNodes = ::new (Storage) FFreeNode{FreeNodes};
				++NumFreeNodes;
				return;
			}

			::operator delete(Storage, StorageAlignment);
		}

		void Empty()
		{
			while (FreeNodes)
			{
				FFreeNode* Node = FreeNodes;
				FreeNodes = Node->Next;
				::operator delete(Node, StorageAlignment);
			}
			NumFreeNodes = 0;
		}

		int32 Num() const
		{
			return NumFreeNodes;
		}

	private:
		FFreeNode* FreeNodes = nullptr;
		int32 NumFreeNodes = 0;
	};

	static_assert(sizeof(CStmList) >= sizeof(void*));

	FStmNodePool StmNodePool;

	int       StmLevel{0};
	CStmList* StmList{nullptr};
	bool      bStmRollingBack{false};
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
	int32     NumStmFrames{0}; // The number of Frame entries in StmList
#endif
}

// begin Public/VerseStm.h
namespace Verse::Stm
{
	void StmClear()
	{
		StmLevel = 0;
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
		NumStmFrames = 0;
#endif
		while (StmList)
		{
			CStmList* Previous = StmList->_Previous;
			delete StmList;
			StmList = Previous;
		}
	}

	void StmRollbackAll()
	{
		ULANG_ASSERTF(!bStmRollingBack, "StmRollback: StmRollbackAll is not allowed to reenter.");

		TGuardValue<bool> ReentrantGuard{bStmRollingBack, true};
		
		const verse::FContentScope* ContentScope =
			verse::FContentScopeGuard::IsActive() ? &verse::FContentScopeGuard::GetActiveScope().Get() : nullptr;
		bool bScopeWasTerminated = false;
		
		while (StmList)
		{
			CStmList* Previous = StmList->_Previous;
			if (!bScopeWasTerminated)
			{
				StmList->Rollback();
				bScopeWasTerminated = ContentScope && !ContentScope->ShouldExecuteCodeWithThisScope();
			}
			delete StmList;
			StmList = Previous;
		}
		
		StmLevel = 0;
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
		NumStmFrames = 0;
#endif
	}

	bool IsStmEmpty()
	{
		return StmLevel == 0 && StmList == nullptr;
	}

	bool StmActive() { return StmLevel > 0; }

	void StmSave(FProperty* Prop, void* Addr, bool bLocal)
	{
		if (StmLevel)
		{
			// There is a space-time-complexity trade off here.
			// 1) This code is the simplest possible, it records everything.
			// 2) Scanning the list to check if Addr is already saved on this level saves space at the cost of time.
			//    If the scan is limited to the first N then time is saved but some Addr will be saved more than needed.
			// 3) Adding a hash table makes it faster to check if Addr is already saved, at the cost of complexity.
			StmList = CStmList::AddPropertyWrite(StmLevel, Prop, Addr, bLocal, StmList);
		}
	}

	void StmEnterFrame()
	{
		// This is a minimal fix. It would be more efficient to store the current StmList in the frame instead.
		StmList = CStmList::AddFrame(StmLevel, StmList);
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
		++NumStmFrames;
#endif
	}

#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
	int32 StmFrameDepth()
	{
		return NumStmFrames;
	}
#endif

	static bool IsLocal(const CStmList& List)
	{
		switch (List._Kind)
		{
		case EKind::PropertyWrite:
			return List._PropertyWrite._bLocal;
		case EKind::MapPropertyAdd:
			return List._MapPropertyAdd._bLocal;
		case EKind::CommitCallback:
		case EKind::RollbackCallback:
		case EKind::PersistentVarUpdated:
		case EKind::Frame:
			return false;
		default:
			VERSE_UNREACHABLE();
		}
	}

	void StmLeaveFrame()
	{
		// Remove all changes to local variables, until the first frame limit is found. 
		// Then remove that frame limit and stop.
		
		// Protect this code from continued execution after a runtime error inside an assert_runtime_error!
		if (!IsStmEmpty())
		{
			// The assert below is not true in an assert_runtime_error where the assert
			// happens in a suspend function. In that case the execution continues after the spawn and
			// the Frame entry will be missing. In fact Stm will be turned of completely in that case.  
			// ULANG_ASSERTF(StmList, "Stm::LeaveFrame with empty StmList, must be at least one Frame");
			CStmList** StmListPtr = &StmList;
			while ((*StmListPtr) && (*StmListPtr)->_Kind != EKind::Frame)
			{
				if (IsLocal(**StmListPtr))
				{
					CStmList* Previous = (*StmListPtr)->_Previous;
					delete (*StmListPtr);
					*StmListPtr = Previous;
				}
				else
				{
					StmListPtr = &(*StmListPtr)->_Previous;
				}
			}
			ULANG_ASSERTF(*StmListPtr && (*StmListPtr)->_Kind == EKind::Frame, "Stm::LeaveFrame could not find Frame");
			CStmList* Previous = (*StmListPtr)->_Previous;
			delete (*StmListPtr);
			*StmListPtr = Previous;
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
			--NumStmFrames;
#endif
		}
	}

	void MapPropertyAdd(const FMapProperty* MapProperty, const void* Map, void* Key, bool bLocal)
	{
		if (StmLevel)
		{
			StmList = CStmList::AddMapPropertyAdd(StmLevel, MapProperty, Map, Key, bLocal, StmList);
		}
	}

	void OnRollback(TFunction<void()>&& Rollback) 
	{
		if (StmLevel)
		{
			StmList = CStmList::AddCallback(StmLevel, false, MoveTemp(Rollback), StmList);
		}
	}

	void OnCommit(TFunction<void()>&& Commit)
	{
		if (StmLevel)
		{
			StmList = CStmList::AddCallback(StmLevel, true, MoveTemp(Commit), StmList);
		}
		else
		{
#if UE_AUTORTFM
			if (AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
			{
				UE_AUTORTFM_ONCOMMIT(Commit = MoveTemp(Commit)) { Commit(); };
			}
			else
#endif
			{
				Commit();
			}
		}
	}

	void PersistentVarUpdated(FString Path, FString RelativePath, const FMapProperty* MapProperty, const void* Map, void* Key)
	{
#if UE_AUTORTFM
		if (AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
		{
			UE_AUTORTFM_ONCOMMIT(=)
			{
				FScriptMapHelper MapHelper(MapProperty, Map);
				void* Value = MapHelper.FindValueFromHash(&Key);
				ULANG_ASSERT(Value);
#if WITH_VERSE_BPVM
				Verse::FUpdatedPersistentPairVM Pair(Path, RelativePath, MapProperty, Key, Value);
				VerseVM::GetEngineEnvironment()->GetPersistence()->UpdatePersistentPairs(&Pair, &Pair + 1);
#endif
			};

			return;
		}
		AutoRTFM::UnreachableIfClosed();
#endif

		if (StmLevel)
		{
			StmList = CStmList::AddPersistentVarUpdated(StmLevel, ::MoveTemp(Path), ::MoveTemp(RelativePath), MapProperty, Map, Key, StmList);
		}
		else
		{
			FScriptMapHelper MapHelper(MapProperty, Map);
			void* Value = MapHelper.FindValueFromHash(&Key);
			ULANG_ASSERT(Value);
#if WITH_VERSE_BPVM
			Verse::FUpdatedPersistentPairVM Pair(::MoveTemp(Path), ::MoveTemp(RelativePath), MapProperty, Key, Value);
			VerseVM::GetEngineEnvironment()->GetPersistence()->UpdatePersistentPairs(&Pair, &Pair + 1);
#endif
		}
	}
}
// end Public/VerseStm.h

void* CStmList::operator new(size_t Size)
{
	check(Size == sizeof(CStmList));

	// The pool is not transactional, so a node made inside an AutoRTFM transaction comes from the heap.
	if (AutoRTFM::IsIdle())
	{
		return StmNodePool.Allocate();
	}

	return ::operator new(Size, FStmNodePool::StorageAlignment);
}

void CStmList::operator delete(void* Storage)
{
	if (!Storage)
	{
		return;
	}

	if (AutoRTFM::IsIdle())
	{
		StmNodePool.Free(Storage);
		return;
	}

	::operator delete(Storage, FStmNodePool::StorageAlignment);
}

CStmList::~CStmList()
{
	switch (_Kind)
	{
	case EKind::CommitCallback:
	case EKind::RollbackCallback:
		::DestructItem(&_Callback);
		break;
	case EKind::PropertyWrite:
		_PropertyWrite._Property->DestroyAndFreeValue(_PropertyWrite._Copy);
		break;
	case EKind::MapPropertyAdd:
		_MapPropertyAdd._MapProperty->KeyProp->DestroyAndFreeValue(_MapPropertyAdd._Key);
		break;
	case EKind::PersistentVarUpdated:
		::DestructItem(&_PersistentVarUpdated);
		break;
	case EKind::Frame:
		break;
	}
}

CStmList* CStmList::AddPropertyWrite(int Level, FProperty* Property, void* Address, bool bLocal, CStmList* Previous)
{
	return new CStmList(Level, Property, Address, bLocal, Previous);
}

CStmList* CStmList::AddMapPropertyAdd(
	int Level,
	const FMapProperty* MapProperty,
	const void* Map,
	void* Key,
	bool bLocal,
	CStmList* Previous)
{
	return new CStmList(Level, MapProperty, Map, Key, bLocal, Previous);
}

CStmList* CStmList::AddCallback(int Level, bool bCommit, TFunction<void()>&& Callback, CStmList* Previous)
{
	return new CStmList(Level, bCommit, ::MoveTemp(Callback), Previous);
}

CStmList* CStmList::AddPersistentVarUpdated(
	int Level,
	FString Path,
	FString RelativePath,
	const FMapProperty* MapProperty,
	const void* Map,
	void* Key,
	CStmList* Previous)
{
	return new CStmList(Level, ::MoveTemp(Path), ::MoveTemp(RelativePath), MapProperty, Map, Key, Previous);
}

CStmList* CStmList::AddFrame(int Level, CStmList* Previous)
{
	return new CStmList(Level, Previous);
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmEnabled)
{
	P_GET_UBOOL(bIsEpicInternal);
	P_FINISH;
	P_NATIVE_BEGIN;

	if (!bIsEpicInternal)
	{
		// Sanity check that we aren't running non-Epic Verse code on clients.
		// This should also be prevented at a higher-level, but this serves as an extra level of redundancy.
		UE_CLOGF(UE::Verse::IsUserVerseCodeDisallowed(), LogVerseInterop, Fatal, "SOL-4610: Unexpected Verse invocation.");
	}

#if UE_AUTORTFM
	*((bool*)RESULT_PARAM) = !AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled();

	if (AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		// This verifies that since StmEnabled is called at the top of every Verse function, we want to ensure we're
		// already in a transactional nest.
		verify(AutoRTFM::IsClosed());
	}

#else
	*((bool*)RESULT_PARAM) = true;
#endif
	P_NATIVE_END;
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmBegin)
{
	P_FINISH;
	P_NATIVE_BEGIN;
	++StmLevel;
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
	// After the increment, because an abort rolls VerseSTM back and that resets StmLevel.
	verse::EnforceClientPredictsBudget(Stack);
#endif
	P_NATIVE_END;
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmRollback)
{
	P_FINISH;
	P_NATIVE_BEGIN;
	ULANG_ASSERTF(StmLevel >= 1, "StmRollback: Stm level < 1 before rollback");
	ULANG_ASSERTF((StmList ? StmLevel > 0:true), "StmRollback: StmList non-empty but no transaction");
	ULANG_ASSERTF(!bStmRollingBack, "StmRollback: StmRollback is not allowed to reenter.");

	TGuardValue<bool> ReentrantGuard{bStmRollingBack, true};
	
	const verse::FContentScope* ContentScope =
		verse::FContentScopeGuard::IsActive() ? &verse::FContentScopeGuard::GetActiveScope().Get() : nullptr;
	bool bScopeWasTerminated = false;
	
	while (StmList && StmList->_Level == StmLevel && StmList->_Kind != EKind::Frame)
	{
		CStmList* Previous = StmList->_Previous;

		if (!bScopeWasTerminated)
		{		
			StmList->Rollback();
			bScopeWasTerminated = ContentScope && !ContentScope->ShouldExecuteCodeWithThisScope();
		}
		
		delete StmList;
		StmList = Previous;
	}
	
	if (!bScopeWasTerminated)
	{
		--StmLevel;
		ULANG_ASSERTF(StmLevel >= 0, "StmRollback: Stm level < 0 after rollback");
		ULANG_ASSERTF((StmList ? StmList->_Level <= StmLevel:true), "StmRollback: Inconsistent Stm state after rollback");
	}
	
	P_NATIVE_END;
}

// @see std::unique
template <typename TIterator>
static TIterator RemoveNonUniqueElementsFromSortedRange(TIterator First, TIterator Last)
{
	if (First == Last)
	{
		return Last;
	}
	TIterator Result = First;
	++First;
	for (; First != Last; ++First)
	{
		if (*Result == *First)
		{
			continue;
		}
		++Result;
		if (Result == First)
		{
			continue;
		}
		*Result = ::MoveTemp(*First);
	}
	return ++Result;
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmCommit)
{
	P_FINISH;
	P_NATIVE_BEGIN;
	ULANG_ASSERTF(StmLevel >= 1, "StmCommit: Stm level < 1 before commit");
	ULANG_ASSERTF((StmList ? StmLevel > 0 : true), "StmCommit: StmList non-empty but no transaction");

	const verse::FContentScope* ContentScope =
		verse::FContentScopeGuard::IsActive() ? &verse::FContentScopeGuard::GetActiveScope().Get() : nullptr;
	bool bScopeWasTerminated = false;
	
	if (StmLevel == 1)
	{
		// Drop all rollbacks and collect the commits
		// Need outer while since DoWork can add new entries to the list
		TArray<Verse::FUpdatedPersistentPairVM> UpdatedPersistentPairs;
		while (StmList && StmList->_Kind != EKind::Frame)
		{
			CStmList* CommitCallbackList = nullptr;
			while (StmList && StmList->_Kind != EKind::Frame)
			{
				ULANG_ASSERTF(StmList->_Level == 1, "StmCommit: Top level commit found level <> 1 (%d)", StmList->_Level);
				CStmList* Previous = StmList->_Previous;
				switch (StmList->_Kind)
				{
				case EKind::RollbackCallback:
				case EKind::PropertyWrite:
				case EKind::MapPropertyAdd:
					delete StmList;
					break;
				case EKind::CommitCallback:
					StmList->_Previous = CommitCallbackList;
					CommitCallbackList = StmList;
					break;
				case EKind::PersistentVarUpdated:
				{
					const FMapProperty* MapProperty = StmList->_PersistentVarUpdated._MapProperty;
					FScriptMapHelper MapHelper(MapProperty, StmList->_PersistentVarUpdated._Map);
					void* Key = StmList->_PersistentVarUpdated._Key;
					void* Value = MapHelper.FindValueFromHash(&Key);
					ULANG_ASSERT(Value);
#if WITH_VERSE_BPVM
					UpdatedPersistentPairs.Emplace(
						::MoveTemp(StmList->_PersistentVarUpdated._Path),
						::MoveTemp(StmList->_PersistentVarUpdated._RelativePath),
						MapProperty,
						Key,
						Value);
#endif
					delete StmList;
					break;
				}
				case EKind::Frame:
				default:
					VERSE_UNREACHABLE();
				}
				StmList = Previous;
			}
			// Execute all commits in oldest-first order.
			while (CommitCallbackList)
			{
				check(CommitCallbackList->_Kind == EKind::CommitCallback);
				CStmList* Next = CommitCallbackList->_Previous;

				if (!bScopeWasTerminated)
				{
					CommitCallbackList->_Callback();
					bScopeWasTerminated = ContentScope && !ContentScope->ShouldExecuteCodeWithThisScope();
				}				

				delete CommitCallbackList;
				CommitCallbackList = Next;
			}
		}
		
		if (!bScopeWasTerminated && !UpdatedPersistentPairs.IsEmpty())
		{
#if WITH_VERSE_BPVM
			AutoRTFM::UnreachableIfClosed();
			UpdatedPersistentPairs.Sort();
			Verse::FUpdatedPersistentPairVM* First = UpdatedPersistentPairs.GetData();
			Verse::FUpdatedPersistentPairVM* Last = RemoveNonUniqueElementsFromSortedRange(First, First + UpdatedPersistentPairs.Num());
			Verse::VerseVM::GetEngineEnvironment()->GetPersistence()->UpdatePersistentPairs(First, Last);
#endif
			bScopeWasTerminated = ContentScope && !ContentScope->ShouldExecuteCodeWithThisScope();
		}
	}
	else
	{	// Merge StmList
		// This is not efficient, should only keep those that are not already in the list with Level < StmLevel.
		for (CStmList* Tmp = StmList; Tmp && Tmp->_Level == StmLevel; Tmp = Tmp->_Previous)
		{
			--Tmp->_Level;
		}
	}

	if (!bScopeWasTerminated)
	{
		--StmLevel;
		ULANG_ASSERTF(StmLevel >= 0, "StmCommit: Stm level < 0 after commit");
		ULANG_ASSERTF((StmList ? StmList->_Level <= StmLevel : true), "StmCommit: Inconsistent Stm state after commit");
	}
	
	P_NATIVE_END;
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmEnterFrame)
{
	P_FINISH;
	P_NATIVE_BEGIN;
	::Verse::Stm::StmEnterFrame();
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
	verse::EnforceClientPredictsBudget(Stack);
#endif
	P_NATIVE_END;
}

DEFINE_FUNCTION(UVerseStmLibrary::execStmLeaveFrame)
{
	P_FINISH;
	P_NATIVE_BEGIN;
	::Verse::Stm::StmLeaveFrame();
	P_NATIVE_END;
}

DEFINE_FUNCTION(UVerseStmLibrary::execEnforceClientPredictsBudget)
{
	// The compiler can emit this thunk for clients regardless of its own Blueprint guard setting.
	P_FINISH;
#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
	P_NATIVE_BEGIN;
	verse::EnforceClientPredictsBudget(Stack);
	P_NATIVE_END;
#endif
}

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseStmNodeReuseTest, "Verse.STM.NodeStorage.Reuse", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseStmNodeReuseTest::RunTest(const FString& Parameters)
{
	StmNodePool.Empty();
	ON_SCOPE_EXIT { StmNodePool.Empty(); };
	if (!TestTrue(TEXT("No AutoRTFM transaction is running"), AutoRTFM::IsIdle()))
	{
		return false;
	}

	CStmList* Frame = CStmList::AddFrame(7, nullptr);
	void* Storage = Frame;
	TestTrue(TEXT("Node storage is aligned"), reinterpret_cast<UPTRINT>(Storage) % alignof(CStmList) == 0);
	delete Frame;
	TestEqual(TEXT("Frame storage is retained"), StmNodePool.Num(), 1);

	int32 CallbackCount = 0;
	TSharedPtr<int32> Payload = MakeShared<int32>(0);
	TWeakPtr<int32> WeakPayload = Payload;
	CStmList* Callback = CStmList::AddCallback(3, false, [Payload, &CallbackCount]() { ++CallbackCount; }, nullptr);
	Payload.Reset();
	TestTrue(TEXT("Callback reuses frame storage"), static_cast<void*>(Callback) == Storage);
	TestTrue(TEXT("Callback owns its capture"), WeakPayload.IsValid());
	Callback->Rollback();
	TestEqual(TEXT("Rollback callback executes once"), CallbackCount, 1);
	delete Callback;
	TestFalse(TEXT("Recycling destroys the callback capture"), WeakPayload.IsValid());
	TestEqual(TEXT("Destruction does not execute the callback again"), CallbackCount, 1);

	Frame = CStmList::AddFrame(2, nullptr);
	TestTrue(TEXT("Frame reuses callback storage"), static_cast<void*>(Frame) == Storage);
	TestTrue(TEXT("Reused node has the frame kind"), Frame->_Kind == EKind::Frame);
	TestEqual(TEXT("Reused node has the new level"), Frame->_Level, 2);
	TestTrue(TEXT("Reused node has the new predecessor"), Frame->_Previous == nullptr);
	delete Frame;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseStmNodeCapacityTest, "Verse.STM.NodeStorage.Capacity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseStmNodeCapacityTest::RunTest(const FString& Parameters)
{
	StmNodePool.Empty();
	ON_SCOPE_EXIT { StmNodePool.Empty(); };
	if (!TestTrue(TEXT("No AutoRTFM transaction is running"), AutoRTFM::IsIdle()))
	{
		return false;
	}

	CStmList* Nodes[FStmNodePool::MaxFreeNodes + 2];
	for (CStmList*& Node : Nodes)
	{
		Node = CStmList::AddFrame(0, nullptr);
	}
	for (CStmList* Node : Nodes)
	{
		delete Node;
	}
	TestEqual(TEXT("Retained storage is bounded"), StmNodePool.Num(), FStmNodePool::MaxFreeNodes);

	for (CStmList*& Node : Nodes)
	{
		Node = CStmList::AddFrame(0, nullptr);
	}
	TestEqual(TEXT("Allocation drains retained storage before using the heap"), StmNodePool.Num(), 0);
	for (CStmList* Node : Nodes)
	{
		delete Node;
	}
	TestEqual(TEXT("Repeated reuse keeps the same bound"), StmNodePool.Num(), FStmNodePool::MaxFreeNodes);
	return true;
}

#endif

#endif // !WITH_VERSE_VM
