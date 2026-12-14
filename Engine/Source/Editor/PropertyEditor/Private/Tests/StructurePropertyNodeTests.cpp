// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/StructurePropertyNodeTests.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

#include "IDetailTreeNode.h"
#include "IPropertyRowGenerator.h"
#include "IStructureDataProvider.h"
#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorHelpers.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "StructurePropertyNode.h"
#include "Tests/EnsureScope.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"

namespace UE::PropertyEditor::Private::StructurePropertyNodeTests
{
	FStructurePropertyNodeTestBase& GetBase(const TSharedPtr<FStructOnScope>& Instance)
	{
		return *reinterpret_cast<FStructurePropertyNodeTestBase*>(Instance->GetStructMemory());
	}

	template<typename StructType>
	TSharedPtr<FStructOnScope> MakeInstance(int32 SharedValue, const TArray<int32>& SharedArray = {})
	{
		TSharedPtr<FStructOnScope> Instance = MakeShared<FStructOnScope>(StructType::StaticStruct());
		GetBase(Instance).SharedValue = SharedValue;
		GetBase(Instance).SharedArray = SharedArray;
		return Instance;
	}

	int32 GetSharedValue(const TSharedPtr<FStructOnScope>& Instance)
	{
		return GetBase(Instance).SharedValue;
	}

	class FUnfilteredStructProvider : public FStructOnScopeStructureDataProvider
	{
	public:
		explicit FUnfilteredStructProvider(const TArray<TSharedPtr<FStructOnScope>>& InInstances)
			: FStructOnScopeStructureDataProvider(InInstances)
			, Instances(InInstances)
		{
		}

		virtual bool IsValid() const override
		{
			return Instances.ContainsByPredicate([](const TSharedPtr<FStructOnScope>& Instance) { return Instance.IsValid() && Instance->GetStructMemory(); });
		}

		virtual const UStruct* GetBaseStructure() const override
		{
			return FStructurePropertyNodeTestBase::StaticStruct();
		}

		virtual void GetInstances(TArray<TSharedPtr<FStructOnScope>>& OutInstances, const UStruct* ExpectedBaseStructure) const override
		{
			OutInstances.Append(Instances);
		}

	private:
		TArray<TSharedPtr<FStructOnScope>> Instances;
	};

	void InitRootNode(TSharedRef<FStructurePropertyNode>& RootNode, const TSharedRef<IStructureDataProvider>& Provider)
	{
		RootNode->SetStructure(Provider);

		FPropertyNodeInitParams InitParams;
		RootNode->InitNode(InitParams);
	}

	TSharedPtr<FPropertyNode> MakeSharedValueNode(TSharedRef<FStructurePropertyNode>& OutRootNode, const TSharedRef<IStructureDataProvider>& Provider)
	{
		InitRootNode(OutRootNode, Provider);
		return OutRootNode->FindChildPropertyNode(GET_MEMBER_NAME_CHECKED(FStructurePropertyNodeTestBase, SharedValue), true);
	}

	TSharedRef<FStructurePropertyNode> MakeNodeWithoutCachedBaseStruct(const TSharedRef<IStructureDataProvider>& Provider)
	{
		TSharedRef<FStructurePropertyNode> Node = MakeShared<FStructurePropertyNode>();
		Node->SetStructure(Provider);
		return Node;
	}

	uint8* GetValueBaseAddressForObjectData(const FPropertyNode& Node)
	{
		uint8* const NoStartAddress = nullptr;
		constexpr bool bIsSparseData = false;
		constexpr bool bIsStruct = false;
		return Node.GetValueBaseAddress(NoStartAddress, bIsSparseData, bIsStruct);
	}

	bool ReadForMultipleSelection(FPropertyNode& Node, FReadAddressList& OutAddresses)
	{
		constexpr bool bRequiresSingleSelection = false;
		return Node.GetReadAddress(bRequiresSingleSelection, OutAddresses);
	}

	bool ReadUncached(const FStructurePropertyNode& RootNode, const FPropertyNode& Node, FReadAddressListData& OutAddresses, const bool bComparePropertyContents)
	{
		constexpr bool bRequiresSingleSelection = false;
		constexpr bool bObjectForceCompare = false;
		constexpr bool bArrayPropertiesCanDifferInSize = false;
		return RootNode.GetReadAddressUncached(Node, bRequiresSingleSelection, &OutAddresses, bComparePropertyContents, bObjectForceCompare, bArrayPropertiesCanDifferInSize);
	}

