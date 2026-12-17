// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "AutoRTFM.h"
#include "Misc/AutomationTest.h"
#include "TestHelpers.h"
#include "UObject/Package.h"
#include "UObject/PropertyOptional.h"
#include "VVMValuePrintingTestObject.h"
#include "VerseVM/Inline/VVMIntInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VVMNativeRef.h"
#include "VerseVM/VVMOpResult.h"
#include "VerseVM/VVMOption.h"
#include "VerseVM/VVMPlaceholder.h"
#include "VerseVM/VVMTransaction.h"

BEGIN_DEFINE_SPEC(FVerseVMNativeRefTests, "VerseVMNativeRef", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMNativeRefTests)

void FVerseVMNativeRefTests::Define()
{
	using namespace Verse;

	auto RunTransaction = [](FRunningContext Context, auto&& Func) {
		if (AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
		{
			AutoRTFM::TransactThenOpen([&] {
				FTransaction Tx;
				Tx.Start(Context);
				Func(Tx);
			});
		}
		else
		{
			FTransaction Tx;
			Tx.Start(Context);
			Func(Tx);
		}
	};

	It("A blocked write leaves native optionals unchanged", [this] {
		TUniquePtr<FOptionalProperty> NestedProperty = MakeUnique<FOptionalProperty>(FFieldVariant(), TEXT("Nested"));
		FOptionalProperty* Property = new FOptionalProperty(NestedProperty.Get(), TEXT("Option"));
		Property->SetValueProperty(new FInt64Property(Property, TEXT("Value")));
		NestedProperty->SetValueProperty(Property);
		FArchive Ar;
		NestedProperty->LinkWithoutChangingOffset(Ar);

		FRunningContext::Create([&](FRunningContext Context) {
			VPlaceholder& Payload = VPlaceholder::New(Context, 0);
			VValue Pending = VValue::Placeholder(Payload);
			VValue Option = VOption::New(Context, Pending);
			auto Store = [&](void* Destination, FOptionalProperty* Target, VValue Value) {
				return VNativeRef::Set<EWriteMode::NonTransactional>(Context, nullptr, nullptr, Destination, Target, Value);
			};

			// Inspect storage before the retry can hide a partial write.
			TOptional<TOptional<int64>> Nested;
			Nested.Emplace();
			VValue NestedOption = VOption::New(Context, Option);
			FOpResult NestedResult = Store(&Nested, NestedProperty.Get(), NestedOption);
			TestTrue(TEXT("Nested write blocked on the payload"), NestedResult.Kind == FOpResult::Block && NestedResult.Value == Pending);
			TestTrue(TEXT("Only the outer option is set"), Nested.IsSet() && !Nested.GetValue().IsSet());

			TOptional<int64> Unset;
			FOpResult First = Store(&Unset, Property, Option);
			TestTrue(TEXT("First write blocked"), First.Kind == FOpResult::Block);
			TestTrue(TEXT("First write waits for the payload"), First.Value == Pending);
			TestFalse(TEXT("Presence bit after blocked write"), Unset.IsSet());

			TOptional<int64> Set(7);
			TestTrue(TEXT("Replacement blocked"), Store(&Set, Property, Option).Kind == FOpResult::Block);
			TestTrue(TEXT("Existing payload was preserved"), Set.IsSet() && Set.GetValue() == 7);

			Payload.SetValue(Context, VValue(VInt(0)));
			FOpResult Retry = Store(&Unset, Property, Option);
			TestTrue(TEXT("Retry stored zero"), Retry.IsReturn() && Unset.IsSet() && Unset.GetValue() == 0);
		});
	});

	It("A blocked transactional write leaves the option unset until retry", [this, RunTransaction] {
		WithRunningContextAndFrankenGC([&](FRunningContext Context) {
			UVVMValuePrintingTestObject* Object = NewObject<UVVMValuePrintingTestObject>(GetTransientPackage());
			Object->Optionals.Add(TOptional<int64>());
			FArrayProperty* OptionalsProperty = CastFieldChecked<FArrayProperty>(
				UVVMValuePrintingTestObject::StaticClass()->FindPropertyByName(TEXT("Optionals")));

			VNativeRef& ArrayRef = VNativeRef::New(Context, Object, OptionalsProperty, /*bInPredicts*/ false);
			VNativeRef& ElementRef = ArrayRef.Call(Context, VValue::FromInt32(0), /*bSet*/ false).Value.StaticCast<VNativeRef>();

			RunTransaction(Context, [&](FTransaction& Tx) {
				VPlaceholder& Payload = VPlaceholder::New(Context, 0);
				VValue Pending = VValue::Placeholder(Payload);
				VValue Option = VOption::New(Context, Pending);

				FOpResult First = ElementRef.Set(Context, Option);
				TestTrue(TEXT("Write blocked on the payload"), First.Kind == FOpResult::Block && First.Value == Pending);
				TestFalse(TEXT("Presence bit before retry"), Object->Optionals[0].IsSet());
				if (!Tx.IsAutoRTFMEnabled())
				{
					TestNull(TEXT("Blocked write does not dirty transaction log"), Tx.Log);
				}

				Payload.SetValue(Context, VValue(VInt(0)));
				TestTrue(TEXT("Retry succeeded"), ElementRef.Set(Context, Option).IsReturn());
				Tx.Commit(Context);
			});
			TestTrue(TEXT("Retry stored zero"), Object->Optionals[0].IsSet() && Object->Optionals[0].GetValue() == 0);

			Object->Optionals[0].Reset();
			RunTransaction(Context, [&](FTransaction& Tx) {
				VPlaceholder& Payload = VPlaceholder::New(Context, 0);
				VValue Pending = VValue::Placeholder(Payload);
				VValue Option = VOption::New(Context, Pending);

				FOpResult First = ElementRef.Set(Context, Option);
				TestTrue(TEXT("Aborted-case write blocked"), First.Kind == FOpResult::Block && First.Value == Pending);
				TestFalse(TEXT("Aborted-case unset before retry"), Object->Optionals[0].IsSet());

				Payload.SetValue(Context, VValue(VInt(42)));
				TestTrue(TEXT("Aborted-case retry succeeded"), ElementRef.Set(Context, Option).IsReturn());
				TestTrue(TEXT("Aborted-case set before abort"), Object->Optionals[0].IsSet() && Object->Optionals[0].GetValue() == 42);
				Tx.Abort(Context);
			});
			TestFalse(TEXT("Abort restores option to unset"), Object->Optionals[0].IsSet());
		});
	});
}

#endif // WITH_VERSE_VM || defined(__INTELLISENSE__)
