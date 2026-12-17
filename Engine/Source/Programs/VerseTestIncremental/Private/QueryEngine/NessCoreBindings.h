// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Ness names of the core types that cannot be reflected with NESS_REFLECT_STRUCT. Their hand-written bindings are
// in NessBlob.cpp, registered with NESS_BLOB_BIND_CUSTOM_STRUCT. Everything else should go through reflection.
// The binding of handles is here, as it is a template.

#include "QueryEngine/QueryHash.h"

#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "NessBind.h"
#include "NessBindTraits.h"
#include "NessBuild.h"
#include "NessIndexCpp.h"
#include "NessInitCpp.h"
#include "NessLoadMember.h"
#include "NessSave.h"
#include "NessSpecify.h"
#include "NessTypes.h"

#include "uLang/Common/Text/UTF8String.h"

#include <string_view>
#include <tuple>

class TQueryHandleUntyped;

template <typename T>
class TQueryHandle;

template <typename T>
class TLazyQueryHandle;

namespace Ness
{
template <> struct TTypename<FQueryHash> { inline static constexpr std::string_view DeclName = "QueryHash"; };
template <> struct TOccupancyOf<FQueryHash> : FRequireAll {};

template <> struct TTypename<uLang::CUTF8String> { inline static constexpr std::string_view DeclName = "ULangString"; };
template <> struct TOccupancyOf<uLang::CUTF8String> : FRequireAll {};
} // namespace Ness

// A handle is saved by Ness as its identity.
template <typename THandle>
struct THandleNessBinding : Ness::ICustomBinding
{
	using Type = THandle;
	const Ness::FMemberId MemberIds[1];

	template <class Ids>
	THandleNessBinding(Ness::TCustomSpecifier<Ids, 1>& Spec)
		: MemberIds{Ids::IndexMember("Identity")}
	{
		Spec.Members[0] = Ness::FMemberSpec(Ness::ESizeType::U8, Ness::FMemberSpec(Ness::SpecU8));
	}

	void Save(Ness::FMemberBuilder& Dst, const THandle& Src, const THandle* Default, const Ness::FSaveContext& Context) const
	{
		const uint8* Bytes = Src.Identity.GetBytes();
		Dst.AddRange(MemberIds[0], Ness::BuildLeafRange(Context.Scratch, Ness::ESizeType::U8, Bytes, sizeof(FQueryHash::ByteArray)));
	}

	void Load(THandle& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
	{
		const Ness::FLeafRangeLoadView Bytes = Ness::FMemberLoader(Src).GrabRange().AsLeaves();
		check(Bytes.Num() == sizeof(FQueryHash::ByteArray));

		int32 Index = 0;
		for (const uint8 Byte : Bytes.As<uint8>())
		{
			Dst.Identity.GetBytes()[Index++] = Byte;
		}
	}

	static bool Diff(const THandle& A, const THandle& B, const Ness::FBindContext&) { return A.Identity != B.Identity; }
};

namespace Ness
{
template <> struct TTypename<TQueryHandleUntyped> { inline static constexpr std::string_view DeclName = "QueryHandleUntyped"; };
template <> struct TOccupancyOf<TQueryHandleUntyped> : FRequireAll {};
template <> struct TCustomBind<TQueryHandleUntyped> { using Type = THandleNessBinding<TQueryHandleUntyped>; };

template <typename T>
struct TTypename<TQueryHandle<T>>
{
	inline static constexpr std::string_view DeclName = "QueryHandle";
	using Parameters = std::tuple<T>;
};
template <typename T> struct TOccupancyOf<TQueryHandle<T>> : FRequireAll {};
template <typename T> struct TCustomBind<TQueryHandle<T>> { using Type = THandleNessBinding<TQueryHandle<T>>; };

template <typename T>
struct TTypename<TLazyQueryHandle<T>>
{
	inline static constexpr std::string_view DeclName = "LazyQueryHandle";
	using Parameters = std::tuple<T>;
};
template <typename T> struct TOccupancyOf<TLazyQueryHandle<T>> : FRequireAll {};
template <typename T> struct TCustomBind<TLazyQueryHandle<T>> { using Type = THandleNessBinding<TLazyQueryHandle<T>>; };
} // namespace Ness
