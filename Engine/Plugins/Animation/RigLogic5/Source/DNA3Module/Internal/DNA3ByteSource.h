// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Tasks/Task.h"

#include "DNA3Image.h"

#include <n2io/Streaming.h>
#include <trio/streams/MemoryStream.h>

// The bytes of the reads a byte source answered Done, and the reads it was asked for. The tests' record of the source.
struct FDNA3ReadCount
{
	// Counted by readAsync, ahead of its answer. Plain members: in the product the fragments' fetch inside
	// FDNA3ImageLock::Fetch is the one caller of readAsync, and a FMutableResidency lock has one holder, on one thread at a time.
	FDNA3IssuedReads Issued;
	// Read from storage: a bulk read of a payload its package holds.
	uint64 NumBytesRead = 0;
	// Copied from memory the source already held: the inline data, a payload in memory.
	uint64 NumBytesCopied = 0;
};

// The byte source an FDNA3Image streams from. A read answers once, on the thread owning the image then: inside
// readAsync, Cancel or Advance, or inside the source's end. A read's landing triggers a task event alone. A source's
// end waits for the reads still in flight.
class FDNA3ByteSource : public n2io::RangedByteSource
{
public:
	// Issues the reads readAsync held back since the last Flush and triggers OnFetched once every one has landed: on the
	// thread they land on, or inside Flush where it holds none back. A landed read answers inside the next Advance.
	virtual void Flush(UE::Tasks::FTaskEvent OnFetched) = 0;
	// Every read held back answers Cancelled; every read in flight is asked to end and lands, Cancelled or Done, as its
	// storage ends it. Waits for nothing.
	virtual void Cancel() = 0;
	// Answers the reads of every Flush whose OnFetched has completed. The thread owning the image.
	virtual void Advance() = 0;
	// Whether a read of the bytes from the offset on, as many as the second argument, is one the source holds bytes for:
	// false only where it would answer Failed whatever the storage does. A source that leaves no byte out holds them all.
	virtual bool HoldsBytes(std::uint64_t, std::uint64_t) const
	{
		return true;
	}

	// Counts the read in the record's Issued and hands it to IssueRead: no source leaves one out of the record.
	virtual void readAsync(std::uint64_t offset, char* destination, std::size_t numBytes, n2io::ReadCallback cb, void* userData, n2io::CancelToken token) override final
	{
		ForTestRecord([numBytes](FDNA3ReadCount& Record)
		{
			++Record.Issued.NumUnits;
			Record.Issued.NumBytes += static_cast<uint64>(numBytes);
		});
		IssueRead(offset, destination, numBytes, cb, userData, MoveTemp(token));
	}
	// The record's Issued; none in a build without the tests' record. The thread owning the image.
	FDNA3IssuedReads GetIssuedReads() const
	{
#if WITH_DEV_AUTOMATION_TESTS
		return TestRecord.Issued;
#else
		return FDNA3IssuedReads();
#endif
	}

protected:
	// readAsync's read, answered as the source's own contract says.
	virtual void IssueRead(std::uint64_t Offset, char* Destination, std::size_t NumBytes, n2io::ReadCallback Callback, void* UserData, n2io::CancelToken Token) = 0;

	// Calls Write with the record where the build has tests, and nothing elsewhere: by readAsync, and by the source that
	// answers a read Done.
	template <typename FWrite>
	void ForTestRecord([[maybe_unused]] FWrite&& Write)
	{
#if WITH_DEV_AUTOMATION_TESTS
		Write(TestRecord);
#endif
	}

private:
	friend struct FDNA3ImageTestSeam;

#if WITH_DEV_AUTOMATION_TESTS
	FDNA3ReadCount TestRecord;
#endif
};

// One FDNA3ImageLock::Fetch: the answers its fragments owe it, and what they came to - Done, or the first of Cancelled
// and Failed one of them answered with. Written by the answers, on the thread owning the image; held by the image from
// the Fetch to the answer that settles it.
class FDNA3FetchRequest
{
public:
	FDNA3FetchRequest() = default;
	FDNA3FetchRequest(const FDNA3FetchRequest&) = delete;
	FDNA3FetchRequest& operator=(const FDNA3FetchRequest&) = delete;
	FDNA3FetchRequest(FDNA3FetchRequest&&) = delete;
	FDNA3FetchRequest& operator=(FDNA3FetchRequest&&) = delete;
	~FDNA3FetchRequest() = default;

private:
	friend class FDNA3Image;

	static void OnFragmentFetched(void* UserData, n2io::ReadResult Result);
	// One fragment's answer, or Fetch's own Done once it has issued every fragment.
	void OnFragmentCompleted(n2io::ReadResult::Status Answer);

	int32 NumPending = 0;
	n2io::ReadResult::Status Status = n2io::ReadResult::Status::Done;
};

namespace UE::DNA3Module
{
	// The bytes a save wrote into Stream; empty for a stream past what a TArray addresses.
	DNA3MODULE_API TArray<uint8> BytesOf(trio::MemoryStream& Stream);
}
