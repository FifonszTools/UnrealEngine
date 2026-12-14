// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnDemandContentFilter.h"

#include "Algo/BinarySearch.h"
#include "Algo/Find.h"
#include "Algo/Sort.h"
#include "Containers/Utf8String.h"
#include "HAL/LowLevelMemTracker.h"
#include "IO/IoChunkId.h"
#include "IO/IoContainerHeader.h"
#include "IO/IoStoreOnDemand.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CString.h"
#include "Misc/Parse.h"
#include "Misc/StringBuilder.h"
#include "OnDemandIoStore.h"
#include "OnDemandPackageStoreBackend.h"

#if WITH_IOSTORE_ONDEMAND_TESTS
#include "TestHarness.h"
#include "TestMacros/Assertions.h"
#endif

namespace UE::IoStore
{

namespace Config
{

////////////////////////////////////////////////////////////////////////////////
static bool TryStripParentheses(FStringView Text, FStringView& OutInner)
{
	Text = Text.TrimStartAndEnd();
	if (Text.Len() < 2 || Text[0] != TEXT('(') || Text[Text.Len() - 1] != TEXT(')'))
	{
		return false;
	}

	OutInner = Text.Mid(1, Text.Len() - 2).TrimStartAndEnd();
	return true;
}

////////////////////////////////////////////////////////////////////////////////
static FStringView Unquote(FStringView Text)
{
	if (Text.Len() >= 2 && Text[0] == TEXT('"') && Text[Text.Len() - 1] == TEXT('"'))
	{
		return Text.Mid(1, Text.Len() - 2);
	}
	return Text;
}

////////////////////////////////////////////////////////////////////////////////
/** Splits at commas outside of quotes and parentheses. Returns false if quotes or parentheses are unbalanced. */
static bool TrySplitTopLevel(FStringView Text, TArray<FStringView>& OutItems)
{
	int32 Depth = 0;
	bool bInQuotes = false;
	int32 ItemStart = 0;

	for (int32 Index = 0; Index < Text.Len(); ++Index)
	{
		const TCHAR Char = Text[Index];
		if (Char == TEXT('"'))
		{
			bInQuotes = !bInQuotes;
		}
		else if (bInQuotes == false)
		{
			if (Char == TEXT('('))
			{
				++Depth;
			}
			else if (Char == TEXT(')'))
			{
				if (--Depth < 0)
				{
					return false;
				}
			}
			else if (Char == TEXT(',') && Depth == 0)
			{
				OutItems.Add(Text.Mid(ItemStart, Index - ItemStart).TrimStartAndEnd());
				ItemStart = Index + 1;
			}
		}
	}

	if (Depth != 0 || bInQuotes)
	{
		return false;
	}

	const FStringView LastItem = Text.Mid(ItemStart).TrimStartAndEnd();
	if (LastItem.IsEmpty() == false || OutItems.IsEmpty() == false)
	{
		OutItems.Add(LastItem);
	}

	return true;
}

////////////////////////////////////////////////////////////////////////////////
static bool TryParseStringList(FStringView Text, TArray<FString>& OutItems)
{
	FStringView Inner;
	TArray<FStringView> Items;
	if (TryStripParentheses(Text, Inner) == false || TrySplitTopLevel(Inner, Items) == false)
	{
		return false;
	}

	for (FStringView Item : Items)
	{
		Item = Unquote(Item).TrimStartAndEnd();
		if (Item.IsEmpty())
		{
			return false;
		}
		OutItems.Emplace(Item);
	}

	return true;
}

////////////////////////////////////////////////////////////////////////////////
/** Unlike FCString::ToBool, rejects values that are not recognizably true or false so typos fail to parse. */
static bool TryParseBool(FStringView Text, bool& OutValue)
{
	for (const TCHAR* TrueValue : { TEXT("true"), TEXT("1"), TEXT("yes"), TEXT("on") })
	{
		if (Text.Equals(TrueValue, ESearchCase::IgnoreCase))
		{
			OutValue = true;
			return true;
		}
	}
	for (const TCHAR* FalseValue : { TEXT("false"), TEXT("0"), TEXT("no"), TEXT("off") })
	{
		if (Text.Equals(FalseValue, ESearchCase::IgnoreCase))
		{
			OutValue = false;
			return true;
		}
	}
	return false;
}

////////////////////////////////////////////////////////////////////////////////
bool TryParseContentFilter(FStringView Text, FOnDemandContentFilter& OutFilter)
{
	FStringView Inner;
	TArray<FStringView> Fields;
	if (TryStripParentheses(Text, Inner) == false || TrySplitTopLevel(Inner, Fields) == false)
	{
		return false;
	}

	OutFilter = FOnDemandContentFilter();

	for (FStringView Field : Fields)
	{
		int32 EqualsIndex = INDEX_NONE;
		if (Field.FindChar(TEXT('='), EqualsIndex) == false)
		{
			return false;
		}

		const FStringView Key = Field.Left(EqualsIndex).TrimStartAndEnd();
		const FStringView Value = Field.Mid(EqualsIndex + 1).TrimStartAndEnd();

		if (Key.Equals(TEXTVIEW("Name"), ESearchCase::IgnoreCase))
		{
			const FStringView Name = Unquote(Value).TrimStartAndEnd();
			if (Name.IsEmpty())
			{
				return false;
			}
			OutFilter.Name = FName(Name);
		}
		else if (Key.Equals(TEXTVIEW("EnabledByDefault"), ESearchCase::IgnoreCase))
		{
			if (TryParseBool(Unquote(Value).TrimStartAndEnd(), OutFilter.bEnabledByDefault) == false)
			{
				return false;
			}
		}
		else if (Key.Equals(TEXTVIEW("MountIds"), ESearchCase::IgnoreCase))
		{
			if (TryParseStringList(Value, OutFilter.MountIds) == false)
			{
				return false;
			}
		}
		else if (Key.Equals(TEXTVIEW("TagSets"), ESearchCase::IgnoreCase))
		{
			if (TryParseStringList(Value, OutFilter.TagSets) == false)
			{
				return false;
			}
		}
		else if (Key.Equals(TEXTVIEW("Packages"), ESearchCase::IgnoreCase))
		{
			TArray<FString> PackageNames;
			if (TryParseStringList(Value, PackageNames) == false)
			{
				return false;
			}

			for (const FString& PackageName : PackageNames)
			{
				// Package names only; object paths such as /Game/Package.Asset would hash to an ID that never matches
				int32 InvalidCharIndex = INDEX_NONE;
				if (PackageName.StartsWith(TEXT("/")) == false || PackageName.FindChar(TEXT('.'), InvalidCharIndex) || PackageName.FindChar(TEXT(':'), InvalidCharIndex))
				{
					return false;
				}
				OutFilter.PackageIds.Add(FPackageId::FromName(FName(PackageName)));
			}
		}
		else
		{
			// Unknown keys are most likely typos, which would silently change what gets installed
			return false;
		}
	}

	return OutFilter.Name.IsNone() == false
		&& (OutFilter.MountIds.IsEmpty() == false || OutFilter.TagSets.IsEmpty() == false || OutFilter.PackageIds.IsEmpty() == false);
}

////////////////////////////////////////////////////////////////////////////////
TArray<FOnDemandContentFilter> ParseContentFilters(const TCHAR* CommandLine)
{
	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore/ContentFilters"));

	TArray<FOnDemandContentFilter> Filters;

	TArray<FString> Entries;
	if (GConfig)
	{
		GConfig->GetArray(TEXT("OnDemandInstall"), TEXT("ContentFilters"), Entries, GEngineIni);
	}

	for (const FString& Entry : Entries)
	{
		FOnDemandContentFilter Filter;
		if (TryParseContentFilter(Entry, Filter) == false)
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Failed to parse [OnDemandInstall] ContentFilters entry '%ls'", *Entry);
			continue;
		}

		if (Algo::FindBy(Filters, Filter.Name, &FOnDemandContentFilter::Name) != nullptr)
		{
			UE_LOGF(LogIoStoreOnDemand, Error, "Ignoring duplicate content filter '%ls'", *Filter.Name.ToString());
			continue;
		}

		Filters.Add(MoveTemp(Filter));
	}

#if !UE_BUILD_SHIPPING
	auto ApplyOverride = [CommandLine, &Filters](const TCHAR* Param, bool bEnabledByDefault)
	{
		FString NameList;
		if (FParse::Value(CommandLine, Param, NameList, /*bShouldStopOnSeparator*/ false) == false)
		{
			return;
		}

		TArray<FString> Names;
		NameList.ParseIntoArray(Names, TEXT(","), true);
		for (FString& Name : Names)
		{
			Name.TrimStartAndEndInline();
			if (FOnDemandContentFilter* Filter = Algo::FindBy(Filters, FName(Name), &FOnDemandContentFilter::Name))
			{
				Filter->bEnabledByDefault = bEnabledByDefault;
			}
			else
			{
				UE_LOGF(LogIoStoreOnDemand, Warning, "Unknown content filter '%ls' in '%ls'", *Name, Param);
			}
		}
	};

