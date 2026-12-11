// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ConvertOnLoadTests.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/Thread.h"
#include "IVerseNativeModule.h"
#include "Serialization/DuplicatedDataReader.h"
#include "Serialization/DuplicatedDataWriter.h"
#include "Serialization/DuplicatedObject.h"
#include "Serialization/LargeMemoryData.h"
#include "UObject/UObjectAnnotation.h"
#include "UObject/VerseClassProperty.h"
#include "VNITestHelper.h"
#include "VerseRuntimeTests.ConvertOnLoad.gen.h"
#include "VerseRuntimeTests.ConvertOnLoad.gen.ipp"
#include "VerseRuntimeTests.ConvertOnLoad.serialize_me.gen.ipp"
#include "VerseRuntimeTests.ConvertOnLoad.some_class.gen.ipp"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/LegacyFunctionProperty.h"
#include "VerseVM/VVMEngineEnvironment.h"
#include "VerseVM/VVMEnumeration.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMIntType.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMType.h"
#include "VerseVM/VVMVerse.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseStruct.h"
#include <atomic>

ULANG_THIRD_PARTY_INCLUDES_START
#include "Misc/AutomationTest.h"
ULANG_THIRD_PARTY_INCLUDES_END

namespace verse
{

namespace ConvertOnLoad
{

TOptional<verse::type> AreClassesEqual(verse::type lhs, verse::type rhs)
{
	TOptional<verse::type> Result;
	if (lhs.IsEqualUnsafeDoNotUse(rhs))
	{
		Result = lhs;
	}
	return Result;
}

} // namespace ConvertOnLoad
} // namespace verse

struct FDuplicateDataHelper
{
	FDuplicateDataHelper(UObject* SourceObject, UObject* DestObject, uint32 PortFlags)
		: Writer(
			DuplicatedObjectAnnotation, // Ref: Object annotation which stores the duplicated object for each source object
			ObjectData.Get(),           // Out: Serialized object data
			SourceObject,               // Source object to copy
			DestObject,                 // Destination object to copy into
			RF_NoFlags,                 // Flags to be copied for duplicated objects
			RF_NoFlags,                 // Flags to always set on duplicated objects
			EInternalObjectFlags::None, // Internal Flags to be copied for duplicated objects
			EInternalObjectFlags::None, // Internal Flags to always set on duplicated objects
			&InstanceGraph,             // Instancing graph
			PortFlags,                  // PortFlags
			true)                       // Assign duplicate external packages
		, Reader(
			  DuplicatedObjectAnnotation,
			  ObjectData.Get(),
			  PortFlags,
			  GetTransientPackage())
	{
		InstanceGraph.EnableSubobjectInstancing(false);
	}

	FPooledLargeMemoryData ObjectData;
	FDuplicatedObjectAnnotation DuplicatedObjectAnnotation;
	FObjectInstancingGraph InstanceGraph;

	FDuplicateDataWriter Writer;
	FDuplicateDataReader Reader;
};

//-------------------------------------------------------------------------------------------------
// FVerseVMConvertOnLoadTestFixture
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
//-------------------------------------------------------------------------------------------------

class FScopedLegacyPropertyGenerationEnvironment final : public Verse::IEngineEnvironment
{
public:
	FScopedLegacyPropertyGenerationEnvironment(
		FVRestValueProperty* InTargetProperty,
		std::atomic<int32>& InNumGenerations,
		FEventRef& InFirstCallerParkedEvent,
		FEventRef& InReleaseFirstCallerEvent,
		FEventRef& InAdditionalGenerationEvent,
		Verse::FRunningContext*& InFirstCallerContext)
		: OriginalEnvironment(Verse::VerseVM::GetEngineEnvironment())
		, TargetProperty(InTargetProperty)
		, NumGenerations(InNumGenerations)
		, FirstCallerParkedEvent(InFirstCallerParkedEvent)
		, ReleaseFirstCallerEvent(InReleaseFirstCallerEvent)
		, AdditionalGenerationEvent(InAdditionalGenerationEvent)
		, FirstCallerContext(InFirstCallerContext)
	{
		check(OriginalEnvironment);
		// SetEngineEnvironment only permits installing into an empty slot.
		Verse::VerseVM::SetEngineEnvironment(nullptr);
		Verse::VerseVM::SetEngineEnvironment(this);
	}

	~FScopedLegacyPropertyGenerationEnvironment()
	{
		Verse::VerseVM::SetEngineEnvironment(nullptr);
		Verse::VerseVM::SetEngineEnvironment(OriginalEnvironment);
	}

