// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AutoRTFM/Defines.h"
#include "Constants.h"
#include "Defines.h"

#include <cstdarg>  // for va_list
#include <cstddef>  // for size_t

// Define UE_AUTORTFM_API (DLL export / import attributes)
#if defined(__cplusplus) && defined(__UNREAL__) \
	&& !(defined(UE_AUTORTFM_DO_NOT_INCLUDE_PLATFORM_H) && UE_AUTORTFM_DO_NOT_INCLUDE_PLATFORM_H)
// Include HAL/Platform.h for DLLIMPORT / DLLEXPORT definitions, which
// UBT can use as a definition for AUTORTFM_API.
#include <HAL/Platform.h>
#define UE_AUTORTFM_API AUTORTFM_API
#else
#ifndef UE_AUTORTFM_API
#define UE_AUTORTFM_API
#endif
#endif

#ifdef __cplusplus
extern "C"
{
#endif

	// The C API exists for a few reasons:
	//
	// - It makes linking easy. AutoRTFM has to deal with a weird kind of linking
	//   where the compiler directly emits calls to functions with a given name.
	//   It's easiest to do that in llvm if the functions have C linkage and C ABI.
	// - It makes testing easy. Even seemingly simple C++ code introduces pitfalls
	//   for AutoRTFM. So very focused tests work best when written in C.
	// - It makes compiler optimizations much easier as there is no mangling to
	// 	 consider when looking for functions in the runtime we can optimize.
	//
	// We use snake_case for C API surface area to make it easy to distinguish.
	//
	// The C API should not be used directly - it is here purely as an
	// implementation detail.

	// This must match values in AutoRTFM::ETransactionStatus / AutoRTFM::ETransactionResult.
	typedef enum
	{
		autortfm_transaction_executing = 0,
		autortfm_transaction_committed,
		autortfm_transaction_aborted_by_request,
		autortfm_transaction_aborted_by_language,
		autortfm_transaction_aborted_by_cascading_abort,
		autortfm_transaction_aborted_by_cascading_retry,
		autortfm_transaction_aborted_by_fallback,
	} autortfm_transaction_status;

	// AutoRTFM logging severity.
	typedef enum
	{
		autortfm_log_verbose = 0,
		autortfm_log_info,
		autortfm_log_warn,
		autortfm_log_error,
		autortfm_log_fatal,
	} autortfm_log_severity;

	// Flags that can be passed to autortfm_record_open_write_with_flags().
	typedef enum
	{
		// No flags applied to the write.
		autortfm_write_default = 0x0,
		// The write should not be considered by the AutoRTFM sanitizer.
		autortfm_write_no_sanitize = 0x1,
		// The autortfm_extern_api::RollbackWrite will be called to perform
		// the rollback for this write if the transaction is aborted.
		autortfm_write_custom_rollback = 0x2,
		// Custom flag bits which can be used by the custom abort callbacks.
		// Requires autortfm_write_custom_rollback for usage.
		autortfm_write_custom_flag_0 = 0x4,
		autortfm_write_custom_flag_1 = 0x8,
	} autortfm_write_flags;

	// An opaque unique identifier for a transaction.
	typedef uint64_t autortfm_transaction_id;

	// A single frame of a callstack capture.
	typedef unsigned long long autortfm_callstack_frame;

	// Function pointers used by AutoRTFM for heap allocations, etc.
	typedef struct
	{
		// The function used to allocate memory from the heap. Must not be null.
		// This API should never return null; if the allocator cannot satisfy the request, it must abort the program.
		void* (*Allocate)(size_t Size, size_t Alignment);

		// The function used to reallocate memory from the heap. Must not be null.
		// This API should never return null; if the allocator cannot satisfy the request, it must abort the program.
		void* (*Reallocate)(void* Pointer, size_t Size, size_t Alignment, size_t PreviousSize);

		// The function used to allocate zeroed memory from the heap. Must not be null.
		// This API should never return null; if the allocator cannot satisfy the request, it must abort the program.
		void* (*AllocateZeroed)(size_t Size, size_t Alignment);

		// The function used to free memory allocated by Allocate(), Reallocate() or AllocateZeroed().
		// Must not be null.
		void (*Free)(void* Pointer, size_t AllocationSize);

		// Function used to log messages using a printf-style format string and va_list arguments.
		// Strings use UTF-8 encoding.
		// Must not be null.
		void (*Log)(
			const char* File, int Line, void* ProgramCounter, autortfm_log_severity Severity, const char* Format, va_list Args);

		// Function used to log messages with a callstack using a printf-style format string and va_list arguments.
		// Strings use UTF-8 encoding.
		// Must not be null.
		void (*LogWithCallstack)(void* ProgramCounter, autortfm_log_severity Severity, const char* Format, va_list Args);

		// Function used to report an ensure failure using a printf-style format string and va_list arguments.
		// Strings use UTF-8 encoding.
		// Must not be null.
		void (*EnsureFailure)(
			const char* File, int Line, void* ProgramCounter, const char* Condition, const char* Format, va_list Args);

		// Function used to query whether a log severity is active.
		// Must not be null.
		bool (*IsLogActive)(autortfm_log_severity Severity);

		// Performs a capture of the currently executing callstack, writing at most MaxFrames frame
		// addresses to StackOut, starting with with the most deeply nested frame.
		// Returns the number of frame addresses actually written.
		// Must not be null.
		size_t (*CaptureCallstack)(size_t MaxFrames, autortfm_callstack_frame* StackOut);

		// Prints a callstack captured with CaptureCallstack to the log with the
		// given severity.
		// Must not be null.
		void (*LogCallstack)(autortfm_log_severity Severity, size_t Count, autortfm_callstack_frame const* Stack);

		// Optional callback to be informed when the value returned by
		// ForTheRuntime::IsAutoRTFMRuntimeEnabled() changes.
		// Can be null.
		void (*OnRuntimeEnabledChanged)();

		// Optional callback to be informed when the value returned by
		// ForTheRuntime::GetRetryTransaction() changes.
		// Can be null.
		void (*OnRetryTransactionsChanged)();

		// Optional callback invoked when an internal abort initiates fallback to
		// non-AutoRTFM execution, before transactions unwind and the runtime is disabled.
		// Can be null.
		void (*OnFallback)();

#if AUTORTFM_SANITIZER
		// Optional callback to be informed when the value returned by
		// ForTheRuntime::GetSanitizerMode() changes.
		// Can be null.
		void (*OnSanitizerModeChanged)();

		// Optional callback to be informed when the value returned by
		// ForTheRuntime::SanitizerRecordClosedWriteCallstacks() changes.
		// Can be null.
		void (*OnSanitizerRecordClosedWriteCallstacksChanged)();
#endif  // AUTORTFM_SANITIZER

#if AUTORTFM_NOTIFY_ON_THROW
		// Optional callback when a throw-try block is entered.
		// Returns an opaque user pointer.
		// Can be null.
		void* (*OnEnterTry)();

		// Optional callback when a transaction fails and the stack is unwound with a throw.
		// The passed pointer is the value return by OnEnterTry.
		// Can be null.
		void (*OnThrow)(void*);
#endif  // AUTORTFM_NOTIFY_ON_THROW

		// Custom abort handler for writes that were added with the
		// autortfm_write_custom_rollback flag. It is the responsibility of this
		// function to perform the rollback (copy of Size bytes from Value to
		// Address).
		// A single call may cover several writes with the same flags, recorded
		// at adjacent addresses and condensed into one contiguous block of
		// memory.
		// A write may be split across several calls, but only at offsets from
		// the start of the write that are a multiple of 8 bytes.
		// Calls are ordered starting with the most recently recorded writes.
		// Address / Value pointers are ordered starting with the least recently
		// recorded writes.
		void (*RollbackWrite)(void* Address, const void* Value, size_t Size, autortfm_write_flags Flags);
	} autortfm_extern_api;

#if AUTORTFM_COVERAGE
	// A description of the build that AutoRTFM is part of, which is recorded in
	// every coverage file, so that a coverage file can be described to a person
	// without anything else being consulted.
	typedef struct
	{
		// The changelist the build was made from, or 0 if it is not known.
		int32_t Changelist;

		// The build version as UTF-8, or null if it is not known.
		const char* BuildVersion;

		// The URL of the job that produced the build as UTF-8, or null if it is
		// not known.
		const char* BuildURL;
	} autortfm_build_info;

	// How a coverage build records coverage. See Documentation/Coverage.md.
	typedef struct
	{
		// A description of the build. AutoRTFM copies its strings, so they need
		// not outlive autortfm_initialize.
		autortfm_build_info BuildInfo;

		// Makes this process write no coverage files of its own, for a process
		// that only forks the processes that do the work. Its marks are kept in
		// memory, and every child it forks writes them into its own files, along
		// with its own marks. Marks the process makes after its last fork are
		// lost. A call to autortfm_coverage_reexport_images ends this, for a
		// process that becomes the worker without forking.
		bool bDeferExportUntilFork;
	} autortfm_coverage_options;
#endif

	// What autortfm_initialize sets the library up with.
	typedef struct
	{
		// Function pointers used by AutoRTFM for heap allocations, logging and
		// so on. Every one must be set, except where autortfm_extern_api says
		// otherwise.
		autortfm_extern_api ExternAPI;

#if AUTORTFM_COVERAGE
		autortfm_coverage_options Coverage;
#endif
	} autortfm_initialize_options;

#if UE_AUTORTFM_ENABLED
	// Initialize the AutoRTFM library.
	// Must only be called once for the lifetime of the application.
	// AutoRTFM copies what it needs from Options, which must be non-null, so
	// Options need not outlive the call.
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_initialize(const autortfm_initialize_options* Options) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_initialize(const autortfm_initialize_options* Options) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(Options);
}
#endif

