// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Algo/Find.h"
#include "Containers/Array.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendDocumentBuilder.h"
#include "MetasoundFrontendNodeClassRegistry.h"
#include "MetasoundFrontendRegistryKey.h"
#include "Misc/AutomationTest.h"
#include "StructUtils/InstancedStruct.h"

#if WITH_DEV_AUTOMATION_TESTS

// Pins produced by retyping a configurable math node from a connected pin. Every operator is checked the same way, so a new
// one is a row.
namespace MetasoundMathConfigurationTestsPrivate
{
	// A type a connected pin retypes the node to, and the type the additional operand takes with it. PrimaryOperand and Out
	// always take the connected type, since every math pairing's output is its primary operand's type.
	struct FRetypeExpectation
	{
		FName InputType;
		FName OperandType;
	};

	struct FMathOperatorCase
	{
		// The configurable node's class name is UE.<Operator>.
		const TCHAR* Operator;

		TArray<FRetypeExpectation> Retypes;

		// Types no pairing of this operator takes as its primary operand, beyond the ones no math operator takes.
		TArray<FName> RefusedTypes;
	};

	const TArray<FMathOperatorCase>& GetMathOperatorCases()
	{
		static const TArray<FMathOperatorCase> Cases =
		{
			// Audio picks Audio rather than Audio by Float, since the first pairing whose primary operand takes the type wins.
			{ TEXT("Add"),      { { "Float", "Float" }, { "Int32", "Int32" }, { "Time", "Time" },  { "Audio", "Audio" } }, {} },
			{ TEXT("Subtract"), { { "Float", "Float" }, { "Int32", "Int32" }, { "Time", "Time" },  { "Audio", "Audio" } }, {} },
			// Multiply and Divide have no like-typed Time pairing, so a Time input lands on Time by Float.
			{ TEXT("Multiply"), { { "Float", "Float" }, { "Int32", "Int32" }, { "Time", "Float" }, { "Audio", "Audio" } }, {} },
			{ TEXT("Divide"),   { { "Float", "Float" }, { "Int32", "Int32" }, { "Time", "Float" }                       }, { "Audio" } },
		};

		return Cases;
	}

	Metasound::Frontend::FNodeClassRegistryKey GetNodeKey(const TCHAR* InOperator)
	{
		return Metasound::Frontend::FNodeClassRegistryKey(EMetasoundFrontendClassType::External, FMetasoundFrontendClassName{ "UE", InOperator, "" }, 1, 0);
	}

	FName FindInputType(const FMetasoundFrontendClassInterface& InInterface, const FName InVertexName)
	{
		const FMetasoundFrontendClassInput* Input = Algo::FindBy(InInterface.Inputs, InVertexName, &FMetasoundFrontendClassInput::Name);

		return Input ? Input->TypeName : FName();
	}

	FName FindOutputType(const FMetasoundFrontendClassInterface& InInterface, const FName InVertexName)
	{
		const FMetasoundFrontendClassOutput* Output = Algo::FindBy(InInterface.Outputs, InVertexName, &FMetasoundFrontendClassOutput::Name);

		return Output ? Output->TypeName : FName();
	}

	FMetasoundFrontendNode MakeNodePresenting(const FMetasoundFrontendClass& InClass, const FMetasoundFrontendClassInterface& InInterface)
	{
		FMetasoundFrontendNode Node(InClass, TInstancedStruct<FMetaSoundFrontendNodeConfiguration>());
		Node.ClassInterfaceOverride = TInstancedStruct<FMetasoundFrontendClassInterface>::Make(InInterface);
		Node.Interface = FMetasoundFrontendNodeInterface(InInterface);
		return Node;
	}

	FMetasoundFrontendNode MakeCurrentNode(const TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& InConfiguration,
		const FMetasoundFrontendClass& InClass)
	{
		const TInstancedStruct<FMetasoundFrontendClassInterface> Presented = InConfiguration.Get().OverrideDefaultInterface(InClass);
		return MakeNodePresenting(InClass, Presented.IsValid() ? Presented.Get() : InClass.GetDefaultInterface());
	}

	bool TryGetRegistered(const TCHAR* InOperator, TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& OutConfiguration, FMetasoundFrontendClass& OutClass)
	{
		using namespace Metasound::Frontend;

		const INodeClassRegistry& Registry = INodeClassRegistry::GetChecked();
		OutConfiguration = Registry.CreateFrontendNodeConfiguration(GetNodeKey(InOperator));
		return OutConfiguration.IsValid() && Registry.FindFrontendClassFromRegistered(GetNodeKey(InOperator), OutClass);
	}
	
