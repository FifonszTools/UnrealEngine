// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelDebug.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelMemoryReportTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

const FVerseCodeModelCacheMemory* FindCache(const FVerseCodeModelMemoryReport& Report, FName Name)
{
	return Report.Caches.FindByPredicate(
		[Name](const FVerseCodeModelCacheMemory& Cache)
		{
			return Cache.Name == Name;
		});
}

const TCHAR* SubjectSnippet = TEXT(R"(
	memory_subject<public> := class:
	    Count<public>:int = 2
	    Scale<public>:float = 0.5
	    Sum<public>:int = 1 + 2
	    Twice<public>(X:int):int = X * 2
)");

} // namespace VerseCodeModelMemoryReportTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The report has a row per cache, its totals add up, and a class the model hands out shows in its instances, with
// the body its function holds and the initializer its field holds as an expression.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMemoryReportTest, "System.VerseCodeModel.MemoryReport", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMemoryReportTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelMemoryReportTestsPrivate;

	const FTestScope Scope(SubjectSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}


	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

	const FVerseCodeModelMemoryReport Before = CodeModel.Debug().GetMemoryReport();

	SIZE_T ReaderCachesSize = 0;
	for (const TCHAR* Name : { TEXT("Reader.PathCache"), TEXT("Reader.ClassCache"),
		TEXT("Reader.DirectSubtypeCache"), TEXT("Reader.DirectSupertypeCache"), TEXT("Model.ClassInstances") })
	{
		const FVerseCodeModelCacheMemory* Cache = FindCache(Before, FName(Name));
		if (TestNotNull(*FString::Printf(TEXT("The report has a '%s' row"), Name), Cache)
			&& FString(Name).StartsWith(TEXT("Reader.")))
		{
			ReaderCachesSize += Cache->AllocatedSize;
		}
	}

	if (const FVerseCodeModelCacheMemory* Classes = FindCache(Before, FName("Reader.ClassCache")))
	{
		TestTrue(TEXT("The reader caches the snippet's classes"), Classes->Num > 0);
		TestTrue(TEXT("A non-empty cache has a size"), Classes->AllocatedSize > 0);
	}

	TestTrue(TEXT("The reader total covers its caches and the reader itself"), Before.ReaderSize > ReaderCachesSize);

	TestTrue(TEXT("The reader recorded when it built its caches"), Before.LastCacheBuildTime.GetTicks() != 0);
	TestTrue(TEXT("The cache build took no negative time"), Before.LastCacheBuildSeconds >= 0.0);
	TestFalse(TEXT("A build on the game thread leaves the sweep to the reader, on the game thread"), Before.bLastCacheBuildOffGameThread);
	TestFalse(TEXT("A compiler over a snippet keeps no project source"), Before.ProjectSource.IsSet());
	TestFalse(TEXT("And its program was compiled from no copy of one"), Before.ProgramSourceProject.IsSet());

	const FVerseCodeModelCacheMemory* InstancesBefore = FindCache(Before, FName("Model.ClassInstances"));
	const FVerseCodeModelCacheMemory* ModulesBefore = FindCache(Before, FName("Model.ModuleInstances"));
	if (InstancesBefore != nullptr && TestNotNull(TEXT("The report has a 'Model.ModuleInstances' row"), ModulesBefore))
	{
		TestEqual(TEXT("The total is the reader plus the instances, the modules, the bodies and the initializer expressions"), Before.TotalSize,
			Before.ReaderSize + InstancesBefore->AllocatedSize + ModulesBefore->AllocatedSize + Before.BodySize + Before.InitializerExpressionSize);
	}

	if (const FVerseCodeModelCacheMemory* Classes = FindCache(Before, FName("Reader.ClassCache")))
	{
		TestFalse(TEXT("Eviction does not apply to a reader cache"), Classes->EvictableNum.IsSet());
	}

	TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("memory_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const FVerseCodeModelMemoryReport Held = CodeModel.Debug().GetMemoryReport();
	Subject.Reset();
	const FVerseCodeModelMemoryReport After = CodeModel.Debug().GetMemoryReport();

	const FVerseCodeModelCacheMemory* InstancesHeld = FindCache(Held, FName("Model.ClassInstances"));
	const FVerseCodeModelCacheMemory* InstancesAfter = FindCache(After, FName("Model.ClassInstances"));
	if (InstancesBefore != nullptr && InstancesHeld != nullptr && InstancesAfter != nullptr)
	{
		TestEqual(TEXT("Finding the class adds one instance"), InstancesAfter->Num, InstancesBefore->Num + 1);
		TestTrue(TEXT("The new instance adds to the instances' size"), InstancesAfter->AllocatedSize > InstancesBefore->AllocatedSize);
		TestEqual(TEXT("The instance's three fields are counted"), After.InstanceFieldNum, Before.InstanceFieldNum + 3);
		TestEqual(TEXT("The instance's one body is counted"), After.BodyNum, Before.BodyNum + 1);
		TestTrue(TEXT("The body's nodes are counted"), After.BodyNodeNum > Before.BodyNodeNum);
		TestTrue(TEXT("The body's nodes are sized"), After.BodySize > Before.BodySize);
		TestEqual(TEXT("The one initializer held as an expression is counted"), After.InitializerExpressionNum, Before.InitializerExpressionNum + 1);
		TestTrue(TEXT("Its nodes are counted"), After.InitializerExpressionNodeNum > Before.InitializerExpressionNodeNum);
		TestTrue(TEXT("And sized"), After.InitializerExpressionSize > Before.InitializerExpressionSize);
		if (const FVerseCodeModelCacheMemory* ModulesAfter = FindCache(After, FName("Model.ModuleInstances")))
		{
			TestEqual(TEXT("The total covers the bodies and the initializer expressions"), After.TotalSize,
				After.ReaderSize + InstancesAfter->AllocatedSize + ModulesAfter->AllocatedSize + After.BodySize + After.InitializerExpressionSize);
		}

		if (TestTrue(TEXT("The instances report what could be evicted"),
			InstancesBefore->EvictableNum.IsSet() && InstancesHeld->EvictableNum.IsSet() && InstancesAfter->EvictableNum.IsSet()))
		{
			TestEqual(TEXT("A class a client holds a shared reference to is not evictable"), *InstancesHeld->EvictableNum, *InstancesBefore->EvictableNum);
			TestEqual(TEXT("Released and unmodified, it is"), *InstancesAfter->EvictableNum, *InstancesBefore->EvictableNum + 1);
		}
	}

	TestEqual(TEXT("Holding the class counts it under another owner"), Held.SharedInstanceNum, Before.SharedInstanceNum + 1);
	TestEqual(TEXT("Releasing it takes it out again"), After.SharedInstanceNum, Before.SharedInstanceNum);

	// Edited through a pin that is released before measuring, so only the edit keeps the instance from being evictable.
	{
		const TSharedPtr<FVerseCodeModelClass> Edited = CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("memory_subject"))).Pin();
		const TSharedPtr<FVerseCodeModelField> CountField = Edited.IsValid() ? Edited->GetMutableField(TEXT("Count")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelIntValue> Count =
			CountField.IsValid() ? CastNode<FVerseCodeModelIntValue>(CountField->GetMutableValue().Pin()) : nullptr;
		if (!TestNotNull(TEXT("memory_subject declares an int Count"), Count.Get()))
		{
			return false;
		}

		Count->SetValue(Count->GetValue() + 1);
	}

	const FVerseCodeModelMemoryReport Modified = CodeModel.Debug().GetMemoryReport();
	TestEqual(TEXT("An unsaved edit counts the instance as modified"), Modified.ModifiedInstanceNum, After.ModifiedInstanceNum + 1);

	const FVerseCodeModelCacheMemory* InstancesModified = FindCache(Modified, FName("Model.ClassInstances"));
	if (InstancesAfter != nullptr && InstancesModified != nullptr && InstancesAfter->EvictableNum.IsSet() && InstancesModified->EvictableNum.IsSet())
	{
		TestEqual(TEXT("An instance with unsaved edits is not evictable"), *InstancesModified->EvictableNum, *InstancesAfter->EvictableNum - 1);
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