#if UE_AUTORTFM_ENABLED
	// Shutdown the AutoRTFM library.
	// Must only be called once for the lifetime of the application, after autortfm_initialize().
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_shutdown() AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_shutdown() AUTORTFM_NOEXCEPT {}
#endif

#if UE_AUTORTFM_ENABLED
	// Note: There is no implementation of this function.
	// The AutoRTFM compiler will replace all calls to this function with a constant boolean value.
	UE_AUTORTFM_API bool autortfm_is_closed(void) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE bool autortfm_is_closed(void) AUTORTFM_NOEXCEPT
{
	return false;
}
#endif

// Debug utility: place a call to this function in a function body to have the
// AutoRTFM compiler dump that function's IR at each pipeline stage (pre/post
// EarlyPass, pre/post InstrumentationPass). The call is stripped after the
// final dump. Has no effect when AutoRTFM is disabled.
#if UE_AUTORTFM_ENABLED
	[[clang::autortfm(autortfm_mode_internal)]] UE_AUTORTFM_API void autortfm_debug_dump_ir(void) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_debug_dump_ir(void) AUTORTFM_NOEXCEPT {}
#endif

#if UE_AUTORTFM_ENABLED
	// Returns the current AutoRTFM context status.
	// This function is handled specially in the compiler and will be constant
	// folded as autortfm_status_on_track in closed code, or preserved as a
	// function call in open code.
	AUTORTFM_OPEN UE_AUTORTFM_API autortfm_context_status autortfm_get_context_status(void) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE autortfm_context_status autortfm_get_context_status(void) AUTORTFM_NOEXCEPT
{
	return autortfm_status_idle;
}
#endif

