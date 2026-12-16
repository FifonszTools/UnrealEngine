// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"

#include "Algo/Find.h"

#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "MaterialDomain.h"
#include "Materials/MaterialInstanceConstantBuildData.h"
#include "Math/Color.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditTextureSelectionMappings.h"

namespace UE::CharacterMaterialTextureSelectionTests::Private
{
	static TStrongObjectPtr<UEnum> MakeTestEnum(FName InName, UEnum::ECppForm InCppForm, UEnum::EUnderlyingType InUnderlyingType)
	{
		TStrongObjectPtr<UEnum> Enum(NewObject<UEnum>(GetTransientPackage(), InName));
		Enum->SetFlags(RF_Transient);

		TArray<TPair<FName, int64>> Values;
		Values.Emplace(FName(*FString::Printf(TEXT("%s::Zero"), *InName.ToString())), 0);
		Values.Emplace(FName(*FString::Printf(TEXT("%s::Maximum"), *InName.ToString())), 255);
		Enum->SetEnums(Values, InCppForm, InUnderlyingType, EEnumFlags::None, UEnum::EAddMaxKeyIfMissing::No);
		return Enum;
	}

	static TStrongObjectPtr<UTexture2D> MakeTestTexture()
	{
		TStrongObjectPtr<UTexture2D> Texture(NewObject<UTexture2D>(GetTransientPackage()));
		Texture->SetFlags(RF_Transient);
		return Texture;
	}

	static TStrongObjectPtr<UMaterialInstanceConstant> MakeTestParentMaterial()
	{
		TStrongObjectPtr<UMaterialInstanceConstant> Material(NewObject<UMaterialInstanceConstant>(GetTransientPackage()));
		Material->SetFlags(RF_Transient);
		Material->GetPartial<FMaterialInstanceConstantBuildData>().SetParentEditorOnly(UMaterial::GetDefaultMaterial(MD_Surface), false);
		Material->PostEditChange();
		return Material;
	}

	static void SetParentTexture(UMaterialInstanceConstant* InMaterial, FName InParameterName, UTexture* InTexture)
	{
		InMaterial->GetPartial<FMaterialInstanceConstantBuildData>().SetTextureParameterValueEditorOnly(FMaterialParameterInfo(InParameterName), InTexture);
	}

	static TStrongObjectPtr<UMaterialInstanceDynamic> MakeTestMaterial(UMaterialInterface* InParent = nullptr)
	{
		TStrongObjectPtr<UMaterialInstanceDynamic> Material(UMaterialInstanceDynamic::Create(
			InParent ? InParent : UMaterial::GetDefaultMaterial(MD_Surface), GetTransientPackage()));
		Material->SetFlags(RF_Transient);
		return Material;
	}

	static FCharacterMaterialMeshSlot MakeTestSlot(FName InMeshName, FName InSlotName)
	{
		FCharacterMaterialMeshSlot Slot;
		Slot.MeshName = InMeshName;
		Slot.MaterialSlotName = InSlotName;
		return Slot;
	}

	static FCharacterMaterialEditTarget MakeTestTarget(const FCharacterMaterialMeshSlot& InSlot, UMaterialInstanceDynamic* InMaterial)
	{
		FCharacterMaterialEditTarget Target;
		Target.Slot = InSlot;
		Target.Material = InMaterial;
		return Target;
	}

	static void AddTextureSelectionMapping(FCharacterMaterialEditTextureSelectionMapping& OutMapping,
		FName InPropertyName, TConstArrayView<FName> InParameterNames, TConstArrayView<FCharacterMaterialMeshSlot> InSlots)
	{
		OutMapping.PropertyName = InPropertyName;
		OutMapping.MaterialParameterNames.Append(InParameterNames.GetData(), InParameterNames.Num());
		OutMapping.TargetMaterialSlots.Append(InSlots.GetData(), InSlots.Num());
	}

	static TSoftObjectPtr<UTexture> MakeTestSoftTexture(const TCHAR* InPath)
	{
		return TSoftObjectPtr<UTexture>(FSoftObjectPath(InPath));
	}

	static bool SetNestedTextureSelectionState(FInstancedPropertyBag& InBag, FName InGroupName, FName InStateName,
		const FCharacterMaterialEditTextureSelectionState& InState)
	{
		const UPropertyBag* BagStruct = InBag.GetPropertyBagStruct();
		const FStructProperty* GroupProperty = BagStruct ? FindFProperty<FStructProperty>(BagStruct, InGroupName) : nullptr;
		const FStructProperty* StateProperty = GroupProperty ? FindFProperty<FStructProperty>(GroupProperty->Struct, InStateName) : nullptr;
		if (!GroupProperty || !StateProperty)
		{
			return false;
		}

		void* GroupValue = GroupProperty->ContainerPtrToValuePtr<void>(InBag.GetMutableValue().GetMemory());
		void* StateValue = StateProperty->ContainerPtrToValuePtr<void>(GroupValue);
		StateProperty->CopyCompleteValue(StateValue, &InState);
		return true;
	}

