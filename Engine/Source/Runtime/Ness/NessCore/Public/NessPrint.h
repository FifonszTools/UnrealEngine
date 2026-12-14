// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessTypes.h"
#include "Containers/StringFwd.h"

#define UE_API NESSCORE_API

namespace Ness
{

class FBatchIds;
class FSchemaBatchId;
struct FDiffPath;
struct FDeepMemberType;
struct FReadDiffPath;

UE_API FAnsiStringView ToString(ELeafWidth Width);
UE_API FAnsiStringView ToString(EMemberKind Kind);
UE_API FAnsiStringView ToString(ESizeType Width);
UE_API FAnsiStringView ToString(ESchemaFormat Format);
UE_API FAnsiStringView ToString(FMemberType Member);
UE_API FAnsiStringView ToString(FStructType Struct);
UE_API FAnsiStringView ToString(FUnpackedLeafType Leaf);
UE_API FAnsiStringView ToString(FRangeType Range);

///////////////////////////////////////////////////////////////////////////////

UE_API void PrintDeepMemberType(FUtf8Builder& Out, const FRuntimeIds& Ids, FDeepMemberType Member);
UE_API void PrintDiff(FUtf8Builder& Out, const FRuntimeIds& Ids, const FDiffPath& Diff);
UE_API void PrintDiff(FUtf8Builder& Out, const FBatchIds& Ids, const FReadDiffPath& Diff);
UE_API void PrintDiffs(FUtf8Builder& Out, const FRuntimeIds& Ids, TConstArrayView<FDiffPath> Diffs);

} // namespace Ness

///////////////////////////////////////////////////////////////////////////////

#if NESS_WITH_TEXT

namespace Ness
{

struct FStructView;

template<typename T> inline void Print(FUtf8Builder& Out, T Value)
{
	static_assert(!sizeof(T), "Unsupported type for Print");
}

template<> UE_API void Print(FUtf8Builder& Out, ESizeType Value);
template<> UE_API void Print(FUtf8Builder& Out, ELeafWidth Value);

template<> UE_API void Print(FUtf8Builder& Out, bool Value);
template<> UE_API void Print(FUtf8Builder& Out, int8 Value);
template<> UE_API void Print(FUtf8Builder& Out, int16 Value);
template<> UE_API void Print(FUtf8Builder& Out, int32 Value);
template<> UE_API void Print(FUtf8Builder& Out, int64 Value);
template<> UE_API void Print(FUtf8Builder& Out, uint8 Value);
template<> UE_API void Print(FUtf8Builder& Out, uint16 Value);
template<> UE_API void Print(FUtf8Builder& Out, uint32 Value);
template<> UE_API void Print(FUtf8Builder& Out, uint64 Value);
template<> UE_API void Print(FUtf8Builder& Out, float Value);
template<> UE_API void Print(FUtf8Builder& Out, double Value);
template<> UE_API void Print(FUtf8Builder& Out, char8_t Value);
template<> UE_API void Print(FUtf8Builder& Out, char16_t Value);
template<> UE_API void Print(FUtf8Builder& Out, char32_t Value);

template<typename T> inline void PrintHex(FUtf8Builder& Out, T Value)
{
	static_assert(!sizeof(T), "Unsupported type for PrintHex");
}
template<> UE_API void PrintHex(FUtf8Builder& Out, uint8 Value);
template<> UE_API void PrintHex(FUtf8Builder& Out, uint16 Value);
template<> UE_API void PrintHex(FUtf8Builder& Out, uint32 Value);
template<> UE_API void PrintHex(FUtf8Builder& Out, uint64 Value);

UE_API void PrintYamlBatch(FUtf8Builder& Out, const FBatchIds& Ids, TConstArrayView<FStructView> Objects);
UE_API void PrintJsonBatch(FUtf8Builder& Out, const FBatchIds& Ids, TConstArrayView<FStructView> Objects);

} // namespace Ness

#endif // NESS_WITH_TEXT

#undef UE_API
