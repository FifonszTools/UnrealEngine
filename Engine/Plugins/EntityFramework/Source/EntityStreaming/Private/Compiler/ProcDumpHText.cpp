// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ProcDumpHText.h"
#include "Misc/HierarchicalLogArchive.h"

#if WITH_EDITOR

FProcDumpHText::FProcDumpHText(const TCHAR* InTaskName)
	: TaskName(InTaskName)
{}

bool FProcDumpHText::Execute(const FGraphCompiler& InCompiler, FGraphCompiler::FIntermediateGraphTree& InIGT)
{
	TUniquePtr<FArchive> LogFileAr = InCompiler.CreateLogFileArchive(FString::Printf(TEXT("%s"), *TaskName), TEXT("log"));
	if (LogFileAr.IsValid())
	{
		FHierarchicalLogArchive HLogAr(*LogFileAr);

		for (int32 NodeIndex = 0; NodeIndex < InIGT.Num(); NodeIndex++)
		{
			const FGraphCompiler::FCellNode& CellNode = InIGT[NodeIndex];
			FHierarchicalLogArchive::FIndentScope NodeIndentScope = HLogAr.PrintfIndent(TEXT("Node %d"), NodeIndex);
			HLogAr.Printf(TEXT("Bounds: %s"), *CellNode.Bounds.ToString());
			HLogAr.Printf(TEXT("IsSpatial: %s"), *LexToString(CellNode.bIsSpatial));
			HLogAr.Printf(TEXT("StreamingDistance: %f"), CellNode.StreamingDistance);

			if (CellNode.Entities.Num())
			{
				FHierarchicalLogArchive::FIndentScope EntitiesIndentScope = HLogAr.PrintIndent(TEXT("Entities"));
				for (const FGraphCompiler::FCellNode::FEntity& Entity : CellNode.Entities)
				{
					FHierarchicalLogArchive::FIndentScope EntityIndentScope = HLogAr.PrintIndent(*Entity.Path.ToString());
					HLogAr.Printf(TEXT("Package: %s"), *Entity.Package.ToString());
					if (Entity.Filters.Num())
					{
						HLogAr.Printf(TEXT("Filters: %s"), *FString::JoinBy(Entity.Filters, TEXT(" & "), [](const FEntityStreamingFilterGroup& Group)
						{
							return FString::Printf(TEXT("(%s)"), *FString::JoinBy(Group.Filters, TEXT(" | "), [](const TObjectPtr<UClass>& Filter) { return GetPathNameSafe(Filter); }));
						}));
					}
					HLogAr.Printf(TEXT("StreamingDistance: %.2f"), Entity.StreamingDistance);

					if (Entity.Assets.Num())
					{
						FHierarchicalLogArchive::FIndentScope AssetsIndentScope = HLogAr.PrintIndent(TEXT("Assets"));
						for (const FTopLevelAssetPath& Asset : Entity.Assets)
						{
							HLogAr.Printf(TEXT("%s"), *Asset.ToString());
						}
					}					
				}
			}

			if (CellNode.InnerEntities.Num())
			{
				FHierarchicalLogArchive::FIndentScope EntitiesIndentScope = HLogAr.PrintIndent(TEXT("InnerEntities"));
				for (const FGraphCompiler::FCellNode::FEntity& Entity : CellNode.InnerEntities)
				{
					FHierarchicalLogArchive::FIndentScope EntityIndentScope = HLogAr.PrintIndent(*Entity.Path.ToString());
					HLogAr.Printf(TEXT("Package: %s"), *Entity.Package.ToString());
					if (Entity.Filters.Num())
					{
						HLogAr.Printf(TEXT("Filters: %s"), *FString::JoinBy(Entity.Filters, TEXT(" & "), [](const FEntityStreamingFilterGroup& Group)
						{
							return FString::Printf(TEXT("(%s)"), *FString::JoinBy(Group.Filters, TEXT(" | "), [](const TObjectPtr<UClass>& Filter) { return GetPathNameSafe(Filter); }));
						}));
					}
					{
						FHierarchicalLogArchive::FIndentScope AssetsIndentScope = HLogAr.PrintIndent(TEXT("Assets"));
						for (const FTopLevelAssetPath& Asset : Entity.Assets)
						{
							HLogAr.Printf(TEXT("%s"), *Asset.ToString());
						}
					}
					HLogAr.Printf(TEXT("StreamingDistance: %.2f"), Entity.StreamingDistance);
				}
			}

			if (CellNode.Assets.Num())
			{
				FHierarchicalLogArchive::FIndentScope AssetsIndentScope = HLogAr.PrintIndent(TEXT("Assets"));
				for (const FTopLevelAssetPath& Asset : CellNode.Assets)
				{
					HLogAr.Printf(TEXT("%s"), *Asset.ToString());
				}
			}

			if (CellNode.Dependents.Num())
			{
				FHierarchicalLogArchive::FIndentScope DependentsIndentScope = HLogAr.PrintIndent(TEXT("Dependents"));
				for (int32 Dependent : CellNode.Dependents)
				{
					HLogAr.Printf(TEXT("Node %d"), Dependent);
				}
			}

			if (CellNode.Prerequisites.Num())
			{
				FHierarchicalLogArchive::FIndentScope PrerequisitesIndentScope = HLogAr.PrintIndent(TEXT("Prerequisites"));
				for (int32 Prerequisite : CellNode.Prerequisites)
				{
					HLogAr.Printf(TEXT("Node %d"), Prerequisite);
				}
			}
		}
	}

	return true;
}

#endif // WITH_EDITOR