	ApplyOverride(TEXT("-Iad.EnableContentFilters="), true);
	ApplyOverride(TEXT("-Iad.DisableContentFilters="), false);
#endif

	for (const FOnDemandContentFilter& Filter : Filters)
	{
		UE_LOGF(LogIoStoreOnDemand, Log, "Content filter '%ls', EnabledByDefault=%ls, MountIds=%d, TagSets=%d, Packages=%d",
			*Filter.Name.ToString(), Filter.bEnabledByDefault ? TEXT("True") : TEXT("False"),
			Filter.MountIds.Num(), Filter.TagSets.Num(), Filter.PackageIds.Num());
	}

	return Filters;
}

} // namespace UE::IoStore::Config

////////////////////////////////////////////////////////////////////////////////
TArray<const FOnDemandContentFilter*> GetActiveContentFilters(
	TConstArrayView<FOnDemandContentFilter> Filters,
	TConstArrayView<FName> Enabled,
	TConstArrayView<FName> Disabled,
	TArray<FName>* OutUnknownNames)
{
	if (OutUnknownNames != nullptr)
	{
		auto AddUnknownNames = [Filters, OutUnknownNames](TConstArrayView<FName> Names)
		{
			for (FName Name : Names)
			{
				if (Algo::FindBy(Filters, Name, &FOnDemandContentFilter::Name) == nullptr)
				{
					OutUnknownNames->AddUnique(Name);
				}
			}
		};
		AddUnknownNames(Enabled);
		AddUnknownNames(Disabled);
	}

	TArray<const FOnDemandContentFilter*> ActiveFilters;
	for (const FOnDemandContentFilter& Filter : Filters)
	{
		const bool bEnabled = Filter.bEnabledByDefault || Enabled.Contains(Filter.Name);
		if (bEnabled && Disabled.Contains(Filter.Name) == false)
		{
			ActiveFilters.Add(&Filter);
		}
	}

	return ActiveFilters;
}

