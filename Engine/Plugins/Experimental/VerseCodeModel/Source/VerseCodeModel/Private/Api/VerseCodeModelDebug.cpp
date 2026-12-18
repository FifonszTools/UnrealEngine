// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Api/VerseCodeModelDebug.h"

#include "Api/VerseCodeModelSource.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelProgramReader.h"
#include "Compiler/VerseCodeModelProjectSourceState.h"
#include "Containers/ArrayView.h"
#include "ISolarisIde.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelMemory.h"

FString FVerseCodeModelDebug::PrintAst(const UE::Core::FVersePath& VersePath) const
{
	return CodeModel.Reader->PrintAst(VersePath);
}

FString FVerseCodeModelDebug::PrintVst(const UE::Core::FVersePath& VersePath) const
{
	return CodeModel.Reader->PrintVst(VersePath);
}

void FVerseCodeModelDebug::LogClassInstances() const
{
	UE_LOGF(LogVerseCodeModel, Display, "%d class instance(s):", CodeModel.ClassInstances.Num());
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : CodeModel.ClassInstances)
	{
		const FVerseCodeModelClass& Class = Instance.Value.Get();
		UE_LOGF(LogVerseCodeModel, Display, "  '%ls'%ls%ls%ls%ls, %d holder(s), compiled: %ls, file: '%ls'",
			*Instance.Key,
			UE::VerseCodeModel::FModelBuilder::IsClassGenerated(Class) ? TEXT(" [generated]") : TEXT(""),
			UE::VerseCodeModel::FModelBuilder::IsClassAdded(Class) ? TEXT(" [added]") : TEXT(""),
			UE::VerseCodeModel::FModelBuilder::IsClassRemoved(Class) ? TEXT(" [removed]") : TEXT(""),
			Class.IsModified() ? TEXT(" [modified]") : TEXT(""),
			Instance.Value.GetSharedReferenceCount(),
			CodeModel.Reader->HasVersePath(Instance.Key) ? TEXT("yes") : TEXT("no"),
			*UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Class));
	}
}

/** Counts a scope's own fields, the initializers they hold as expressions, and the bodies of its functions and of OtherBodyOwners. */
static void AddMembersToReport(const FVerseCodeModelScope& Scope, TConstArrayView<const FVerseCodeModelBodyOwner*> OtherBodyOwners, FVerseCodeModelMemoryReport& Report)
{
	const TArray<TSharedRef<const FVerseCodeModelField>> OwnFields = Scope.GetFields(EVerseCodeModelFieldFilter::Own);
	Report.InstanceFieldNum += OwnFields.Num();
	for (const TSharedRef<const FVerseCodeModelField>& Field : OwnFields)
	{
		for (const FVerseCodeModelExpressionValue* ExpressionValue : Field->FindAll<FVerseCodeModelExpressionValue>())
		{
			if (const TSharedPtr<const FVerseCodeModelExpr> Expression = ExpressionValue->GetExpression().Pin())
			{
				++Report.InitializerExpressionNum;
				Report.InitializerExpressionNodeNum += Expression->FindAll<FVerseCodeModelExpr>().Num();
				Report.InitializerExpressionSize += FVerseCodeModelExpr::GetTreeAllocatedSize(*Expression);
			}
		}
	}

	TArray<const FVerseCodeModelBodyOwner*> BodyOwners;
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Scope.GetFunctions(EVerseCodeModelFieldFilter::Own))
	{
		BodyOwners.Add(&Function.Get());
	}
	BodyOwners.Append(OtherBodyOwners.GetData(), OtherBodyOwners.Num());
	for (const FVerseCodeModelBodyOwner* BodyOwner : BodyOwners)
	{
		if (const FVerseCodeModelBlockExpr* Body = UE::VerseCodeModel::FModelBuilder::GetHeldBody(*BodyOwner))
		{
			++Report.BodyNum;
			Report.BodyNodeNum += Body->FindAll<FVerseCodeModelExpr>().Num();
			Report.BodySize += FVerseCodeModelExpr::GetTreeAllocatedSize(*Body);
		}
	}
}