	// Retypes every operator to each type it supports, and checks the three pins the retyped interface carries.
	void RetypesEveryCase(FAutomationTestBase& InTest, const Metasound::EVertexDirection InDirection)
	{
		for (const FMathOperatorCase& Case : GetMathOperatorCases())
		{
			for (const FRetypeExpectation& Retype : Case.Retypes)
			{
				const FString Prefix = FString::Printf(TEXT("%s %s from %s"), Case.Operator, *Retype.InputType.ToString(), InDirection == Metasound::EVertexDirection::Input ? TEXT("Input"): TEXT("Output"));

				TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration;
				FMetasoundFrontendClass Class;
				if (!InTest.TestTrue(Prefix + TEXT(": invalid configuration"), TryGetRegistered(Case.Operator, Configuration, Class)))
				{
					continue;
				}
				
				const FMetasoundFrontendNode Node = MakeCurrentNode(Configuration, Class);
				bool bRetyped;
				PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
				if (InDirection == Metasound::EVertexDirection::Input)
				{
					bRetyped = Configuration.GetMutable().TrySetVertexDataType(Class, Node, "PrimaryOperand", InDirection, Retype.InputType);
				}
				else
				{
					bRetyped = Configuration.GetMutable().TrySetVertexDataType(Class, Node, "Out", InDirection, Retype.InputType);
				}
				PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

				if (!InTest.TestTrue(Prefix + FString::Printf(TEXT(": retypes to accept %s"), *Retype.InputType.ToString()), bRetyped))
				{
					continue;
				}

				const TInstancedStruct<FMetasoundFrontendClassInterface> Presented = Configuration.Get().OverrideDefaultInterface(Class);
				if (!InTest.TestTrue(Prefix + FString::Printf(TEXT(": %s presents an interface"), *Retype.InputType.ToString()), Presented.IsValid()))
				{
					continue;
				}
				const FMetasoundFrontendClassInterface& Interface = Presented.Get();

				InTest.TestEqual(Prefix + TEXT(" PrimaryOperand type"), FindInputType(Interface, "PrimaryOperand"), Retype.InputType);
				InTest.TestEqual(Prefix + TEXT(" AdditionalOperands type"), FindInputType(Interface, "AdditionalOperands"), Retype.OperandType);
				InTest.TestEqual(Prefix + TEXT(" Out type"), FindOutputType(Interface, "Out"), Retype.InputType);
			}
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundMathRetypesFromInputTest, "Audio.Metasound.Nodes.Math.RetypesFromInputDataType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundMathRetypesFromInputTest::RunTest(const FString&)
{
	using namespace MetasoundMathConfigurationTestsPrivate;

	// Dragging forward from an output pin asks the node to accept that type on an input.
	PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
	RetypesEveryCase(*this, Metasound::EVertexDirection::Input);
	PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundMathRetypesFromOutputTest, "Audio.Metasound.Nodes.Math.RetypesFromOutputDataType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundMathRetypesFromOutputTest::RunTest(const FString&)
{
	using namespace MetasoundMathConfigurationTestsPrivate;

	// Dragging backward from an input pin asks the node to produce that type on its output. Without this, the palette offers
	// no math node for a non-Float input once the legacy per-type classes are hidden.
	PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
	RetypesEveryCase(*this, Metasound::EVertexDirection::Output);
	PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMetasoundMathRefusesUnsupportedInputTest, "Audio.Metasound.Nodes.Math.RefusesUnsupportedInputDataType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMetasoundMathRefusesUnsupportedInputTest::RunTest(const FString&)
{
	using namespace Metasound::Frontend;
	using namespace MetasoundMathConfigurationTestsPrivate;

	for (const FMathOperatorCase& Case : GetMathOperatorCases())
	{
		TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration;
		FMetasoundFrontendClass Class;
		if ( !TestTrue(FString::Printf(TEXT("%s offers a configuration"), Case.Operator), TryGetRegistered(Case.Operator, Configuration, Class)) )
		{
			continue;
		}
		const TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Original = Configuration;

		TArray<FName> RefusedTypes = { FName("Bool"), FName("Trigger") };
		RefusedTypes.Append(Case.RefusedTypes);

		for (const FName DataType : RefusedTypes)
		{
			PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
			const FMetasoundFrontendNode Node = MakeCurrentNode(Configuration, Class);
			const bool bRetypedInput = Configuration.GetMutable().TrySetVertexDataType(Class, Node, "PrimaryOperand", Metasound::EVertexDirection::Input, DataType);
			const bool bRetypedOutput = Configuration.GetMutable().TrySetVertexDataType(Class, Node, "Out", Metasound::EVertexDirection::Output, DataType);
			PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

			TestFalse(FString::Printf(TEXT("%s refuses '%s' on its primary input"), Case.Operator, *DataType.ToString()), bRetypedInput);
			TestFalse(FString::Printf(TEXT("%s refuses '%s' on its output"), Case.Operator, *DataType.ToString()), bRetypedOutput);
		}

		TestTrue(FString::Printf(TEXT("A refused retype leaves %s unchanged"), Case.Operator), Configuration == Original);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
