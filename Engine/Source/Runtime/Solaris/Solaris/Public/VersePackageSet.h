// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/TVariant.h"
#include "UObject/NameTypes.h"

#define UE_API SOLARIS_API

namespace UE::VersePackage
{

/**
 * A set of Verse packages, by name.  To be used as a by-package map key or query predicate.
 */
class FPackageSet
{
public:
	UE_API explicit FPackageSet(FName Package);
	UE_API explicit FPackageSet(TConstArrayView<FName> InPackages);

	/** Nominal wildcard set, resembling all Verse packages known to the compiled package registry. */
	static FPackageSet All()
	{
		return FPackageSet();
	}

	bool IsAll() const
	{
		return Packages.IsType<FEmptyVariantState>();
	}

	/** The packages of a finite set.  Only safe to call if !IsAll() */
	TConstArrayView<FName> GetPackages() const
	{
		check(!IsAll());
		return Packages.Get<FPackageArray>();
	}

	UE_API bool Contains(FName Package) const;
	bool operator==(const FPackageSet& Other) const
	{
		return Packages == Other.Packages;
	}

private:
	using FPackageArray = TArray<FName, TInlineAllocator<2>>;

	// All()
	FPackageSet() = default;

	// The array is sorted and unique, so that equal sets compare equal regardless of construction order.
	TVariant<FEmptyVariantState, FPackageArray> Packages;
};

} // namespace UE::VersePackage

#undef UE_API