	virtual TSharedRef<Verse::IVersePersistence> GetPersistence() override
	{
		return OriginalEnvironment->GetPersistence();
	}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	virtual bool FitsInPlayerMap(Verse::VValue Value) override
	{
		return OriginalEnvironment->FitsInPlayerMap(Value);
	}

	virtual bool IsValidWeakMapKey(Verse::VValue Value) override
	{
		return OriginalEnvironment->IsValidWeakMapKey(Value);
	}

	AUTORTFM_DISABLE virtual UE::Verse::FRuntimeType* GetRuntimeTypeForVValue(Verse::FAllocationContext Context, Verse::VValue Value) override
	{
		return OriginalEnvironment->GetRuntimeTypeForVValue(Context, Value);
	}
#endif

	virtual void ArchiveType(FStructuredArchive::FSlot Slot, UE::Verse::FRuntimeType*& Type) override
	{
		OriginalEnvironment->ArchiveType(Slot, Type);
	}

	virtual UE::Verse::FRuntimeType* ImportRuntimeTypeFromText(const TCHAR*& InputCursor, FOutputDevice* ErrorText) override
	{
		return OriginalEnvironment->ImportRuntimeTypeFromText(InputCursor, ErrorText);
	}

	virtual void ExportRuntimeTypeToText(FString& OutputString, UE::Verse::FRuntimeType& Type) override
	{
		OriginalEnvironment->ExportRuntimeTypeToText(OutputString, Type);
	}

#if WITH_VERSE_BPVM
	virtual void TryBindVniType(UField* Type) override
	{
		OriginalEnvironment->TryBindVniType(Type);
	}
#endif

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	AUTORTFM_DISABLE virtual FProperty* CreateProperty(Verse::FAllocationContext Context, UPackage* Package, UStruct* Struct, FUtf8StringView PropertyName, FUtf8StringView CRCPropertyName, Verse::VValue Type, bool bIsNative, bool bIsInstanced) override
	{
		return OriginalEnvironment->CreateProperty(Context, Package, Struct, PropertyName, CRCPropertyName, Type, bIsNative, bIsInstanced);
	}

	AUTORTFM_DISABLE virtual FProperty* CreateLegacyProperty(Verse::FAllocationContext Context, FVRestValueProperty* Property) override
	{
		FProperty* Result = OriginalEnvironment->CreateLegacyProperty(Context, Property);
		if (Property != TargetProperty)
		{
			return Result;
		}

		if (NumGenerations.fetch_add(1) != 0)
		{
			AdditionalGenerationEvent->Trigger();
			return Result;
		}

		FirstCallerParkedEvent->Trigger();
		FirstCallerContext->RelinquishAccess([this](Verse::FIOContext) {
			ReleaseFirstCallerEvent->Wait();
		});
		return Result;
	}

	AUTORTFM_DISABLE virtual bool ValidateProperty(Verse::FAllocationContext Context, const FName& Name, Verse::VType* Type, const FProperty* ExistingProperty, bool bIsNative, bool bIsInstanced) override
	{
		return OriginalEnvironment->ValidateProperty(Context, Name, Type, ExistingProperty, bIsNative, bIsInstanced);
	}

	virtual void TryBindVniType(Verse::VPackage* Scope, UStruct* Struct) override
	{
		OriginalEnvironment->TryBindVniType(Scope, Struct);
	}

	virtual void TryBindVniModule(Verse::VPackage* Scope, const FTopLevelAssetPath& Path) override
	{
		OriginalEnvironment->TryBindVniModule(Scope, Path);
	}

	virtual UPackage* CreateUPackage(Verse::FAllocationContext Context, const TCHAR* PackageName) override
	{
		return OriginalEnvironment->CreateUPackage(Context, PackageName);
	}
#endif

private:
	Verse::IEngineEnvironment* OriginalEnvironment;
	FVRestValueProperty* TargetProperty;
	std::atomic<int32>& NumGenerations;
	FEventRef& FirstCallerParkedEvent;
	FEventRef& ReleaseFirstCallerEvent;
	FEventRef& AdditionalGenerationEvent;
	Verse::FRunningContext*& FirstCallerContext;
};

BEGIN_DEFINE_SPEC(FVerseVMConvertOnLoadTestFixture,
	"VerseVMVNI",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMConvertOnLoadTestFixture)

void FVerseVMConvertOnLoadTestFixture::Define()
{
#if WITH_VERSE_VM_LAYOUT
	using namespace Verse;

	Describe("When testing convert-on-load functionality", [this]() {
		It("the code should compile without errors", [this]() {
			FVNITestHelper::Begin();
		});

		It("A BPVM-serialized object should serialize, deserialize, convert-on-load and contain valid values", [this]() {
			FRunningContext Context = FRunningContextPromise{};

			UClass* VerseVMClass = verse::serialize_me::StaticClass();

			// 1) Construct a BPVM-style class
			// Use the VerseVM class as a template
			UClass* BPVMClass = NewObject<UClass>(GetTransientPackage(), TEXT("serialize_me_bpvm"), RF_Public | RF_Transient);
			BPVMClass->SetSuperStruct(UObject::StaticClass());
			BPVMClass->ClassWithin = UObject::StaticClass();
			FField** PrevBPVMProperty = &BPVMClass->ChildProperties;
			for (TFieldIterator<FProperty> VerseVMProperty(VerseVMClass); VerseVMProperty; ++VerseVMProperty)
			{
				FDuplicateDataHelper Helper(VerseVMClass, nullptr, EPropertyPortFlags::PPF_None);

				// Make a copy of each associated native property and attach to the new class
				// All properties MUST be FVRestValuePropertys
				FVRestValueProperty* RestValueProperty = CastFieldChecked<FVRestValueProperty>(*VerseVMProperty);
				FProperty* LegacyProperty = RestValueProperty->GetOrCreateLegacyProperty(Context);
				check(LegacyProperty);
				SerializeSingleField(Helper.Writer, LegacyProperty, VerseVMClass);
				FField* DuplicatedProperty;
				SerializeSingleField(Helper.Reader, DuplicatedProperty, BPVMClass);

				*PrevBPVMProperty = DuplicatedProperty;
				PrevBPVMProperty = &DuplicatedProperty->Next;
			}
			*PrevBPVMProperty = nullptr;
			BPVMClass->StaticLink(true);
			BPVMClass->Bind();
			BPVMClass->GetDefaultObject(); // Create (blank) CDO

			// 2) Create and populate the BPVM-style object
			UObject* BPVMObject = NewObject<UObject>(GetTransientPackage(), BPVMClass, NAME_None);
			// MyFalseLogic
			FBoolProperty* MyFalseLogicProperty = CastFieldChecked<FBoolProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0x6EBBA008_MyFalseLogic")));
			MyFalseLogicProperty->SetPropertyValue_InContainer(BPVMObject, false);
			// MyTrueLogic
			FBoolProperty* MyTrueLogicProperty = CastFieldChecked<FBoolProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0xCF3FDC6B_MyTrueLogic")));
			MyTrueLogicProperty->SetPropertyValue_InContainer(BPVMObject, true);
			// MyInt
			FInt64Property* MyIntProperty = CastFieldChecked<FInt64Property>(BPVMClass->FindPropertyByName(TEXT("__verse_0xD2889702_MyInt")));
			MyIntProperty->SetPropertyValue_InContainer(BPVMObject, 42);
			// MyFloat
			FDoubleProperty* MyFloatProperty = CastFieldChecked<FDoubleProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0x58F4E99E_MyFloat")));
			MyFloatProperty->SetPropertyValue_InContainer(BPVMObject, 4711.0);
			// MyRational
			FStructProperty* MyRationalProperty = CastFieldChecked<FStructProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0x94AA8BAF_MyRational")));
			FInt64Property* MyRationalNumeratorProperty = CastFieldChecked<FInt64Property>(MyRationalProperty->Struct->FindPropertyByName(TEXT("Numerator")));
			FInt64Property* MyRationalDenominatorProperty = CastFieldChecked<FInt64Property>(MyRationalProperty->Struct->FindPropertyByName(TEXT("Denominator")));
			void* MyRationalData = MyRationalProperty->ContainerPtrToValuePtr<void>(BPVMObject);
			MyRationalNumeratorProperty->SetPropertyValue_InContainer(MyRationalData, 66);
			MyRationalDenominatorProperty->SetPropertyValue_InContainer(MyRationalData, 99);
			// MyChar8
			FByteProperty* MyChar8Property = CastFieldChecked<FByteProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0x936A95AB_MyChar8")));
			MyChar8Property->SetPropertyValue_InContainer(BPVMObject, 'V');
			// MyChar32
			FIntProperty* MyChar32Property = CastFieldChecked<FIntProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0xE3F78B81_MyChar32")));
			MyChar32Property->SetPropertyValue_InContainer(BPVMObject, U'😀');
			// MyType
			FObjectProperty* MyTypeProperty = CastFieldChecked<FObjectProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0xB8E86E8D_MyType")));
			MyTypeProperty->SetPropertyValue_InContainer(BPVMObject, VerseVMClass);
			// MyObject
			FObjectProperty* MyObjectProperty = CastFieldChecked<FObjectProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0xD52E97A4_MyObject")));
			verse::some_class* SomeObject = NewObject<verse::some_class>(GetTransientPackage(), NAME_None);
			SomeObject->SomeInt.Init(1234567890, SomeObject);
			MyObjectProperty->SetPropertyValue_InContainer(BPVMObject, SomeObject);
			// MyTuple
			FStructProperty* MyTupleProperty = CastFieldChecked<FStructProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0x174E9182_MyTuple")));
			FInt64Property* Elem0Property = CastFieldChecked<FInt64Property>(MyTupleProperty->Struct->FindPropertyByName(TEXT("__verse_0x18E3F084_Elem0")));
			FDoubleProperty* Elem1Property = CastFieldChecked<FDoubleProperty>(MyTupleProperty->Struct->FindPropertyByName(TEXT("__verse_0x7D844C3C_Elem1")));
			FStructProperty* Elem2Property = CastFieldChecked<FStructProperty>(MyTupleProperty->Struct->FindPropertyByName(TEXT("__verse_0x932BF92E_Elem2")));
			FInt64Property* Elem2NumeratorProperty = CastFieldChecked<FInt64Property>(Elem2Property->Struct->FindPropertyByName(TEXT("Numerator")));
			FInt64Property* Elem2DenominatorProperty = CastFieldChecked<FInt64Property>(Elem2Property->Struct->FindPropertyByName(TEXT("Denominator")));
			void* MyTupleData = MyTupleProperty->ContainerPtrToValuePtr<void>(BPVMObject);
			void* Elem2Data = Elem2Property->ContainerPtrToValuePtr<void>(MyTupleData);
			Elem0Property->SetPropertyValue_InContainer(MyTupleData, 42);
			Elem1Property->SetPropertyValue_InContainer(MyTupleData, 0.25);
			Elem2NumeratorProperty->SetPropertyValue_InContainer(Elem2Data, 1);
			Elem2DenominatorProperty->SetPropertyValue_InContainer(Elem2Data, 7);
			// MyEnum
			FEnumProperty* MyEnumProperty = CastFieldChecked<FEnumProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0x4F65F530_MyEnum")));
			UVerseEnum* VerseEnum = CastChecked<UVerseEnum>(MyEnumProperty->GetEnum());
			Verse::VEnumerator* DeweyEnumerator = VerseEnum->Enumeration->GetEnumerator(Verse::VUniqueString::New(Context, "Dewey"));
			check(DeweyEnumerator);
			FByteProperty* MyEnumUnderlyingProperty = CastFieldChecked<FByteProperty>(MyEnumProperty->GetUnderlyingProperty());
			MyEnumUnderlyingProperty->SetPropertyValue_InContainer(MyEnumProperty->ContainerPtrToValuePtr<void>(BPVMObject), (uint8)DeweyEnumerator->GetIntValue());
			// MyArray
			FArrayProperty* MyArrayProperty = CastFieldChecked<FArrayProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0x31AED5D9_MyArray")));
			FArrayProperty* MyArrayInnerProperty = CastFieldChecked<FArrayProperty>(MyArrayProperty->Inner);
			FInt64Property* MyArrayInnerInnerProperty = CastFieldChecked<FInt64Property>(MyArrayInnerProperty->Inner);
			FScriptArrayHelper MyArray(MyArrayProperty, MyArrayProperty->GetPropertyValuePtr_InContainer(BPVMObject));
			MyArray.AddValues(3);
			for (int32 OuterIndex = 0; OuterIndex < MyArray.Num(); ++OuterIndex)
			{
				FScriptArrayHelper MyInnerArray(MyArrayInnerProperty, MyArrayInnerProperty->GetPropertyValuePtr_InContainer(MyArray.GetElementPtr(OuterIndex)));
				MyInnerArray.AddValues(3);
				for (int32 InnerIndex = 0; InnerIndex < MyInnerArray.Num(); ++InnerIndex)
				{
					const int64 ElemValue = OuterIndex * 3 + InnerIndex + 1;
					MyArrayInnerInnerProperty->SetPropertyValue_InContainer(MyInnerArray.GetElementPtr(InnerIndex), ElemValue);
				}
			}
			// MyString
			FVerseStringProperty* MyStringProperty = CastFieldChecked<FVerseStringProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0x09C4854D_MyString")));
			MyStringProperty->SetPropertyValue_InContainer(BPVMObject, "supercalifragilisticexpialidocious");
			// MyMap
			FMapProperty* MyMapProperty = CastFieldChecked<FMapProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0x5636D357_MyMap")));
			FScriptMapHelper MyMap(MyMapProperty, MyMapProperty->ContainerPtrToValuePtr<void>(BPVMObject));
			int64 Key, Value;
			MyMap.AddPair(&(Key = 1), &(Value = 1));
			MyMap.AddPair(&(Key = 2), &(Value = 4));
			MyMap.AddPair(&(Key = 3), &(Value = 9));
			MyMap.AddPair(&(Key = 4), &(Value = 16));
			// MyVar
			FInt64Property* MyVarProperty = CastFieldChecked<FInt64Property>(BPVMClass->FindPropertyByName(TEXT("__verse_0x2FB75080_MyVar")));
			MyVarProperty->SetPropertyValue_InContainer(BPVMObject, 19);
			// MySetOption
			FOptionalProperty* MySetOptionProperty = CastFieldChecked<FOptionalProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0xAE42312E_MySetOption")));
			FInt64Property* MySetOptionValueProperty = CastFieldChecked<FInt64Property>(MySetOptionProperty->GetValueProperty());
			void* ValueData = MySetOptionProperty->MarkSetAndGetInitializedValuePointerToReplace(MySetOptionProperty->ContainerPtrToValuePtr<void>(BPVMObject));
			MySetOptionValueProperty->SetPropertyValue_InContainer(ValueData, 6502);
			// MyUnsetOption
			FOptionalProperty* MyUnsetOptionProperty = CastFieldChecked<FOptionalProperty>(BPVMClass->FindPropertyByName(TEXT("__verse_0xD4041FA6_MyUnsetOption")));
			MyUnsetOptionProperty->MarkUnset(MyUnsetOptionProperty->ContainerPtrToValuePtr<void>(BPVMObject));

			// MyScaleFunction, MyCombineFunction, MyConstantFunction
			// BPVM named a function as the object it is bound to plus the mangled name of a UFunction on
			// that object's class; for a module-scoped function that object is the module itself. These
			// name the opposite function of each field's own default, so the checks in IsValid can only
			// pass on a value that was actually converted.
			FString ModulePackagePath = FString(Verse::Names::GetUPackagePathForVni<TCHAR>(TEXT("Engine"), TEXT("VerseRuntimeTests")));
			UPackage* ModulePackage = FindObjectChecked<UPackage>(nullptr, *ModulePackagePath);
			UObject* ConvertOnLoadModule = FindObjectChecked<UClass>(ModulePackage, TEXT("ConvertOnLoad"))->GetDefaultObject();

			auto SetLegacyFunction = [BPVMObject, BPVMClass, ConvertOnLoadModule](const TCHAR* PropertyName, FUtf8StringView DecoratedFunctionName) {
				// The BPVM class's properties carry mangled names, so mangle the Verse name to match.
				FVerseFunctionProperty* Property = CastFieldChecked<FVerseFunctionProperty>(
					BPVMClass->FindPropertyByName(Verse::Names::VersePropToUEFName(PropertyName)));

				const FUtf8StringView ScopePath = UTF8TEXTVIEW("/Verse.org/Tests/VerseRuntimeTests/ConvertOnLoad");
				Property->SetPropertyValue_InContainer(BPVMObject,
					Verse::FLegacyFunction(
						ConvertOnLoadModule,
						Verse::Names::VerseFuncToUEFName(FString(Verse::Names::GetDecoratedName(ScopePath, DecoratedFunctionName)))));
			};

			SetLegacyFunction(TEXT("MyScaleFunction"), UTF8TEXTVIEW("Negate(:int)"));
			SetLegacyFunction(TEXT("MyCombineFunction"), UTF8TEXTVIEW("Difference(:int,:?int)"));
			// No parentheses: a decorated name only carries a parameter list when there are parameters.
			SetLegacyFunction(TEXT("MyConstantFunction"), UTF8TEXTVIEW("One"));

			auto SetDynamicProperty = [BPVMObject, BPVMClass](const TCHAR* PropertyName, UE::FDynamicallyTypedValueType& Type, const auto& InValue) {
				FVerseDynamicProperty* Property = CastFieldChecked<FVerseDynamicProperty>(BPVMClass->FindPropertyByName(PropertyName));
				UE::FDynamicallyTypedValue DynamicallyTypedValue;
				DynamicallyTypedValue.InitializeAsType(Type);
				Type.InitializeValueFromCopy(DynamicallyTypedValue.GetDataPointer(), &InValue);
				Property->SetPropertyValue_InContainer(BPVMObject, DynamicallyTypedValue);
			};

			SetDynamicProperty(TEXT("__verse_0xD0BFF24B_MyDynamicFalseLogic"), UE::Verse::FRuntimeTypeLogic::Get(), false);
			SetDynamicProperty(TEXT("__verse_0xBE827A4C_MyDynamicTrueLogic"), UE::Verse::FRuntimeTypeLogic::Get(), true);
			SetDynamicProperty(TEXT("__verse_0x976D1A4E_MyDynamicInt"), UE::Verse::FRuntimeTypeInt64::Get(), int64(42));
			SetDynamicProperty(TEXT("__verse_0x2F032191_MyDynamicFloat"), UE::Verse::FRuntimeTypeFloat::Get(), double(4711.0));
			SetDynamicProperty(TEXT("__verse_0x843170EB_MyDynamicRational"), UE::Verse::FRuntimeTypeRational::Get(), FVerseRational{66, 99});
			SetDynamicProperty(TEXT("__verse_0xE49D5DA4_MyDynamicChar8"), UE::Verse::FRuntimeTypeChar8::Get(), verse::char8('V'));
			SetDynamicProperty(TEXT("__verse_0x444A7454_MyDynamicChar32"), UE::Verse::FRuntimeTypeChar32::Get(), verse::char32(U'😀'));
			SetDynamicProperty(TEXT("__verse_0x60B9598D_MyDynamicTuple"),
				UE::Verse::FRuntimeTypeTuple::Get({
					&UE::Verse::FRuntimeTypeInt64::Get(), &UE::Verse::FRuntimeTypeFloat::Get(), &UE::Verse::FRuntimeTypeRational::Get()
            }),
				TTuple<int64, double, FVerseRational>{42, 0.25, FVerseRational{1, 7}});
			SetDynamicProperty(TEXT("__verse_0xB63451C2_MyDynamicEnum"), UE::Verse::FRuntimeTypeEnum::Get(VerseEnum), UE::Verse::EVerseAnyEnum(DeweyEnumerator->GetIntValue()));
			SetDynamicProperty(TEXT("__verse_0x46591DD6_MyDynamicArray"),
				UE::Verse::FRuntimeTypeArray::Get(UE::Verse::FRuntimeTypeArray::Get(UE::Verse::FRuntimeTypeInt64::Get())),
				TArray<TArray<int64>>{
					TArray<int64>{1, 2, 3},
					TArray<int64>{4, 5, 6},
					TArray<int64>{7, 8, 9}
            });
			SetDynamicProperty(TEXT("__verse_0xAE797A98_MyDynamicString"), UE::Verse::FRuntimeTypeString::Get(), verse::string("supercalifragilisticexpialidocious"));
			SetDynamicProperty(TEXT("__verse_0x13D35E1B_MyDynamicMap"),
				UE::Verse::FRuntimeTypeMap::Get(UE::Verse::FRuntimeTypeInt64::Get(), UE::Verse::FRuntimeTypeInt64::Get()),
				TMap<int64, int64>{
					{1,  1},
					{2,  4},
					{3,  9},
					{4, 16}
            });
			SetDynamicProperty(TEXT("__verse_0x6A52DDCC_MyDynamicVar"), UE::Verse::FRuntimeTypeInt64::Get(), int64(19));
			SetDynamicProperty(TEXT("__verse_0xDFFF9709_MyDynamicSetOption"), UE::Verse::FRuntimeTypeOption::Get(UE::Verse::FRuntimeTypeInt64::Get()), TOptional<int64>(6502));
			SetDynamicProperty(TEXT("__verse_0x5DBAE33B_MyDynamicUnsetOption"), UE::Verse::FRuntimeTypeOption::Get(UE::Verse::FRuntimeTypeInt64::Get()), TOptional<int64>());

			// 3) Serialize/deserialize the object
			verse::serialize_me* DeserializedObject = NewObject<verse::serialize_me>(GetTransientPackage(), TEXT("deserialized_versevm"));
			FDuplicateDataHelper Helper(BPVMObject, DeserializedObject, EPropertyPortFlags::PPF_DuplicateForPIE); // PPF_DuplicateForPIE enables property type conversion
			BPVMObject->Serialize(Helper.Writer);
			DeserializedObject->Serialize(Helper.Reader); // The conversion will occur in FVRestValueProperty::ConvertFromType()

			// 4) Validate the object
			TIfNoRuntimeError<TOptional<EVerseTrue>> Result = FDecidesContext::Transact(
				[&](FDecidesContext DecidesContext) -> TOptional<TOptional<EVerseTrue>> {
					return verse::ConvertOnLoad::IsValid(verse::FExecutionContext::GetActiveContext(), DecidesContext, DeserializedObject);
				});
			check(Result.IsSet() && Result->IsSet());

			// 5) Clean up
			DeserializedObject->ClearFlags(RF_NeedPostLoad | RF_NeedPostLoadSubobjects); // Gets set by duplication
		});

		It("Legacy numeric properties should not add constraints to their owning Verse class", [this]() {
			FRunningContext Context = FRunningContextPromise{};
			UVerseClass* VerseVMClass = CastChecked<UVerseClass>(verse::serialize_me::StaticClass());
			VIntType& ConstrainedIntType = VIntType::New(Context, VInt(Context, 0), VInt(Context, 10));

			FVRestValueProperty* ConstrainedIntProperty = new FVRestValueProperty(VerseVMClass, TEXT("ConstrainedInt_Metadata"));
			ConstrainedIntProperty->Type.Set(Context, ConstrainedIntType);
			FProperty* LegacyIntProperty = ConstrainedIntProperty->GetOrCreateLegacyProperty(Context);
			if (TestNotNull(TEXT("Constrained int legacy property"), LegacyIntProperty))
			{
				TestNull(TEXT("Constrained int owner metadata"), VerseVMClass->PropertyMetadata.Find(LegacyIntProperty));
			}
			delete ConstrainedIntProperty;

			VArrayType& ConstrainedIntArrayType = VArrayType::New(Context, ConstrainedIntType);
			FVRestValueProperty* ConstrainedIntArrayProperty = new FVRestValueProperty(VerseVMClass, TEXT("ConstrainedIntArray_Metadata"));
			ConstrainedIntArrayProperty->Type.Set(Context, ConstrainedIntArrayType);
			FArrayProperty* LegacyArrayProperty = CastField<FArrayProperty>(ConstrainedIntArrayProperty->GetOrCreateLegacyProperty(Context));
			if (TestNotNull(TEXT("Constrained int array legacy property"), LegacyArrayProperty))
			{
				TestNull(TEXT("Nested constrained int owner metadata"), VerseVMClass->PropertyMetadata.Find(LegacyArrayProperty->Inner));
			}
			delete ConstrainedIntArrayProperty;

			const FVRestValueProperty* TupleProperty = nullptr;
			for (TFieldIterator<FVRestValueProperty> It(VerseVMClass, EFieldIterationFlags::None); It; ++It)
			{
				if (It->GetName().EndsWith(TEXT("_MyTuple")))
				{
					TupleProperty = *It;
					break;
				}
			}
			if (TestNotNull(TEXT("MyTuple property"), TupleProperty))
			{
				FStructProperty* LegacyTupleProperty = CastField<FStructProperty>(const_cast<FVRestValueProperty*>(TupleProperty)->GetOrCreateLegacyProperty(Context));
				if (TestNotNull(TEXT("MyTuple legacy property"), LegacyTupleProperty))
				{
					UVerseStruct* TupleStruct = CastChecked<UVerseStruct>(LegacyTupleProperty->Struct);
					TFieldIterator<FDoubleProperty> TupleFloatPropertyIt(TupleStruct, EFieldIterationFlags::None);
					FDoubleProperty* TupleFloatProperty = TupleFloatPropertyIt ? *TupleFloatPropertyIt : nullptr;
					if (TestNotNull(TEXT("MyTuple float property"), TupleFloatProperty))
					{
						TestNotNull(TEXT("Separately reflected tuple constraint metadata"), TupleStruct->PropertyMetadata.Find(TupleFloatProperty));
					}
				}
			}
		});

		It("GetOrCreateLegacyProperty should block a concurrent caller until the legacy property is linked and published", [this]() {
			if (!FPlatformProcess::SupportsMultithreading())
			{
				AddWarning(TEXT("Skipped: multithreading is not supported."));
				return;
			}

			FRunningContext Context = FRunningContextPromise{};

			// A tuple maps to an FStructProperty, whose element size is only known once it is linked.
			UClass* VerseVMClass = verse::serialize_me::StaticClass();
			const FVRestValueProperty* SourceProperty = nullptr;
			for (TFieldIterator<FVRestValueProperty> It(VerseVMClass, EFieldIterationFlags::None); It; ++It)
			{
				if (It->GetName().EndsWith(TEXT("_MyTuple")))
				{
					SourceProperty = *It;
					break;
				}
			}
			if (!TestNotNull(TEXT("MyTuple property"), SourceProperty))
			{
				return;
			}

			// A never-converted copy, so both callers take the lazy creation path.
			FVRestValueProperty* FreshProperty = new FVRestValueProperty(VerseVMClass, TEXT("MyTuple_ConcurrentCreation"));
			FreshProperty->SetPropertyFlags(SourceProperty->GetPropertyFlags());
			FreshProperty->Type.Set(Context, SourceProperty->Type.Get());
			FreshProperty->bNativeRepresentation = SourceProperty->bNativeRepresentation;

			std::atomic<int32> NumGenerations = 0;
			FEventRef FirstCallerParkedEvent;
			FEventRef ReleaseFirstCallerEvent;
			FEventRef SecondCallerStartedEvent;
			FEventRef AdditionalGenerationEvent;
			FRunningContext* FirstCallerContext = nullptr;
			FProperty* FirstResult = nullptr;
			FProperty* SecondResult = nullptr;
			int32 SecondResultElementSize = -1;

			// The first target generation is parked immediately before the factory returns it.
			FScopedLegacyPropertyGenerationEnvironment ScopedEnvironment(
				FreshProperty,
				NumGenerations,
				FirstCallerParkedEvent,
				ReleaseFirstCallerEvent,
				AdditionalGenerationEvent,
				FirstCallerContext);

			auto RunFirstCaller = [&]() {
				FRunningContext::Create([&](FRunningContext WorkerContext) {
					FirstCallerContext = &WorkerContext;
					FirstResult = FreshProperty->GetOrCreateLegacyProperty(WorkerContext);
				});
			};

			auto RunSecondCaller = [&]() {
				FRunningContext::Create([&](FRunningContext WorkerContext) {
					SecondCallerStartedEvent->Trigger();
					SecondResult = FreshProperty->GetOrCreateLegacyProperty(WorkerContext);
					SecondResultElementSize = SecondResult ? SecondResult->GetElementSize() : -1;
				});
			};

			bool bFirstCallerParked = false;
			bool bSecondCallerStarted = false;
			auto RunCallers = [&]() {
				FThread FirstThread(TEXT("LegacyPropertyFirstCaller"), RunFirstCaller);
				bFirstCallerParked = FirstCallerParkedEvent->Wait(30'000);

				TOptional<FThread> SecondThread;
				if (bFirstCallerParked)
				{
					SecondThread.Emplace(TEXT("LegacyPropertySecondCaller"), RunSecondCaller);
					bSecondCallerStarted = SecondCallerStartedEvent->Wait(30'000);

					// No API exposes the mutex waiter state, so give an unlocked second caller a bounded window to enter the factory.
					AdditionalGenerationEvent->Wait(250);
				}

				ReleaseFirstCallerEvent->Trigger();
				FirstThread.Join();
				if (SecondThread)
				{
					SecondThread->Join();
				}
			};

			// This thread must not hold heap access while it waits for the worker threads.
			if (Context.UsesManualStackScanning())
			{
				FIOContext IOContext = Context.RelinquishAccessForManualStackScanning();
				RunCallers();
				IOContext.AcquireAccessForManualStackScanning();
			}
			else
			{
				Context.RelinquishAccess([&RunCallers](FIOContext) { RunCallers(); });
			}

			TestTrue(TEXT("First caller was parked mid-creation"), bFirstCallerParked);
			TestTrue(TEXT("Second caller started"), bSecondCallerStarted);
			TestEqual(TEXT("Legacy property generations"), NumGenerations.load(), 1);
			TestTrue(TEXT("Both callers got the published legacy property"), FirstResult && FirstResult == SecondResult && FirstResult == FreshProperty->LegacyProperty);
			if (FirstResult)
			{
				TestTrue(TEXT("Legacy property is linked"), FirstResult->GetElementSize() > 0);
				TestEqual(TEXT("Second caller observed the linked element size"), SecondResultElementSize, FirstResult->GetElementSize());
			}

			delete FreshProperty;
		});

		It("VNI test helper should shut down without issue", [this]() {
			FVNITestHelper::End();
		});
	});
#endif
}
#endif