////////////////////////////////////////////////////////////////////////////////
FOnDemandContentFilterSet::FOnDemandContentFilterSet(
	FSharedOnDemandContentFilters InFilters,
	TArray<const FOnDemandContentFilter*>&& InActiveFilters,
	const TSet<FSharedOnDemandContainer>& Containers,
	FStringView InRequestMountId,
	TSharedPtr<const IOnDemandPackageStoreBackend> InPackageStore)
	: Filters(MoveTemp(InFilters))
	, ActiveFilters(MoveTemp(InActiveFilters))
	, RequestMountId(InRequestMountId)
	, PackageStore(MoveTemp(InPackageStore))
{
	if (ActiveFilters.IsEmpty())
	{
		return;
	}

	LLM_SCOPE_BYNAME(TEXT("FileSystem/OnDemandIoStore/ContentFilters"));

	TArray<TPair<FUtf8String, FName>> FilteredTags;
	for (const FOnDemandContentFilter* Filter : ActiveFilters)
	{
		for (const FString& Tag : Filter->TagSets)
		{
			FilteredTags.Emplace(FUtf8String(Tag), Filter->Name);
		}
	}

	for (const FSharedOnDemandContainer& Container : Containers)
	{
		if (RequestMountId.IsEmpty() == false && RequestMountId.Equals(Container->MountId, ESearchCase::IgnoreCase))
		{
			ExemptContainers.Add(Container);
			continue;
		}

		if (const FName FilterName = FindFilter(FStringView(Container->MountId)); FilterName.IsNone() == false)
		{
			FilteredContainers.Add(FFilteredContainer{ Container, FilterName });
			for (const FPackageId RefOnlyPackageId : Container->ContainerHeader.RefOnlyPackages.PackageIds)
			{
				FilteredRefOnlyPackages.FindOrAdd(RefOnlyPackageId, FilterName);
			}
			continue;
		}

		if (FilteredTags.IsEmpty() || Container->IsContainerHeaderMounted() == false)
		{
			continue;
		}

		for (const FOnDemandTagSet& TagSet : Container->TagSets)
		{
			const FUtf8StringView TagSetTag = Container->HeaderView.GetString(TagSet.Tag);
			for (const TPair<FUtf8String, FName>& FilteredTag : FilteredTags)
			{
				if (TagSetTag != FilteredTag.Key)
				{
					continue;
				}

				for (const uint32 PackageIndex : Container->TagSetIndices.Mid(TagSet.Offset, TagSet.Count))
				{
					const FPackageId PackageId = Container->ContainerHeader.PackageIds[IntCastChecked<int32>(PackageIndex)];
					FilteredTagSetPackages.FindOrAdd(PackageId, FilteredTag.Value);
				}
				break;
			}
		}
	}
}

