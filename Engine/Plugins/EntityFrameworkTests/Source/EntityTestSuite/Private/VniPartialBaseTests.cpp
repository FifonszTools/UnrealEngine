// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VniPartialBaseTests.h"

#include "Misc/AutomationTest.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "VerseVM/VVMVerseClass.h"

#include "EntityTestSuite.test_vni_partial_base.gen.ipp"
#include "EntityTestSuite.test_vni_partial_derived.gen.ipp"

namespace verse
{

TEST_VNI_PARTIAL_DERIVED_IMPL()

} // namespace verse

#if WITH_AUTOMATION_WORKER

namespace UE::VerseNative::Tests::Private
{

/**
 * Offset from the start of the object to the end of its allocation. Property offsets are from the start of the object,
 * which StaticAllocateObject places after the partial memory of UCLASS(Partial) super classes (negative
 * PropertiesStartOffset); PropertiesSize counts that memory as well as the object.
 */
static int32 GetObjectEnd(const UClass* Class)
{
	return Class->GetPropertiesSize() + Class->GetPropertiesStartOffset();
}

} // namespace UE::VerseNative::Tests::Private

BEGIN_DEFINE_SPEC(FVniPartialBaseAllocationSpec, "VerseNativeInterface.PartialBaseAllocation", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVniPartialBaseAllocationSpec)

void FVniPartialBaseAllocationSpec::Define()
{
	using namespace UE::VerseNative::Tests::Private;

	// Catches VNI binding setting the class size to the size of the C++ class, which drops the partial memory in front of
	// the object: the last bytes of every object would then lie past the end of its heap block.
	It("Allocates the whole C++ object of a VNI class below a UCLASS(Partial) class", [this]
	{
		const UClass* Class = verse::test_vni_partial_derived::StaticClass();
		const UClass* BaseClass = UTestVniPartialBase::StaticClass();

		// The partial must put memory in front of the object, or this case checks nothing
		if (!TestTrue(TEXT("The UCLASS(Partial) base keeps its partial in front of the object"), BaseClass->GetPropertiesStartOffset() < 0))
		{
			return;
		}
		TestEqual(TEXT("The VNI class keeps the partial memory of its base in front of the object"), Class->GetPropertiesStartOffset(), BaseClass->GetPropertiesStartOffset());

		const int32 CppObjectSize = static_cast<int32>(sizeof(verse::test_vni_partial_derived));
		TestTrue(FString::Printf(TEXT("The allocation, which ends %d bytes into the object, holds the C++ object of %d bytes"), GetObjectEnd(Class), CppObjectSize),
			GetObjectEnd(Class) >= CppObjectSize);
	});

	// Catches the same bug in shipped classes (verse::editable_curve below UCurveBase in editor builds), and any other
	// layout where a native-bound property lies past the allocation.
	It("Places every property of a native-bound Verse class inside the allocation", [this]
	{
		int32 NumClassesChecked = 0;
		for (TObjectIterator<UVerseClass> It; It; ++It)
		{
			const UVerseClass* Class = *It;
			if (!Class->IsNativeBound() || Class->HasAnyClassFlags(CLASS_NewerVersionExists))
			{
				continue;
			}
			++NumClassesChecked;

			const int32 ObjectEnd = GetObjectEnd(Class);
			for (const FProperty* Property = Class->PropertyLink; Property != nullptr; Property = Property->PropertyLinkNext)
			{
				const int32 PropertyEnd = Property->GetOffset_ForInternal() + Property->GetSize();
				if (PropertyEnd > ObjectEnd)
				{
					AddError(FString::Printf(TEXT("%s: property %s ends %d bytes into the object, but the allocation ends at %d"),
						*Class->GetPathName(), *Property->GetName(), PropertyEnd, ObjectEnd));
				}
			}
		}

		TestTrue(TEXT("The test class is among the native-bound Verse classes"), NumClassesChecked > 0);
	});
}

#endif // WITH_AUTOMATION_WORKER
