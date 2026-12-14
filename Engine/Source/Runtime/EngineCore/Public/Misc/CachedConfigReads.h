// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/ConfigAccessTracking.h"

#if UE_WITH_CONFIG_TRACKING

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Misc/ConfigAccessData.h"
#include "UObject/NameTypes.h"

#define UE_API ENGINECORE_API

namespace UE::ConfigAccessTracking
{

/**
 * The config reads made while computing a value that is then cached for the whole process.
 *
 * Cooks record config reads as dependencies of the package being processed on the reading thread, so without this a
 * cache hit gives the dependency only to the first package per process that computes the value. Replaying the reads
 * gives it to every package that uses the value.
 */
class FRecordedConfigReads
{
public:
	/**
	 * Reports the recorded reads to the config read callbacks again, on the current thread, without reading the
	 * values; the cook's config tracker attributes them to the current package.
	 */
	UE_API void Replay() const;

private:
	friend class FConfigReadRecorder;

	/** Sorted and unique; RequestingPlatform is always null since it comes from the package scope at replay time. */
	TArray<FConfigAccessData> Reads;
};

/** Records the config reads made on the current thread while in scope. */
class FConfigReadRecorder
{
public:
	UE_NONCOPYABLE(FConfigReadRecorder);

	UE_API explicit FConfigReadRecorder(FRecordedConfigReads& InRecording);
	UE_API ~FConfigReadRecorder();

private:
	FRecordedConfigReads& Recording;
	FConfigValueReadCallbackId CallbackId;
};

/**
 * Whether config reads are recorded for cooks: in the cook commandlet (or an automation test) while anything subscribes
 * to config reads, such as the cook's config tracker when dependency tracking is on. Callers skip recording and
 * replaying when false.
 */
UE_API bool IsConfigReadTrackingActive();

/**
 * Whether the current thread records config reads as cook dependencies of a package that has not yet received, for
 * the current target platform, the reads behind the cached value CacheKey. Marks them as received. Returns false, and
 * marks nothing, outside package build scopes (including UE_COOK_DISABLE_PACKAGE_ACCESS_TRACKING_SCOPED scopes) and
 * when config reads are not tracked.
 */
UE_API bool ShouldProvideCachedConfigReads(FStringView CacheKey);
/** ShouldProvideCachedConfigReads for a key that is already an FName. */
UE_API bool ShouldProvideCachedConfigReadsByName(FName CacheKey);

/**
 * For a single config value cached in a function-local static: reads Section/Key from Filename again when the current
 * package has not yet received it for the current target platform, so every package that uses the cached value records
 * it, not only the first one per process. Call on every use of the cached value. CacheKey names the value.
 */
UE_API void ProvideCachedConfigValueRead(FName CacheKey, const TCHAR* Section, const TCHAR* Key, const FString& Filename);

} // namespace UE::ConfigAccessTracking

/** Place right after a function-local static that caches Section/Key of Filename; see ProvideCachedConfigValueRead. */
#define UE_PROVIDE_CACHED_CONFIG_VALUE_READ(Section, Key, Filename) \
	do \
	{ \
		static const FName UE_CachedConfigValueKey(*(FString(Filename) + TEXT(":") + (Section) + TEXT(":") + (Key))); \
		UE::ConfigAccessTracking::ProvideCachedConfigValueRead(UE_CachedConfigValueKey, (Section), (Key), (Filename)); \
	} while (0)

#undef UE_API

#else

#define UE_PROVIDE_CACHED_CONFIG_VALUE_READ(Section, Key, Filename) do { } while (0)

#endif // UE_WITH_CONFIG_TRACKING
