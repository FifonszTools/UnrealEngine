// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseAssetUsage.h"

#include "Algo/BinarySearch.h"
#include "Algo/Sort.h"
#include "Algo/Unique.h"

namespace UE::VersePackage
{

/* FPackageSet
 *****************************************************************************/

FPackageSet::FPackageSet(FName Package)
	: Packages(TInPlaceType<FPackageArray>(), FPackageArray{ Package })
{
}

FPackageSet::FPackageSet(TConstArrayView<FName> InPackages)
	: Packages(TInPlaceType<FPackageArray>(), InPackages)
{
	// FNameFast is okay for this struct because it's not serializable.
	FPackageArray& Array = Packages.Get<FPackageArray>();
	Array.Sort(FNameFastLess());
	Array.SetNum(Algo::Unique(Array));
}

bool FPackageSet::Contains(FName Package) const
{
	return IsAll() || Packages.Get<FPackageArray>().Contains(Package);
}

/* FSoftObjectPaths
 *****************************************************************************/

FSoftObjectPaths::FSoftObjectPaths(TArray<FSoftObjectPath>&& UniquePaths)
	: Paths(MoveTemp(UniquePaths))
{
	Algo::Sort(Paths, FSoftObjectPathLexicalLess());
}

FSoftObjectPathIndex FSoftObjectPaths::IndexOf(const FSoftObjectPath& Path) const
{
	const int32 Index = Algo::LowerBound(Paths, Path, FSoftObjectPathLexicalLess());
	return (Index < Paths.Num() && Paths[Index] == Path) ? FSoftObjectPathIndex(Index) : FSoftObjectPathIndex();
}

void FSoftObjectPaths::ForEachSoftObjectPath(TFunctionRef<void(const FSoftObjectPath&)> Visitor, const TBitArray<>* Mask) const
{
	if (!Mask)
	{
		for (const FSoftObjectPath& Path : Paths)
		{
			Visitor(Path);
		}
		return;
	}

	check(Mask->Num() == Paths.Num());
	for (TConstSetBitIterator<> It(*Mask); It; ++It)
	{
		Visitor(Paths[It.GetIndex()]);
	}
}

bool FSoftObjectPaths::ContainsPackage(FName AssetPackageName, const TBitArray<>* Mask) const
{
	check(!Mask || Mask->Num() == Paths.Num());

	// LexicalLess orders by package name before asset name, so every entry of one package forms a contiguous run
	// that starts at the lower bound of the package name.
	const int32 Start = Algo::LowerBoundBy(Paths, AssetPackageName,
		[](const FSoftObjectPath& Path) { return Path.GetLongPackageFName(); },
		[](FName Lhs, FName Rhs) { return Lhs.Compare(Rhs) < 0; });

	for (int32 Index = Start; Index < Paths.Num() && Paths[Index].GetLongPackageFName() == AssetPackageName; ++Index)
	{
		if (!Mask || (*Mask)[Index])
		{
			return true;
		}
	}
	return false;
}

/* FReachabilityCache
 *****************************************************************************/

FReachabilityCache::FReachabilityCache(FPackageSet&& InRoots, TSet<FName>&& InTraversedPackages, TMap<FName, TBitArray<>>&& Masks)
	: Roots(MoveTemp(InRoots))
	, TraversedPackages(MoveTemp(InTraversedPackages))
{
	UsesPerPackage.Reserve(Masks.Num());
	for (TPair<FName, TBitArray<>>& Pair : Masks)
	{
		FBitArrayWithNum Used(MoveTemp(Pair.Value));
		if (Used.Num() > 0)
		{
			UsesPerPackage.Add(Pair.Key, MoveTemp(Used));
		}
	}
}

} // namespace UE::VersePackage
