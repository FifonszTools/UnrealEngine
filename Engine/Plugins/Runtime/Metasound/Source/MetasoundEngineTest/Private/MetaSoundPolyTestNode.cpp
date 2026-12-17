// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetaSoundPolyTestNode.h"

#include "MetasoundDataFactory.h"
#include "MetasoundDataReference.h"
#include "MetasoundDataTypeRegistrationMacro.h"
#include "MetasoundExecutableOperator.h"
#include "MetasoundFacade.h"
#include "MetasoundNodeInterface.h"
#include "MetasoundNodeRegistrationMacro.h"
#include "MetasoundPolymorphic.h"
#include "MetasoundVertex.h"

#define LOCTEXT_NAMESPACE "MetasoundEngineTest"

namespace Metasound
{
	// Polymorphic test data types: an abstract base plus two concrete derived types, related by real
	// C++ inheritance. 
	struct FMetaSoundPolyTestBase
	{
		FName TypeName;
		const void* TypeId = nullptr;

		// Required so data references to the type resolve (CHasPolymorphicTypeFunctions).
		const FName& GetDataTypeName() const { return TypeName; }
		const void* GetDataTypeId() const { return TypeId; }

		FMetaSoundPolyTestBase(const FName InTypeName = NAME_None, const void* InTypeId = nullptr)
			: TypeName(InTypeName)
			, TypeId(InTypeId)
		{
		}
		virtual ~FMetaSoundPolyTestBase() = default;

		// Pure virtual makes the base abstract; concrete children override it.
		virtual void Identify() const = 0;

		// Abstract poly types must provide a factory that yields a concrete default.
		static TSharedRef<FMetaSoundPolyTestBase> CreateNew(const FOperatorSettings&);
	};

	struct FMetaSoundPolyTestDerivedA final : FMetaSoundPolyTestBase
	{
		// static const (not constexpr) so each type gets a distinct address.
		static const uint8 Token;
		explicit FMetaSoundPolyTestDerivedA(const FOperatorSettings&)
			: FMetaSoundPolyTestBase(TEXT("PolyTestDerivedA"), &Token)
		{
		}
		virtual void Identify() const override {}
	};

	struct FMetaSoundPolyTestDerivedB final : FMetaSoundPolyTestBase
	{
		static const uint8 Token;
		explicit FMetaSoundPolyTestDerivedB(const FOperatorSettings&)
			: FMetaSoundPolyTestBase(TEXT("PolyTestDerivedB"), &Token)
		{
		}
		virtual void Identify() const override {}
	};

	const uint8 FMetaSoundPolyTestDerivedA::Token = 0;
	const uint8 FMetaSoundPolyTestDerivedB::Token = 1;

	TSharedRef<FMetaSoundPolyTestBase> FMetaSoundPolyTestBase::CreateNew(const FOperatorSettings& InSettings)
	{
		return MakeShared<FMetaSoundPolyTestDerivedA>(InSettings);
	}

	template<> struct TEnableAutoArrayTypeRegistration<FMetaSoundPolyTestBase>     { static constexpr bool Value = false; };
	template<> struct TEnableAutoArrayTypeRegistration<FMetaSoundPolyTestDerivedA> { static constexpr bool Value = false; };
	template<> struct TEnableAutoArrayTypeRegistration<FMetaSoundPolyTestDerivedB> { static constexpr bool Value = false; };

	DECLARE_METASOUND_ABSTRACT_POLY_TYPE(FMetaSoundPolyTestBase, void, FMetaSoundPolyTestDerivedA);
	DECLARE_METASOUND_DATA_REFERENCE_TYPES_NO_ALIASES(FMetaSoundPolyTestBase, METASOUNDENGINETEST_API);

	DECLARE_METASOUND_POLY_TYPE(FMetaSoundPolyTestDerivedA, FMetaSoundPolyTestBase, false);
	DECLARE_METASOUND_DATA_REFERENCE_TYPES_NO_ALIASES(FMetaSoundPolyTestDerivedA, METASOUNDENGINETEST_API);
	REGISTER_METASOUND_DATATYPE(FMetaSoundPolyTestDerivedA, "PolyTestDerivedA");

	DECLARE_METASOUND_POLY_TYPE(FMetaSoundPolyTestDerivedB, FMetaSoundPolyTestBase, false);
	DECLARE_METASOUND_DATA_REFERENCE_TYPES_NO_ALIASES(FMetaSoundPolyTestDerivedB, METASOUNDENGINETEST_API);
	REGISTER_METASOUND_DATATYPE(FMetaSoundPolyTestDerivedB, "PolyTestDerivedB");
	REGISTER_METASOUND_DATATYPE(FMetaSoundPolyTestBase, "PolyTestBase");