#if UE_AUTORTFM_ENABLED
	// Returns true if the AutoRTFM context status is equal to Status.
	// This is equivallent to (autortfm_get_context_status() == Status) and exists
	// as a constant-folding optimization for non-optimized builds.
	// This function is handled specially in the compiler and will be constant
	// folded if possible.
	AUTORTFM_OPEN UE_AUTORTFM_API bool autortfm_is_context_status(autortfm_context_status Status) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE bool autortfm_is_context_status(autortfm_context_status Status) AUTORTFM_NOEXCEPT
{
	return Status == autortfm_status_idle;
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API autortfm_transaction_status autortfm_transact(
		void (*UninstrumentedWork)(void*), void (*InstrumentedWork)(void*), void* Arg) AUTORTFM_EXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE autortfm_transaction_status autortfm_transact(
	void (*UninstrumentedWork)(void*), void (*InstrumentedWork)(void*), void* Arg) AUTORTFM_EXCEPT
{
	UE_AUTORTFM_UNUSED(InstrumentedWork);
	UninstrumentedWork(Arg);
	return autortfm_transaction_committed;
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API autortfm_transaction_status autortfm_transact_then_open(
		void (*UninstrumentedWork)(void*), void* Arg) AUTORTFM_EXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE autortfm_transaction_status autortfm_transact_then_open(
	void (*UninstrumentedWork)(void*), void* Arg) AUTORTFM_EXCEPT
{
	UninstrumentedWork(Arg);
	return autortfm_transaction_committed;
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API UE_AUTORTFM_FORCENOINLINE void autortfm_abort_transaction() AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_abort_transaction() AUTORTFM_NOEXCEPT {}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API UE_AUTORTFM_FORCENOINLINE void autortfm_cascading_abort_transaction() AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_cascading_abort_transaction() AUTORTFM_NOEXCEPT {}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API UE_AUTORTFM_FORCENOINLINE void autortfm_cascading_retry_transaction() AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_cascading_retry_transaction() AUTORTFM_NOEXCEPT {}
#endif

#if UE_AUTORTFM_ENABLED
	AUTORTFM_DISABLE UE_AUTORTFM_API void* autortfm_push_stack_start(void* TransactionStackStart) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void* autortfm_push_stack_start(void* TransactionStackStart) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(TransactionStackStart);
	return 0;
}
#endif

#if UE_AUTORTFM_ENABLED
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_pop_stack_start(void* PreviousStackStart) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_pop_stack_start(void* PreviousStackStart) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(PreviousStackStart);
}
#endif

#if UE_AUTORTFM_ENABLED
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_start_transaction() AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_start_transaction() AUTORTFM_NOEXCEPT {}
#endif

#if UE_AUTORTFM_ENABLED
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_commit_transaction() AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_commit_transaction() AUTORTFM_NOEXCEPT {}
#endif

#if UE_AUTORTFM_ENABLED
	AUTORTFM_OPEN UE_AUTORTFM_API autortfm_transaction_id autortfm_current_transaction_id() AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE autortfm_transaction_id autortfm_current_transaction_id() AUTORTFM_NOEXCEPT
{
	return 0;
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_FORCENOINLINE UE_AUTORTFM_API void autortfm_open(void (*work)(void* arg), void* arg);
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_open(void (*work)(void* arg), void* arg)
{
	work(arg);
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_FORCENOINLINE UE_AUTORTFM_API void autortfm_open_no_sanitize(void (*work)(void* arg), void* arg);
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_open_no_sanitize(void (*work)(void* arg), void* arg)
{
	work(arg);
}
#endif

#if UE_AUTORTFM_ENABLED
	[[nodiscard]] UE_AUTORTFM_API autortfm_transaction_status autortfm_close(
		void (*UninstrumentedWork)(void*), void (*InstrumentedWork)(void*), void* Arg);
#else
AUTORTFM_DISABLE_UNREACHABLE_CODE_WARNINGS
[[nodiscard]] UE_AUTORTFM_CRITICAL_INLINE autortfm_transaction_status autortfm_close(
	void (*UninstrumentedWork)(void*), void (*InstrumentedWork)(void*), void* Arg)
{
	UE_AUTORTFM_UNUSED(UninstrumentedWork);
	UE_AUTORTFM_UNUSED(InstrumentedWork);
	UE_AUTORTFM_UNUSED(Arg);
#if defined(__clang__)
	__builtin_trap();
#endif
	return autortfm_transaction_aborted_by_request;
}
AUTORTFM_RESTORE_UNREACHABLE_CODE_WARNINGS
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API void autortfm_record_open_write(void* Ptr, size_t Size) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_record_open_write(void* Ptr, size_t Size) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(Ptr);
	UE_AUTORTFM_UNUSED(Size);
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API void autortfm_record_open_write_with_flags(void* Ptr, size_t Size, autortfm_write_flags Flags) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_record_open_write_with_flags(
	void* Ptr, size_t Size, autortfm_write_flags Flags) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(Ptr);
	UE_AUTORTFM_UNUSED(Size);
	UE_AUTORTFM_UNUSED(Flags);
}
#endif

	// autortfm_open_to_closed_mapping maps an open function to its closed variant.
	struct autortfm_open_to_closed_mapping
	{
		void* Open;
		void* Closed;
	};

	// autortfm_open_to_closed_table holds a pointer to a null-terminated list of
	// autortfm_open_to_closed_mapping, and an intrusive linked-list pointer to the
	// previous and next registered autortfm_open_to_closed_table.
	struct autortfm_open_to_closed_table
	{
		// Null-terminated open function to closed function mapping table.
		const struct autortfm_open_to_closed_mapping* Mappings;
		// An intrusive linked-list pointer to the previous autortfm_open_to_closed_table.
		// Used by autortfm_register_open_to_closed_functions().
		struct autortfm_open_to_closed_table* Prev;
		// An intrusive linked-list pointer to the next autortfm_open_to_closed_table.
		// Used by autortfm_register_open_to_closed_functions().
		struct autortfm_open_to_closed_table* Next;
	};

#if UE_AUTORTFM_ENABLED
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_register_open_to_closed_functions(
		struct autortfm_open_to_closed_table* Table) AUTORTFM_NOEXCEPT;
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_unregister_open_to_closed_functions(
		struct autortfm_open_to_closed_table* Table) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_register_open_to_closed_functions(autortfm_open_to_closed_table* Table) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(Table);
}
UE_AUTORTFM_CRITICAL_INLINE void autortfm_unregister_open_to_closed_functions(autortfm_open_to_closed_table* Table) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(Table);
}
#endif

	// autortfm_coverage_image describes the closed-function coverage flags of one
	// linked image. The AutoRTFM compiler emits exactly one in every executable or
	// shared library that has a translation unit built with -autortfm-coverage,
	// and a constructor in that image passes it to
	// autortfm_coverage_register_image(). A modular build therefore registers one
	// per module, and a monolithic build registers one for the whole program.
	//
	// The compiler writes Version, Start, Stop, Bias and Sentinel, and
	// zero-initializes the rest, which the runtime owns. Keeping the runtime's state in the record is
	// what lets an image register before the runtime is initialized, without an
	// allocation. The layout is shared with EmitCoverageImage in the EpicClang
	// AutoRTFM pass, so the two change together and Version is bumped.
	struct autortfm_coverage_image
	{
		// Layout version, which the runtime checks before reading anything else.
		uint32_t Version;
		// Runtime-owned registration state.
		uint32_t State;
		// The first flag byte of this image, and one past the last.
		uint8_t* Start;
		uint8_t* Stop;
		// This image's displacement from a flag to the byte that records it, which
		// the runtime publishes once it has mapped the image's coverage file.
		int64_t* Bias;
		// This image's sentinel flag, which lies in [Start, Stop) and which no
		// probe ever marks. Its offset from Start is written into the image's
		// coverage file, so that a reader can refuse a file in which it is set.
		uint8_t* Sentinel;
		// Runtime-owned intrusive list pointer.
		struct autortfm_coverage_image* Next;
		// Runtime-owned. The mapping of the coverage file that backs the flags.
		uint8_t* View;
	};

