// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AnalysisServicePrivate.h"
#include "Common/ProviderLock.h"
#include "Misc/AutomationTest.h"
#include "Model/ObjectProviderPrivate.h"
#include "TraceServices/Model/ObjectProvider.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace TraceServices
{

/** Builds snapshots through the editable object provider, as the object analyzer does. */
namespace ObjectProviderTestHelpers
{
	constexpr uint32 NoOuter = FObjectSnapshot::InvalidObjectId;

	// Ids 0-4 are the classes and id 5 the package FObjectSnapshot::Validate looks for, so a test snapshot validates without errors.
	constexpr uint32 ScriptPackageId = 5;
	// Validate takes an object of class 0 for a UClass.
	constexpr uint32 TestClassId = 3;

	struct FTestObject
	{
		uint32 Id = 0;
		uint32 OuterId = NoOuter;
		uint32 ClassId = TestClassId;
		uint64 SystemMemoryBytes = 0;
		uint64 VideoMemoryBytes = 0;
		bool bIsPackage = false;
		/** A class has ClassId 0 (Class) and, optionally, a super class. */
		bool bIsClass = false;
		const TCHAR* Name = TEXT("TestObject");
		uint32 SuperId = NoOuter;
		/** For a package whose runtime name differs from its source package, as in Play In Editor. */
		const TCHAR* SourcePackageName = nullptr;
	};

	struct FObjectProviderTestSession
	{
		FObjectProviderTestSession()
			: Session(0, TEXT("ObjectProviderTest"), TUniquePtr<UE::Trace::IInDataStream>())
			, Provider(Session)
		{
		}

		/** Begins a snapshot that holds the objects Validate expects, then the given objects. */
		IObjectEditableSnapshot* BeginSnapshot(TConstArrayView<FTestObject> TestObjects)
		{
			FProviderEditScopeLock _(Provider);
			IObjectEditableSnapshot* Snapshot = Provider.BeginSnapshot(0.0);

			const TCHAR* const ClassNames[] = { TEXT("Class"), TEXT("Function"), TEXT("Struct"), TEXT("Field"), TEXT("Package") };
			for (uint32 ClassId = 0; ClassId < UE_ARRAY_COUNT(ClassNames); ++ClassId)
			{
				FObjectInfo* Class = Provider.AddObject(ClassId, 0, ScriptPackageId, 0, ClassNames[ClassId]);
				Class->FlagsEx = EObjectInfoFlags::IsClass | EObjectInfoFlags::IsStruct | EObjectInfoFlags::IsField;
			}
			FObjectInfo* ScriptPackage = Provider.AddObject(ScriptPackageId, 4, NoOuter, 0, TEXT("/Script/CoreUObject"));
			ScriptPackage->FlagsEx = EObjectInfoFlags::IsPackage;

			for (const FTestObject& TestObject : TestObjects)
			{
				FObjectInfo* Object = Provider.AddObject(TestObject.Id, TestObject.ClassId, TestObject.OuterId, 0, TestObject.Name);
				Object->SystemMemoryBytes = TestObject.SystemMemoryBytes;
				Object->VideoMemoryBytes = TestObject.VideoMemoryBytes;
				Object->SuperId = TestObject.SuperId;
				Object->SourcePackageName = TestObject.SourcePackageName;
				if (TestObject.bIsPackage)
				{
					Object->FlagsEx = EObjectInfoFlags::IsPackage;
				}
				else if (TestObject.bIsClass)
				{
					Object->FlagsEx = EObjectInfoFlags::IsClass | EObjectInfoFlags::IsStruct | EObjectInfoFlags::IsField;
				}
			}
			return Snapshot;
		}

		bool AddTracedTotal(uint32 ObjectId, uint64 SystemMemoryBytes, uint64 VideoMemoryBytes)
		{
			FProviderEditScopeLock _(Provider);
			return Provider.GetCurrentSnapshot()->AddTracedTotalMemorySize(ObjectId, SystemMemoryBytes, VideoMemoryBytes);
		}

		void SetNumPermanentObjects(uint32 Num)
		{
			FProviderEditScopeLock _(Provider);
			Provider.GetCurrentSnapshot()->SetTracedObjectArrayNumPermanent(Num);
		}

		/** Name must outlive the session; a literal does. */
		void AddLabel(uint16 LabelId, const TCHAR* Name)
		{
			FProviderEditScopeLock _(Provider);
			Provider.GetCurrentSnapshot()->AddReferenceLabel(LabelId, Name);
		}

		bool AddExternalReferencer(uint32 Index, const TCHAR* Name)
		{
			FProviderEditScopeLock _(Provider);
			return Provider.GetCurrentSnapshot()->AddExternalReferencer(ObjectExternalReferencerIdBit | Index, Name);
		}

		void AddReferences(uint32 ReferencerId, TConstArrayView<uint32> ObjectIds, TConstArrayView<uint16> LabelIds = {})
		{
			FProviderEditScopeLock _(Provider);
			Provider.GetCurrentSnapshot()->AddObjectReferences(ReferencerId, ObjectIds, LabelIds);
		}

		bool AddGCInfo(const FObjectGCInfo& Info)
		{
			FProviderEditScopeLock _(Provider);
			return Provider.GetCurrentSnapshot()->AddGCInfo(Info);
		}

		/** Marks the snapshot as traced with references, as the runtime's summary event does. */
		void SetReferencesSummary(uint32 NumLabels, uint32 NumExternalReferencers)
		{
			FObjectReferencesSummary Summary;
			Summary.NumLabels = NumLabels;
			Summary.NumExternalReferencers = NumExternalReferencers;
			FProviderEditScopeLock _(Provider);
			Provider.GetCurrentSnapshot()->SetReferencesSummary(Summary);
		}

		const IObjectSnapshot* EndSnapshot()
		{
			FProviderEditScopeLock _(Provider);
			return Provider.EndSnapshot(1.0);
		}

		FAnalysisSession Session;
		FObjectProvider Provider; // destroyed before the session
	};

	inline void TestTotals(FAutomationTestBase& Test, const IObjectSnapshot& Snapshot, uint32 ObjectId, uint64 ExpectedSystemMemoryBytes, uint64 ExpectedVideoMemoryBytes)
	{
		const FObjectInfo* Object = Snapshot.GetObject(ObjectId);
		if (!Test.TestNotNull(*FString::Printf(TEXT("object %u is in the snapshot"), ObjectId), Object))
		{
			return;
		}
		Test.TestEqual(*FString::Printf(TEXT("object %u inclusive system memory"), ObjectId), int64(Object->TotalSystemMemoryBytes), int64(ExpectedSystemMemoryBytes));
		Test.TestEqual(*FString::Printf(TEXT("object %u inclusive video memory"), ObjectId), int64(Object->TotalVideoMemoryBytes), int64(ExpectedVideoMemoryBytes));
	}

	inline bool IsOuterMissing(const IObjectSnapshot& Snapshot, uint32 ObjectId)
	{
		const FObjectInfo* Object = Snapshot.GetObject(ObjectId);
		return Object && EnumHasAnyFlags(Object->FlagsEx, EObjectInfoFlags::IsOuterMissing);
	}
}

} // namespace TraceServices

#endif // WITH_DEV_AUTOMATION_TESTS
