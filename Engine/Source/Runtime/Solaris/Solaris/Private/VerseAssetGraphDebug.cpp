// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Algo/Transform.h"
#include "HAL/IConsoleManager.h"
#include "Misc/StringBuilder.h"

#include "Modules/ModuleManager.h"
#include "SolarisCompiledPackageRegistry.h"
#include "SolarisModule.h"
#include "SolarisRuntime.h"
#include "ULangUEUtils.h"
#include "VerseAssetUsage.h"
#include "uLang/Common/Text/UTF8String.h"

#if WITH_VERSE_COMPILER

DEFINE_LOG_CATEGORY_STATIC(LogVerseAssetGraphDebug, Log, All);

// Read-only diagnostics over the asset usage each Verse package's last compile recorded (see VerseAssetUsage.h).
// Reflects in-memory compiler data; run after a Verse compile in the editor. Lives in the Solaris module because it
// reads the raw records, which do not leave it.
namespace
{
	const FCompiledPackageRegistry& GetRegistry()
	{
		return FModuleManager::GetModuleChecked<FSolarisModule>(TEXT("Solaris")).GetSolarisRuntime()->GetCompiledPackageRegistry();
	}

	AUTORTFM_DISABLE void DumpVerseAssetGraph(const TArray<FString>& Args);
	AUTORTFM_DISABLE void DumpVerseAssetsReachableFrom(const TArray<FString>& Args);

	FAutoConsoleCommand GDumpVerseAssetGraphCommand(
		TEXT("Solaris.DumpVerseAssetGraph"),
		TEXT("Dump each Verse package's recorded asset usage: its soft object paths and every definition's direct assets and edges. No args = every compiled package; <VersePackageName> = that package; <VersePackageName> <AssetPackageName> = that package and also the classes whose code reaches that asset."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&DumpVerseAssetGraph));

	FAutoConsoleCommand GDumpVerseAssetsReachableFromCommand(
		TEXT("Solaris.DumpVerseAssetsReachableFrom"),
		TEXT("<VersePackageName>... : treat the given packages as roots and list every compiled package's soft object paths, each marked used (reachable from the roots' Verse code) or unused."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&DumpVerseAssetsReachableFrom));

	// Each command writes its whole dump into one builder and logs it with this, once: a UE_LOGF per line would pay
	// for a log record and a category/verbosity/timestamp prefix on every line. UTF-8 with plain "" literals so the
	// editor binary doesn't carry UTF-16 copies of the dump text.
	void LogDump(FUtf8StringBuilderBase& Out)
	{
		if (Out.ToView().EndsWith(UTF8TEXT('\n')))
		{
			Out.RemoveSuffix(1);
		}
		UE_LOGF(LogVerseAssetGraphDebug, Display, "%s", *Out);
	}

	void AppendPaths(FUtf8StringBuilderBase& Out, const UE::VersePackage::FSoftObjectPaths& Paths, TConstArrayView<UE::VersePackage::FSoftObjectPathIndex> Indices)
	{
		const char* Separator = "";
		Paths.ForEach(Indices, [&Out, &Separator](const FSoftObjectPath& Path)
		{
			Out << Separator << Path;
			Separator = ", ";
		});
	}

	template <typename ElementType, typename ToStringType>
	void AppendSorted(FUtf8StringBuilderBase& Out, TConstArrayView<ElementType> Elements, ToStringType&& ToString)
	{
		TArray<FUtf8String> Strings;
		Strings.Reserve(Elements.Num());
		for (const ElementType& Element : Elements)
		{
			Strings.Add(ToString(Element));
		}
		Strings.Sort();
		Out.Join(Strings, ", ");
	}