////////////////////////////////////////////////////////////////////////////////
FName FOnDemandContentFilterSet::FindFilter(FPackageId PackageId) const
{
	if (ActiveFilters.IsEmpty())
	{
		return NAME_None;
	}

	// Exemption is only checked for a package that a filter could match, since the check looks the package up in every
	// exempt container.
	if (const FName FilterName = FindFilterInTables(PackageId); FilterName.IsNone() == false)
	{
		return IsExemptPackage(PackageId) ? NAME_None : FilterName;
	}

	// Exemption comes before the filtered containers, which are often more than the exempt ones
	if (FilteredContainers.IsEmpty() || IsExemptPackage(PackageId))
	{
		return NAME_None;
	}

	const FIoChunkId ChunkId = CreatePackageDataChunkId(PackageId);
	for (const FFilteredContainer& FilteredContainer : FilteredContainers)
	{
		if (ContainsPackage(*FilteredContainer.Container, PackageId, ChunkId))
		{
			return FilteredContainer.FilterName;
		}
	}

	return NAME_None;
}

////////////////////////////////////////////////////////////////////////////////
bool FOnDemandContentFilterSet::IsExemptPackage(FPackageId PackageId) const
{
	const FIoChunkId ChunkId = CreatePackageDataChunkId(PackageId);
	for (const FSharedOnDemandContainer& Container : ExemptContainers)
	{
		// A reference-only package has no package chunk for ContainsPackage to find
		if (Algo::BinarySearch(Container->ContainerHeader.RefOnlyPackages.PackageIds, PackageId) != INDEX_NONE)
		{
			return true;
		}

		// A header can list a package without holding it, such as a deleted package of a patch container, so the package
		// chunk decides. A container without packages in its header exempts none.
		if (Container->ContainerHeader.PackageIds.IsEmpty() == false && ContainsPackage(*Container, PackageId, ChunkId))
		{
			return true;
		}
	}

	return false;
}

////////////////////////////////////////////////////////////////////////////////
FName FOnDemandContentFilterSet::FindFilterInTables(FPackageId PackageId) const
{
	for (const FOnDemandContentFilter* Filter : ActiveFilters)
	{
		if (Filter->PackageIds.Contains(PackageId))
		{
			return Filter->Name;
		}
	}

	if (const FName* FilterName = FilteredTagSetPackages.Find(PackageId))
	{
		return *FilterName;
	}

	if (const FName* FilterName = FilteredRefOnlyPackages.Find(PackageId))
	{
		return *FilterName;
	}

	return NAME_None;
}

////////////////////////////////////////////////////////////////////////////////
bool FOnDemandContentFilterSet::ContainsPackage(const FOnDemandContainer& Container, FPackageId PackageId, const FIoChunkId& PackageChunkId) const
{
	if (PackageStore.IsValid())
	{
		if (const TOptional<bool> IsInContainer = PackageStore->IsPackageInContainer(Container, PackageId); IsInContainer.IsSet())
		{
			checkSlow(IsInContainer.GetValue() == (Container.FindChunkEntryIndex(PackageChunkId) != INDEX_NONE));
			return IsInContainer.GetValue();
		}
	}

	return Container.FindChunkEntryIndex(PackageChunkId) != INDEX_NONE;
}