	bool ReadWithoutComparing(const FStructurePropertyNode& RootNode, const FPropertyNode& Node, FReadAddressListData& OutAddresses)
	{
		constexpr bool bComparePropertyContents = false;
		return ReadUncached(RootNode, Node, OutAddresses, bComparePropertyContents);
	}

	bool ReadComparing(const FStructurePropertyNode& RootNode, const FPropertyNode& Node, FReadAddressListData& OutAddresses)
	{
		constexpr bool bComparePropertyContents = true;
		return ReadUncached(RootNode, Node, OutAddresses, bComparePropertyContents);
	}

	TSharedPtr<IPropertyHandle> FindPropertyHandle(const TArray<TSharedRef<IDetailTreeNode>>& Nodes, FName PropertyName)
	{
		for (const TSharedRef<IDetailTreeNode>& Node : Nodes)
		{
			TSharedPtr<IPropertyHandle> Handle = Node->CreatePropertyHandle();
			if (Handle.IsValid() && Handle->GetProperty() && Handle->GetProperty()->GetFName() == PropertyName)
			{
				return Handle;
			}

			TArray<TSharedRef<IDetailTreeNode>> Children;
			constexpr bool bIgnoreVisibility = true;
			Node->GetChildren(Children, bIgnoreVisibility);
			if (TSharedPtr<IPropertyHandle> Found = FindPropertyHandle(Children, PropertyName))
			{
				return Found;
			}
		}
		return nullptr;
	}

	template<typename StructType>
	UStructurePropertyNodeTestInstancedStructOwner* MakeInstancedStructOwner(int32 SharedValue, const TArray<int32>& SharedArray)
	{
		StructType Struct;
		Struct.SharedValue = SharedValue;
		Struct.SharedArray = SharedArray;

		UStructurePropertyNodeTestInstancedStructOwner* Owner = NewObject<UStructurePropertyNodeTestInstancedStructOwner>(GetTransientPackage());
		Owner->Value = FInstancedStruct::Make(Struct);
		return Owner;
	}

	int32 GetSharedValue(const UStructurePropertyNodeTestInstancedStructOwner& Owner)
	{
		return Owner.Value.Get<FStructurePropertyNodeTestBase>().SharedValue;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStructurePropertyNodeMixedTypesTest,
	"PropertyEditor.StructurePropertyNode.MixedDerivedTypes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStructurePropertyNodeMixedTypesTest::RunTest(const FString& Parameters)
{
	using namespace UE::PropertyEditor::Private::StructurePropertyNodeTests;

	{
		TArray<TSharedPtr<FStructOnScope>> Instances = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5), MakeInstance<FStructurePropertyNodeTestDerivedB>(5) };
		TSharedRef<FStructurePropertyNode> RootNode = MakeShared<FStructurePropertyNode>();
		TSharedPtr<FPropertyNode> SharedValueNode = MakeSharedValueNode(RootNode, MakeShared<FStructOnScopeStructureDataProvider>(Instances));
		if (!TestNotNull(TEXT("SharedValue node exists for mixed derived types"), SharedValueNode.Get()))
		{
			return false;
		}

		FReadAddressList Addresses;
		TestTrue(TEXT("Same base value across different derived types is not 'Multiple Values'"), ReadForMultipleSelection(*SharedValueNode, Addresses));
		TestEqual(TEXT("One read address per instance"), Addresses.Num(), 2);

		FReadAddressListData UncomparedAddresses;
		TestTrue(TEXT("Different derived types are all valid when not comparing contents"), ReadWithoutComparing(*RootNode, *SharedValueNode, UncomparedAddresses));
		TestEqual(TEXT("One read address per instance when not comparing contents"), UncomparedAddresses.Num(), 2);

		TSharedPtr<IPropertyHandle> Handle = PropertyEditorHelpers::GetPropertyHandle(SharedValueNode.ToSharedRef(), nullptr, nullptr);
		if (TestTrue(TEXT("Property handle is valid"), Handle.IsValid()))
		{
			TestEqual(TEXT("Regression guard: SetValue succeeds across different derived types"), Handle->SetValue(9), FPropertyAccess::Success);
			TestEqual(TEXT("Regression guard: SetValue writes instance A"), GetSharedValue(Instances[0]), 9);
			TestEqual(TEXT("Regression guard: SetValue writes instance B"), GetSharedValue(Instances[1]), 9);
		}
	}

