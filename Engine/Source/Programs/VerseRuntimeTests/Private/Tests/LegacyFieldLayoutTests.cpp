// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_VERSE_VM && !WITH_VERSE_VM_LAYOUT

#include "AutoRTFM.h"
#include "Misc/AutomationTest.h"
#include "UObject/DynamicallyTypedValue.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "UObject/VerseValueProperty.h"
#include "VNITestHelper.h"
#include "ConvertOnLoadTests.h"
#include "VerseValue.h"
#include "VerseVM/Inline/VVMIntInline.h"
#include "VerseVM/Inline/VVMMapInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/LegacyFunctionProperty.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/VVMArray.h"
#include "VerseVM/VVMBytecodeEmitter.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMEngineEnvironment.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMHeapInt.h"
#include "VerseVM/VVMInt.h"
#include "VerseVM/VVMMap.h"
#include "VerseVM/VVMNativeFunction.h"
#include "VerseVM/VVMNativeType.h"
#include "VerseVM/VVMOption.h"
#include "VerseVM/VVMVerse.h"
#include "TestHelpers.h"

BEGIN_DEFINE_SPEC(FLegacyFieldLayoutTestFixture,
	"VerseVMLegacyFieldLayout",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FLegacyFieldLayoutTestFixture)

void FLegacyFieldLayoutTestFixture::Define()
{
	using namespace Verse;

	Describe("When WITH_VERSE_VM_LAYOUT is 0", [this]() {
		It("initializes VNI test helper", [this]() {
			FVNITestHelper::Begin();
		});

		It("gives VNI classes zero FVRestValueProperty fields and legacy wrapper layouts", [this]() {
			static_assert(sizeof(FVerseValue) == sizeof(UE::FDynamicallyTypedValue));
			static_assert(sizeof(FVerseFunction) == sizeof(Verse::FLegacyFunction));
			static_assert(sizeof(Verse::FNativeType) == sizeof(TObjectPtr<UStruct>));

			UClass* Class = verse::serialize_me::StaticClass();
			TestNotNull(TEXT("serialize_me StaticClass exists"), Class);

			int32 RestValuePropertyCount = 0;
			int32 DynamicPropertyCount = 0;
			int32 FunctionPropertyCount = 0;
			for (TFieldIterator<FProperty> It(Class); It; ++It)
			{
				if (CastField<FVRestValueProperty>(*It))
				{
					++RestValuePropertyCount;
				}
				else if (CastField<FVerseDynamicProperty>(*It))
				{
					++DynamicPropertyCount;
				}
				else if (CastField<FVerseFunctionProperty>(*It))
				{
					++FunctionPropertyCount;
				}
			}

			TestEqual(TEXT("serialize_me has zero FVRestValueProperty fields"), RestValuePropertyCount, 0);
			TestTrue(TEXT("serialize_me has FVerseDynamicProperty fields"), DynamicPropertyCount > 0);
			TestTrue(TEXT("serialize_me has FVerseFunctionProperty fields"), FunctionPropertyCount > 0);
		});

		It("round-trips supported VValues through FDynamicallyTypedValue and rejects unsupported ones", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			// VClass (type value) round-trip
			{
				VClass* TestClass = CastChecked<UVerseClass>(verse::some_class::StaticClass())->Class.Get();
				UE::FDynamicallyTypedValue DynVal;
				TestTrue(TEXT("VClass converts"), DynVal.InitializeFromVValue(Context, VValue(*TestClass)));
				VValue RoundTripped = DynVal.ToVValue(Context);
				TestTrue(TEXT("VClass round-trips as VClass"), RoundTripped.DynamicCast<VClass>() == TestClass);
			}

			// int64 round-trip
			{
				UE::FDynamicallyTypedValue DynVal;
				TestTrue(TEXT("int64 converts"), DynVal.InitializeFromVValue(Context, VInt(Context, 42)));
				VValue RoundTripped = DynVal.ToVValue(Context);
				TestTrue(TEXT("int64 round-trips"), RoundTripped.IsInt() && RoundTripped.AsInt().AsInt64() == 42);
			}

			// VHeapInt > int64 is rejected
			{
				VHeapInt& BigInt = VHeapInt::FromInt64(Context, MAX_int64);
				VHeapInt* TooBig = VHeapInt::Add(Context, BigInt, VHeapInt::FromInt64(Context, 1));
				UE::FDynamicallyTypedValue DynVal;
				TestFalse(TEXT("VInt exceeding int64 is rejected"), DynVal.InitializeFromVValue(Context, VValue(*TooBig)));
			}

			// VOption round-trip (nested option with dynamic inner value, plus failure cleanup)
			{
				VOption& InnerOpt = VOption::New(Context, VInt(Context, 99));
				VOption& OuterOpt = VOption::New(Context, VValue(InnerOpt));
				UE::FDynamicallyTypedValue DynVal;
				TestTrue(TEXT("Nested VOption converts"), DynVal.InitializeFromVValue(Context, VValue(OuterOpt)));
				VValue RoundTripped = DynVal.ToVValue(Context);
				VOption* OutOuter = RoundTripped.DynamicCast<VOption>();
				TestNotNull(TEXT("Outer VOption round-trips"), OutOuter);
				if (OutOuter)
				{
					VOption* OutInner = OutOuter->GetValue().DynamicCast<VOption>();
					TestNotNull(TEXT("Inner VOption round-trips"), OutInner);
					if (OutInner)
					{
						TestTrue(TEXT("VOption inner value preserved"), OutInner->GetValue().IsInt() && OutInner->GetValue().AsInt().AsInt64() == 99);
					}
				}

				// Failure inside VOption leaves FDynamicallyTypedValue cleanly null.
				VHeapInt& BigInt = VHeapInt::FromInt64(Context, MAX_int64);
				VHeapInt* TooBig = VHeapInt::Add(Context, BigInt, VHeapInt::FromInt64(Context, 1));
				VOption& BadOpt = VOption::New(Context, VValue(*TooBig));
				TestFalse(TEXT("VOption with unsupported inner value is rejected"), DynVal.InitializeFromVValue(Context, VValue(BadOpt)));
				TestTrue(TEXT("Failed VOption conversion resets to NullType"), &DynVal.GetType() == &UE::FDynamicallyTypedValue::NullType());
			}

			// VArray and VMap round-trip (including failure cleanup)
			{
				VArray& Arr = VArray::New(Context, {VInt(Context, 1), VInt(Context, 2)});
				UE::FDynamicallyTypedValue DynVal;
				TestTrue(TEXT("VArray converts"), DynVal.InitializeFromVValue(Context, VValue(Arr)));
				VValue RoundTripped = DynVal.ToVValue(Context);
				VArrayBase* OutArr = RoundTripped.DynamicCast<VArrayBase>();
				TestNotNull(TEXT("VArray round-trips"), OutArr);
				if (OutArr)
				{
					TestEqual(TEXT("VArray length"), OutArr->Num(), 2u);
				}

				VMapBase& Map = VMapBase::New<VMap>(Context, 2, [&Context](uint32 Index) -> TPair<VValue, VValue> {
					return {VInt(Context, static_cast<int32>(Index + 1)), VInt(Context, static_cast<int32>((Index + 1) * 10))};
				});
				UE::FDynamicallyTypedValue MapDynVal;
				TestTrue(TEXT("VMap converts"), MapDynVal.InitializeFromVValue(Context, VValue(Map)));
				VValue MapRoundTripped = MapDynVal.ToVValue(Context);
				VMapBase* OutMap = MapRoundTripped.DynamicCast<VMapBase>();
				TestNotNull(TEXT("VMap round-trips"), OutMap);
				if (OutMap)
				{
					TestEqual(TEXT("VMap size"), OutMap->Num(), 2u);
				}

				VHeapInt& BigInt = VHeapInt::FromInt64(Context, MAX_int64);
				VHeapInt* TooBig = VHeapInt::Add(Context, BigInt, VHeapInt::FromInt64(Context, 1));
				VMapBase& BadMap = VMapBase::New<VMap>(Context, 2, [&Context, TooBig](uint32 Index) -> TPair<VValue, VValue> {
					return Index == 0 ? TPair<VValue, VValue>{VInt(Context, 1), VInt(Context, 10)} : TPair<VValue, VValue>{VInt(Context, 2), VValue(*TooBig)};
				});
				TestFalse(TEXT("VMap with unsupported value is rejected"), MapDynVal.InitializeFromVValue(Context, VValue(BadMap)));
				TestTrue(TEXT("Failed VMap conversion resets to NullType"), &MapDynVal.GetType() == &UE::FDynamicallyTypedValue::NullType());
			}
		});

		It("rejects closures in FromFunction and writes transactionally", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			// An anonymous VFunction not bound to a class shape or package definition is rejected.
			FEmptyLocationOpEmitter Emitter(Context, 0, 0);
			Emitter.Return(Emitter.AllocateConstant(VInt(7)));
			VFunction& Closure = MakeFunction(Context, Emitter);

			Verse::FLegacyFunction Func(GetTransientPackage(), FName(TEXT("Sentinel")));
			TestFalse(TEXT("anonymous closure is rejected"), FVerseFunctionProperty::FromFunction(Context, VValue(Closure), Func));
			TestEqual(TEXT("failed conversion leaves target unchanged"), Func.GetFunctionName(), FName(TEXT("Sentinel")));

			// Empty VFunction (without procedure) converts to empty FLegacyFunction.
			VFunction& EmptyFunc = VFunction::NewWithoutProcedure(Context);
			TestTrue(TEXT("empty VFunction converts"), FVerseFunctionProperty::FromFunction(Context, VValue(EmptyFunc), Func));
			TestTrue(TEXT("empty VFunction clears function name"), Func.GetFunctionName().IsNone());
		});

		It("keeps UObjects referenced by FVerseDynamicProperty and FVerseFunctionProperty alive across GC", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			TStrongObjectPtr<verse::serialize_me> Holder(NewObject<verse::serialize_me>(GetTransientPackage()));
			UObject* DynamicTarget = NewObject<verse::some_class>(GetTransientPackage());
			UObject* FuncTarget = NewObject<verse::some_class>(GetTransientPackage());
			TWeakObjectPtr<UObject> WeakDynamicTarget(DynamicTarget);
			TWeakObjectPtr<UObject> WeakFuncTarget(FuncTarget);

			UClass* Class = verse::serialize_me::StaticClass();
			FVerseDynamicProperty* DynamicProp = nullptr;
			FVerseFunctionProperty* FuncProp = nullptr;
			for (TFieldIterator<FProperty> It(Class); It; ++It)
			{
				if (!DynamicProp)
				{
					DynamicProp = CastField<FVerseDynamicProperty>(*It);
				}
				if (!FuncProp)
				{
					FuncProp = CastField<FVerseFunctionProperty>(*It);
				}
			}
			TestNotNull(TEXT("found FVerseDynamicProperty"), DynamicProp);
			TestNotNull(TEXT("found FVerseFunctionProperty"), FuncProp);

			if (DynamicProp && FuncProp)
			{
				TestTrue(TEXT("stored UObject in FVerseDynamicProperty"),
					FVRestValueProperty::ConvertFromVValueLegacy(Context, Holder.Get(), DynamicProp, VValue(DynamicTarget)));

				Verse::FLegacyFunction* FuncSlot = FuncProp->ContainerPtrToValuePtr<Verse::FLegacyFunction>(Holder.Get());
				*FuncSlot = Verse::FLegacyFunction(FuncTarget, FName(TEXT("DummyFunc")));

				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

				TestTrue(TEXT("UObject in FVerseDynamicProperty survived GC"), WeakDynamicTarget.IsValid());
				TestTrue(TEXT("UObject in FVerseFunctionProperty survived GC"), WeakFuncTarget.IsValid());
			}
		});

		It("shuts down VNI test helper", [this]() {
			FVNITestHelper::End();
		});
	});
}

#endif // WITH_VERSE_VM && !WITH_VERSE_VM_LAYOUT