	namespace PolyTestNodePrivate
	{
		const FLazyName InputName{ "In" };
		const FLazyName OutputName{ "Out" };

		// Register the poly relationships (base plus children) so IsCastable(Derived -> Base) holds.
		const bool bRegisteredPolyTypes = []() -> bool
		{
			REGISTER_METASOUND_POLY_TYPE(FMetaSoundPolyTestBase);
			REGISTER_METASOUND_POLY_TYPE(FMetaSoundPolyTestDerivedA);
			REGISTER_METASOUND_POLY_TYPE(FMetaSoundPolyTestDerivedB);
			return true;
		}();

		FVertexInterface GetVertexInterface(const FName InTypeName)
		{
			FInputVertexInterface InputInterface;
			InputInterface.Add(FInputDataVertex(InputName, InTypeName, FDataVertexMetadata{ LOCTEXT("PolyTestIn", "Poly test input") }));

			FOutputVertexInterface OutputInterface;
			OutputInterface.Add(FOutputDataVertex(OutputName, InTypeName, FDataVertexMetadata{ LOCTEXT("PolyTestOut", "Poly test output") }, EVertexAccessType::Reference));

			return FVertexInterface(MoveTemp(InputInterface), MoveTemp(OutputInterface));
		}
	}

	// A no-op node whose default vertex type is the base; FMetaSoundPolyTestNodeConfiguration overrides
	// the interface to select a concrete derived type. 
	class FPolyTestOperator : public FNoOpOperator
	{
	public:
		static const FNodeClassMetadata& GetNodeInfo()
		{
			auto Create = []() -> FNodeClassMetadata
			{
				using namespace PolyTestNodePrivate;
				return FNodeClassMetadata
				{
					FNodeClassName{ "Test", "PolyTestNode", "" },
					1, // Major version
					0, // Minor version
					LOCTEXT("PolyTestNodeName", "Poly Config Test Node"),
					LOCTEXT("PolyTestNodeDesc", "Test node whose vertex type is chosen by its configuration."),
					{}, // Author
					{}, // Prompt if missing
					GetVertexInterface(GetMetasoundDataTypeName<FMetaSoundPolyTestBase>()),
					{} // Category / keywords / style
				};
			};
			static const FNodeClassMetadata Info = Create();
			return Info;
		}

		static TUniquePtr<IOperator> CreateOperator(const FBuildOperatorParams&, FBuildResults&)
		{
			return MakeUnique<FPolyTestOperator>();
		}

		virtual void BindInputs(FInputVertexInterfaceData&) override {}
		virtual void BindOutputs(FOutputVertexInterfaceData&) override {}
	};

	using FPolyTestNode = TNodeFacade<FPolyTestOperator>;
}

FName Metasound::Test::PolyTestNode::GetDataTypeName(EMetaSoundPolyTestType InType)
{
	using namespace Metasound;
	switch (InType)
	{
	case EMetaSoundPolyTestType::DerivedA:
		return GetMetasoundDataTypeName<FMetaSoundPolyTestDerivedA>();
	case EMetaSoundPolyTestType::DerivedB:
		return GetMetasoundDataTypeName<FMetaSoundPolyTestDerivedB>();
	case EMetaSoundPolyTestType::Base:
	default:
		return GetMetasoundDataTypeName<FMetaSoundPolyTestBase>();
	}
}

namespace Metasound::Test::PolyTestNode
{
	const FName InputVertexName = "In";
	const FName OutputVertexName = "Out";
	const FMetasoundFrontendClassName NodeClassName = { "Test", "PolyTestNode", "" };

	static Frontend::FModuleInfo GetTestModuleInfo()
	{
#if WITH_EDITORONLY_DATA
		return Frontend::FModuleInfo{ TEXT(UE_STRINGIZE(METASOUND_PLUGIN)), TEXT(UE_STRINGIZE(METASOUND_MODULE)) };
#else
		return Frontend::FModuleInfo{};
#endif
	}

	bool RegisterTestNode()
	{
		return Frontend::RegisterNode<FPolyTestNode, FMetaSoundPolyTestNodeConfiguration>(
			FPolyTestOperator::GetNodeInfo(), GetTestModuleInfo());
	}

	bool UnregisterTestNode()
	{
		return Frontend::UnregisterNode(
			FPolyTestOperator::GetNodeInfo(), GetTestModuleInfo());
	}
}