#if UE_AUTORTFM_ENABLED
	// Registers and unregisters an image's coverage flags. Only compiler-emitted
	// code calls these, and they are defined only when the runtime is built with
	// coverage, so a target whose compiler flag and runtime disagree fails to
	// link rather than recording nothing.
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_coverage_register_image(
		struct autortfm_coverage_image* Image) AUTORTFM_NOEXCEPT;
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_coverage_unregister_image(
		struct autortfm_coverage_image* Image) AUTORTFM_NOEXCEPT;

	// Gives this process coverage files of its own, starting from every mark it
	// has made so far. A process that forks does this in every child by itself,
	// so that a child never marks its parent's files. A process brought back
	// from a snapshot of another process's memory calls this once it is running,
	// because it would otherwise mark the files of the process it was taken
	// from. The files are made on the way into the next transaction. Does
	// nothing in a build without coverage.
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_coverage_reexport_images(void) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_coverage_reexport_images(void) AUTORTFM_NOEXCEPT
{
}
#endif

#if UE_AUTORTFM_ENABLED
	AUTORTFM_OPEN UE_AUTORTFM_API bool autortfm_is_on_current_transaction_stack(void* Ptr) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE bool autortfm_is_on_current_transaction_stack(void* Ptr) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(Ptr);
	return false;
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API void autortfm_on_commit(void (*work)(void* arg), void* arg);
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_on_commit(void (*work)(void* arg), void* arg)
{
	work(arg);
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API void autortfm_on_pre_abort(void (*work)(void* arg), void* arg) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_on_pre_abort(void (*work)(void* arg), void* arg) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(work);
	UE_AUTORTFM_UNUSED(arg);
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API void autortfm_on_abort(void (*work)(void* arg), void* arg) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_on_abort(void (*work)(void* arg), void* arg) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(work);
	UE_AUTORTFM_UNUSED(arg);
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API void autortfm_push_on_abort_handler(const void* key, void (*work)(void* arg), void* arg) AUTORTFM_NOEXCEPT;
	UE_AUTORTFM_API void autortfm_pop_on_abort_handler(const void* key) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_push_on_abort_handler(
	const void* key, void (*work)(void* arg), void* arg) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(key);
	UE_AUTORTFM_UNUSED(work);
	UE_AUTORTFM_UNUSED(arg);
}