FVerseCodeModelMemoryReport FVerseCodeModelDebug::GetMemoryReport() const{
	FVerseCodeModelMemoryReport Report;
	CodeModel.Reader->AppendMemoryReport(Report);

	// Asked only of a compiler that holds a program: without one no inputs are described, and the refusal is logged.
	if (CodeModel.Reader->GetCompiler().GetProgram().IsValid())
	{
		const TOptional<FVerseCodeModelBuildInputs> Inputs = CodeModel.Source().DescribeInputsWithOverrides(TConstArrayView<FVerseCodeModelSourceOverride>());
		if (Inputs.IsSet() && Inputs->ProjectSource.IsValid())
		{
			const FVerseCodeModelProjectSource::FState& State = UE::VerseCodeModel::FProjectSourceAccess::GetState(*Inputs->ProjectSource);
			if (State.PackageSources.IsValid())
			{
				Report.ProjectSource = UE::VerseCodeModel::MeasurePackageSources(*State.PackageSources);
			}
		}
	}

	// Shallow: an instance counts as its object only, and its fields stand in for what it owns beyond that.
	FVerseCodeModelCacheMemory& Instances = Report.Caches.AddDefaulted_GetRef();
	Instances.Name = FName("Model.ClassInstances");
	Instances.Num = CodeModel.ClassInstances.Num();
	Instances.AllocatedSize = UE::VerseCodeModel::Private::GetVersePathKeyedAllocatedSize(CodeModel.ClassInstances)
		+ CodeModel.ClassInstances.Num() * sizeof(FVerseCodeModelClass);

	// Iterated by reference: a copy of the TSharedRef would itself make every instance look shared.
	int32 EvictableNum = 0;
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Instance : CodeModel.ClassInstances)
	{
		TArray<const FVerseCodeModelBodyOwner*> BlockClauses;
		for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Instance.Value->GetBlockClauses())
		{
			BlockClauses.Add(&BlockClause.Get());
		}
		AddMembersToReport(Instance.Value.Get(), BlockClauses, Report);

		const bool bIsShared = !Instance.Value.IsUnique();
		const bool bIsModified = Instance.Value->IsModified();
		const bool bIsAdded = UE::VerseCodeModel::FModelBuilder::IsClassAdded(Instance.Value.Get());
		Report.SharedInstanceNum += bIsShared ? 1 : 0;
		Report.ModifiedInstanceNum += bIsModified ? 1 : 0;
		Report.AddedInstanceNum += bIsAdded ? 1 : 0;

		if (UE::VerseCodeModel::Private::IsInstanceEvictable(Instance.Value))
		{
			++EvictableNum;
		}
	}
	Instances.EvictableNum = EvictableNum;
	// Read before the module row is appended: Instances is a reference into Caches, which the append may reallocate.
	const SIZE_T InstancesSize = Instances.AllocatedSize;
	Report.ExtractedSinceModelChangeNum = CodeModel.ExtractedSinceModelChangeNum;

	FVerseCodeModelCacheMemory& Modules = Report.Caches.AddDefaulted_GetRef();
	Modules.Name = FName("Model.ModuleInstances");
	Modules.Num = CodeModel.ModuleInstances.Num();
	Modules.AllocatedSize = UE::VerseCodeModel::Private::GetVersePathKeyedAllocatedSize(CodeModel.ModuleInstances)
		+ CodeModel.ModuleInstances.Num() * sizeof(FVerseCodeModelVerseModule);
	int32 EvictableModuleNum = 0;
	for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelVerseModule>>& Module : CodeModel.ModuleInstances)
	{
		if (UE::VerseCodeModel::Private::IsModuleEvictable(Module.Value))
		{
			++EvictableModuleNum;
		}

		AddMembersToReport(Module.Value.Get(), TArray<const FVerseCodeModelBodyOwner*>(), Report);
	}
	Modules.EvictableNum = EvictableModuleNum;

	Report.TotalSize = Report.ReaderSize + InstancesSize + Modules.AllocatedSize + Report.BodySize + Report.InitializerExpressionSize;
	return Report;
}
