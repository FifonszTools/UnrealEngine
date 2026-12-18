// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassReferenceId.h"

#if WITH_EDITOR

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "IVerseAssetUsageGraph.h"
#include "SolarisLoadCompilerModule.h"
#include "Templates/SharedPointer.h"
#include "ULangUEUtils.h"
#include "UObject/Package.h"
#include "uLang/Semantics/VersePathUtils.h"
#include "VerseCollapsedReferences.h"
#include "VerseDefinitionPackageId.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMVerseClass.h"

namespace UE::Verse::IoStore
{

namespace
{

/** The classes asked for that one Verse package defines. */
struct FVersePackageClasses
{
	FString VersePackageName;

	/** Null if the compiler does not know the package. */
	TSharedPtr<const IAssetUsageGraph> UsageGraph;

	/** Each class that has a usage node, and its index in the classes asked for. */
	TMap<FAssetUsageNodeIndex, int32> ClassIndices;

	FPackageId GetNodeId(const uLang::CUTF8String& NodePath) const
	{
		// Both parts outlive the FReferenceId, which holds views.
		const FString NodePathString = FULangConversionUtils::ULangStrToFString(NodePath);
		return FReferenceId(VersePackageName, NodePathString).CalculateReferenceOnlyPackageId();
	}
};

} // namespace

TArray<TOptional<FVerseClassReferenceIds>> GetVerseClassReferenceIds(TConstArrayView<const UVerseClass*> Classes)
{
	TArray<TOptional<FVerseClassReferenceIds>> ReferenceIds;
	ReferenceIds.SetNum(Classes.Num());

	TMap<FName, FVersePackageClasses> Packages;
	for (int32 ClassIndex = 0; ClassIndex < Classes.Num(); ++ClassIndex)
	{
		const UVerseClass& Class = *Classes[ClassIndex];
		const FName VersePackageName = ::Verse::FPackageName::GetVersePackageNameFromUPackagePath(Class.GetOutermost()->GetFName());
		if (VersePackageName.IsNone())
		{
			continue;
		}

		FVersePackageClasses* Package = Packages.Find(VersePackageName);
		if (!Package)
		{
			Package = &Packages.Add(VersePackageName);
			Package->VersePackageName = VersePackageName.ToString();
			Package->UsageGraph = ISolarisLoadCompilerModule::Get().GetAssetUsage(VersePackageName);
		}

		const uLang::CUTF8String ClassPath = uLang::VersePathUtils::ReplaceSeparators(
			FULangConversionUtils::FStringToULangStr(Class.PackageRelativeVersePath).ToStringView(), '/', '.');

		FVerseClassReferenceIds& Ids = ReferenceIds[ClassIndex].Emplace();
		Ids.ClassId = Package->GetNodeId(ClassPath);

		const FAssetUsageNodeIndex ClassNode = Package->UsageGraph ? Package->UsageGraph->FindNode(ClassPath) : FAssetUsageNodeIndex();
		if (ClassNode.IsValid())
		{
			Ids.bMembersKnown = true;
			Package->ClassIndices.Add(ClassNode, ClassIndex);
		}
	}

	TMap<FAssetUsageNodeIndex, TArray<FAssetUsageNodeIndex>> MembersByClass;
	for (const TPair<FName, FVersePackageClasses>& PackagePair : Packages)
	{
		const FVersePackageClasses& Package = PackagePair.Value;
		if (Package.ClassIndices.IsEmpty())
		{
			continue;
		}

		MembersByClass.Reset();
		for (const TPair<FAssetUsageNodeIndex, int32>& ClassPair : Package.ClassIndices)
		{
			MembersByClass.Add(ClassPair.Key);
		}
		FindUnlinkedClassMembers(*Package.UsageGraph, MembersByClass);

		for (const TPair<FAssetUsageNodeIndex, TArray<FAssetUsageNodeIndex>>& MembersPair : MembersByClass)
		{
			TArray<FPackageId>& MemberIds = ReferenceIds[Package.ClassIndices[MembersPair.Key]]->UnlinkedMemberIds;
			for (const FAssetUsageNodeIndex Member : MembersPair.Value)
			{
				MemberIds.Add(Package.GetNodeId(Package.UsageGraph->GetVersePath(Member)));
			}
		}
	}
	return ReferenceIds;
}

} // namespace UE::Verse::IoStore

#endif // WITH_EDITOR