	static const FCharacterMaterialEditTextureSelectionState* FindNestedTextureSelectionState(
		const FInstancedPropertyBag& InBag, FName InGroupName, FName InStateName)
	{
		const UPropertyBag* BagStruct = InBag.GetPropertyBagStruct();
		const FStructProperty* GroupProperty = BagStruct ? FindFProperty<FStructProperty>(BagStruct, InGroupName) : nullptr;
		const FStructProperty* StateProperty = GroupProperty ? FindFProperty<FStructProperty>(GroupProperty->Struct, InStateName) : nullptr;
		if (!GroupProperty || !StateProperty)
		{
			return nullptr;
		}

		const void* GroupValue = GroupProperty->ContainerPtrToValuePtr<void>(InBag.GetValue().GetMemory());
		const void* StateValue = StateProperty->ContainerPtrToValuePtr<void>(GroupValue);
		return StateProperty->Struct == FCharacterMaterialEditTextureSelectionState::StaticStruct()
			? static_cast<const FCharacterMaterialEditTextureSelectionState*>(StateValue)
			: nullptr;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionValueTypesTest,
	"CharacterEditTools.MaterialTextureSelection.ValueTypes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionValueTypesTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName TypedStateName(TEXT("TypedSelection"));
	const FName Int32Name(TEXT("IntegerSelection"));
	const FName ByteName(TEXT("RawByteSelection"));
	const FName ByteEnumName(TEXT("ByteEnumSelection"));
	const FName FloatName(TEXT("FloatSelection"));
	const FName Int64Name(TEXT("WideIntegerSelection"));
	const FName WideEnumName(TEXT("WideEnumSelection"));

	const TStrongObjectPtr<UEnum> ByteEnum = MakeTestEnum(ByteEnumName, UEnum::ECppForm::Regular, UEnum::EUnderlyingType::uint8);
	const TStrongObjectPtr<UEnum> WideEnum = MakeTestEnum(WideEnumName, UEnum::ECppForm::EnumClass, UEnum::EUnderlyingType::int32);
	FCharacterMaterialEditTextureSelectionState TypedState;
	TypedState.Selection = -17;

	FInstancedPropertyBag State;
	TestTrue(TEXT("Add typed texture-selection state"), State.AddProperty(TypedStateName, EPropertyBagPropertyType::Struct,
		FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add plain int32 field"), State.AddProperty(Int32Name, EPropertyBagPropertyType::Int32) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add raw byte field"), State.AddProperty(ByteName, EPropertyBagPropertyType::Byte) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add byte-backed enum field"), State.AddProperty(ByteEnumName, EPropertyBagPropertyType::Enum, ByteEnum.Get()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add float field"), State.AddProperty(FloatName, EPropertyBagPropertyType::Float) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add int64 field"), State.AddProperty(Int64Name, EPropertyBagPropertyType::Int64) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add int32-backed enum field"), State.AddProperty(WideEnumName, EPropertyBagPropertyType::Enum, WideEnum.Get()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Set typed texture-selection state"), State.SetValueStruct(TypedStateName, TypedState) == EPropertyBagResult::Success);

	const FCharacterMaterialEditApplyContext Context{ State.GetValue(), TConstArrayView<FCharacterMaterialEditTarget>() };
	const FCharacterMaterialEditTextureSelectionState* ReadState = nullptr;
	TestTrue(TEXT("Read typed texture-selection state"), Context.TryReadTextureSelectionState(TypedStateName, ReadState));
	TestNotNull(TEXT("Typed state output is populated"), ReadState);
	if (ReadState)
	{
		TestEqual(TEXT("Read the typed Selection field"), ReadState->Selection, -17);
	}

	for (const FName InvalidPropertyName : { Int32Name, ByteName, ByteEnumName, FloatName, Int64Name, WideEnumName })
	{
		ReadState = &TypedState;
		TestFalse(FString::Printf(TEXT("Reject untyped selection source %s"), *InvalidPropertyName.ToString()),
			Context.TryReadTextureSelectionState(InvalidPropertyName, ReadState));
		TestNull(TEXT("Rejected typed-state read clears output"), ReadState);
	}

	ReadState = &TypedState;
	TestFalse(TEXT("Reject missing typed selection source"), Context.TryReadTextureSelectionState(TEXT("MissingSelection"), ReadState));
	TestNull(TEXT("Missing typed-state read clears output"), ReadState);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionCustomFallbackTest,
	"CharacterEditTools.MaterialTextureSelection.CustomFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionCustomFallbackTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName SelectionProperty(TEXT("Selection"));
	const FName NullSource(TEXT("NullTexture"));
	const FName UnloadedSource(TEXT("UnloadedTexture"));
	const FName MissingSource(TEXT("MissingTexture"));
	const FName ParameterA(TEXT("ParameterA"));
	const FName ParameterB(TEXT("ParameterB"));
	const FName ParameterC(TEXT("ParameterC"));
	const FCharacterMaterialMeshSlot SlotA = MakeTestSlot(TEXT("MeshA"), TEXT("SlotA"));
	const FCharacterMaterialMeshSlot SlotB = MakeTestSlot(TEXT("MeshB"), TEXT("SlotB"));
	const TArray<FName> ParameterNames{ ParameterA, ParameterB, ParameterC };
	const TArray<FCharacterMaterialMeshSlot> Slots{ SlotA, SlotB };

	FCharacterMaterialEditTextureSelectionState TypedState;
	TypedState.Selection = INDEX_NONE;
	TypedState.bAllowCustomTextures = true;
	TypedState.bUseCustomTextures = true;
	FCharacterMaterialEditCustomTexture& NullTexture = TypedState.CustomTextures.AddDefaulted_GetRef();
	NullTexture.TextureName = NullSource;
	NullTexture.DefaultTexture = TSoftObjectPtr<UTexture>(FSoftObjectPath());
	FCharacterMaterialEditCustomTexture& UnloadedTexture = TypedState.CustomTextures.AddDefaulted_GetRef();
	UnloadedTexture.TextureName = UnloadedSource;
	UnloadedTexture.DefaultTexture = MakeTestSoftTexture(TEXT("/Game/Textures/Unloaded.Unloaded"));

	FInstancedPropertyBag State;
	TestTrue(TEXT("Add typed texture-selection state"), State.AddProperty(SelectionProperty, EPropertyBagPropertyType::Struct,
		FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Set typed custom state with null and unloaded defaults"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);

	const TStrongObjectPtr<UTexture2D> SeedA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> SeedB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> SeedC = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> SeedD = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> SeedE = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> SeedF = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> TargetOverrideA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> TargetOverrideB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> TargetOverrideC = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> TargetOverrideD = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> TargetOverrideE = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> TargetOverrideF = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> UnrelatedTextureA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> UnrelatedTextureB = MakeTestTexture();
	const FName UnrelatedParameter(TEXT("UnrelatedParameter"));
	const TStrongObjectPtr<UMaterialInstanceConstant> ParentMaterialA = MakeTestParentMaterial();
	const TStrongObjectPtr<UMaterialInstanceConstant> ParentMaterialB = MakeTestParentMaterial();
	SetParentTexture(ParentMaterialA.Get(), ParameterA, SeedA.Get());
	SetParentTexture(ParentMaterialA.Get(), ParameterB, SeedB.Get());
	SetParentTexture(ParentMaterialA.Get(), ParameterC, SeedC.Get());
	SetParentTexture(ParentMaterialB.Get(), ParameterA, SeedD.Get());
	SetParentTexture(ParentMaterialB.Get(), ParameterB, SeedE.Get());
	SetParentTexture(ParentMaterialB.Get(), ParameterC, SeedF.Get());
	ParentMaterialA->PostEditChange();
	ParentMaterialB->PostEditChange();
	const TStrongObjectPtr<UMaterialInstanceDynamic> MaterialA = MakeTestMaterial(ParentMaterialA.Get());
	const TStrongObjectPtr<UMaterialInstanceDynamic> MaterialB = MakeTestMaterial(ParentMaterialB.Get());
	MaterialA->SetTextureParameterValue(ParameterA, TargetOverrideA.Get());
	MaterialA->SetTextureParameterValue(ParameterB, TargetOverrideB.Get());
	MaterialA->SetTextureParameterValue(ParameterC, TargetOverrideC.Get());
	MaterialA->SetTextureParameterValue(UnrelatedParameter, UnrelatedTextureA.Get());
	MaterialB->SetTextureParameterValue(ParameterA, TargetOverrideD.Get());
	MaterialB->SetTextureParameterValue(ParameterB, TargetOverrideE.Get());
	MaterialB->SetTextureParameterValue(ParameterC, TargetOverrideF.Get());
	MaterialB->SetTextureParameterValue(UnrelatedParameter, UnrelatedTextureB.Get());
	const TArray<FCharacterMaterialEditTarget> Targets{
		MakeTestTarget(SlotA, MaterialA.Get()),
		MakeTestTarget(SlotB, MaterialB.Get())
	};

	const TStrongObjectPtr<UCharacterMaterialEditTextureSelectionMappings> MappingGroup(
		NewObject<UCharacterMaterialEditTextureSelectionMappings>(GetTransientPackage()));
	FCharacterMaterialEditTextureSelectionMapping& Mapping = MappingGroup->Mappings.AddDefaulted_GetRef();
	AddTextureSelectionMapping(Mapping, SelectionProperty, ParameterNames, Slots);
	FCharacterMaterialCustomTextureBinding& NullBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	NullBinding.TextureName = NullSource;
	NullBinding.MaterialParameter = ParameterA;
	FCharacterMaterialCustomTextureBinding& UnloadedBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	UnloadedBinding.TextureName = UnloadedSource;
	UnloadedBinding.MaterialParameter = ParameterC;
	FCharacterMaterialCustomTextureBinding& MissingBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	MissingBinding.TextureName = MissingSource;
	MissingBinding.MaterialParameter = ParameterB;

	const UCharacterMaterialEditMapping* MappingBase = MappingGroup.Get();
	MappingBase->Apply(FCharacterMaterialEditApplyContext{ State.GetValue(), Targets });
	TestTrue(TEXT("Null custom default falls back to first slot's parent value"), MaterialA->K2_GetTextureParameterValue(ParameterA) == SeedA.Get());
	TestTrue(TEXT("Missing named custom default falls back to the next parent value"), MaterialA->K2_GetTextureParameterValue(ParameterB) == SeedB.Get());
	TestTrue(TEXT("Unloaded soft custom default falls back to the remaining parent value"), MaterialA->K2_GetTextureParameterValue(ParameterC) == SeedC.Get());
	TestTrue(TEXT("Fallback reads the second slot's own first parent value"), MaterialB->K2_GetTextureParameterValue(ParameterA) == SeedD.Get());
	TestTrue(TEXT("Fallback preserves the second slot's distinct second parent value"), MaterialB->K2_GetTextureParameterValue(ParameterB) == SeedE.Get());
	TestTrue(TEXT("Fallback preserves the second slot's distinct remaining parent value"), MaterialB->K2_GetTextureParameterValue(ParameterC) == SeedF.Get());
	TestTrue(TEXT("Fallback preserves unrelated parameter on first target"), MaterialA->K2_GetTextureParameterValue(UnrelatedParameter) == UnrelatedTextureA.Get());
	TestTrue(TEXT("Fallback preserves unrelated parameter on second target"), MaterialB->K2_GetTextureParameterValue(UnrelatedParameter) == UnrelatedTextureB.Get());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionTypedCustomSwitchesTest,
	"CharacterEditTools.MaterialTextureSelection.TypedCustomSwitches",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionTypedCustomSwitchesTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName SelectionProperty(TEXT("TypedSelection"));
	const FName Int32SelectionProperty(TEXT("IntegerSelection"));
	const FName ByteSelectionProperty(TEXT("RawByteSelection"));
	const FName ByteEnumSelectionProperty(TEXT("ByteEnumSelection"));
	const FName ParameterA(TEXT("TypedParameterA"));
	const FName ParameterB(TEXT("TypedParameterB"));
	const FName ParameterC(TEXT("TypedParameterC"));
	const FName SwitchA(TEXT("TypedSwitchA"));
	const FName SwitchB(TEXT("TypedSwitchB"));
	const FName UnrelatedScalar(TEXT("UnrelatedScalar"));
	const FCharacterMaterialMeshSlot Slot = MakeTestSlot(TEXT("Mesh"), TEXT("Slot"));
	const TArray<FName> ParameterNames{ ParameterA, ParameterB, ParameterC };
	const TArray<FCharacterMaterialMeshSlot> Slots{ Slot };

	FCharacterMaterialEditTextureSelectionState TypedState;
	TypedState.Selection = 42;
	TypedState.bAllowCustomTextures = true;
	TypedState.bUseCustomTextures = true;
	const TStrongObjectPtr<UTexture2D> CustomTextureA = MakeTestTexture();
	FCharacterMaterialEditCustomTexture& CustomA = TypedState.CustomTextures.AddDefaulted_GetRef();
	CustomA.TextureName = TEXT("CustomA");
	CustomA.DefaultTexture = TSoftObjectPtr<UTexture>(CustomTextureA.Get());
	FCharacterMaterialEditCustomTexture& EmptyCustomB = TypedState.CustomTextures.AddDefaulted_GetRef();
	EmptyCustomB.TextureName = TEXT("CustomB");
	FCharacterMaterialEditCustomTexture& EmptyCustomC = TypedState.CustomTextures.AddDefaulted_GetRef();
	EmptyCustomC.TextureName = TEXT("CustomC");

	FInstancedPropertyBag State;
	const TStrongObjectPtr<UEnum> ByteEnum = MakeTestEnum(
		ByteEnumSelectionProperty, UEnum::ECppForm::Regular, UEnum::EUnderlyingType::uint8);
	TestTrue(TEXT("Add typed texture-selection state"), State.AddProperty(SelectionProperty, EPropertyBagPropertyType::Struct,
		FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add plain int32 selection source"), State.AddProperty(Int32SelectionProperty, EPropertyBagPropertyType::Int32) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add raw byte selection source"), State.AddProperty(ByteSelectionProperty, EPropertyBagPropertyType::Byte) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add byte-backed enum selection source"), State.AddProperty(
		ByteEnumSelectionProperty, EPropertyBagPropertyType::Enum, ByteEnum.Get()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Set typed texture-selection state"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);
	TestTrue(TEXT("Set plain int32 to the matching preset value"), State.SetValueInt32(Int32SelectionProperty, 42) == EPropertyBagResult::Success);
	TestTrue(TEXT("Set raw byte selection to matching preset value"), State.SetValueByte(ByteSelectionProperty, 255) == EPropertyBagResult::Success);
	TestTrue(TEXT("Set byte-backed enum selection to matching preset value"),
		State.SetValueEnum(ByteEnumSelectionProperty, 255, ByteEnum.Get()) == EPropertyBagResult::Success);

	const TStrongObjectPtr<UTexture2D> ParentTextureB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> PresetTextureA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> PresetTextureB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> PresetTextureC = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureC = MakeTestTexture();
	const TStrongObjectPtr<UMaterialInstanceConstant> ParentMaterial = MakeTestParentMaterial();
	SetParentTexture(ParentMaterial.Get(), ParameterB, ParentTextureB.Get());
	ParentMaterial->PostEditChange();
	const TStrongObjectPtr<UMaterialInstanceDynamic> Material = MakeTestMaterial(ParentMaterial.Get());
	Material->SetTextureParameterValue(ParameterA, StaleTextureA.Get());
	Material->SetTextureParameterValue(ParameterB, StaleTextureB.Get());
	Material->SetTextureParameterValue(ParameterC, StaleTextureC.Get());
	Material->SetScalarParameterValue(SwitchA, 0.0f);
	Material->SetScalarParameterValue(SwitchB, 0.0f);
	Material->SetScalarParameterValue(UnrelatedScalar, 0.375f);
	const TArray<FCharacterMaterialEditTarget> Targets{ MakeTestTarget(Slot, Material.Get()) };

	const TStrongObjectPtr<UCharacterMaterialEditTextureSelectionMappings> MappingGroup(
		NewObject<UCharacterMaterialEditTextureSelectionMappings>(GetTransientPackage()));
	FCharacterMaterialEditTextureSelectionMapping& Mapping = MappingGroup->Mappings.AddDefaulted_GetRef();
	AddTextureSelectionMapping(Mapping, SelectionProperty, ParameterNames, Slots);
	FCharacterMaterialCustomTextureBinding& BindingC = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	BindingC.TargetMaterialSlotIndex = 0;
	BindingC.TextureName = TEXT("CustomC");
	BindingC.MaterialParameter = ParameterC;
	FCharacterMaterialCustomTextureBinding& BindingB = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	BindingB.TargetMaterialSlotIndex = 0;
	BindingB.TextureName = TEXT("CustomB");
	BindingB.MaterialParameter = ParameterB;
	BindingB.CustomTextureSwitchParameter = SwitchB;
	FCharacterMaterialCustomTextureBinding& BindingA = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	BindingA.TargetMaterialSlotIndex = 0;
	BindingA.TextureName = TEXT("CustomA");
	BindingA.MaterialParameter = ParameterA;
	BindingA.CustomTextureSwitchParameter = SwitchA;
	FCharacterMaterialTextureSelection& Preset = Mapping.TextureSelections.AddDefaulted_GetRef();
	Preset.PropertyValue = 42;
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetTextureA.Get()));
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetTextureB.Get()));
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetTextureC.Get()));
	FCharacterMaterialTextureSelection& Preset255 = Mapping.TextureSelections.AddDefaulted_GetRef();
	Preset255.PropertyValue = 255;
	Preset255.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetTextureA.Get()));
	Preset255.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetTextureB.Get()));
	Preset255.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetTextureC.Get()));

	const UCharacterMaterialEditMapping* MappingBase = MappingGroup.Get();
	const FCharacterMaterialEditApplyContext Context{ State.GetValue(), Targets };
	MappingBase->Apply(Context);
	TestTrue(TEXT("Named custom texture is applied independent of binding order"), Material->K2_GetTextureParameterValue(ParameterA) == CustomTextureA.Get());
	TestTrue(TEXT("Empty custom texture restores its parent material value"), Material->K2_GetTextureParameterValue(ParameterB) == ParentTextureB.Get());
	TestTrue(TEXT("Empty custom texture without a parent value drops its override"),
		Material->K2_GetTextureParameterValue(ParameterC) == nullptr);
	TestEqual(TEXT("First custom switch activates"), Material->K2_GetScalarParameterValue(SwitchA), 1.0f);
	TestEqual(TEXT("Empty custom texture still activates its switch"), Material->K2_GetScalarParameterValue(SwitchB), 1.0f);
	TestEqual(TEXT("Binding with no switch leaves unrelated scalar untouched"), Material->K2_GetScalarParameterValue(UnrelatedScalar), 0.375f);

	// The preset value is retained while custom mode is active and is selected again when custom mode is turned off.
	TypedState.bUseCustomTextures = false;
	TestTrue(TEXT("Update typed state to preset mode"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);
	MappingBase->Apply(Context);
	TestTrue(TEXT("Preset uses the retained Selection field"), Material->K2_GetTextureParameterValue(ParameterA) == PresetTextureA.Get());
	TestTrue(TEXT("All preset parameters are restored on the custom-to-preset switch"),
		Material->K2_GetTextureParameterValue(ParameterB) == PresetTextureB.Get()
		&& Material->K2_GetTextureParameterValue(ParameterC) == PresetTextureC.Get());
	TestEqual(TEXT("First custom switch resets in preset mode"), Material->K2_GetScalarParameterValue(SwitchA), 0.0f);
	TestEqual(TEXT("Second custom switch resets in preset mode"), Material->K2_GetScalarParameterValue(SwitchB), 0.0f);
	TestEqual(TEXT("Missing optional switch remains untouched in preset mode"), Material->K2_GetScalarParameterValue(UnrelatedScalar), 0.375f);

	// Allow=false must win even when the typed state's use flag is true.
	TypedState.bAllowCustomTextures = false;
	TypedState.bUseCustomTextures = true;
	TestTrue(TEXT("Update typed state with custom textures disallowed"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);
	Material->SetTextureParameterValue(ParameterA, StaleTextureA.Get());
	Material->SetTextureParameterValue(ParameterB, StaleTextureB.Get());
	Material->SetTextureParameterValue(ParameterC, StaleTextureC.Get());
	Material->SetScalarParameterValue(SwitchA, 1.0f);
	Material->SetScalarParameterValue(SwitchB, 1.0f);
	MappingBase->Apply(Context);
	TestTrue(TEXT("Disallowed custom mode applies the retained preset"), Material->K2_GetTextureParameterValue(ParameterA) == PresetTextureA.Get());
	TestEqual(TEXT("Disallowed custom mode resets switch values"), Material->K2_GetScalarParameterValue(SwitchA), 0.0f);
	TestEqual(TEXT("Disallowed custom mode resets every configured switch"), Material->K2_GetScalarParameterValue(SwitchB), 0.0f);

	TypedState.Selection = 99;
	TypedState.bAllowCustomTextures = true;
	TypedState.bUseCustomTextures = false;
	TestTrue(TEXT("Update typed state to an unmapped preset"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);
	Material->SetTextureParameterValue(ParameterA, StaleTextureA.Get());
	Material->SetScalarParameterValue(SwitchA, 1.0f);
	Material->SetScalarParameterValue(SwitchB, 1.0f);
	MappingBase->Apply(Context);
	TestTrue(TEXT("Unmapped typed preset drops its override when no parent value exists"),
		Material->K2_GetTextureParameterValue(ParameterA) == nullptr);
	TestEqual(TEXT("Unmapped typed preset still resets configured switches"), Material->K2_GetScalarParameterValue(SwitchA), 0.0f);
	TestEqual(TEXT("Unmapped typed preset resets every configured switch"), Material->K2_GetScalarParameterValue(SwitchB), 0.0f);

	for (const FName UnsupportedPropertyName : { Int32SelectionProperty, ByteSelectionProperty, ByteEnumSelectionProperty })
	{
		Mapping.PropertyName = UnsupportedPropertyName;
		Material->SetTextureParameterValue(ParameterA, StaleTextureA.Get());
		Material->SetScalarParameterValue(SwitchA, 0.625f);
		MappingBase->Apply(Context);
		// A rejected selection writes nothing, so what the mapping writes falls back to the material's own values.
		const FString PropertyName = UnsupportedPropertyName.ToString();
		TestTrue(FString::Printf(TEXT("Rejected %s selection drops its texture override"), *PropertyName),
			Material->K2_GetTextureParameterValue(ParameterA) == nullptr);
		TestEqual(FString::Printf(TEXT("Rejected %s selection restores the switch"), *PropertyName),
			Material->K2_GetScalarParameterValue(SwitchA), 0.0f);
	}

	Mapping.PropertyName = SelectionProperty;
	FCharacterMaterialEditTextureSelectionMapping& DuplicateMapping = MappingGroup->Mappings.AddDefaulted_GetRef();
	DuplicateMapping.PropertyName = SelectionProperty;
	FCharacterMaterialEditTextureSelectionMapping& EmptyMapping = MappingGroup->Mappings.AddDefaulted_GetRef();
	EmptyMapping.PropertyName = NAME_None;
	const TArray<FName> MappedProperties = MappingBase->GetMappedProperties();
	TestEqual(TEXT("Mapped sources deduplicate typed selection properties and exclude empty names"), MappedProperties.Num(), 1);
	TestTrue(TEXT("Mapped source is the typed selection PropertyName"), MappedProperties.Contains(SelectionProperty));
	TestFalse(TEXT("Empty PropertyName is not mapped"), MappedProperties.Contains(NAME_None));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionTypedBindingSlotIsolationTest,
	"CharacterEditTools.MaterialTextureSelection.TypedBindingSlotIsolation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionTypedBindingSlotIsolationTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName SelectionProperty(TEXT("TypedSelection"));
	const FName SharedTextureParameter(TEXT("SharedTextureParameter"));
	const FName AllSlotsTextureParameter(TEXT("AllSlotsTextureParameter"));
	const FName SharedSwitchParameter(TEXT("SharedSwitchParameter"));
	const FName AllSlotsSwitchParameter(TEXT("AllSlotsSwitchParameter"));
	const FName ExcludedSwitchParameter(TEXT("ExcludedSwitchParameter"));
	const FName MissingSwitchParameter(TEXT("MissingSwitchParameter"));
	const FName NegativeIndexSwitchParameter(TEXT("NegativeIndexSwitchParameter"));
	const FName OversizedIndexSwitchParameter(TEXT("OversizedIndexSwitchParameter"));
	const FName MissingSlotTextureParameter(TEXT("MissingSlotTextureParameter"));
	const FName NegativeIndexTextureParameter(TEXT("NegativeIndexTextureParameter"));
	const FName OversizedIndexTextureParameter(TEXT("OversizedIndexTextureParameter"));
	const FName LogicalTextureA(TEXT("LogicalTextureA"));
	const FName LogicalTextureB(TEXT("LogicalTextureB"));
	const FName LogicalTextureExcluded(TEXT("LogicalTextureExcluded"));
	const FCharacterMaterialMeshSlot SlotA = MakeTestSlot(TEXT("MeshA"), TEXT("Body"));
	const FCharacterMaterialMeshSlot SlotB = MakeTestSlot(TEXT("MeshB"), TEXT("Body"));
	const FCharacterMaterialMeshSlot SlotSameNameDifferentMesh = MakeTestSlot(TEXT("MeshC"), TEXT("Body"));
	const FCharacterMaterialMeshSlot MissingMaterialSlot = MakeTestSlot(TEXT("MissingMesh"), TEXT("Body"));
	const TArray<FCharacterMaterialMeshSlot> MappingSlots{ SlotA, SlotB, MissingMaterialSlot };
	const TArray<FName> NoPresetParameterNames;

	const TStrongObjectPtr<UTexture2D> TextureA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> TextureB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> TextureExcluded = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> InitialTextureA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> InitialTextureB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> InitialTextureC = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> ParentTextureA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> ParentTextureB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> InvalidTextureA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> InvalidTextureB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> InvalidTextureC = MakeTestTexture();
	FCharacterMaterialEditTextureSelectionState TypedState;
	TypedState.Selection = 17;
	TypedState.bAllowCustomTextures = true;
	TypedState.bUseCustomTextures = true;
	FCharacterMaterialEditCustomTexture& CustomTextureA = TypedState.CustomTextures.AddDefaulted_GetRef();
	CustomTextureA.TextureName = LogicalTextureA;
	CustomTextureA.DefaultTexture = TSoftObjectPtr<UTexture>(TextureA.Get());
	FCharacterMaterialEditCustomTexture& CustomTextureB = TypedState.CustomTextures.AddDefaulted_GetRef();
	CustomTextureB.TextureName = LogicalTextureB;
	CustomTextureB.DefaultTexture = TSoftObjectPtr<UTexture>(TextureB.Get());
	FCharacterMaterialEditCustomTexture& CustomTextureExcluded = TypedState.CustomTextures.AddDefaulted_GetRef();
	CustomTextureExcluded.TextureName = LogicalTextureExcluded;
	CustomTextureExcluded.DefaultTexture = TSoftObjectPtr<UTexture>(TextureExcluded.Get());

	FInstancedPropertyBag State;
	TestTrue(TEXT("Add typed texture-selection state"), State.AddProperty(SelectionProperty, EPropertyBagPropertyType::Struct,
		FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Set typed custom state"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);

	const TStrongObjectPtr<UMaterialInstanceConstant> ParentMaterialA = MakeTestParentMaterial();
	const TStrongObjectPtr<UMaterialInstanceConstant> ParentMaterialB = MakeTestParentMaterial();
	SetParentTexture(ParentMaterialA.Get(), SharedTextureParameter, ParentTextureA.Get());
	SetParentTexture(ParentMaterialB.Get(), SharedTextureParameter, ParentTextureB.Get());
	ParentMaterialA->PostEditChange();
	ParentMaterialB->PostEditChange();
	const TStrongObjectPtr<UMaterialInstanceDynamic> MaterialA = MakeTestMaterial(ParentMaterialA.Get());
	const TStrongObjectPtr<UMaterialInstanceDynamic> MaterialB = MakeTestMaterial(ParentMaterialB.Get());
	const TStrongObjectPtr<UMaterialInstanceDynamic> MaterialSameNameDifferentMesh = MakeTestMaterial();
	for (UMaterialInstanceDynamic* Material : { MaterialA.Get(), MaterialB.Get(), MaterialSameNameDifferentMesh.Get() })
	{
		Material->SetScalarParameterValue(AllSlotsSwitchParameter, 0.25f);
		Material->SetScalarParameterValue(ExcludedSwitchParameter, 0.5f);
		Material->SetScalarParameterValue(MissingSwitchParameter, 0.625f);
		Material->SetScalarParameterValue(NegativeIndexSwitchParameter, 0.75f);
		Material->SetScalarParameterValue(OversizedIndexSwitchParameter, 0.875f);
	}
	MaterialA->SetTextureParameterValue(SharedTextureParameter, InitialTextureA.Get());
	MaterialA->SetTextureParameterValue(AllSlotsTextureParameter, InitialTextureA.Get());
	MaterialA->SetTextureParameterValue(MissingSlotTextureParameter, InvalidTextureA.Get());
	MaterialA->SetTextureParameterValue(NegativeIndexTextureParameter, InvalidTextureA.Get());
	MaterialA->SetTextureParameterValue(OversizedIndexTextureParameter, InvalidTextureA.Get());
	MaterialA->SetScalarParameterValue(SharedSwitchParameter, 0.0f);
	MaterialB->SetTextureParameterValue(SharedTextureParameter, InitialTextureB.Get());
	MaterialB->SetTextureParameterValue(AllSlotsTextureParameter, InitialTextureB.Get());
	MaterialB->SetTextureParameterValue(MissingSlotTextureParameter, InvalidTextureB.Get());
	MaterialB->SetTextureParameterValue(NegativeIndexTextureParameter, InvalidTextureB.Get());
	MaterialB->SetTextureParameterValue(OversizedIndexTextureParameter, InvalidTextureB.Get());
	MaterialB->SetScalarParameterValue(SharedSwitchParameter, 0.0f);
	MaterialSameNameDifferentMesh->SetTextureParameterValue(SharedTextureParameter, InitialTextureC.Get());
	MaterialSameNameDifferentMesh->SetTextureParameterValue(AllSlotsTextureParameter, InitialTextureC.Get());
	MaterialSameNameDifferentMesh->SetTextureParameterValue(MissingSlotTextureParameter, InvalidTextureC.Get());
	MaterialSameNameDifferentMesh->SetTextureParameterValue(NegativeIndexTextureParameter, InvalidTextureC.Get());
	MaterialSameNameDifferentMesh->SetTextureParameterValue(OversizedIndexTextureParameter, InvalidTextureC.Get());
	MaterialSameNameDifferentMesh->SetScalarParameterValue(SharedSwitchParameter, 0.75f);
	const TArray<FCharacterMaterialEditTarget> Targets{
		MakeTestTarget(SlotA, MaterialA.Get()),
		MakeTestTarget(SlotB, MaterialB.Get()),
		MakeTestTarget(SlotSameNameDifferentMesh, MaterialSameNameDifferentMesh.Get())
	};

	const TStrongObjectPtr<UCharacterMaterialEditTextureSelectionMappings> MappingGroup(
		NewObject<UCharacterMaterialEditTextureSelectionMappings>(GetTransientPackage()));
	FCharacterMaterialEditTextureSelectionMapping& Mapping = MappingGroup->Mappings.AddDefaulted_GetRef();
	AddTextureSelectionMapping(Mapping, SelectionProperty, NoPresetParameterNames, MappingSlots);
	FCharacterMaterialCustomTextureBinding& BindingA = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	BindingA.TargetMaterialSlotIndex = 0;
	BindingA.TextureName = LogicalTextureA;
	BindingA.MaterialParameter = SharedTextureParameter;
	BindingA.CustomTextureSwitchParameter = SharedSwitchParameter;
	FCharacterMaterialCustomTextureBinding& BindingB = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	BindingB.TargetMaterialSlotIndex = 1;
	BindingB.TextureName = LogicalTextureB;
	BindingB.MaterialParameter = SharedTextureParameter;
	BindingB.CustomTextureSwitchParameter = SharedSwitchParameter;
	FCharacterMaterialCustomTextureBinding& DefaultAllSlotsBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	DefaultAllSlotsBinding.TextureName = LogicalTextureExcluded;
	DefaultAllSlotsBinding.MaterialParameter = AllSlotsTextureParameter;
	DefaultAllSlotsBinding.CustomTextureSwitchParameter = AllSlotsSwitchParameter;
	TestEqual(TEXT("Default target index preserves all-slot targeting"), DefaultAllSlotsBinding.TargetMaterialSlotIndex, INDEX_NONE);
	FCharacterMaterialCustomTextureBinding& MissingMaterialBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	MissingMaterialBinding.TargetMaterialSlotIndex = 2;
	MissingMaterialBinding.TextureName = LogicalTextureA;
	MissingMaterialBinding.MaterialParameter = MissingSlotTextureParameter;
	MissingMaterialBinding.CustomTextureSwitchParameter = MissingSwitchParameter;
	FCharacterMaterialCustomTextureBinding& NegativeIndexBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	NegativeIndexBinding.TargetMaterialSlotIndex = -2;
	NegativeIndexBinding.TextureName = LogicalTextureA;
	NegativeIndexBinding.MaterialParameter = NegativeIndexTextureParameter;
	NegativeIndexBinding.CustomTextureSwitchParameter = NegativeIndexSwitchParameter;
	FCharacterMaterialCustomTextureBinding& OversizedIndexBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	OversizedIndexBinding.TargetMaterialSlotIndex = Mapping.TargetMaterialSlots.Num();
	OversizedIndexBinding.TextureName = LogicalTextureExcluded;
	OversizedIndexBinding.MaterialParameter = OversizedIndexTextureParameter;
	OversizedIndexBinding.CustomTextureSwitchParameter = OversizedIndexSwitchParameter;

	TestTrue(TEXT("Typed bindings need no preset parameter-name list"), Mapping.MaterialParameterNames.IsEmpty());
	const UCharacterMaterialEditMapping* MappingBase = MappingGroup.Get();
	MappingBase->Apply(FCharacterMaterialEditApplyContext{ State.GetValue(), Targets });

	TestTrue(TEXT("First logical texture writes only to its bound mesh slot"),
		MaterialA->K2_GetTextureParameterValue(SharedTextureParameter) == TextureA.Get());
	TestTrue(TEXT("Second logical texture writes only to its bound mesh slot"),
		MaterialB->K2_GetTextureParameterValue(SharedTextureParameter) == TextureB.Get());
	TestEqual(TEXT("First slot's switch activates"), MaterialA->K2_GetScalarParameterValue(SharedSwitchParameter), 1.0f);
	TestEqual(TEXT("Second slot's switch activates"), MaterialB->K2_GetScalarParameterValue(SharedSwitchParameter), 1.0f);
	TestTrue(TEXT("Default index applies to every mapped slot on the first mesh"),
		MaterialA->K2_GetTextureParameterValue(AllSlotsTextureParameter) == TextureExcluded.Get());
	TestTrue(TEXT("Default index applies to every mapped slot on the second mesh"),
		MaterialB->K2_GetTextureParameterValue(AllSlotsTextureParameter) == TextureExcluded.Get());
	TestEqual(TEXT("Default index activates its switch on the first mapped slot"),
		MaterialA->K2_GetScalarParameterValue(AllSlotsSwitchParameter), 1.0f);
	TestEqual(TEXT("Default index activates its switch on the second mapped slot"),
		MaterialB->K2_GetScalarParameterValue(AllSlotsSwitchParameter), 1.0f);
	TestTrue(TEXT("Same slot name on a different mesh is not an owning target"),
		MaterialSameNameDifferentMesh->K2_GetTextureParameterValue(SharedTextureParameter) == InitialTextureC.Get());
	TestTrue(TEXT("Default all-slot binding excludes the same slot name on another mesh"),
		MaterialSameNameDifferentMesh->K2_GetTextureParameterValue(AllSlotsTextureParameter) == InitialTextureC.Get());
	TestEqual(TEXT("Binding outside owning slots leaves its switch untouched"),
		MaterialSameNameDifferentMesh->K2_GetScalarParameterValue(ExcludedSwitchParameter), 0.5f);
	TestEqual(TEXT("Same-name slot on another mesh is excluded from the all-slot switch"),
		MaterialSameNameDifferentMesh->K2_GetScalarParameterValue(AllSlotsSwitchParameter), 0.25f);
	TestEqual(TEXT("Excluded same-name slot's other switch is untouched"),
		MaterialSameNameDifferentMesh->K2_GetScalarParameterValue(SharedSwitchParameter), 0.75f);
	for (UMaterialInstanceDynamic* Material : { MaterialA.Get(), MaterialB.Get(), MaterialSameNameDifferentMesh.Get() })
	{
		TestEqual(TEXT("Unconfigured switch is untouched"), Material->K2_GetScalarParameterValue(ExcludedSwitchParameter), 0.5f);
		TestEqual(TEXT("Missing mapped material instance is ignored"), Material->K2_GetScalarParameterValue(MissingSwitchParameter), 0.625f);
		TestEqual(TEXT("Negative target index is ignored"), Material->K2_GetScalarParameterValue(NegativeIndexSwitchParameter), 0.75f);
		TestEqual(TEXT("Oversized target index is ignored"), Material->K2_GetScalarParameterValue(OversizedIndexSwitchParameter), 0.875f);
	}

	Mapping.CustomTextureBindings[1].CustomTextureSwitchParameter = NAME_None;
	MaterialB->SetScalarParameterValue(SharedSwitchParameter, 0.375f);
	MappingBase->Apply(FCharacterMaterialEditApplyContext{ State.GetValue(), Targets });
	TestEqual(TEXT("First slot's switch does not leak onto the second slot"), MaterialB->K2_GetScalarParameterValue(SharedSwitchParameter), 0.375f);

	TypedState.bUseCustomTextures = false;
	TestTrue(TEXT("Disable typed custom mode"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);
	MappingBase->Apply(FCharacterMaterialEditApplyContext{ State.GetValue(), Targets });
	TestEqual(TEXT("Indexed binding resets its switch without a preset"), MaterialA->K2_GetScalarParameterValue(SharedSwitchParameter), 0.0f);
	TestEqual(TEXT("Indexed switch reset does not leak onto another slot"), MaterialB->K2_GetScalarParameterValue(SharedSwitchParameter), 0.375f);
	TestEqual(TEXT("All-slot binding resets first slot's switch without a preset"), MaterialA->K2_GetScalarParameterValue(AllSlotsSwitchParameter), 0.0f);
	TestEqual(TEXT("All-slot binding resets second slot's switch without a preset"), MaterialB->K2_GetScalarParameterValue(AllSlotsSwitchParameter), 0.0f);
	TestEqual(TEXT("All-slot switch reset excludes context-only slots"), MaterialSameNameDifferentMesh->K2_GetScalarParameterValue(AllSlotsSwitchParameter), 0.25f);
	TestTrue(TEXT("Disabling custom textures restores first slot's distinct parent texture"),
		MaterialA->K2_GetTextureParameterValue(SharedTextureParameter) == ParentTextureA.Get());
	TestTrue(TEXT("Disabling custom textures restores second slot's distinct parent texture"),
		MaterialB->K2_GetTextureParameterValue(SharedTextureParameter) == ParentTextureB.Get());
	TestTrue(TEXT("All-slot binding without parent texture drops its override on first slot"),
		MaterialA->K2_GetTextureParameterValue(AllSlotsTextureParameter) == nullptr);
	TestTrue(TEXT("All-slot binding without parent texture drops its override on second slot"),
		MaterialB->K2_GetTextureParameterValue(AllSlotsTextureParameter) == nullptr);
	TestTrue(TEXT("Disabled binding leaves same-name context-only slot texture untouched"),
		MaterialSameNameDifferentMesh->K2_GetTextureParameterValue(SharedTextureParameter) == InitialTextureC.Get());
	TestTrue(TEXT("All-slot reset leaves context-only slot texture untouched"),
		MaterialSameNameDifferentMesh->K2_GetTextureParameterValue(AllSlotsTextureParameter) == InitialTextureC.Get());
	TestTrue(TEXT("Missing, negative, and oversized bindings leave first slot textures untouched"),
		MaterialA->K2_GetTextureParameterValue(MissingSlotTextureParameter) == InvalidTextureA.Get()
		&& MaterialA->K2_GetTextureParameterValue(NegativeIndexTextureParameter) == InvalidTextureA.Get()
		&& MaterialA->K2_GetTextureParameterValue(OversizedIndexTextureParameter) == InvalidTextureA.Get());
	TestTrue(TEXT("Missing, negative, and oversized bindings leave second slot textures untouched"),
		MaterialB->K2_GetTextureParameterValue(MissingSlotTextureParameter) == InvalidTextureB.Get()
		&& MaterialB->K2_GetTextureParameterValue(NegativeIndexTextureParameter) == InvalidTextureB.Get()
		&& MaterialB->K2_GetTextureParameterValue(OversizedIndexTextureParameter) == InvalidTextureB.Get());
	TestTrue(TEXT("Missing, negative, and oversized bindings leave context-only textures untouched"),
		MaterialSameNameDifferentMesh->K2_GetTextureParameterValue(MissingSlotTextureParameter) == InvalidTextureC.Get()
		&& MaterialSameNameDifferentMesh->K2_GetTextureParameterValue(NegativeIndexTextureParameter) == InvalidTextureC.Get()
		&& MaterialSameNameDifferentMesh->K2_GetTextureParameterValue(OversizedIndexTextureParameter) == InvalidTextureC.Get());

	TypedState.bAllowCustomTextures = false;
	TypedState.bUseCustomTextures = true;
	TestTrue(TEXT("Disallow typed custom mode"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);
	MaterialA->SetTextureParameterValue(SharedTextureParameter, InitialTextureA.Get());
	MaterialA->SetTextureParameterValue(AllSlotsTextureParameter, InitialTextureA.Get());
	MaterialB->SetTextureParameterValue(SharedTextureParameter, InitialTextureB.Get());
	MaterialB->SetTextureParameterValue(AllSlotsTextureParameter, InitialTextureB.Get());
	MappingBase->Apply(FCharacterMaterialEditApplyContext{ State.GetValue(), Targets });
	TestTrue(TEXT("Disallowing custom textures restores first slot's parent texture"),
		MaterialA->K2_GetTextureParameterValue(SharedTextureParameter) == ParentTextureA.Get());
	TestTrue(TEXT("Disallowing custom textures restores second slot's parent texture"),
		MaterialB->K2_GetTextureParameterValue(SharedTextureParameter) == ParentTextureB.Get());
	TestTrue(TEXT("Disallowing custom textures leaves context-only slot unchanged"),
		MaterialSameNameDifferentMesh->K2_GetTextureParameterValue(SharedTextureParameter) == InitialTextureC.Get());
	TestTrue(TEXT("Disallowing all-slot reset leaves context-only slot unchanged"),
		MaterialSameNameDifferentMesh->K2_GetTextureParameterValue(AllSlotsTextureParameter) == InitialTextureC.Get());
	TestTrue(TEXT("Disallowing custom textures drops its override on first slot"),
		MaterialA->K2_GetTextureParameterValue(AllSlotsTextureParameter) == nullptr);
	TestTrue(TEXT("Disallowing custom textures drops its override on second slot"),
		MaterialB->K2_GetTextureParameterValue(AllSlotsTextureParameter) == nullptr);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionPropertyOptionsTest,
	"CharacterEditTools.MaterialTextureSelection.PropertyOptions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionPropertyOptionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName TopLevelStateName(TEXT("TopLevelSelection"));
	const FName GroupName(TEXT("Settings"));
	const FName NestedStateName(TEXT("NestedSelection"));
	const FName NestedScalarName(TEXT("NestedScalar"));
	const FName NestedColorName(TEXT("NestedColor"));

	FInstancedPropertyBag GroupSchema;
	TestTrue(TEXT("Add nested texture-selection state to grouping schema"), GroupSchema.AddProperty(NestedStateName,
		EPropertyBagPropertyType::Struct, FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add nested scalar to grouping schema"), GroupSchema.AddProperty(NestedScalarName,
		EPropertyBagPropertyType::Int32) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add nested color to grouping schema"), GroupSchema.AddProperty(NestedColorName,
		EPropertyBagPropertyType::Struct, TBaseStructure<FLinearColor>::Get()) == EPropertyBagAlterationResult::Success);

	const TStrongObjectPtr<UCharacterMaterialEditConfig> Config(NewObject<UCharacterMaterialEditConfig>(GetTransientPackage()));
	TestTrue(TEXT("Add top-level texture-selection state to config schema"), Config->CustomPropertiesStruct.AddProperty(TopLevelStateName,
		EPropertyBagPropertyType::Struct, FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add grouping struct to config schema"), Config->CustomPropertiesStruct.AddProperty(GroupName,
		EPropertyBagPropertyType::Struct, GroupSchema.GetPropertyBagStruct()) == EPropertyBagAlterationResult::Success);

	const TArray<FName> PropertyOptions = Config->GetPropertyOptions();
	TestFalse(TEXT("Direct property options exclude top-level typed texture-selection state"), PropertyOptions.Contains(TopLevelStateName));
	TestFalse(TEXT("Direct property options exclude nested typed texture-selection state"),
		PropertyOptions.Contains(FName(TEXT("Settings.NestedSelection"))));
	const TArray<FName> TypedStateFieldNames{
		GET_MEMBER_NAME_CHECKED(FCharacterMaterialEditTextureSelectionState, Selection),
		GET_MEMBER_NAME_CHECKED(FCharacterMaterialEditTextureSelectionState, bAllowCustomTextures),
		GET_MEMBER_NAME_CHECKED(FCharacterMaterialEditTextureSelectionState, bUseCustomTextures),
		GET_MEMBER_NAME_CHECKED(FCharacterMaterialEditTextureSelectionState, CustomTextures)
	};
	for (const FName FieldName : TypedStateFieldNames)
	{
		const FString TopLevelFieldPath = FString::Printf(TEXT("%s.%s"), *TopLevelStateName.ToString(), *FieldName.ToString());
		const FString NestedFieldPath = FString::Printf(TEXT("Settings.%s.%s"), *NestedStateName.ToString(), *FieldName.ToString());
		TestFalse(FString::Printf(TEXT("Direct property options omit top-level state field %s"), *FieldName.ToString()),
			PropertyOptions.Contains(FName(*TopLevelFieldPath)));
		TestFalse(FString::Printf(TEXT("Direct property options omit nested state field %s"), *FieldName.ToString()),
			PropertyOptions.Contains(FName(*NestedFieldPath)));
	}
	TestTrue(TEXT("Direct property options retain nested scalar leaves"),
		PropertyOptions.Contains(FName(TEXT("Settings.NestedScalar"))));
	TestTrue(TEXT("Direct property options retain nested color values"),
		PropertyOptions.Contains(FName(TEXT("Settings.NestedColor"))));

	const TArray<FName> TextureSelectionOptions = Config->GetTextureSelectionOptions();
	TestTrue(TEXT("Texture selection options include top-level typed state"), TextureSelectionOptions.Contains(TopLevelStateName));
	TestTrue(TEXT("Texture selection options include nested typed state"),
		TextureSelectionOptions.Contains(FName(TEXT("Settings.NestedSelection"))));
	TestFalse(TEXT("Texture selection options exclude nested scalar leaves"),
		TextureSelectionOptions.Contains(FName(TEXT("Settings.NestedScalar"))));
	TestFalse(TEXT("Texture selection options exclude nested color values"),
		TextureSelectionOptions.Contains(FName(TEXT("Settings.NestedColor"))));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionPresetFallbackTest,
	"CharacterEditTools.MaterialTextureSelection.PresetFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionPresetFallbackTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName SelectionProperty(TEXT("Selection"));
	const FName ParameterA(TEXT("PresetParameterA"));
	const FName ParameterB(TEXT("PresetParameterB"));
	const FName ParameterC(TEXT("PresetParameterC"));
	const FName ParameterD(TEXT("PresetParameterD"));
	const FName UnrelatedParameter(TEXT("UnrelatedPresetParameter"));
	const FName SlotAName(TEXT("SlotA"));
	const FName SlotBName(TEXT("SlotB"));
	const FCharacterMaterialMeshSlot SlotA = MakeTestSlot(TEXT("MeshA"), SlotAName);
	const FCharacterMaterialMeshSlot SlotB = MakeTestSlot(TEXT("MeshB"), SlotBName);
	const TArray<FName> ParameterNames{ ParameterA, ParameterB, ParameterC, ParameterD };
	const TArray<FCharacterMaterialMeshSlot> Slots{ SlotA, SlotB };

	FCharacterMaterialEditTextureSelectionState TypedState;
	TypedState.Selection = 1024;
	TypedState.bAllowCustomTextures = true;
	TypedState.bUseCustomTextures = false;
	FInstancedPropertyBag State;
	TestTrue(TEXT("Add typed texture-selection state"), State.AddProperty(SelectionProperty, EPropertyBagPropertyType::Struct,
		FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Set high-valued preset selection"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);

	const TStrongObjectPtr<UTexture2D> ParentTextureB0 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> ParentTextureC0 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> ParentTextureB1 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> ParentTextureC1 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> PresetTextureA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureA0 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureB0 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureC0 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureD0 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureA1 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureB1 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureC1 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> StaleTextureD1 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> UnrelatedTexture0 = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> UnrelatedTexture1 = MakeTestTexture();
	const TStrongObjectPtr<UMaterialInstanceConstant> ParentMaterial0 = MakeTestParentMaterial();
	const TStrongObjectPtr<UMaterialInstanceConstant> ParentMaterial1 = MakeTestParentMaterial();
	SetParentTexture(ParentMaterial0.Get(), ParameterB, ParentTextureB0.Get());
	SetParentTexture(ParentMaterial0.Get(), ParameterC, ParentTextureC0.Get());
	SetParentTexture(ParentMaterial1.Get(), ParameterB, ParentTextureB1.Get());
	SetParentTexture(ParentMaterial1.Get(), ParameterC, ParentTextureC1.Get());
	ParentMaterial0->PostEditChange();
	ParentMaterial1->PostEditChange();
	const TStrongObjectPtr<UMaterialInstanceDynamic> Material0 = MakeTestMaterial(ParentMaterial0.Get());
	const TStrongObjectPtr<UMaterialInstanceDynamic> Material1 = MakeTestMaterial(ParentMaterial1.Get());
	Material0->SetTextureParameterValue(ParameterA, StaleTextureA0.Get());
	Material0->SetTextureParameterValue(ParameterB, StaleTextureB0.Get());
	Material0->SetTextureParameterValue(ParameterC, StaleTextureC0.Get());
	Material0->SetTextureParameterValue(ParameterD, StaleTextureD0.Get());
	Material0->SetTextureParameterValue(UnrelatedParameter, UnrelatedTexture0.Get());
	Material1->SetTextureParameterValue(ParameterA, StaleTextureA1.Get());
	Material1->SetTextureParameterValue(ParameterB, StaleTextureB1.Get());
	Material1->SetTextureParameterValue(ParameterC, StaleTextureC1.Get());
	Material1->SetTextureParameterValue(ParameterD, StaleTextureD1.Get());
	Material1->SetTextureParameterValue(UnrelatedParameter, UnrelatedTexture1.Get());
	const TArray<FCharacterMaterialEditTarget> Targets{
		MakeTestTarget(SlotA, Material0.Get()),
		MakeTestTarget(SlotB, Material1.Get())
	};

	const TStrongObjectPtr<UCharacterMaterialEditTextureSelectionMappings> MappingGroup(
		NewObject<UCharacterMaterialEditTextureSelectionMappings>(GetTransientPackage()));
	FCharacterMaterialEditTextureSelectionMapping& Mapping = MappingGroup->Mappings.AddDefaulted_GetRef();
	AddTextureSelectionMapping(Mapping, SelectionProperty, ParameterNames, Slots);
	TestTrue(TEXT("Preset-only mapping has no custom texture bindings"), Mapping.CustomTextureBindings.IsEmpty());
	FCharacterMaterialTextureSelection& Preset = Mapping.TextureSelections.AddDefaulted_GetRef();
	Preset.PropertyValue = 1024;
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetTextureA.Get()));
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>());
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(FSoftObjectPath(TEXT("/Game/Textures/MissingPreset.MissingPreset"))));
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(FSoftObjectPath(TEXT("/Game/Textures/MissingDefault.MissingDefault"))));

	const UCharacterMaterialEditMapping* MappingBase = MappingGroup.Get();
	MappingBase->Apply(FCharacterMaterialEditApplyContext{ State.GetValue(), Targets });
	TestTrue(TEXT("Selection above 255 applies its matching preset texture"),
		Material0->K2_GetTextureParameterValue(ParameterA) == PresetTextureA.Get());
	TestTrue(TEXT("Null preset texture restores first slot's distinct parent texture"),
		Material0->K2_GetTextureParameterValue(ParameterB) == ParentTextureB0.Get());
	TestTrue(TEXT("Null preset texture restores second slot's distinct parent texture"),
		Material1->K2_GetTextureParameterValue(ParameterB) == ParentTextureB1.Get());
	TestTrue(TEXT("Missing preset asset restores first slot's parent texture"),
		Material0->K2_GetTextureParameterValue(ParameterC) == ParentTextureC0.Get());
	TestTrue(TEXT("Missing preset asset restores second slot's parent texture"),
		Material1->K2_GetTextureParameterValue(ParameterC) == ParentTextureC1.Get());
	TestTrue(TEXT("Preset application leaves unrelated parameter on first slot untouched"),
		Material0->K2_GetTextureParameterValue(UnrelatedParameter) == UnrelatedTexture0.Get());
	TestTrue(TEXT("Preset application leaves unrelated parameter on second slot untouched"),
		Material1->K2_GetTextureParameterValue(UnrelatedParameter) == UnrelatedTexture1.Get());
	TestTrue(TEXT("Missing preset asset without parent texture drops its override"),
		Material0->K2_GetTextureParameterValue(ParameterD) == nullptr);
	TestTrue(TEXT("Missing preset asset without parent texture drops its override on second slot"),
		Material1->K2_GetTextureParameterValue(ParameterD) == nullptr);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionReconcileStateTest,
	"CharacterEditTools.MaterialTextureSelection.ReconcileState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionReconcileStateTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName GroupName(TEXT("TextureSettings"));
	const FName SelectionName(TEXT("SelectionState"));
	const FName UnrelatedValueName(TEXT("UnrelatedValue"));
	const FName ConfiguredAName(TEXT("ConfiguredA"));
	const FName ConfiguredBName(TEXT("ConfiguredB"));
	const FName ConfiguredCName(TEXT("ConfiguredC"));
	const FName RemovedName(TEXT("RemovedFromConfig"));
	const TSoftObjectPtr<UTexture> ConfiguredATexture = MakeTestSoftTexture(TEXT("/Game/Textures/ConfiguredA.ConfiguredA"));
	const TSoftObjectPtr<UTexture> ConfiguredBTexture = MakeTestSoftTexture(TEXT("/Game/Textures/ConfiguredB.ConfiguredB"));
	const TSoftObjectPtr<UTexture> DuplicateBTexture = MakeTestSoftTexture(TEXT("/Game/Textures/DuplicateB.DuplicateB"));
	const TSoftObjectPtr<UTexture> ConfiguredCTexture = MakeTestSoftTexture(TEXT("/Game/Textures/ConfiguredC.ConfiguredC"));
	const TSoftObjectPtr<UTexture> UnnamedTexture = MakeTestSoftTexture(TEXT("/Game/Textures/Unnamed.Unnamed"));
	const TSoftObjectPtr<UTexture> SavedAOverride = MakeTestSoftTexture(TEXT("/Game/Textures/SavedAOverride.SavedAOverride"));
	const TSoftObjectPtr<UTexture> RemovedTexture = MakeTestSoftTexture(TEXT("/Game/Textures/Removed.Removed"));

	FInstancedPropertyBag GroupSchema;
	TestTrue(TEXT("Create nested grouping schema"), GroupSchema.AddProperty(SelectionName, EPropertyBagPropertyType::Struct,
		FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);

	const TStrongObjectPtr<UCharacterMaterialEditConfig> Config(NewObject<UCharacterMaterialEditConfig>(GetTransientPackage()));
	TestTrue(TEXT("Add grouping struct to config schema"), Config->CustomPropertiesStruct.AddProperty(GroupName,
		EPropertyBagPropertyType::Struct, GroupSchema.GetPropertyBagStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add unrelated scalar to config schema"), Config->CustomPropertiesStruct.AddProperty(UnrelatedValueName,
		EPropertyBagPropertyType::Int32) == EPropertyBagAlterationResult::Success);

	FCharacterMaterialEditTextureSelectionState ConfiguredState;
	ConfiguredState.Selection = 5;
	ConfiguredState.bAllowCustomTextures = true;
	ConfiguredState.bUseCustomTextures = false;
	FCharacterMaterialEditCustomTexture& ConfiguredA = ConfiguredState.CustomTextures.AddDefaulted_GetRef();
	ConfiguredA.TextureName = ConfiguredAName;
	ConfiguredA.DefaultTexture = ConfiguredATexture;
	FCharacterMaterialEditCustomTexture& ConfiguredB = ConfiguredState.CustomTextures.AddDefaulted_GetRef();
	ConfiguredB.TextureName = ConfiguredBName;
	ConfiguredB.DefaultTexture = ConfiguredBTexture;
	FCharacterMaterialEditCustomTexture& DuplicateB = ConfiguredState.CustomTextures.AddDefaulted_GetRef();
	DuplicateB.TextureName = ConfiguredBName;
	DuplicateB.DefaultTexture = DuplicateBTexture;
	FCharacterMaterialEditCustomTexture& ConfiguredC = ConfiguredState.CustomTextures.AddDefaulted_GetRef();
	ConfiguredC.TextureName = ConfiguredCName;
	ConfiguredC.DefaultTexture = ConfiguredCTexture;
	FCharacterMaterialEditCustomTexture& Unnamed = ConfiguredState.CustomTextures.AddDefaulted_GetRef();
	Unnamed.DefaultTexture = UnnamedTexture;
	TestTrue(TEXT("Seed nested configured state"), SetNestedTextureSelectionState(Config->CustomPropertiesStruct,
		GroupName, SelectionName, ConfiguredState));
	TestTrue(TEXT("Set config's unrelated scalar"), Config->CustomPropertiesStruct.SetValueInt32(UnrelatedValueName, 123) == EPropertyBagResult::Success);

	FInstancedPropertyBag PersistedState = Config->CustomPropertiesStruct;
	FCharacterMaterialEditTextureSelectionState SavedState;
	SavedState.Selection = 73;
	SavedState.bAllowCustomTextures = false;
	SavedState.bUseCustomTextures = true;
	FCharacterMaterialEditCustomTexture& SavedA = SavedState.CustomTextures.AddDefaulted_GetRef();
	SavedA.TextureName = ConfiguredAName;
	SavedA.DefaultTexture = SavedAOverride;
	FCharacterMaterialEditCustomTexture& SavedC = SavedState.CustomTextures.AddDefaulted_GetRef();
	SavedC.TextureName = ConfiguredCName;
	// An explicit null override is meaningful: reconciliation must not restore the config default.
	FCharacterMaterialEditCustomTexture& Removed = SavedState.CustomTextures.AddDefaulted_GetRef();
	Removed.TextureName = RemovedName;
	Removed.DefaultTexture = RemovedTexture;
	SavedState.CustomTextures.AddDefaulted();
	TestTrue(TEXT("Seed nested saved state"), SetNestedTextureSelectionState(PersistedState, GroupName, SelectionName, SavedState));
	TestTrue(TEXT("Set persisted unrelated scalar"), PersistedState.SetValueInt32(UnrelatedValueName, 456) == EPropertyBagResult::Success);
	TestTrue(TEXT("Config and persisted bags start with the same schema"), PersistedState.HasSameLayout(Config->CustomPropertiesStruct));

	TestTrue(TEXT("Reconcile adds missing names and removes obsolete entries"), Config->ReconcileState(PersistedState));
	const FCharacterMaterialEditTextureSelectionState* ReconciledState = FindNestedTextureSelectionState(PersistedState, GroupName, SelectionName);
	TestNotNull(TEXT("Nested selection state remains readable"), ReconciledState);
	if (ReconciledState)
	{
		TestEqual(TEXT("Keep only the configured named texture entries"), ReconciledState->CustomTextures.Num(), 3);
		TestEqual(TEXT("Preserve saved selection"), ReconciledState->Selection, 73);
		TestFalse(TEXT("Preserve saved allow-custom flag"), ReconciledState->bAllowCustomTextures);
		TestTrue(TEXT("Preserve saved use-custom flag"), ReconciledState->bUseCustomTextures);

		const FCharacterMaterialEditCustomTexture* SavedAAfterReconcile =
			Algo::FindBy(ReconciledState->CustomTextures, ConfiguredAName, &FCharacterMaterialEditCustomTexture::TextureName);
		TestNotNull(TEXT("Keep existing configured entry"), SavedAAfterReconcile);
		if (SavedAAfterReconcile)
		{
			TestTrue(TEXT("Preserve saved texture override instead of config default"), SavedAAfterReconcile->DefaultTexture.ToSoftObjectPath() == SavedAOverride.ToSoftObjectPath());
		}

		const FCharacterMaterialEditCustomTexture* SavedCAfterReconcile =
			Algo::FindBy(ReconciledState->CustomTextures, ConfiguredCName, &FCharacterMaterialEditCustomTexture::TextureName);
		TestNotNull(TEXT("Keep explicit null override for a configured name"), SavedCAfterReconcile);
		if (SavedCAfterReconcile)
		{
			TestTrue(TEXT("Do not replace explicit null override with configured default"), SavedCAfterReconcile->DefaultTexture.IsNull());
		}

		const FCharacterMaterialEditCustomTexture* AddedBAfterReconcile =
			Algo::FindBy(ReconciledState->CustomTextures, ConfiguredBName, &FCharacterMaterialEditCustomTexture::TextureName);
		TestNotNull(TEXT("Append configured missing name"), AddedBAfterReconcile);
		if (AddedBAfterReconcile)
		{
			TestTrue(TEXT("Copy first matching configured soft reference without loading"), AddedBAfterReconcile->DefaultTexture.ToSoftObjectPath() == ConfiguredBTexture.ToSoftObjectPath());
			TestFalse(TEXT("Unresolved configured soft reference remains unloaded"), AddedBAfterReconcile->DefaultTexture.IsLoaded());
		}

		TestNull(TEXT("Remove saved entries no longer in the config"),
			Algo::FindBy(ReconciledState->CustomTextures, RemovedName, &FCharacterMaterialEditCustomTexture::TextureName));
		TestNull(TEXT("Remove unnamed saved entries and ignore unnamed defaults"),
			Algo::FindBy(ReconciledState->CustomTextures, NAME_None, &FCharacterMaterialEditCustomTexture::TextureName));
	}
	TestEqual(TEXT("Preserve unrelated persisted scalar"), PersistedState.GetValueInt32(UnrelatedValueName).GetValue(), 456);

	const FCharacterMaterialEditTextureSelectionState* ConfigStateAfterReconcile = FindNestedTextureSelectionState(Config->CustomPropertiesStruct, GroupName, SelectionName);
	TestNotNull(TEXT("Config state remains readable"), ConfigStateAfterReconcile);
	if (ConfigStateAfterReconcile)
	{
		TestEqual(TEXT("Do not mutate config texture defaults"), ConfigStateAfterReconcile->CustomTextures.Num(), 5);
	}
	TestFalse(TEXT("Reconciliation is idempotent"), Config->ReconcileState(PersistedState));

	ConfiguredState.CustomTextures.Reset();
	TestTrue(TEXT("Remove all configured texture entries"), SetNestedTextureSelectionState(Config->CustomPropertiesStruct,
		GroupName, SelectionName, ConfiguredState));
	TestTrue(TEXT("Removing entries alone reports a change"), Config->ReconcileState(PersistedState));
	const FCharacterMaterialEditTextureSelectionState* ClearedState = FindNestedTextureSelectionState(PersistedState, GroupName, SelectionName);
	TestNotNull(TEXT("Selection state survives an empty texture definition"), ClearedState);
	if (ClearedState)
	{
		TestTrue(TEXT("An empty definition clears saved custom texture entries"), ClearedState->CustomTextures.IsEmpty());
		TestEqual(TEXT("Removing entries preserves the selected preset"), ClearedState->Selection, 73);
		TestFalse(TEXT("Removing entries preserves the allow-custom flag"), ClearedState->bAllowCustomTextures);
		TestTrue(TEXT("Removing entries preserves the use-custom flag"), ClearedState->bUseCustomTextures);
	}
	TestFalse(TEXT("Reconciliation after removal is idempotent"), Config->ReconcileState(PersistedState));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionReconcileMigrationTest,
	"CharacterEditTools.MaterialTextureSelection.ReconcileMigration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionReconcileMigrationTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName SelectionName(TEXT("SelectionState"));
	const FName KeepValueName(TEXT("KeepValue"));
	const FName ConfigOnlyName(TEXT("ConfigOnly"));
	const FName ExistingName(TEXT("ExistingTexture"));
	const FName RemovedName(TEXT("RemovedTexture"));
	const FName AddedName(TEXT("AddedTexture"));
	const TSoftObjectPtr<UTexture> SavedOverride = MakeTestSoftTexture(TEXT("/Game/Textures/MigrationOverride.MigrationOverride"));
	const TSoftObjectPtr<UTexture> ConfiguredDefault = MakeTestSoftTexture(TEXT("/Game/Textures/MigrationDefault.MigrationDefault"));

	const TStrongObjectPtr<UCharacterMaterialEditConfig> Config(NewObject<UCharacterMaterialEditConfig>(GetTransientPackage()));
	FInstancedPropertyBag PersistedState;
	TestTrue(TEXT("Add persisted selection struct"), PersistedState.AddProperty(SelectionName, EPropertyBagPropertyType::Struct,
		FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Add persisted scalar"), PersistedState.AddProperty(KeepValueName, EPropertyBagPropertyType::Int32) == EPropertyBagAlterationResult::Success);

	FCharacterMaterialEditTextureSelectionState SavedState;
	SavedState.Selection = 19;
	SavedState.bAllowCustomTextures = true;
	SavedState.bUseCustomTextures = true;
	FCharacterMaterialEditCustomTexture& Existing = SavedState.CustomTextures.AddDefaulted_GetRef();
	Existing.TextureName = ExistingName;
	Existing.DefaultTexture = SavedOverride;
	FCharacterMaterialEditCustomTexture& Removed = SavedState.CustomTextures.AddDefaulted_GetRef();
	Removed.TextureName = RemovedName;
	TestTrue(TEXT("Set persisted selection value"), PersistedState.SetValueStruct(SelectionName, SavedState) == EPropertyBagResult::Success);
	TestTrue(TEXT("Set persisted scalar value"), PersistedState.SetValueInt32(KeepValueName, 91) == EPropertyBagResult::Success);

	Config->CustomPropertiesStruct = PersistedState;
	TestTrue(TEXT("Add config-only schema field to require migration"), Config->CustomPropertiesStruct.AddProperty(ConfigOnlyName,
		EPropertyBagPropertyType::Bool) == EPropertyBagAlterationResult::Success);
	const bool bConfigOnlyDefault = true;
	TestTrue(TEXT("Set migrated config-only field"), Config->CustomPropertiesStruct.SetValueBool(ConfigOnlyName, bConfigOnlyDefault) == EPropertyBagResult::Success);
	FCharacterMaterialEditTextureSelectionState ConfigState = SavedState;
	ConfigState.CustomTextures.RemoveAt(1);
	ConfigState.CustomTextures[0].DefaultTexture = MakeTestSoftTexture(TEXT("/Game/Textures/ConfigExisting.ConfigExisting"));
	FCharacterMaterialEditCustomTexture& Added = ConfigState.CustomTextures.AddDefaulted_GetRef();
	Added.TextureName = AddedName;
	Added.DefaultTexture = ConfiguredDefault;
	TestTrue(TEXT("Set config's custom texture defaults"), Config->CustomPropertiesStruct.SetValueStruct(SelectionName, ConfigState) == EPropertyBagResult::Success);
	TestFalse(TEXT("Test begins with differing generated schema"), PersistedState.HasSameLayout(Config->CustomPropertiesStruct));

	TestTrue(TEXT("Schema migration and texture append report a change"), Config->ReconcileState(PersistedState));
	TestTrue(TEXT("Persisted bag adopts config schema"), PersistedState.HasSameLayout(Config->CustomPropertiesStruct));
	TestEqual(TEXT("Migration preserves existing scalar"), PersistedState.GetValueInt32(KeepValueName).GetValue(), 91);
	TestTrue(TEXT("Migration seeds newly added config field"), PersistedState.GetValueBool(ConfigOnlyName).GetValue());
	TValueOrError<FStructView, EPropertyBagResult> MigratedStateValue = PersistedState.GetValueStruct(SelectionName,
		FCharacterMaterialEditTextureSelectionState::StaticStruct());
	TestTrue(TEXT("Read migrated texture-selection state"), MigratedStateValue.IsValid());
	if (MigratedStateValue.IsValid())
	{
		const FCharacterMaterialEditTextureSelectionState* MigratedState = MigratedStateValue.GetValue().GetPtr<FCharacterMaterialEditTextureSelectionState>();
		TestNotNull(TEXT("Migrated state has expected type"), MigratedState);
		if (MigratedState)
		{
			TestEqual(TEXT("Migration preserves selection"), MigratedState->Selection, 19);
			TestTrue(TEXT("Migration preserves allow-custom flag"), MigratedState->bAllowCustomTextures);
			TestTrue(TEXT("Migration preserves use-custom flag"), MigratedState->bUseCustomTextures);
			TestEqual(TEXT("Migration retains configured entries and removes obsolete names"), MigratedState->CustomTextures.Num(), 2);
			const FCharacterMaterialEditCustomTexture* Preserved =
				Algo::FindBy(MigratedState->CustomTextures, ExistingName, &FCharacterMaterialEditCustomTexture::TextureName);
			TestNotNull(TEXT("Preserve existing entry during migration"), Preserved);
			if (Preserved)
			{
				TestTrue(TEXT("Preserve saved override during migration"), Preserved->DefaultTexture.ToSoftObjectPath() == SavedOverride.ToSoftObjectPath());
			}
			TestNull(TEXT("Remove obsolete saved entry during migration"),
				Algo::FindBy(MigratedState->CustomTextures, RemovedName, &FCharacterMaterialEditCustomTexture::TextureName));
			const FCharacterMaterialEditCustomTexture* Appended =
				Algo::FindBy(MigratedState->CustomTextures, AddedName, &FCharacterMaterialEditCustomTexture::TextureName);
			TestNotNull(TEXT("Append configured texture after migration"), Appended);
			if (Appended)
			{
				TestTrue(TEXT("Appended migrated texture keeps soft path"), Appended->DefaultTexture.ToSoftObjectPath() == ConfiguredDefault.ToSoftObjectPath());
			}
		}
	}
	TestFalse(TEXT("Migrated reconciliation is idempotent"), Config->ReconcileState(PersistedState));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionReconcileUninitializedTest,
	"CharacterEditTools.MaterialTextureSelection.ReconcileUninitialized",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionReconcileUninitializedTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const TStrongObjectPtr<UCharacterMaterialEditConfig> EmptyConfig(NewObject<UCharacterMaterialEditConfig>(GetTransientPackage()));
	FInstancedPropertyBag InitializedState;
	TestTrue(TEXT("Add value to state tested against empty config"), InitializedState.AddProperty(TEXT("Unchanged"),
		EPropertyBagPropertyType::Int32) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Set value in state tested against empty config"), InitializedState.SetValueInt32(TEXT("Unchanged"), 27) == EPropertyBagResult::Success);
	TestFalse(TEXT("Empty config is a no-op"), EmptyConfig->ReconcileState(InitializedState));
	TestEqual(TEXT("Empty config leaves persisted value untouched"), InitializedState.GetValueInt32(TEXT("Unchanged")).GetValue(), 27);

	const TStrongObjectPtr<UCharacterMaterialEditConfig> InitializedConfig(NewObject<UCharacterMaterialEditConfig>(GetTransientPackage()));
	TestTrue(TEXT("Initialize config schema"), InitializedConfig->CustomPropertiesStruct.AddProperty(TEXT("Configured"),
		EPropertyBagPropertyType::Int32) == EPropertyBagAlterationResult::Success);
	FInstancedPropertyBag EmptyState;
	TestFalse(TEXT("Uninitialized persisted state is not first-use seeded here"), InitializedConfig->ReconcileState(EmptyState));
	TestTrue(TEXT("Uninitialized persisted bag remains uninitialized"), EmptyState.GetPropertyBagStruct() == nullptr);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionCustomModePresetCleanupTest,
	"CharacterEditTools.MaterialTextureSelection.CustomModePresetCleanup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionCustomModePresetCleanupTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName SelectionProperty = GET_MEMBER_NAME_CHECKED(FCharacterMaterialEditTextureSelectionState, Selection);
	const FName BaseColorParameter(TEXT("BaseColor"));
	const FName NormalParameter(TEXT("Normal"));
	const FName AllSlotsParameter(TEXT("Mask"));
	const FName BaseColorTextureName(TEXT("CustomBaseColor"));
	const FName InvalidTextureName(TEXT("InvalidNormal"));
	const FName AllSlotsTextureName(TEXT("AllSlotsCustom"));
	const FCharacterMaterialMeshSlot SlotA = MakeTestSlot(TEXT("MeshA"), TEXT("SlotA"));
	const FCharacterMaterialMeshSlot SlotB = MakeTestSlot(TEXT("MeshB"), TEXT("SlotB"));
	const TArray<FName> ParameterNames{ BaseColorParameter, NormalParameter, AllSlotsParameter };
	const TArray<FCharacterMaterialMeshSlot> Slots{ SlotA, SlotB };

	const TStrongObjectPtr<UTexture2D> ParentBaseColorA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> ParentNormalA = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> ParentBaseColorB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> ParentNormalB = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> PresetBaseColor = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> PresetNormal = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> CustomBaseColor = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> InvalidNormal = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> AllSlotsCustom = MakeTestTexture();
	const TStrongObjectPtr<UMaterialInstanceConstant> ParentMaterialA = MakeTestParentMaterial();
	const TStrongObjectPtr<UMaterialInstanceConstant> ParentMaterialB = MakeTestParentMaterial();
	SetParentTexture(ParentMaterialA.Get(), BaseColorParameter, ParentBaseColorA.Get());
	SetParentTexture(ParentMaterialA.Get(), NormalParameter, ParentNormalA.Get());
	SetParentTexture(ParentMaterialB.Get(), BaseColorParameter, ParentBaseColorB.Get());
	SetParentTexture(ParentMaterialB.Get(), NormalParameter, ParentNormalB.Get());
	ParentMaterialA->PostEditChange();
	ParentMaterialB->PostEditChange();

	const TStrongObjectPtr<UMaterialInstanceDynamic> ReusedMaterialA = MakeTestMaterial(ParentMaterialA.Get());
	const TStrongObjectPtr<UMaterialInstanceDynamic> ReusedMaterialB = MakeTestMaterial(ParentMaterialB.Get());
	const TStrongObjectPtr<UMaterialInstanceDynamic> FreshMaterialA = MakeTestMaterial(ParentMaterialA.Get());
	const TStrongObjectPtr<UMaterialInstanceDynamic> FreshMaterialB = MakeTestMaterial(ParentMaterialB.Get());
	const TArray<FCharacterMaterialEditTarget> ReusedTargets{
		MakeTestTarget(SlotA, ReusedMaterialA.Get()), MakeTestTarget(SlotB, ReusedMaterialB.Get())
	};
	const TArray<FCharacterMaterialEditTarget> FreshTargets{
		MakeTestTarget(SlotA, FreshMaterialA.Get()), MakeTestTarget(SlotB, FreshMaterialB.Get())
	};

	FCharacterMaterialEditTextureSelectionState TypedState;
	TypedState.Selection = 1;
	TypedState.bAllowCustomTextures = true;
	FCharacterMaterialEditCustomTexture& BaseColorDefault = TypedState.CustomTextures.AddDefaulted_GetRef();
	BaseColorDefault.TextureName = BaseColorTextureName;
	BaseColorDefault.DefaultTexture = TSoftObjectPtr<UTexture>(CustomBaseColor.Get());
	FCharacterMaterialEditCustomTexture& InvalidDefault = TypedState.CustomTextures.AddDefaulted_GetRef();
	InvalidDefault.TextureName = InvalidTextureName;
	InvalidDefault.DefaultTexture = TSoftObjectPtr<UTexture>(InvalidNormal.Get());
	FCharacterMaterialEditCustomTexture& AllSlotsDefault = TypedState.CustomTextures.AddDefaulted_GetRef();
	AllSlotsDefault.TextureName = AllSlotsTextureName;
	AllSlotsDefault.DefaultTexture = TSoftObjectPtr<UTexture>(AllSlotsCustom.Get());
	FInstancedPropertyBag State;
	TestTrue(TEXT("Add typed selection state"), State.AddProperty(SelectionProperty, EPropertyBagPropertyType::Struct,
		FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Set initial preset state"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);

	const TStrongObjectPtr<UCharacterMaterialEditTextureSelectionMappings> MappingGroup(
		NewObject<UCharacterMaterialEditTextureSelectionMappings>(GetTransientPackage()));
	FCharacterMaterialEditTextureSelectionMapping& Mapping = MappingGroup->Mappings.AddDefaulted_GetRef();
	AddTextureSelectionMapping(Mapping, SelectionProperty, ParameterNames, Slots);
	FCharacterMaterialTextureSelection& Preset = Mapping.TextureSelections.AddDefaulted_GetRef();
	Preset.PropertyValue = 1;
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetBaseColor.Get()));
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetNormal.Get()));
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetBaseColor.Get()));
	FCharacterMaterialCustomTextureBinding& BaseColorBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	BaseColorBinding.TargetMaterialSlotIndex = 0;
	BaseColorBinding.TextureName = BaseColorTextureName;
	BaseColorBinding.MaterialParameter = BaseColorParameter;
	FCharacterMaterialCustomTextureBinding& AllSlotsBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	AllSlotsBinding.TextureName = AllSlotsTextureName;
	AllSlotsBinding.MaterialParameter = AllSlotsParameter;
	TestEqual(TEXT("All-slots binding uses INDEX_NONE"), AllSlotsBinding.TargetMaterialSlotIndex, INDEX_NONE);
	FCharacterMaterialCustomTextureBinding& InvalidBinding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	InvalidBinding.TargetMaterialSlotIndex = Slots.Num();
	InvalidBinding.TextureName = InvalidTextureName;
	InvalidBinding.MaterialParameter = NormalParameter;

	const UCharacterMaterialEditMapping* MappingBase = MappingGroup.Get();
	MappingBase->Apply(FCharacterMaterialEditApplyContext{ State.GetValue(), ReusedTargets });
	TestTrue(TEXT("Preset writes BaseColor on the first reused MID"), ReusedMaterialA->K2_GetTextureParameterValue(BaseColorParameter) == PresetBaseColor.Get());
	TestTrue(TEXT("Preset writes Normal on the second reused MID"), ReusedMaterialB->K2_GetTextureParameterValue(NormalParameter) == PresetNormal.Get());

	TypedState.bUseCustomTextures = true;
	TestTrue(TEXT("Enable custom texture mode"), State.SetValueStruct(SelectionProperty, TypedState) == EPropertyBagResult::Success);
	MappingBase->Apply(FCharacterMaterialEditApplyContext{ State.GetValue(), ReusedTargets });
	MappingBase->Apply(FCharacterMaterialEditApplyContext{ State.GetValue(), FreshTargets });

	TestTrue(TEXT("Slot-zero binding retains custom BaseColor on reused MID"), ReusedMaterialA->K2_GetTextureParameterValue(BaseColorParameter) == CustomBaseColor.Get());
	TestTrue(TEXT("Slot-zero binding retains custom BaseColor on fresh MID"), FreshMaterialA->K2_GetTextureParameterValue(BaseColorParameter) == CustomBaseColor.Get());
	TestTrue(TEXT("Slot-zero binding does not cover slot one BaseColor"), ReusedMaterialB->K2_GetTextureParameterValue(BaseColorParameter) == ParentBaseColorB.Get());
	TestTrue(TEXT("Uncovered Normal restores each slot's own parent texture"), ReusedMaterialA->K2_GetTextureParameterValue(NormalParameter) == ParentNormalA.Get()
		&& ReusedMaterialB->K2_GetTextureParameterValue(NormalParameter) == ParentNormalB.Get());
	TestTrue(TEXT("Invalid indexed Normal binding does not cover either slot"), ReusedMaterialA->K2_GetTextureParameterValue(NormalParameter) != InvalidNormal.Get()
		&& ReusedMaterialB->K2_GetTextureParameterValue(NormalParameter) != InvalidNormal.Get());
	TestTrue(TEXT("INDEX_NONE binding applies custom texture to both slots"), ReusedMaterialA->K2_GetTextureParameterValue(AllSlotsParameter) == AllSlotsCustom.Get()
		&& ReusedMaterialB->K2_GetTextureParameterValue(AllSlotsParameter) == AllSlotsCustom.Get());
	TestTrue(TEXT("Custom-mode reused MIDs match fresh-pipeline BaseColor values"), ReusedMaterialA->K2_GetTextureParameterValue(BaseColorParameter) == FreshMaterialA->K2_GetTextureParameterValue(BaseColorParameter)
		&& ReusedMaterialB->K2_GetTextureParameterValue(BaseColorParameter) == FreshMaterialB->K2_GetTextureParameterValue(BaseColorParameter));
	TestTrue(TEXT("Custom-mode reused MIDs match fresh-pipeline per-parent Normal values"), ReusedMaterialA->K2_GetTextureParameterValue(NormalParameter) == FreshMaterialA->K2_GetTextureParameterValue(NormalParameter)
		&& ReusedMaterialB->K2_GetTextureParameterValue(NormalParameter) == FreshMaterialB->K2_GetTextureParameterValue(NormalParameter));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterMaterialTextureSelectionSkippedParametersTest,
	"CharacterEditTools.MaterialTextureSelection.SkippedParameters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FCharacterMaterialTextureSelectionSkippedParametersTest::RunTest(const FString& Parameters)
{
	using namespace UE::CharacterMaterialTextureSelectionTests::Private;

	const FName SelectionProperty(TEXT("Selection"));
	const FName WrittenParameter(TEXT("WrittenParameter"));
	const FName SkippedParameter(TEXT("SkippedParameter"));
	const FName SkippedSwitch(TEXT("SkippedSwitch"));
	const FCharacterMaterialMeshSlot Slot = MakeTestSlot(TEXT("Mesh"), TEXT("Slot"));
	const TArray<FName> ParameterNames{ WrittenParameter, SkippedParameter };
	const TArray<FCharacterMaterialMeshSlot> Slots{ Slot };

	FCharacterMaterialEditTextureSelectionState SelectionState;
	SelectionState.Selection = 1;
	SelectionState.bAllowCustomTextures = true;
	const TStrongObjectPtr<UTexture2D> CustomTexture = MakeTestTexture();
	FCharacterMaterialEditCustomTexture& Custom = SelectionState.CustomTextures.AddDefaulted_GetRef();
	Custom.TextureName = TEXT("Custom");
	Custom.DefaultTexture = TSoftObjectPtr<UTexture>(CustomTexture.Get());

	FInstancedPropertyBag State;
	TestTrue(TEXT("Add texture-selection state"), State.AddProperty(SelectionProperty, EPropertyBagPropertyType::Struct,
		FCharacterMaterialEditTextureSelectionState::StaticStruct()) == EPropertyBagAlterationResult::Success);
	TestTrue(TEXT("Set preset-mode state"), State.SetValueStruct(SelectionProperty, SelectionState) == EPropertyBagResult::Success);

	const TStrongObjectPtr<UTexture2D> OverrideTexture = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> PresetWrittenTexture = MakeTestTexture();
	const TStrongObjectPtr<UTexture2D> PresetSkippedTexture = MakeTestTexture();
	const TStrongObjectPtr<UMaterialInstanceDynamic> Material = MakeTestMaterial();
	Material->SetTextureParameterValue(SkippedParameter, OverrideTexture.Get());
	Material->SetScalarParameterValue(SkippedSwitch, 0.5f);

	FCharacterMaterialEditTarget Target = MakeTestTarget(Slot, Material.Get());
	Target.SkippedParameters = { SkippedParameter, SkippedSwitch };
	const TArray<FCharacterMaterialEditTarget> Targets{ Target };

	const TStrongObjectPtr<UCharacterMaterialEditTextureSelectionMappings> MappingGroup(
		NewObject<UCharacterMaterialEditTextureSelectionMappings>(GetTransientPackage()));
	FCharacterMaterialEditTextureSelectionMapping& Mapping = MappingGroup->Mappings.AddDefaulted_GetRef();
	AddTextureSelectionMapping(Mapping, SelectionProperty, ParameterNames, Slots);
	FCharacterMaterialCustomTextureBinding& Binding = Mapping.CustomTextureBindings.AddDefaulted_GetRef();
	Binding.TextureName = TEXT("Custom");
	Binding.MaterialParameter = SkippedParameter;
	Binding.CustomTextureSwitchParameter = SkippedSwitch;
	FCharacterMaterialTextureSelection& Preset = Mapping.TextureSelections.AddDefaulted_GetRef();
	Preset.PropertyValue = 1;
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetWrittenTexture.Get()));
	Preset.MaterialParameterValues.Add(TSoftObjectPtr<UTexture2D>(PresetSkippedTexture.Get()));

	const UCharacterMaterialEditMapping* MappingBase = MappingGroup.Get();
	const FCharacterMaterialEditApplyContext Context{ State.GetValue(), Targets };
	MappingBase->Apply(Context);
	TestTrue(TEXT("Preset writes unskipped parameters"), Material->K2_GetTextureParameterValue(WrittenParameter) == PresetWrittenTexture.Get());
	TestTrue(TEXT("Preset leaves skipped parameters untouched"), Material->K2_GetTextureParameterValue(SkippedParameter) == OverrideTexture.Get());
	TestEqual(TEXT("Binding reset leaves skipped switches untouched"), Material->K2_GetScalarParameterValue(SkippedSwitch), 0.5f);

	SelectionState.bUseCustomTextures = true;
	TestTrue(TEXT("Set custom-mode state"), State.SetValueStruct(SelectionProperty, SelectionState) == EPropertyBagResult::Success);
	MappingBase->Apply(Context);
	TestTrue(TEXT("Custom bindings leave skipped parameters untouched"), Material->K2_GetTextureParameterValue(SkippedParameter) == OverrideTexture.Get());
	TestEqual(TEXT("Custom bindings leave skipped switches untouched"), Material->K2_GetScalarParameterValue(SkippedSwitch), 0.5f);
	TestTrue(TEXT("Custom-mode cleanup restores unskipped preset parameters"), Material->K2_GetTextureParameterValue(WrittenParameter) != PresetWrittenTexture.Get());
	return true;
}

#endif
