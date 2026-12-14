// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Serialization/Archive.h"
#include "UObject/Linker.h"
#include "UObject/LinkerLoad.h"
#include "UObject/Object.h"
#include "UObject/ObjectResource.h"

#include <type_traits>

namespace UE::DNA3Module::Private
{
	// The archive an object's own bytes load from, and where it says the object's export ends at the latest. Not every
	// archive holds a read to what it has - the cooked loader's reads on behind its export - so each read of the object's
	// own is asked for here first. Under the cooked loader, with no linker, the archive's size and position are its
	// current export's (AsyncLoading2's FExportArchive). Hostile bytes are bounded here beside the engine's own machinery,
	// on purpose.
	struct FLoadArchive
	{
		FLoadArchive(FArchive& InAr, const UObject* Owner)
			: Ar(InAr)
		{
			const FLinkerLoad* Linker = Cast<FLinkerLoad>(Ar.GetLinker());
			if (Linker == nullptr)
			{
				End = Ar.TotalSize();
			}
			// A linker hands an export of a text-format package out through an adapter that ends the
			// process when asked for its size and whose position is no offset of the file: neither is used.
			else if (!Linker->IsTextFormat())
			{
				// The owner's own export entry, by its linker index, holds the reads to that export's bytes.
				if (Owner != nullptr && Owner->GetLinker() == Linker && Linker->ExportMap.IsValidIndex(Owner->GetLinkerIndex()))
				{
					Export = &Linker->ExportMap[Owner->GetLinkerIndex()];
					// A damaged export map claims an export past its file.
					const int64 FileSize = Ar.TotalSize();
					End = FileSize >= 0 ? FMath::Min(Export->SerialOffset + Export->SerialSize, FileSize) : Export->SerialOffset + Export->SerialSize;
				}
				else
				{
					End = Ar.TotalSize();
				}
			}
		}

		// Whether Num more bytes are there; true where the archive does not say.
		bool Holds(int64 Num) const
		{
			return End < 0 || Num <= End - Ar.Tell();
		}

		// Whether the export is read to its end; true where the archive does not say where that is. Not !Holds(1): under a
		// linker reading no export of Owner's, End is the file's and sound bytes hold more.
		bool IsAtTheEnd() const
		{
			return !EndIsTheExports(true) || Ar.Tell() >= End;
		}

		// A value of fixed size, read where its bytes are there.
		template <typename T>
		bool Read(T& OutValue) const
		{
			static_assert(std::is_arithmetic_v<T>, "a value whose bytes are its size");
			if (!Holds(static_cast<int64>(sizeof(OutValue))))
			{
				return false;
			}
			Ar << OutValue;
			return true;
		}

		// Num bytes, as TArray<uint8>'s save writes them behind their count; false, ahead of any allocation, for a length
		// the archive does not hold. An archive that gives fewer ends in error.
		bool ReadBytes(int32 Num, TArray<uint8>& OutBytes) const
		{
			if (Num < 0 || !Holds(Num))
			{
				return false;
			}
			if (End >= 0)
			{
				OutBytes.Reserve(Num);
			}
			// Where the archive does not say what it holds, the array grows with the bytes it gives, never to a lying Num.
			constexpr int32 Block = 1 << 16;
			while (OutBytes.Num() < Num && !Ar.IsError())
			{
				const int32 Step = FMath::Min(Block, Num - OutBytes.Num());
				const int32 At = OutBytes.AddUninitialized(Step);
				Ar.Serialize(OutBytes.GetData() + At, Step);
			}
			return true;
		}

		// Behind a refused read: at the export's end where EndIsTheExports(bSeekWithNoLinker), the load of what follows
		// reading on from there; elsewhere the archive is set in error. A refusal the object's load fails with passes false, one
		// the object reads past as data it does not hold passes true.
		void SkipToTheEnd(bool bSeekWithNoLinker) const
		{
			if (EndIsTheExports(bSeekWithNoLinker))
			{
				Ar.Seek(End);
			}
			else
			{
				Ar.SetError();
			}
		}

		// Whether End is the export's end: under Owner's linker, and where bWithNoLinker under an archive with no linker that
		// says what it holds, its export's under the cooked loader.
		bool EndIsTheExports(bool bWithNoLinker) const
		{
			return Export != nullptr || (bWithNoLinker && End >= 0 && Ar.GetLinker() == nullptr);
		}

		FArchive& Ar;
		// Owner's export where Ar is the linker of Owner's package reading it; null elsewhere.
		const FObjectExport* Export = nullptr;
		// A position of Ar: the export's end under that linker, the archive's elsewhere; below zero where
		// the archive does not say what it holds.
		int64 End = INDEX_NONE;
	};
}