TInstancedStruct<FMetasoundFrontendClassInterface> FMetaSoundPolyTestNodeConfiguration::OverrideDefaultInterface(const FMetasoundFrontendClass& /*InNodeClass*/) const
{
	const FName TypeName = Metasound::Test::PolyTestNode::GetDataTypeName(SelectedType);
	return TInstancedStruct<FMetasoundFrontendClassInterface>::Make(
		FMetasoundFrontendClassInterface::GenerateClassInterface(Metasound::PolyTestNodePrivate::GetVertexInterface(TypeName)));
}

namespace Metasound::PolyTestNodePrivate
{
	static constexpr EMetaSoundPolyTestType SelectableDataTypes[] = { EMetaSoundPolyTestType::Base, EMetaSoundPolyTestType::DerivedA,
		EMetaSoundPolyTestType::DerivedB };

	// Both vertices carry SelectedType, so either one sets it.
	static bool IsSettableVertex(FName InVertexName, EVertexDirection InDirection)
	{
		return ((InVertexName == FName(InputName)) && (InDirection == EVertexDirection::Input))
			|| ((InVertexName == FName(OutputName)) && (InDirection == EVertexDirection::Output));
	}

	static TOptional<EMetaSoundPolyTestType> FindSelection(const FName InDataType)
	{
		for (const EMetaSoundPolyTestType Candidate : SelectableDataTypes)
		{
			if (Test::PolyTestNode::GetDataTypeName(Candidate) == InDataType)
			{
				return Candidate;
			}
		}
		return {};
	}
}

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
FMetaSoundFrontendSettableDataTypes FMetaSoundPolyTestNodeConfiguration::GetSettableVertexDataTypes(const FMetasoundFrontendClass& /*InClass*/,
	const FMetasoundFrontendNode& /*InNode*/, FName InVertexName, Metasound::EVertexDirection InDirection) const
{
	using namespace Metasound::PolyTestNodePrivate;

	if (!IsSettableVertex(InVertexName, InDirection))
	{
		return FMetaSoundFrontendSettableDataTypes::MakeFixed();
	}

	TArray<FName> DataTypes;
	for (const EMetaSoundPolyTestType Candidate : SelectableDataTypes)
	{
		DataTypes.Add(Metasound::Test::PolyTestNode::GetDataTypeName(Candidate));
	}
	return FMetaSoundFrontendSettableDataTypes::MakeListed(MoveTemp(DataTypes));
}

bool FMetaSoundPolyTestNodeConfiguration::ResolveVertexDataType(const FMetasoundFrontendClass& InClass,
	const FMetasoundFrontendNode& InNode, FName InVertexName, Metasound::EVertexDirection InDirection, FName InDataType,
	FMetaSoundFrontendVertexDataTypeResolution& OutResolution) const
{
	using namespace Metasound;
	using namespace Metasound::PolyTestNodePrivate;

	if (!Super::ResolveVertexDataType(InClass, InNode, InVertexName, InDirection, InDataType, OutResolution))
	{
		return false;
	}

	// Each entry describes the vertex OverrideDefaultInterface presents for the new selection.
	OutResolution.Changes.Reset();
	const FVertexInterface ConfiguredInterface = GetVertexInterface(OutResolution.DataType);
	for (const FInputDataVertex& Input : ConfiguredInterface.GetInputInterface())
	{
		OutResolution.Changes.Add({ Input.VertexName, EVertexDirection::Input, Input.DataTypeName,
			Frontend::CoreVertexAccessTypeToFrontendVertexAccessType(Input.AccessType), EMetaSoundFrontendVertexChangeKind::Retyped });
	}

	for (const FOutputDataVertex& Output : ConfiguredInterface.GetOutputInterface())
	{
		OutResolution.Changes.Add({ Output.VertexName, EVertexDirection::Output, Output.DataTypeName,
			Frontend::CoreVertexAccessTypeToFrontendVertexAccessType(Output.AccessType), EMetaSoundFrontendVertexChangeKind::Retyped });
	}
	return true;
}

bool FMetaSoundPolyTestNodeConfiguration::ApplyVertexDataType(const FMetasoundFrontendClass& /*InClass*/,
	const FMetasoundFrontendNode& /*InNode*/, FName /*InVertexName*/, Metasound::EVertexDirection /*InDirection*/,
	const FMetaSoundFrontendVertexDataTypeResolution& InResolution)
{
	const TOptional<EMetaSoundPolyTestType> Selection = Metasound::PolyTestNodePrivate::FindSelection(InResolution.DataType);
	if (!Selection.IsSet())
	{
		return false;
	}

	SelectedType = *Selection;
	return true;
}
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#undef LOCTEXT_NAMESPACE