	{
		TArray<TSharedPtr<FStructOnScope>> Instances = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5, { 1, 2, 3 }), MakeInstance<FStructurePropertyNodeTestDerivedB>(5, { 1, 2, 3 }) };
		TSharedRef<FStructurePropertyNode> RootNode = MakeShared<FStructurePropertyNode>();
		InitRootNode(RootNode, MakeShared<FStructOnScopeStructureDataProvider>(Instances));
		TSharedPtr<FPropertyNode> SharedArrayNode = RootNode->FindChildPropertyNode(GET_MEMBER_NAME_CHECKED(FStructurePropertyNodeTestBase, SharedArray), true);
		if (TestNotNull(TEXT("SharedArray node exists for mixed derived types"), SharedArrayNode.Get()))
		{
			TestEqual(TEXT("An equal array across different derived types gets one child per element"), SharedArrayNode->GetNumChildNodes(), 3);
		}
	}

	{
		TArray<TSharedPtr<FStructOnScope>> Instances = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5), MakeInstance<FStructurePropertyNodeTestDerivedB>(5) };
		GetBase(Instances[0]).SharedObject = NewObject<UStructurePropertyNodeTestInlineObject>(GetTransientPackage());
		GetBase(Instances[1]).SharedObject = NewObject<UStructurePropertyNodeTestInlineObject>(GetTransientPackage());
		TSharedRef<FStructurePropertyNode> RootNode = MakeShared<FStructurePropertyNode>();
		InitRootNode(RootNode, MakeShared<FStructOnScopeStructureDataProvider>(Instances));
		TSharedPtr<FPropertyNode> SharedObjectNode = RootNode->FindChildPropertyNode(GET_MEMBER_NAME_CHECKED(FStructurePropertyNodeTestBase, SharedObject), true);
		if (TestNotNull(TEXT("SharedObject node exists for mixed derived types"), SharedObjectNode.Get()))
		{
			TestEqual(TEXT("An inline object across different derived types gets an object node"), SharedObjectNode->GetNumChildNodes(), 1);
		}
	}

	for (const bool bCondition : { false, true })
	{
		TArray<TSharedPtr<FStructOnScope>> Instances = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5), MakeInstance<FStructurePropertyNodeTestDerivedB>(5) };
		GetBase(Instances[0]).bSharedCondition = bCondition;
		GetBase(Instances[1]).bSharedCondition = bCondition;
		TSharedRef<FStructurePropertyNode> RootNode = MakeShared<FStructurePropertyNode>();
		InitRootNode(RootNode, MakeShared<FStructOnScopeStructureDataProvider>(Instances));
		TSharedPtr<FPropertyNode> ConditionalNode = RootNode->FindChildPropertyNode(GET_MEMBER_NAME_CHECKED(FStructurePropertyNodeTestBase, ConditionalValue), true);
		if (TestNotNull(TEXT("ConditionalValue node exists for mixed derived types"), ConditionalNode.Get()))
		{
			TestEqual(FString::Printf(TEXT("Regression guard: the edit condition across different derived types reads %s"), bCondition ? TEXT("true") : TEXT("false")), ConditionalNode->IsEditConditionMet(), bCondition);
		}
	}

	{
		TArray<TSharedPtr<FStructOnScope>> Instances = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5), nullptr };
		TSharedRef<FStructurePropertyNode> RootNode = MakeShared<FStructurePropertyNode>();
		InitRootNode(RootNode, MakeShared<FUnfilteredStructProvider>(Instances));

		TArray<UPackage*> Packages;
		RootNode->GetOwnerPackages(Packages);
		TestEqual(TEXT("A null instance from the provider still gets a package entry"), Packages.Num(), 2);
	}

	{
		TArray<TSharedPtr<FStructOnScope>> Instances = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5), MakeInstance<FStructurePropertyNodeTestDerivedB>(7) };
		TSharedRef<FStructurePropertyNode> RootNode = MakeShared<FStructurePropertyNode>();
		TSharedPtr<FPropertyNode> SharedValueNode = MakeSharedValueNode(RootNode, MakeShared<FStructOnScopeStructureDataProvider>(Instances));
		if (TestNotNull(TEXT("SharedValue node exists for differing values"), SharedValueNode.Get()))
		{
			FReadAddressList Addresses;
			TestFalse(TEXT("Different base values are 'Multiple Values'"), ReadForMultipleSelection(*SharedValueNode, Addresses));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStructurePropertyNodeInstancedStructTest,
	"PropertyEditor.StructurePropertyNode.InstancedStructMixedDerivedTypes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStructurePropertyNodeInstancedStructTest::RunTest(const FString& Parameters)
{
	using namespace UE::PropertyEditor::Private::StructurePropertyNodeTests;

	if (!TestNotNull(TEXT("StructUtilsEditor, which customizes FInstancedStruct, is loaded"), FModuleManager::Get().LoadModule(TEXT("StructUtilsEditor"))))
	{
		return false;
	}

	FPropertyEditorModule& PropertyEditorModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	{
		UStructurePropertyNodeTestInstancedStructOwner* OwnerA = MakeInstancedStructOwner<FStructurePropertyNodeTestDerivedA>(5, { 1, 2, 3 });
		UStructurePropertyNodeTestInstancedStructOwner* OwnerB = MakeInstancedStructOwner<FStructurePropertyNodeTestDerivedB>(5, { 1, 2, 3 });

		const TSharedRef<IPropertyRowGenerator> RowGenerator = PropertyEditorModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		RowGenerator->SetObjects({ OwnerA, OwnerB });

		TSharedPtr<IPropertyHandle> SharedValueHandle = FindPropertyHandle(RowGenerator->GetRootTreeNodes(), GET_MEMBER_NAME_CHECKED(FStructurePropertyNodeTestBase, SharedValue));
		if (!TestTrue(TEXT("Instanced structs of different derived types get a SharedValue row"), SharedValueHandle.IsValid()))
		{
			return false;
		}

		int32 Value = 0;
		TestEqual(TEXT("Same base value in instanced structs of different derived types is not 'Multiple Values'"), SharedValueHandle->GetValue(Value), FPropertyAccess::Success);
		TestEqual(TEXT("The instanced structs' shared value is read"), Value, 5);

		TSharedPtr<IPropertyHandle> SharedArrayHandle = FindPropertyHandle(RowGenerator->GetRootTreeNodes(), GET_MEMBER_NAME_CHECKED(FStructurePropertyNodeTestBase, SharedArray));
		if (TestTrue(TEXT("Instanced structs of different derived types get a SharedArray row"), SharedArrayHandle.IsValid()))
		{
			uint32 NumChildren = 0;
			SharedArrayHandle->GetNumChildren(NumChildren);
			TestEqual(TEXT("An equal array in instanced structs of different derived types gets one child per element"), NumChildren, 3u);
		}

		TestEqual(TEXT("SetValue succeeds on instanced structs of different derived types"), SharedValueHandle->SetValue(9), FPropertyAccess::Success);
		TestEqual(TEXT("SetValue writes the DerivedA instanced struct"), GetSharedValue(*OwnerA), 9);
		TestEqual(TEXT("SetValue writes the DerivedB instanced struct"), GetSharedValue(*OwnerB), 9);
	}

	{
		UStructurePropertyNodeTestInstancedStructOwner* OwnerA = MakeInstancedStructOwner<FStructurePropertyNodeTestDerivedA>(5, {});
		UStructurePropertyNodeTestInstancedStructOwner* OwnerB = MakeInstancedStructOwner<FStructurePropertyNodeTestDerivedB>(7, {});

		const TSharedRef<IPropertyRowGenerator> RowGenerator = PropertyEditorModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		RowGenerator->SetObjects({ OwnerA, OwnerB });

		TSharedPtr<IPropertyHandle> SharedValueHandle = FindPropertyHandle(RowGenerator->GetRootTreeNodes(), GET_MEMBER_NAME_CHECKED(FStructurePropertyNodeTestBase, SharedValue));
		if (TestTrue(TEXT("Instanced structs with differing values get a SharedValue row"), SharedValueHandle.IsValid()))
		{
			int32 Value = 0;
			TestEqual(TEXT("Different base values in instanced structs are 'Multiple Values'"), SharedValueHandle->GetValue(Value), FPropertyAccess::MultipleValues);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStructurePropertyNodeIncompatibleInstancesTest,
	"PropertyEditor.StructurePropertyNode.IncompatibleInstances",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStructurePropertyNodeIncompatibleInstancesTest::RunTest(const FString& Parameters)
{
	using namespace UE::PropertyEditor::Private::StructurePropertyNodeTests;

	ResetEnsureState();
	FEnsureScopeNoBreak IncompatibleStructEnsure([](const FEnsureHandlerArgs& Args)
	{
		return FPlatformString::Strcmp(Args.Expression, "Struct->IsChildOf(ExpectedBaseStruct)") == 0;
	});

	TSharedPtr<FStructOnScope> Unrelated = MakeShared<FStructOnScope>(FStructurePropertyNodeTestUnrelated::StaticStruct());
	TArray<TSharedPtr<FStructOnScope>> Instances = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5), Unrelated };
	TSharedRef<IStructureDataProvider> Provider = MakeShared<FUnfilteredStructProvider>(Instances);

	TSharedRef<FStructurePropertyNode> RootNode = MakeShared<FStructurePropertyNode>();
	TSharedPtr<FPropertyNode> SharedValueNode = MakeSharedValueNode(RootNode, Provider);
	if (!TestNotNull(TEXT("SharedValue node exists for the unfiltered provider"), SharedValueNode.Get()))
	{
		return false;
	}

	{
		FReadAddressList Addresses;
		TestFalse(TEXT("An incompatible instance is treated as differing data"), ReadForMultipleSelection(*SharedValueNode, Addresses));
		TestEqual(TEXT("The incompatible instance has no read address"), Addresses.Num(), 1);
	}

	{
		FReadAddressListData Addresses;
		TestFalse(TEXT("An incompatible instance is treated as differing data when not comparing contents"), ReadWithoutComparing(*RootNode, *SharedValueNode, Addresses));
		TestEqual(TEXT("The incompatible instance has no read address when not comparing contents"), Addresses.Num(), 1);
	}

	{
		FReadAddressList Addresses;
		TestTrue(TEXT("Single-argument GetReadAddress finds the compatible instance"), SharedValueNode->GetReadAddress(Addresses));
		TestEqual(TEXT("Single-argument GetReadAddress gives the incompatible instance no read address"), Addresses.Num(), 1);
	}

	{
		TestNotNull(TEXT("The compatible instance has memory"), RootNode->GetMemoryOfInstance(0));
		TestNull(TEXT("The incompatible instance has no memory"), RootNode->GetMemoryOfInstance(1));

		TSharedPtr<IPropertyHandle> Handle = PropertyEditorHelpers::GetPropertyHandle(SharedValueNode.ToSharedRef(), nullptr, nullptr);
		if (TestTrue(TEXT("Property handle is valid for the unfiltered provider"), Handle.IsValid()))
		{
			TestEqual(TEXT("SetValue fails when an instance is incompatible"), Handle->SetValue(9), FPropertyAccess::Fail);
			TestEqual(TEXT("SetValue still writes the compatible instance listed before the incompatible one"), GetSharedValue(Instances[0]), 9);
			TestEqual(TEXT("SetValue doesn't write into the incompatible instance"), reinterpret_cast<const FStructurePropertyNodeTestUnrelated*>(Unrelated->GetStructMemory())->OtherValue, int64(0));
		}
	}

	{
		TArray<TSharedPtr<FStructOnScope>> UnrelatedOnly = { Unrelated };
		TSharedRef<FStructurePropertyNode> StandaloneNode = MakeShared<FStructurePropertyNode>();
		InitRootNode(StandaloneNode, MakeShared<FUnfilteredStructProvider>(UnrelatedOnly));
		TestNull(TEXT("A standalone incompatible instance has no value base address for object data"), GetValueBaseAddressForObjectData(*StandaloneNode));

		TArray<TSharedPtr<FStructOnScope>> CompatibleOnly = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5) };
		TSharedRef<FStructurePropertyNode> CompatibleNode = MakeShared<FStructurePropertyNode>();
		InitRootNode(CompatibleNode, MakeShared<FStructOnScopeStructureDataProvider>(CompatibleOnly));
		TestNotNull(TEXT("A standalone compatible instance has a value base address for object data"), GetValueBaseAddressForObjectData(*CompatibleNode));
	}

	TestEqual(TEXT("Incompatible instances trigger the 'doesn't derive from the expected base structure' ensure once"), IncompatibleStructEnsure.GetCount(), 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStructurePropertyNodeMissingStructOrBaseTest,
	"PropertyEditor.StructurePropertyNode.MissingStructOrBase",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FStructurePropertyNodeMissingStructOrBaseTest::RunTest(const FString& Parameters)
{
	using namespace UE::PropertyEditor::Private::StructurePropertyNodeTests;

	int64 StructlessMemory = 0;
	const UScriptStruct* const NoStruct = nullptr;
	TSharedPtr<FStructOnScope> StructlessInstance = MakeShared<FStructOnScope>(NoStruct, reinterpret_cast<uint8*>(&StructlessMemory));

	{
		TArray<TSharedPtr<FStructOnScope>> WithStructless = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5), StructlessInstance };
		TSharedRef<FStructurePropertyNode> StructlessNode = MakeShared<FStructurePropertyNode>();
		TSharedPtr<FPropertyNode> StructlessValueNode = MakeSharedValueNode(StructlessNode, MakeShared<FUnfilteredStructProvider>(WithStructless));
		if (TestNotNull(TEXT("SharedValue node exists with a structless instance"), StructlessValueNode.Get()))
		{
			TestNull(TEXT("An instance without a struct has no memory"), StructlessNode->GetMemoryOfInstance(1));

			FReadAddressListData Addresses;
			StructlessNode->GetReadAddressUncached(*StructlessValueNode, Addresses);
			TestEqual(TEXT("An instance without a struct has no read address"), Addresses.Num(), 1);

			TestEqual(TEXT("The default value skips an instance without a struct"), StructlessValueNode->GetDefaultValueAsString(), FString(TEXT("0")));
		}
	}

	{
		TArray<TSharedPtr<FStructOnScope>> CompatibleOnly = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5) };
		TSharedRef<FStructurePropertyNode> RootNode = MakeShared<FStructurePropertyNode>();
		TSharedPtr<FPropertyNode> SharedValueNode = MakeSharedValueNode(RootNode, MakeShared<FStructOnScopeStructureDataProvider>(CompatibleOnly));
		if (!TestNotNull(TEXT("SharedValue node exists for a compatible instance"), SharedValueNode.Get()))
		{
			return false;
		}

		TSharedPtr<FStructOnScope> Unrelated = MakeShared<FStructOnScope>(FStructurePropertyNodeTestUnrelated::StaticStruct());
		TArray<TSharedPtr<FStructOnScope>> WithStructless = { MakeInstance<FStructurePropertyNodeTestDerivedA>(5), Unrelated, StructlessInstance };
		TSharedRef<FStructurePropertyNode> NullBaseNode = MakeNodeWithoutCachedBaseStruct(MakeShared<FUnfilteredStructProvider>(WithStructless));

		FReadAddressListData CompareAddresses;
		TestFalse(TEXT("A null base structure is treated as differing data"), ReadComparing(*NullBaseNode, *SharedValueNode, CompareAddresses));
		TestEqual(TEXT("A null base structure gives no read addresses"), CompareAddresses.Num(), 0);

		FReadAddressListData UncomparedAddresses;
		TestFalse(TEXT("A null base structure is treated as differing data when not comparing contents"), ReadWithoutComparing(*NullBaseNode, *SharedValueNode, UncomparedAddresses));
		TestEqual(TEXT("A null base structure gives no read addresses when not comparing contents"), UncomparedAddresses.Num(), 0);

		FReadAddressListData SingleArgumentAddresses;
		TestFalse(TEXT("Single-argument read with a null base structure finds no data"), NullBaseNode->GetReadAddressUncached(*SharedValueNode, SingleArgumentAddresses));
		TestEqual(TEXT("Single-argument read with a null base structure gives no read addresses"), SingleArgumentAddresses.Num(), 0);

		TestNull(TEXT("A null base structure gives an instance without a struct no memory"), NullBaseNode->GetMemoryOfInstance(2));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA
