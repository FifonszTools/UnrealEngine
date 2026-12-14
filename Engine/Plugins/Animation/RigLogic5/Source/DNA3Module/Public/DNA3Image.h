// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "Tasks/Task.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/ValueOrError.h"

#include <dna3/DNA.h>
#include <dna3/Types.h>
#include <n2io/Filter.h>
#include <n2io/Image.h>
#include <n2io/Streaming.h>
#include <pma/ScopedPtr.h>

class FDNA3ByteSource;
class FDNA3FetchRequest;
class FDNA3Image;
class FDNA3MemoryResources;
class UDNA3Asset;
struct FDNA3ImportedImage;
struct FDNA3ImportReport;

// The tests' record of an image.
struct FDNA3ImageTestRecord
{
	// The Unload calls of its fetch locks made on the game thread.
	uint32 NumUnloadsOnTheGameThread = 0;
};

// The reads a byte source was asked for, a read a unit, whatever each came to.
struct FDNA3IssuedReads
{
	uint32 NumUnits = 0;
	uint64 NumBytes = 0;
};

// TryLock's token to an FDNA3Image's fragments, holding the image; empty means IsLocked, TryLock never waits. A whole image
// hands out any number, on any thread, none writing it; a streamed one hands out one, read by its holder alone on the thread
// it is on or moved to, its end ordering the holder's writes ahead of the next TryLock's. Move-only; moved from, empty.
class FDNA3LockedImage
{
public:
	DNA3MODULE_API FDNA3LockedImage();
	DNA3MODULE_API FDNA3LockedImage(FDNA3LockedImage&& Other);
	// Ends what it held first.
	DNA3MODULE_API FDNA3LockedImage& operator=(FDNA3LockedImage&& Other);
	FDNA3LockedImage(const FDNA3LockedImage&) = delete;
	FDNA3LockedImage& operator=(const FDNA3LockedImage&) = delete;
	DNA3MODULE_API ~FDNA3LockedImage();

	DNA3MODULE_API bool IsValid() const;

	// Every call below asks a locked image that IsValid.
	DNA3MODULE_API bool IsStreamed() const;
	DNA3MODULE_API bool HoldsEveryRigUnit() const;
	DNA3MODULE_API const dna3::DNA& GetDNA() const;
	// The DNA3 assets InComposition names - its own first, then those of the parts it names, in the DNA's order - as the
	// fragment that holds it states them; empty where no fragment holds it.
	DNA3MODULE_API TArray<uint32> GetCompositionAssetIds(n2io::PersistentId InComposition) const;
	// Filter narrows the payload gates to the units a load through it keeps (null: every one); a unit they validate that
	// is not resident answers UnitNotResident.
	DNA3MODULE_API dna3::Result Validate(dna3::ValidationTier Tiers, const n2io::ImageFilter* Filter = nullptr) const;
	// Whether every unit Filter keeps (null: every one) that is not Ready lies in bytes the image's source holds: a Fetch
	// through Filter asks for none its source answers Failed for want of bytes. True for a whole image; false where a
	// fragment refuses the walk. Reads the manifest alone.
	DNA3MODULE_API bool HoldsBytesOf(const n2io::ImageFilter* Filter) const;
#if WITH_EDITOR
	// DNA::validate(Tiers), then where bSemantic dna3algo::validate with no Error finding, keeping at most MaxNumIssues
	// findings in the report; the default is what an import asks. The structural mask is added under bSemantic: no
	// semantic walk reads ungated bytes.
	DNA3MODULE_API FDNA3ImportReport ValidateForImport(dna3::ValidationTier Tiers = dna3::ValidationTier::All, bool bSemantic = true, int32 MaxNumIssues = 1000) const;
#endif
	DNA3MODULE_API const TSharedRef<FDNA3MemoryResources>& GetMemoryResources() const;

protected:
	explicit FDNA3LockedImage(TSharedRef<const FDNA3Image>&& InImage);
	const FDNA3Image& GetImage() const;

private:
	friend class FDNA3Image;

	void End();

	TSharedPtr<const FDNA3Image> Image;
};

// TryLockToFetch's locked image, whose holder changes which units the image holds: each a block of its own, taken by a Fetch
// and given back by the Unload naming it, a view into it void from then. Off the game thread only where nothing writes the
// payloads behind the load (a cooked game): the issue reads their bulk data, which the editor's game thread saves.
class FDNA3FetchLock : public FDNA3LockedImage
{
public:
	FDNA3FetchLock() = default;
	FDNA3FetchLock(FDNA3FetchLock&& Other) = default;
	FDNA3FetchLock& operator=(FDNA3FetchLock&& Other) = default;

	// The fetch of OnFetched stands as the image's last from here: HasFetchInFlight, IsLocked and the asset's save see it
	// in flight until OnFetched completes. Ahead of every Fetch, with its OnFetched; changes nothing where the last fetch's
	// reads have not landed, and nothing of a whole image. Game thread.
	DNA3MODULE_API FDNA3FetchLock& ExpectFetch(UE::Tasks::FTaskEvent OnFetched);
	// Reads each non-resident unit Filter admits (null: all), OnFetched triggered once all land (at once where none is read);
	// the holder commits behind it, a lock ended first leaving that to the next. Refused, OnFetched triggered and Commit Failed:
	// behind an unlanded Fetch, an OnFetched not ExpectFetch's or completed, a refused fragment. Done reads are not layout-gated.
	// The reads it asked its source for, a unit's each, from the tests' record of the source: none in a build without it.
	DNA3MODULE_API FDNA3IssuedReads Fetch(const n2io::ImageFilter* Filter, UE::Tasks::FTaskEvent OnFetched);
	// Behind the last Fetch's OnFetched: every unit that arrived made resident, and what the reads came to. Done where no
	// Fetch is outstanding; Failed where the reads have not all landed.
	DNA3MODULE_API n2io::ReadResult::Status Commit();
	// Releases the bytes of every resident unit Filter admits (null: every one) but the fragments' Required units; a unit
	// in flight that Filter admits lands nothing and counts as Cancelled for its Fetch. The units released; none of a
	// whole image.
	DNA3MODULE_API uint32 Unload(const n2io::ImageFilter* Filter);

private:
	friend class FDNA3Image;

	explicit FDNA3FetchLock(TSharedRef<FDNA3Image>&& InImage);
	FDNA3Image& GetFetchedImage();
};

// A DNA3 image and its dna3::DNA, one Fragment per (assetId, fragmentId): whole (every byte, read zero-copy) or streamed from
// its manifest (a unit absent until a Fetch, and after an Unload). A load runs the Header and IndexTable gates alone; an
// untrusted image is Validate(Structural)'d before its first typed read, a streamed one over the units fetched, by their filter.
class FDNA3Image : public TSharedFromThis<FDNA3Image>
{
public:
#if WITH_EDITOR
	// The one maker from foreign bytes, which it takes: the load gates, then ValidateForImport of Tiers, bSemantic and
	// MaxNumIssues, an import's by default. No image where a gate refuses, bytes above the library's file version
	// (NewerFileVersion) among them; the report says which gate. An image made under fewer tiers than an import's is
	// for its report alone: no typed read is made of it.
	DNA3MODULE_API static FDNA3ImportedImage Import(TArray<uint8>&& InBytes, dna3::ValidationTier Tiers = dna3::ValidationTier::All, bool bSemantic = true, int32 MaxNumIssues = 1000);
#endif

	// Finds no read in flight - the asset's IsReadyForFinishDestroy and a residency's end wait for the last fetch's
	// landing; one that is, a defect, logs an Error and is cancelled and waited for - then answers the landed reads, on
	// whichever thread drops the last reference.
	DNA3MODULE_API ~FDNA3Image();
	FDNA3Image(const FDNA3Image&) = delete;
	FDNA3Image& operator=(const FDNA3Image&) = delete;
	FDNA3Image(FDNA3Image&&) = delete;
	FDNA3Image& operator=(FDNA3Image&&) = delete;