////////////////////////////////////////////////////////////////////////////////
FName FOnDemandContentFilterSet::FindFilter(FStringView MountId) const
{
	if (RequestMountId.IsEmpty() == false && MountId.Equals(RequestMountId, ESearchCase::IgnoreCase))
	{
		return NAME_None;
	}

	for (const FOnDemandContentFilter* Filter : ActiveFilters)
	{
		for (const FString& FilteredMountId : Filter->MountIds)
		{
			if (MountId.Equals(FilteredMountId, ESearchCase::IgnoreCase))
			{
				return Filter->Name;
			}
		}
	}

	return NAME_None;
}

////////////////////////////////////////////////////////////////////////////////
FString FOnDemandContentFilterSet::GetActiveFilterNames() const
{
	TStringBuilder<128> Sb;
	for (const FOnDemandContentFilter* Filter : ActiveFilters)
	{
		if (Sb.Len() > 0)
		{
			Sb << TEXT(",");
		}
		Sb << Filter->Name;
	}
	return FString(Sb);
}

#if WITH_IOSTORE_ONDEMAND_TESTS

TEST_CASE("IoStore::OnDemand::ContentFilter::Parse", "[IoStoreOnDemand][Iad]")
{
	using namespace UE::IoStore::Config;

	SECTION("Full")
	{
		FOnDemandContentFilter Filter;
		REQUIRE(TryParseContentFilter(
			TEXT("(Name=Cosmetics, EnabledByDefault=true, MountIds=(\"MountA\", MountB), TagSets=(\"TagA\"), Packages=(\"/Game/PackageA\"))"),
			Filter));
		CHECK(Filter.Name == FName(TEXT("Cosmetics")));
		CHECK(Filter.bEnabledByDefault);
		CHECK(Filter.MountIds == TArray<FString>{ TEXT("MountA"), TEXT("MountB") });
		CHECK(Filter.TagSets == TArray<FString>{ TEXT("TagA") });
		CHECK(Filter.PackageIds.Num() == 1);
		CHECK(Filter.PackageIds.Contains(FPackageId::FromName(FName(TEXT("/Game/PackageA")))));
	}

	SECTION("EmptyListsAndDefaults")
	{
		FOnDemandContentFilter Filter;
		REQUIRE(TryParseContentFilter(TEXT("(Name=\"Quoted Name\",MountIds=(MountA),TagSets=(),Packages=())"), Filter));
		CHECK(Filter.Name == FName(TEXT("Quoted Name")));
		CHECK(Filter.bEnabledByDefault == false);
		CHECK(Filter.MountIds.Num() == 1);
		CHECK(Filter.TagSets.IsEmpty());
		CHECK(Filter.PackageIds.IsEmpty());
	}

	SECTION("Malformed")
	{
		FOnDemandContentFilter Filter;
		CHECK_FALSE(TryParseContentFilter(TEXT(""), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("Name=A,MountIds=(MountA)"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,MountIds=(MountA)"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,MountIds=(\"MountA)))"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,MountIds=MountA)"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,MountIds=(MountA,,MountB))"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,MountId=(MountA))"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,Packages=(Game/NoLeadingSlash))"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(MountIds=(MountA))"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A)"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,MountIds=(),TagSets=())"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,EnabledByDefault=ture,MountIds=(MountA))"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,Packages=(/Game/Package.Package))"), Filter));
		CHECK_FALSE(TryParseContentFilter(TEXT("(Name=A,Packages=(/Game/Package.Package:Object))"), Filter));
	}

	SECTION("Bool")
	{
		FOnDemandContentFilter Filter;
		REQUIRE(TryParseContentFilter(TEXT("(Name=A,EnabledByDefault=\"True\",MountIds=(MountA))"), Filter));
		CHECK(Filter.bEnabledByDefault);
		REQUIRE(TryParseContentFilter(TEXT("(Name=A,EnabledByDefault=0,MountIds=(MountA))"), Filter));
		CHECK(Filter.bEnabledByDefault == false);
	}
}