	// Solaris.DumpVerseAssetGraph <VersePackageName>: the raw record, nodes in verse path order so dumps diff cleanly.
	void DumpPackage(FUtf8StringBuilderBase& Out, const FCompiledPackageRegistry& Registry, const FName VersePackageName)
	{
		using namespace UE::VersePackage;

		const TSharedPtr<const FAssetUsageGraph> Usage = Registry.GetPackageAssetUsage(VersePackageName);
		if (!Usage)
		{
			Out << "[DumpVerseAssetGraph] " << VersePackageName << ": not a compiled package.\n";
			return;
		}

		const FSoftObjectPaths& Paths = Usage->GetSoftObjectPaths();
		Out << "[DumpVerseAssetGraph] " << VersePackageName << ": " << Paths.Num() << " soft object path(s), "
			<< Usage->GetNodes().Num() << " definition(s):\n";
		Paths.ForEachSoftObjectPath([&Out](const FSoftObjectPath& Path)
		{
			Out << "    path " << Path << "\n";
		});

		TArray<uLang::CUTF8String> Keys;
		Usage->GetNodes().GetKeys(Keys);
		Keys.Sort([](const uLang::CUTF8String& Lhs, const uLang::CUTF8String& Rhs) { return Lhs < Rhs; });
		for (const uLang::CUTF8String& Key : Keys)
		{
			const FAssetUsageNode& Node = Usage->GetNodes()[Key];
			const FUtf8StringView KeyString = Key.IsEmpty() ? UTF8TEXTVIEW("<package root>") : FULangConversionUtils::ULangStrToFUtf8StringView(Key);
			const FUtf8StringView ParentClass = FULangConversionUtils::ULangStrToFUtf8StringView(Node.GetParentClass());
			Out << "    " << KeyString;
			if (!ParentClass.IsEmpty())
			{
				// A class is its own ParentClass.
				if (Node.GetParentClass() == Key)
				{
					Out << " (class)";
				}
				else
				{
					Out << " (in " << ParentClass << ")";
				}
			}
			Out << "\n";
			if (!Node.GetAssets().IsEmpty())
			{
				Out << "        assets   {";
				AppendPaths(Out, Paths, Node.GetAssets());
				Out << "}\n";
			}
			if (!Node.GetCalls().IsEmpty())
			{
				Out << "        calls    [";
				AppendSorted(Out, Node.GetCalls(),
					[&Usage](FAssetUsageNodeIndex Call) { return FULangConversionUtils::ULangStrToFUtf8String(Usage->GetVersePath(Call)); });
				Out << "]\n";
			}
			if (!Node.GetImports().IsEmpty())
			{
				Out << "        imports  [";
				AppendSorted(Out, Node.GetImports(),
					[&Usage](FAssetUsageImportIndex ImportIndex)
					{
						const FAssetUsageNodeKey& Import = Usage->GetImport(ImportIndex);
						return FUtf8String(WriteToUtf8String<256>(Import.GetPackage(), ":", FULangConversionUtils::ULangStrToFUtf8StringView(Import.GetPath())));
					});
				Out << "]\n";
			}
			const FAssetUsageNode::FPreloads& Preloads = Node.GetPreloads();
			if (const TArray<FSoftObjectPathIndex>* PreloadPaths = Preloads.TryGet<TArray<FSoftObjectPathIndex>>(); PreloadPaths && !PreloadPaths->IsEmpty())
			{
				Out << "        preloads {";
				AppendPaths(Out, Paths, *PreloadPaths);
				Out << "}\n";
			}
			if (const TArray<FPrimaryAssetId>* ResolvedPreloads = Preloads.TryGet<TArray<FPrimaryAssetId>>(); ResolvedPreloads && !ResolvedPreloads->IsEmpty())
			{
				Out << "        preloads (resolved) {";
				AppendSorted(Out, MakeConstArrayView(*ResolvedPreloads),
					[](const FPrimaryAssetId& Id) { return FUtf8String(Id.ToString()); });
				Out << "}\n";
			}
		}
	}

