// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/SparseSet.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Math/Color.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPath.h"

struct FAssetData;
struct FSlateBrush;

namespace TraceServices
{
	enum class EObjectLiveness : uint8;
}

namespace UE::Insights
{
	class FTableTreeNode;
}

namespace UE::Insights::ObjectProfiler
{

class FObjectNode;
struct FAssetInfoNode;

class FActorInfo
{
public:
	FActorInfo() = default;
	FActorInfo(FSoftObjectPath&& InPath, FGuid&& InGuid) : Path(InPath), Guid(InGuid) { UpdateHashInternal(); }

	const FSoftObjectPath& GetPath() const { return Path; }
	const FGuid& GetGuid() const { return Guid; }

	friend uint32 GetTypeHash(const FActorInfo& Info)
	{
		return Info.Hash;
	}
	friend bool operator==(const FActorInfo& Left, const FActorInfo& Right)
	{
		return Left.Hash == Right.Hash
			&& Left.Path == Right.Path
			&& Left.Guid == Right.Guid;
	}
	friend bool operator!=(const FActorInfo& Left, const FActorInfo& Right)
	{
		return !(Left == Right);
	}

private:
	void UpdateHashInternal()
	{
		Hash = Guid.IsValid() ? GetTypeHash(Guid) : GetTypeHash(Path);
	}

private:
	FSoftObjectPath Path;
	FGuid Guid;
	uint32 Hash = 0;
};

struct FActorSet
{
public:
	FActorSet() = default;
	FActorSet(TSet<FActorInfo>&& InActors)
		: Actors(MoveTemp(InActors))
	{
	}

	const TSet<FActorInfo>& GetActors() const { return Actors; }
	int32 Num() const { return Actors.Num(); }

private:
	TSet<FActorInfo> Actors;
};

class IAssetInfoCategory
{
public:
	IAssetInfoCategory() = default;
	virtual ~IAssetInfoCategory() = default;

	virtual uint32 GetId() const = 0;

	virtual FText GetDisplayName() const = 0;
	virtual FLinearColor GetColor() const = 0;
	virtual const FSlateBrush* GetIcon() const = 0;
};

class IAssetInfoProvider
{
public:
	IAssetInfoProvider() = default;
	virtual ~IAssetInfoProvider() = default;

	virtual const IAssetInfoCategory& GetClassCategory(const FName InClassName) const = 0;
	virtual const IAssetInfoCategory& GetObjectCategory(const FName InClassName, const TCHAR* InObjectName, const TCHAR* InObjectPath = nullptr) const = 0;

	virtual FText GetDisplayName(const FAssetData& InAssetData, const FName InClassName) const = 0;
	virtual FLinearColor GetColor(const FAssetData& InAssetData, const FName InClassName) const = 0;
	virtual const FSlateBrush* GetIcon(const FAssetData& InAssetData, const FName InClassName) const = 0;
	virtual const FSlateBrush* GetThumbnail(const FAssetData& InAssetData, const FName InClassName) const = 0;

	virtual bool GetAssetData(const FObjectNode& InObjectNode, FAssetData& OutAsset) const { return false; }
	virtual bool GetAssetToBrowseTo(const FObjectNode& InObjectNode, FAssetData& OutAsset, FText& OutReason) const { return false; }
	virtual bool FindMatchedAsset(const TArray<TSharedPtr<FTableTreeNode>>& InSelectedNodes, FAssetData& OutAsset) const { return false; }

	virtual bool GetActors(const FAssetData& InAssetData, TArray<FSoftObjectPath>& OutActors) const { return false; }
	virtual TMap<FName, TSharedRef<FActorSet>> MatchNamesToActors(const TArray<FName>& PackageNames) const { return TMap<FName, TSharedRef<FActorSet>>(); }

	virtual void GetValidationIssues(const FAssetData& InAssetData, TArray<FText>& OutIssues) const {}

	virtual bool SupportsBrowsingToAssets() const { return false; }
	virtual bool BrowseToAsset(const FAssetInfoNode& InAssetInfo) const { return false; }
	virtual bool BrowseToActor(const FAssetInfoNode& InAssetInfo) const { return false; }

	virtual void ConvertRuntimePathToEditorPath(FString& ObjectPath) const {}

	virtual bool ShouldMaskAssetIdentity(const FAssetData& MatchedAsset) const { return false; }

	/**
	 * Whether an object belongs to the user's currently-opened project (UEFN simplified mode).
	 * With Insights.MemorySnapshot.UsePackageOwnership on, it is called once per mount point with an FAssetData built from
	 * a package path alone (only PackageName and PackagePath are meaningful), and the answer applies to every package under
	 * that mount, so it must depend only on the mount point of PackagePath. With it off, it is called with each object's
	 * matched editor asset.
	 */
	virtual bool IsAssetOwnedByCurrentProject(const FAssetData& MatchedAsset) const { return true; }

	/**
	 * The name of the group Hide External keeps the assets in other packages that the project's actors reference in, and the
	 * group's tooltip. An empty text keeps the engine's.
	 */
	virtual FText GetUsedContentGroupName() const { return FText::GetEmpty(); }
	virtual FText GetUsedContentGroupDescription() const { return FText::GetEmpty(); }

	/** The Liveness column's text for a liveness, and its tooltip. An empty text keeps the engine's neutral wording. */
	virtual FText GetLivenessDisplayName(TraceServices::EObjectLiveness Liveness) const { return FText::GetEmpty(); }
	virtual FText GetLivenessDescription(TraceServices::EObjectLiveness Liveness) const { return FText::GetEmpty(); }

	/** How to take a snapshot with runtime references, shown when a snapshot has none. An empty text keeps the engine's. */
	virtual FText GetHowToCaptureReferencesText() const { return FText::GetEmpty(); }
};

} // namespace UE::Insights::ObjectProfiler