TEST_CASE("IoStore::OnDemand::ContentFilter::Active", "[IoStoreOnDemand][Iad]")
{
	const FName DefaultOn(TEXT("DefaultOn"));
	const FName DefaultOff(TEXT("DefaultOff"));
	const FName Unknown(TEXT("Unknown"));

	TArray<FOnDemandContentFilter> Filters;
	Filters.Add(FOnDemandContentFilter{ .Name = DefaultOn, .MountIds = { TEXT("MountA") }, .bEnabledByDefault = true });
	Filters.Add(FOnDemandContentFilter{ .Name = DefaultOff, .MountIds = { TEXT("MountB") }, .bEnabledByDefault = false });

	auto GetActiveNames = [&Filters](TConstArrayView<FName> Enabled, TConstArrayView<FName> Disabled)
	{
		TArray<FName> Names;
		for (const FOnDemandContentFilter* Filter : GetActiveContentFilters(Filters, Enabled, Disabled))
		{
			Names.Add(Filter->Name);
		}
		return Names;
	};

	CHECK(GetActiveNames({}, {}) == TArray<FName>{ DefaultOn });
	CHECK(GetActiveNames({ DefaultOff }, {}) == TArray<FName>{ DefaultOn, DefaultOff });
	CHECK(GetActiveNames({}, { DefaultOn }).IsEmpty());
	CHECK(GetActiveNames({ DefaultOff }, { DefaultOff }) == TArray<FName>{ DefaultOn });

	TArray<FName> UnknownNames;
	GetActiveContentFilters(Filters, { Unknown }, { DefaultOn, Unknown }, &UnknownNames);
	CHECK(UnknownNames == TArray<FName>{ Unknown });

	SECTION("FilterSet")
	{
		const FSharedOnDemandContentFilters SharedFilters = MakeShared<TArray<FOnDemandContentFilter>, ESPMode::ThreadSafe>(Filters);
		const FPackageId PackageId = FPackageId::FromName(FName(TEXT("/Game/PackageA")));

		TArray<FOnDemandContentFilter> PackageFilters;
		PackageFilters.Add(FOnDemandContentFilter{ .Name = DefaultOn, .PackageIds = { PackageId }, .bEnabledByDefault = true });
		const FSharedOnDemandContentFilters SharedPackageFilters = MakeShared<TArray<FOnDemandContentFilter>, ESPMode::ThreadSafe>(PackageFilters);

		const FOnDemandContentFilterSet Empty;
		CHECK(Empty.IsEmpty());
		CHECK(Empty.FindFilter(PackageId).IsNone());

		const FOnDemandContentFilterSet MountFilterSet(SharedFilters, GetActiveContentFilters(*SharedFilters, {}, {}), {}, TEXTVIEW("Plugin"));
		CHECK(MountFilterSet.FindFilter(TEXTVIEW("MountA")) == DefaultOn);
		CHECK(MountFilterSet.FindFilter(TEXTVIEW("mounta")) == DefaultOn);
		CHECK(MountFilterSet.FindFilter(TEXTVIEW("MountB")).IsNone());
		CHECK(MountFilterSet.FindFilter(PackageId).IsNone());

		const FOnDemandContentFilterSet PackageFilterSet(SharedPackageFilters, GetActiveContentFilters(*SharedPackageFilters, {}, {}), {}, TEXTVIEW("Plugin"));
		CHECK(PackageFilterSet.FindFilter(PackageId) == DefaultOn);
		CHECK(PackageFilterSet.FindFilter(FPackageId::FromName(FName(TEXT("/Game/PackageB")))).IsNone());

		// Installing a filtered mount by its own MountId is never filtered
		const FOnDemandContentFilterSet OwnMountFilterSet(SharedFilters, GetActiveContentFilters(*SharedFilters, {}, {}), {}, TEXTVIEW("mounta"));
		CHECK(OwnMountFilterSet.IsEmpty() == false);
		CHECK(OwnMountFilterSet.FindFilter(TEXTVIEW("MountA")).IsNone());

		// A reference-only package has no chunks, so only the container header's reference-only packages say which
		// container it belongs to: that decides both exemption and filtering, as a package data chunk does otherwise.
		const FPackageId PluginRefOnlyId = FPackageId::FromValue(0x10);
		const FPackageId FilteredRefOnlyId = FPackageId::FromValue(0x20);
		const TArray<FPackageId> PluginRefOnlyIds = { PluginRefOnlyId };
		const TArray<FPackageId> FilteredRefOnlyIds = { FilteredRefOnlyId };

		// A real package the island holds, and one its header lists without holding, as a patch container lists a
		// deleted package
		const FPackageId PluginPackageId = FPackageId::FromValue(0x30);
		const FPackageId PluginDeletedPackageId = FPackageId::FromValue(0x40);
		const TArray<FPackageId> PluginPackageIds = { PluginPackageId, PluginDeletedPackageId };
		const TArray<FIoChunkId> PluginChunkIds = { CreatePackageDataChunkId(PluginPackageId) };

		FSharedOnDemandContainer PluginContainer = MakeShared<FOnDemandContainer>();
		PluginContainer->MountId = TEXT("Plugin");
		PluginContainer->ChunkIds = PluginChunkIds;
		PluginContainer->ContainerHeader.PackageIds = PluginPackageIds;
		PluginContainer->ContainerHeader.RefOnlyPackages.PackageIds = PluginRefOnlyIds;

		FSharedOnDemandContainer FilteredContainer = MakeShared<FOnDemandContainer>();
		FilteredContainer->MountId = TEXT("MountA");
		FilteredContainer->ContainerHeader.RefOnlyPackages.PackageIds = FilteredRefOnlyIds;

		const TSet<FSharedOnDemandContainer> Containers = { PluginContainer, FilteredContainer };

		// A mount filter covers the reference-only packages of the mount it filters, so the walk stops there
		const FOnDemandContentFilterSet MountFilterWithContainers(SharedFilters, GetActiveContentFilters(*SharedFilters, {}, {}), Containers, TEXTVIEW("Plugin"));
		CHECK(MountFilterWithContainers.FindFilter(FilteredRefOnlyId) == DefaultOn);
		CHECK(MountFilterWithContainers.FindFilter(PluginRefOnlyId).IsNone());

		// A package filter naming a package of the request's own mount does not apply to that request, reference-only or
		// not, provided the container holds the package
		TArray<FOnDemandContentFilter> RefOnlyPackageFilters;
		RefOnlyPackageFilters.Add(FOnDemandContentFilter{ .Name = DefaultOn, .PackageIds = { PluginRefOnlyId, PluginPackageId, PluginDeletedPackageId }, .bEnabledByDefault = true });
		const FSharedOnDemandContentFilters SharedRefOnlyPackageFilters = MakeShared<TArray<FOnDemandContentFilter>, ESPMode::ThreadSafe>(RefOnlyPackageFilters);
		const FOnDemandContentFilterSet OwnMountPackageFilter(SharedRefOnlyPackageFilters, GetActiveContentFilters(*SharedRefOnlyPackageFilters, {}, {}), Containers, TEXTVIEW("Plugin"));
		CHECK(OwnMountPackageFilter.FindFilter(PluginRefOnlyId).IsNone());
		CHECK(OwnMountPackageFilter.FindFilter(PluginPackageId).IsNone());
		CHECK(OwnMountPackageFilter.FindFilter(PluginDeletedPackageId) == DefaultOn);

		// ...but does to any other request
		const FOnDemandContentFilterSet OtherMountPackageFilter(SharedRefOnlyPackageFilters, GetActiveContentFilters(*SharedRefOnlyPackageFilters, {}, {}), Containers, TEXTVIEW("Elsewhere"));
		CHECK(OtherMountPackageFilter.FindFilter(PluginRefOnlyId) == DefaultOn);

		// Exemption across several containers of the request's own mount, against a filtered container that shares a
		// package with one of them
		const FName PackageFilterName(TEXT("PackageFilter"));
		const FPackageId FirstRefOnlyId = FPackageId::FromValue(0x51);
		const FPackageId MiddleRefOnlyId = FPackageId::FromValue(0x52);
		const FPackageId LastRefOnlyId = FPackageId::FromValue(0x53);
		const FPackageId UnlistedRefOnlyId = FPackageId::FromValue(0x54);
		const FPackageId FirstPluginPackageId = FPackageId::FromValue(0x60);
		const FPackageId SecondPluginPackageId = FPackageId::FromValue(0x61);
		const FPackageId SharedPackageId = FPackageId::FromValue(0x62);
		const FPackageId HeaderlessPackageId = FPackageId::FromValue(0x63);
		const FPackageId FilteredPackageId = FPackageId::FromValue(0x64);

		const TArray<FPackageId> FirstPluginRefOnlyIds = { FirstRefOnlyId, MiddleRefOnlyId, LastRefOnlyId };
		const TArray<FPackageId> FirstPluginPackageIds = { FirstPluginPackageId };
		const TArray<FIoChunkId> FirstPluginChunkIds = { CreatePackageDataChunkId(FirstPluginPackageId) };

		const TArray<FPackageId> SecondPluginPackageIds = { SecondPluginPackageId, SharedPackageId };
		TArray<FIoChunkId> SecondPluginChunkIds = { CreatePackageDataChunkId(SecondPluginPackageId), CreatePackageDataChunkId(SharedPackageId) };
		Algo::Sort(SecondPluginChunkIds);

		const TArray<FIoChunkId> HeaderlessChunkIds = { CreatePackageDataChunkId(HeaderlessPackageId) };

		TArray<FIoChunkId> FilteredChunkIds = { CreatePackageDataChunkId(FilteredPackageId), CreatePackageDataChunkId(SharedPackageId) };
		Algo::Sort(FilteredChunkIds);

		FSharedOnDemandContainer FirstPluginContainer = MakeShared<FOnDemandContainer>();
		FirstPluginContainer->MountId = TEXT("Plugin");
		FirstPluginContainer->ChunkIds = FirstPluginChunkIds;
		FirstPluginContainer->ContainerHeader.PackageIds = FirstPluginPackageIds;
		FirstPluginContainer->ContainerHeader.RefOnlyPackages.PackageIds = FirstPluginRefOnlyIds;

		FSharedOnDemandContainer SecondPluginContainer = MakeShared<FOnDemandContainer>();
		SecondPluginContainer->MountId = TEXT("Plugin");
		SecondPluginContainer->ChunkIds = SecondPluginChunkIds;
		SecondPluginContainer->ContainerHeader.PackageIds = SecondPluginPackageIds;

		FSharedOnDemandContainer HeaderlessPluginContainer = MakeShared<FOnDemandContainer>();
		HeaderlessPluginContainer->MountId = TEXT("Plugin");
		HeaderlessPluginContainer->ChunkIds = HeaderlessChunkIds;

		FSharedOnDemandContainer FilteredChunkContainer = MakeShared<FOnDemandContainer>();
		FilteredChunkContainer->MountId = TEXT("MountA");
		FilteredChunkContainer->ChunkIds = FilteredChunkIds;

		const TSet<FSharedOnDemandContainer> ExemptionContainers = { FirstPluginContainer, SecondPluginContainer, HeaderlessPluginContainer, FilteredChunkContainer };

		TArray<FOnDemandContentFilter> ExemptionFilters;
		ExemptionFilters.Add(FOnDemandContentFilter{ .Name = DefaultOn, .MountIds = { TEXT("MountA") }, .bEnabledByDefault = true });
		ExemptionFilters.Add(FOnDemandContentFilter{ .Name = PackageFilterName, .PackageIds = { MiddleRefOnlyId, UnlistedRefOnlyId, SecondPluginPackageId, HeaderlessPackageId }, .bEnabledByDefault = true });
		const FSharedOnDemandContentFilters SharedExemptionFilters = MakeShared<TArray<FOnDemandContentFilter>, ESPMode::ThreadSafe>(ExemptionFilters);

		// The reference-only store has no entries for any container, so ContainsPackage falls back to the chunk IDs
		const TSharedPtr<const IOnDemandPackageStoreBackend> PackageStores[] = { nullptr, MakeOnDemandReferenceOnlyPackageStore({}) };
		for (const TSharedPtr<const IOnDemandPackageStoreBackend>& PackageStore : PackageStores)
		{
			const FOnDemandContentFilterSet ExemptionFilterSet(SharedExemptionFilters, GetActiveContentFilters(*SharedExemptionFilters, {}, {}), ExemptionContainers, TEXTVIEW("Plugin"), PackageStore);
			CHECK(ExemptionFilterSet.FindFilter(FilteredPackageId) == DefaultOn);
			CHECK(ExemptionFilterSet.FindFilter(SharedPackageId).IsNone());
			CHECK(ExemptionFilterSet.FindFilter(SecondPluginPackageId).IsNone());
			CHECK(ExemptionFilterSet.FindFilter(FirstPluginPackageId).IsNone());
			CHECK(ExemptionFilterSet.FindFilter(MiddleRefOnlyId).IsNone());
			CHECK(ExemptionFilterSet.FindFilter(UnlistedRefOnlyId) == PackageFilterName);

			// A container with no packages in its header exempts none, even a package chunk it holds
			CHECK(ExemptionFilterSet.FindFilter(HeaderlessPackageId) == PackageFilterName);
		}
	}
}

#endif // WITH_IOSTORE_ONDEMAND_TESTS

} // namespace UE::IoStore