	//   (no args)                         -> every compiled package (discover the keys).
	//   <VersePackageName>                -> that package (AST package name, e.g. "VerseContent").
	//   <VersePackageName> <AssetPackage> -> also the classes whose code reaches the asset.
	AUTORTFM_DISABLE void DumpVerseAssetGraph(const TArray<FString>& Args)
	{
		const FCompiledPackageRegistry& Registry = GetRegistry();
		TUtf8StringBuilder<4096> Out;

		if (Args.Num() < 1)
		{
			TArray<FName> PackageNames;
			Registry.GetAllCompiledPackageNames(PackageNames);
			PackageNames.Sort(FNameLexicalLess());
			Out << "[DumpVerseAssetGraph] " << PackageNames.Num()
				<< " compiled package(s). Pass a package name to narrow, then an asset package name for reverse refs.\n";
			for (const FName PackageName : PackageNames)
			{
				DumpPackage(Out, Registry, PackageName);
			}
			LogDump(Out);
			return;
		}

		DumpPackage(Out, Registry, FName(*Args[0]));

		if (Args.Num() >= 2)
		{
			const FName AssetPackageName(*Args[1]);
			TArray<TPair<FName, uLang::CUTF8String>> Referencers;
			if (Registry.GetVerseClassesReferencingAsset(AssetPackageName, Referencers))
			{
				Referencers.Sort([](const TPair<FName, uLang::CUTF8String>& Lhs, const TPair<FName, uLang::CUTF8String>& Rhs)
				{
					return Lhs.Key != Rhs.Key ? FNameLexicalLess()(Lhs.Key, Rhs.Key) : Lhs.Value < Rhs.Value;
				});
				Out << "[DumpVerseAssetGraph] " << Referencers.Num() << " verse class(es) reach " << AssetPackageName << ":\n";
				for (const TPair<FName, uLang::CUTF8String>& Ref : Referencers)
				{
					Out << "    " << Ref.Key << " : " << FULangConversionUtils::ULangStrToFUtf8StringView(Ref.Value) << "\n";
				}
			}
			else
			{
				Out << "[DumpVerseAssetGraph] no verse classes reach " << AssetPackageName << ".\n";
			}
		}
		LogDump(Out);
	}

	// Solaris.DumpVerseAssetsReachableFrom <VersePackageName>...
	AUTORTFM_DISABLE void DumpVerseAssetsReachableFrom(const TArray<FString>& Args)
	{
		if (Args.IsEmpty())
		{
			UE_LOGF(LogVerseAssetGraphDebug, Display, "[DumpVerseAssetsReachableFrom] Pass one or more Verse package names to use as roots.");
			return;
		}

		const FCompiledPackageRegistry& Registry = GetRegistry();
		TArray<FName> RootNames;
		Algo::Transform(Args, RootNames, [](const FString& Arg) { return FName(*Arg); });
		const UE::VersePackage::FPackageSet Roots(RootNames);

		TArray<FName> PackageNames;
		Registry.GetAllCompiledPackageNames(PackageNames);
		PackageNames.Sort(FNameLexicalLess());

		TUtf8StringBuilder<4096> Out;
		int32 NumUsed = 0;
		int32 NumTotal = 0;
		for (const FName PackageName : PackageNames)
		{
			const TOptional<UE::VersePackage::FSoftObjectPathsView> AllPaths = Registry.GetSoftObjectPaths(PackageName, UE::VersePackage::FPackageSet::All());
			const TOptional<UE::VersePackage::FSoftObjectPathsView> UsedPaths = Registry.GetSoftObjectPaths(PackageName, Roots);
			if (!AllPaths || !UsedPaths || AllPaths->IsEmpty())
			{
				continue;
			}

			TSet<FSoftObjectPath> Used;
			UsedPaths->ForEachSoftObjectPath([&Used](const FSoftObjectPath& Path) { Used.Add(Path); });
			Out << "[DumpVerseAssetsReachableFrom] " << PackageName << ": " << UsedPaths->Num() << " of " << AllPaths->Num() << " used\n";
			AllPaths->ForEachSoftObjectPath([&Out, &Used](const FSoftObjectPath& Path)
			{
				Out << (Used.Contains(Path) ? "    used   " : "    unused ") << Path << "\n";
			});
			NumUsed += UsedPaths->Num();
			NumTotal += AllPaths->Num();
		}
		Out << "[DumpVerseAssetsReachableFrom] " << NumUsed << " of " << NumTotal << " soft object path(s) used.";
		LogDump(Out);
	}
}

#endif // WITH_VERSE_COMPILER
