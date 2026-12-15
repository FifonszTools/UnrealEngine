// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "n2io/Macros.h"

N2IO_IGNORE_STDLIB_WARNINGS_PUSH
#include <cstddef>
#include <cstdint>
#include <type_traits>
N2IO_IGNORE_STDLIB_WARNINGS_POP

namespace n2io {

// The byte count of a transfer that returns the count itself. A stream whose
// read and write return a result type declares std::size_t bytesOf(const
// ThatType&) beside that type, as trio does for trio::Result; StreamTraits
// calls bytesOf unqualified, so argument-dependent lookup finds it there.
constexpr std::size_t bytesOf(std::size_t moved) noexcept {
    return moved;
}

// Every call load, save and the merged write make on a stream goes through
// here, and n2io never consumes a partial count: read and write answer
// whether the WHOLE requested transfer happened with an Ok verdict, seek
// answers the stream's verdict, size is the stream's length in bytes. The
// default addresses the duck type read(char*, std::size_t),
// write(const char*, std::size_t), seek(std::uint64_t) and size(): an
// integral result is its own count and must equal the request; any other
// result must convert to true AND its bytesOf must equal the request, so a
// failing verdict carrying the full count is a short transfer. A stream of
// another shape specializes the trait for its type.
template<class TStream>
struct StreamTraits {
    static bool read(TStream& stream, char* destination, std::size_t length) {
        return whole(stream.read(destination, length), length);
    }

    static bool write(TStream& stream, const char* source, std::size_t length) {
        return whole(stream.write(source, length), length);
    }

    static bool seek(TStream& stream, std::uint64_t position) {
        N2IO_IGNORE_USELESS_CAST_PUSH
        return static_cast<bool>(stream.seek(position));
        N2IO_IGNORE_USELESS_CAST_POP
    }

    static std::uint64_t size(TStream& stream) {
        return stream.size();
    }

private:
    template<class TResult>
    static typename std::enable_if<std::is_integral<TResult>::value, bool>::type whole(const TResult& numBytes,
                                                                                       std::size_t length) {
        // bool is integral: a stream answering a verdict alone would be judged as a count of 1.
        static_assert(!std::is_same<TResult, bool>::value,
                      "a stream's read/write must answer a byte count or a result type with bytesOf, not bool");
        return bytesOf(numBytes) == length;
    }

    template<class TResult>
    static typename std::enable_if<!std::is_integral<TResult>::value, bool>::type whole(const TResult& result,
                                                                                        std::size_t length) {
        return static_cast<bool>(result) && bytesOf(result) == length;
    }
};

}  // namespace n2io