UE_AUTORTFM_CRITICAL_INLINE void autortfm_pop_on_abort_handler(const void* key) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(key);
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API void* autortfm_did_allocate(void* ptr, size_t size) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void* autortfm_did_allocate(void* ptr, size_t size) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(size);
	return ptr;
}
#endif

#if UE_AUTORTFM_ENABLED
	UE_AUTORTFM_API void autortfm_did_free(void* ptr) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_did_free(void* ptr) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(ptr);
}
#endif

// If running with AutoRTFM enabled, then perform an ABI check between the
// AutoRTFM compiler and the AutoRTFM runtime, to ensure that memory is being
// laid out in an identical manner between the AutoRTFM runtime and the AutoRTFM
// compiler pass. Should not be called manually by the user, a call to this will
// be injected by the compiler into a global constructor in the AutoRTFM compiled
// code.
#if UE_AUTORTFM_ENABLED
	AUTORTFM_DISABLE UE_AUTORTFM_API void autortfm_check_abi(void* ptr, size_t size) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_check_abi(void* ptr, size_t size) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(ptr);
	UE_AUTORTFM_UNUSED(size);
}
#endif

#if UE_AUTORTFM_ENABLED
	// Called when execution unexpectedly reaches a code path that was considered unreachable.
	// Either aborts execution of the program or aborts the current transaction, depending on the
	// current 'InternalAbortAction' state.
	[[noreturn]] AUTORTFM_OPEN UE_AUTORTFM_API void autortfm_unreachable(const char* Message) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void autortfm_unreachable(const char* Message) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(Message);
}
#endif

#if UE_AUTORTFM_ENABLED
	// Given an open function pointer, returns the equivalent closed function pointer.
	extern "C" [[clang::preserve_most]] UE_AUTORTFM_FORCENOINLINE UE_AUTORTFM_API void* autortfm_lookup_function(
		void* OriginalFunction) AUTORTFM_NOEXCEPT;
#else
UE_AUTORTFM_CRITICAL_INLINE void* autortfm_lookup_function(void* OriginalFunction) AUTORTFM_NOEXCEPT
{
	UE_AUTORTFM_UNUSED(OriginalFunction);
	return nullptr;
}
#endif

#ifdef __cplusplus
}  // extern "C"
#endif