	// Empty where the image hands out none now. Answers no landed read: a locked image of it changes nothing.
	DNA3MODULE_API FDNA3LockedImage TryLock() const;
	// Empty where the image hands out none now; answers the reads of a fetch whose lock ended first, on the game thread.
	DNA3MODULE_API FDNA3FetchLock TryLockToFetch();
	// Empty for a streamed image.
	DNA3MODULE_API TConstArrayView<uint8> GetBytes() const;
	DNA3MODULE_API bool IsStreamed() const;
	// False for a streamed image whose stored layout holds no bytes of a unit a rig reads, which no fetch brings. Any thread.
	DNA3MODULE_API bool HoldsEveryRigUnit() const;
	// Whether the reads of its last Fetch have not all landed: a task event's state, no source is advanced. Game thread.
	DNA3MODULE_API bool HasFetchInFlight() const;
	// Blocks until the reads of its last Fetch have landed. Game thread.
	DNA3MODULE_API void WaitForFetch() const;
	// Asks the reads of its last Fetch to end where no locked image stands; they land as HasFetchInFlight then says.
	// Nothing of a whole image. Game thread.
	DNA3MODULE_API void CancelFetch() const;
	// Whether TryLock answers none now: a locked image stands, or HasFetchInFlight. Game thread.
	DNA3MODULE_API bool IsLocked() const;
	// The bytes of the resident units as the last holder of a fetch lock found them at its take: what the asset's resource
	// size reports while a locked image stands or off the game thread. Game thread.
	DNA3MODULE_API void SetResidentSize(uint64 NumBytes);
	DNA3MODULE_API uint64 GetResidentSize() const;

private:
	friend class UDNA3Asset;
	friend class FDNA3LockedImage;
	friend class FDNA3FetchLock;
	friend struct FDNA3ImageTestSeam;

	explicit FDNA3Image(const TSharedRef<FDNA3MemoryResources>& InMemoryResources);
	// Streamed from Source, which the image takes, over Manifest - the image's bytes from its first to the one ahead of its
	// first unit, or more: the manifest's Header and IndexTable gates alone. The refusal otherwise, LoadFailed for a null
	// Source or InMemoryResources, NewerFileVersion for a manifest above the library's file version.
	static TValueOrError<TSharedRef<FDNA3Image>, dna3::Result> Load(TConstArrayView<uint8> Manifest, TUniquePtr<FDNA3ByteSource>&& InSource, const TSharedPtr<FDNA3MemoryResources>& InMemoryResources);
	// Whole over InBytes, which it takes, the load gates alone. The refusal otherwise, LoadFailed for a null InMemoryResources.
	static TValueOrError<TSharedRef<FDNA3Image>, dna3::Result> Load(TArray<uint8>&& InBytes, const TSharedPtr<FDNA3MemoryResources>& InMemoryResources);
	// Whether a locked image may be handed out now; marks it held where the image is streamed. Game thread for a streamed one.
	bool TryHold() const;
	// Its source's answers to the reads that landed, and what the request came to once they settle it, which ends it; Done
	// with none. The thread owning the image: the holder of its fetch lock, or the game thread with no locked image standing.
	n2io::ReadResult::Status AnswerTheLandedReads();
	// Whether a locked image stands. Game thread.
	bool IsHeld() const;

	template <typename FWrite>
	void ForTestRecord([[maybe_unused]] FWrite&& Write)
	{
#if WITH_DEV_AUTOMATION_TESTS
		Write(TestRecord);
#endif
	}

	// The DNA allocates from its Image category. Declared first: destroyed last, behind every block the image gives back.
	TSharedRef<FDNA3MemoryResources> MemoryResources;
	TArray<uint8> Bytes;
	TUniquePtr<FDNA3ByteSource> Source;
	// Declared after Bytes and Source: destroyed first, while what it reads is still there.
	pma::ScopedPtr<dna3::DNA> DNA;
	// The last Fetch's, from its issue to the answer that settles it. Written by the thread owning the image.
	TUniquePtr<FDNA3FetchRequest> Request;
	// The last fetch's OnFetched, set by ExpectFetch on the game thread ahead of the hand-off: its completion is the one
	// thing of a fetch another thread's landing reaches.
	TOptional<UE::Tasks::FTaskEvent> Landed;
	// A streamed image is held from TryLock, which sets it on the game thread while none is set or the one set has
	// completed, to the locked image's end, which completes it on its holder's thread. Mutable: the lock's own flag.
	mutable TOptional<UE::Tasks::FTaskEvent> Held;
	uint64 ResidentSize = 0;
	// The stored layout's FDNA3ImageBulkData::HoldsEveryRigUnit, written by the asset's load behind the manifest's gate and
	// ahead of the image's hand-out, never after: read on any thread with no synchronization.
	bool bHoldsEveryRigUnit = true;
#if WITH_DEV_AUTOMATION_TESTS
	FDNA3ImageTestRecord TestRecord;
#endif
};
