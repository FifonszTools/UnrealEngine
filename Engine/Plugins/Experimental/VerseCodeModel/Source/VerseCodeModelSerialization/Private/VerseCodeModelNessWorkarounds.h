// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "NessBind.h"
#include "NessBindUECore.h"
#include "NessBuild.h"
#include "NessSave.h"
#include "NessSaveMember.h"
#include "NessTypename.h"
#include "NessTypes.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"

#include <string_view>
#include <type_traits>

namespace UE::VerseCodeModel::Serialization::Private
{

// NESS's TArrayBinding loads into an array by SetNum whenever std::is_default_constructible_v says the item type
// can be default-constructed. TSharedRef has an unconstrained default ctor, so the trait says yes for a ref to an
// abstract class and for a struct holding one, and SetNum then fails to compile. Its other path sizes the array
// uninitialized over the live elements without destroying them, which leaks the refs they hold. This binding
// destroys the elements first and hands every item to the custom binding unconstructed. It cannot derive from
// TArrayBinding: constructing the binding emits the base vtable, which compiles the SetNum path. Remove once
// TArrayBinding resets the array and lets an item type opt out of default construction.
template <typename T>
struct TRebuildArrayBinding : Ness::IItemRangeBinding
{
	using SizeType = int32;
	using ItemType = T;
	using ArrayType = TArray<T>;
	using Ness::IItemRangeBinding::IItemRangeBinding;
	inline static constexpr std::string_view RangeBindName = Ness::TTypename<ArrayType>::RangeBindName;

	virtual void MakeItems(Ness::FLoadRangeContext& Ctx) const override
	{
		ArrayType& Array = Ctx.Request.GetRange<ArrayType>();
		Array.Reset();
		Array.SetNumUninitialized(IntCastChecked<SizeType>(Ctx.Request.NumTotal()));
		Ctx.Items.SetUnconstructed();
		Ctx.Items.Set(Array.GetData(), Ctx.Request.NumTotal());
	}

	virtual void ReadItems(Ness::FSaveRangeContext& Ctx) const override
	{
		const ArrayType& Array = Ctx.Request.GetRange<ArrayType>();
		Ctx.Items.SetAll(Array.GetData(), static_cast<uint64>(Array.Num()));
	}
};

// NESS's TEnumSerializer::SaveMember hands the enum itself to ValueCast, which only has integer and float
// overloads, so a custom binding with a scoped-enum member does not compile. FMemberBuilder::AddEnum casts to the
// underlying type first; this serializer does the same. Remove once TEnumSerializer casts.
template <Ness::Enumeration T>
struct TEnumMemberSerializer : Ness::TEnumSerializer<T>
{
	using Super = Ness::TEnumSerializer<T>;
	using Super::Super;

	Ness::FTypedValue SaveMember(T Value, const Ness::FSaveContext&) const
	{
		using UnderlyingType = std::underlying_type_t<T>;
		return Ness::TLeafSerializer<UnderlyingType>::SaveLeaf(
			Super::MemberType, Ness::FInnerId(Super::Id), static_cast<UnderlyingType>(Value));
	}
};

} // namespace UE::VerseCodeModel::Serialization::Private

namespace Ness
{

template <> struct TRangeBind<TArray<TSharedRef<FVerseCodeModelField>>> { using Type = ::UE::VerseCodeModel::Serialization::Private::TRebuildArrayBinding<TSharedRef<FVerseCodeModelField>>; };
template <> struct TRangeBind<TArray<TSharedRef<FVerseCodeModelFunction>>> { using Type = ::UE::VerseCodeModel::Serialization::Private::TRebuildArrayBinding<TSharedRef<FVerseCodeModelFunction>>; };
template <> struct TRangeBind<TArray<TSharedRef<FVerseCodeModelBlockClause>>> { using Type = ::UE::VerseCodeModel::Serialization::Private::TRebuildArrayBinding<TSharedRef<FVerseCodeModelBlockClause>>; };
template <> struct TRangeBind<TArray<FVerseCodeModelArchetypeValue::FChild>> { using Type = ::UE::VerseCodeModel::Serialization::Private::TRebuildArrayBinding<FVerseCodeModelArchetypeValue::FChild>; };
template <> struct TRangeBind<TArray<TSharedRef<FVerseCodeModelValue>>> { using Type = ::UE::VerseCodeModel::Serialization::Private::TRebuildArrayBinding<TSharedRef<FVerseCodeModelValue>>; };
template <> struct TRangeBind<TArray<FVerseCodeModelMapValue::FEntry>> { using Type = ::UE::VerseCodeModel::Serialization::Private::TRebuildArrayBinding<FVerseCodeModelMapValue::FEntry>; };
template <> struct TRangeBind<TArray<FVerseCodeModelArrayValue::FElement>> { using Type = ::UE::VerseCodeModel::Serialization::Private::TRebuildArrayBinding<FVerseCodeModelArrayValue::FElement>; };

} // namespace Ness
