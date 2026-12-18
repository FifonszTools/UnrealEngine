// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/Count.h"
#include "Algo/IsSorted.h"
#include "Algo/Transform.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AudioEditorScriptingUtils.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "DocumentTemplates/MetasoundFrontendPresetTemplate.h"
#include "DocumentTemplates/MetasoundRandomizerTemplate.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "GraphEditorSettings.h"
#include "HAL/IConsoleManager.h"
#include "IAssetTools.h"
#include "Interfaces/MetasoundFrontendSourceInterface.h"
#include "Interfaces/MetasoundOutputFormatInterfaces.h"
#include "Internationalization/Text.h"
#include "Internationalization/TextNamespaceUtil.h"
#include "Internationalization/TextPackageNamespaceUtil.h"
#include "Metasound.h"
#include "MetasoundAssetBase.h"
#include "MetasoundBuilderBase.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundDocumentBuilderRegistry.h"
#include "MetasoundDocumentInterface.h"
#include "MetasoundEditorGraph.h"
#include "MetasoundEditorGraphBuilder.h"
#include "MetasoundEditorGraphCommentNode.h"
#include "MetasoundEditorGraphMemberDefaults.h"
#include "MetasoundEditorGraphNode.h"
#include "MetasoundEditorGraphValidation.h"
#include "MetasoundEditorLiteralValue.h"
#include "MetasoundEditorModule.h"
#include "MetasoundEditorSettings.h"
#include "MetasoundEditorSubsystem.h"
#include "MetasoundExecutableOperator.h"
#include "MetasoundFacade.h"
#include "MetasoundFrontendDataTypeRegistry.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendDocumentModifyDelegates.h"
#include "MetasoundFrontendLiteral.h"
#include "MetasoundFrontendNodeClassRegistry.h"
#include "MetasoundFrontendQuery.h"
#include "MetasoundFrontendSearchEngine.h"
#include "MetasoundNodeInterface.h"
#include "MetasoundNodeRegistrationMacro.h"
#include "MetasoundPrimitives.h"
#include "MetasoundSettings.h"
#include "MetasoundSource.h"
#include "MetasoundUObjectRegistry.h"
#include "MetasoundVertex.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "NodeTemplates/MetasoundFrontendNodeTemplateAudioAnalyzer.h"
#include "NodeTemplates/MetasoundFrontendNodeTemplateInput.h"
#include "ScopedTransaction.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundWave.h"
#include "Templates/Function.h"
#include "UObject/Package.h"
#include "UObject/PerPlatformProperties.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

#include <limits>

namespace MetaSoundEditorSubsystemAssetTestPrivate
{
	const Metasound::Frontend::FModuleInfo VersionedModuleInfo{ TEXT("Metasound"), TEXT("MetasoundEditor") };
	const FName VersionedName("SubsystemAssetVersioned");
	const FName WiredInputName("In");
	const FName ValueInputName("Amount");

	template<int32 MajorVersion, Metasound::ENodeClassAccessFlags Flag>
	class TVersionedOperator : public Metasound::FNoOpOperator
	{
	public:
		static Metasound::FNodeClassMetadata CreateNodeClassMetadata()
		{
			using namespace Metasound;

			FNodeClassMetadata Metadata
			{
				FNodeClassName{ "Test", VersionedName, "" },
				MajorVersion,
				0,
				INVTEXT("Versioned Subsystem Test Node"),
				INVTEXT("Each major version carries different access flags."),
				{ },
				{ },
				FVertexInterface(
					FInputVertexInterface(
						TInputDataVertex<float>(WiredInputName, FDataVertexMetadata{ INVTEXT("In") }),
						TInputDataVertex<float>(ValueInputName, FDataVertexMetadata{ INVTEXT("Amount") }, 1.0f)),
					FOutputVertexInterface())
			};
			EnumAddFlags(Metadata.AccessFlags, Flag);
			return Metadata;
		}

		static const Metasound::FNodeClassMetadata& GetNodeInfo()
		{
			static const Metasound::FNodeClassMetadata Info = CreateNodeClassMetadata();
			return Info;
		}

		static TUniquePtr<Metasound::IOperator> CreateOperator(const Metasound::FBuildOperatorParams& InParams, Metasound::FBuildResults& OutResults)
		{
			return MakeUnique<TVersionedOperator>();
		}

		virtual void BindInputs(Metasound::FInputVertexInterfaceData& InOutVertexData) override
		{
		}

		virtual void BindOutputs(Metasound::FOutputVertexInterfaceData& InOutVertexData) override
		{
		}
	};

	using FVersionedV1Node = Metasound::TNodeFacade<TVersionedOperator<1, Metasound::ENodeClassAccessFlags::None>>;
	using FVersionedV2Node = Metasound::TNodeFacade<TVersionedOperator<2, Metasound::ENodeClassAccessFlags::None>>;
	using FVersionedV3Node = Metasound::TNodeFacade<TVersionedOperator<3, Metasound::ENodeClassAccessFlags::Experimental>>;
}

BEGIN_DEFINE_SPEC(
	FMetaSoundEditorSubsystemAssetSpec,
	TEXT("Audio.Editor.MetaSoundEditorSubsystem.Asset"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	const FName InputName = "Gain";
	const FName LowPage = "AssetTestLow";
	const FName HighPage = "AssetTestHigh";
	const FName Android = "Android";

	TStrongObjectPtr<UPackage> Package;
	TStrongObjectPtr<UObject> MetaSound;
	TArray<FMetaSoundPageSettings> SavedPageSettings;

	static FMetasoundFrontendLiteral FloatLiteral(float Value)
	{
		FMetasoundFrontendLiteral Literal;
		Literal.Set(Value);
		return Literal;
	}

	static float FloatOf(const FString& Value)
	{
		return FCString::Atof(*Value);
	}

	// PageSettings and the per-page platform flags are private; set them the way the settings panel does.
	static FProperty& PageSettingsProperty()
	{
		FProperty* Property = FindFProperty<FProperty>(UMetaSoundSettings::StaticClass(), "PageSettings");
		check(Property);
		return *Property;
	}

	static TArray<FMetaSoundPageSettings>& MutablePageSettings()
	{
		return *PageSettingsProperty().ContainerPtrToValuePtr<TArray<FMetaSoundPageSettings>>(GetMutableDefault<UMetaSoundSettings>());
	}

	static FPerPlatformBool& PerPlatformFlag(FMetaSoundPageSettings& Page, FName FlagName)
	{
		FProperty* Property = FindFProperty<FProperty>(FMetaSoundPageSettings::StaticStruct(), FlagName);
		check(Property);
		return *Property->ContainerPtrToValuePtr<FPerPlatformBool>(&Page);
	}

	static void ConformPageSettings()
	{
		FPropertyChangedEvent Event(&PageSettingsProperty());
		static_cast<UObject*>(GetMutableDefault<UMetaSoundSettings>())->PostEditChangeProperty(Event);
	}

	// Project pages, in order: Default, Low, High. Android can't target Low and excludes it from cook.
	void DeclareTestPages()
	{
		TArray<FMetaSoundPageSettings>& Pages = MutablePageSettings();
		SavedPageSettings = Pages;
		Pages.Reset();

		FMetaSoundPageSettings& Low = Pages.AddDefaulted_GetRef();
		Low.UniqueId = FGuid::NewGuid();
		Low.Name = LowPage;
		PerPlatformFlag(Low, "CanTarget").PerPlatform.Add(Android, false);
		PerPlatformFlag(Low, "ExcludeFromCook").PerPlatform.Add(Android, true);

		FMetaSoundPageSettings& High = Pages.AddDefaulted_GetRef();
		High.UniqueId = FGuid::NewGuid();
		High.Name = HighPage;
		PerPlatformFlag(High, "CanTarget").PerPlatform.Add(Android, true);

		ConformPageSettings();
	}

	void RestorePageSettings()
	{
		MutablePageSettings() = MoveTemp(SavedPageSettings);
		ConformPageSettings();
	}

	void CreateSavedSource()
	{
		FMetaSoundBuilderNodeOutputHandle OnPlayOutput;
		FMetaSoundBuilderNodeInputHandle OnFinishedInput;
		TArray<FMetaSoundBuilderNodeInputHandle> AudioOutInputs;
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		UMetaSoundSourceBuilder* SourceBuilder = UMetaSoundBuilderSubsystem::GetChecked().CreateSourceBuilder(
			"MetaSoundEditorSubsystemAssetTest", OnPlayOutput, OnFinishedInput, AudioOutInputs, Result);
		if (!TestNotNull(TEXT("Source builder"), SourceBuilder))
		{
			return;
		}

		SourceBuilder->AddGraphInputNode(InputName, "Float", FloatLiteral(1.0f), Result);
		TestEqual(TEXT("Added the float input"), Result, EMetaSoundBuilderResult::Succeeded);
		constexpr bool bIsConstructorInput = true;
		SourceBuilder->AddGraphInputNode("Seed", "Int32", FMetasoundFrontendLiteral(), Result, bIsConstructorInput);
		TestEqual(TEXT("Added the constructor input"), Result, EMetaSoundBuilderResult::Succeeded);
		SourceBuilder->AddGraphOutputNode("Level", "Float", FMetasoundFrontendLiteral(), Result);
		TestEqual(TEXT("Added the output"), Result, EMetaSoundBuilderResult::Succeeded);
		SourceBuilder->AddGraphVariable("Count", "Int32", FMetasoundFrontendLiteral(), Result);
		TestEqual(TEXT("Added the variable"), Result, EMetaSoundBuilderResult::Succeeded);

		// Builders are named after their asset and can outlive the previous test.
		const FName AssetName(FString::Printf(TEXT("AssetMetaSound_%s"), *FGuid::NewGuid().ToString()));
		Package.Reset(CreatePackage(*FString::Printf(TEXT("/Temp/MetaSoundEditorSubsystemAssetTest/%s"), *AssetName.ToString())));
		// AssetTools' flags; RF_Transactional lets Modify() record undo.
		MetaSound.Reset(NewObject<UMetaSoundSource>(Package.Get(), AssetName, RF_Public | RF_Standalone | RF_Transactional));

		FMetaSoundBuilderOptions Options;
		Options.Name = AssetName;
		Options.ExistingMetaSound = MetaSound.Get();
		Options.bForceUniqueClassName = true;
		Options.bAddToRegistry = true;
		SourceBuilder->Build(Options);
		TestTrue(TEXT("MetaSound is an asset"), MetaSound->IsAsset());
	}

	static void DestroySavedAsset(TStrongObjectPtr<UPackage>& AssetPackage, TStrongObjectPtr<UObject>& Asset)
	{
		using namespace Metasound::Frontend;

		if (Asset)
		{
			TScriptInterface<IMetaSoundDocumentInterface> DocInterface(Asset.Get());
			IDocumentBuilderRegistry::GetChecked().FinishBuilding(DocInterface->GetConstDocument().RootGraph.Metadata.GetClassName());
			if (FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(Asset.Get()))
			{
				INodeClassRegistry::Get()->WaitForAsyncGraphRegistration(AssetBase->GetGraphRegistryKey());
				AssetBase->UnregisterGraphWithFrontend();
			}
			Asset->ClearFlags(RF_Public | RF_Standalone);
			Asset->MarkAsGarbage();
		}
		if (AssetPackage)
		{
			AssetPackage->MarkAsGarbage();
		}
		Asset.Reset();
		AssetPackage.Reset();
	}

	// A preset references its parent, so it goes first.
	void DestroySavedSource()
	{
		DestroySavedAsset(PresetOfPresetPackage, PresetOfPreset);
		DestroySavedAsset(PresetPackage, Preset);
		DestroySavedAsset(Package, MetaSound);
	}

	// A direct C++ call has no script frame, so RaiseError only reports inside one.
	void ExpectRaise(const FString& Expected, TFunction<void()>&& Call)
	{
		constexpr int32 AtLeastOnce = 0;
		AddExpectedMessagePlain(Expected, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, AtLeastOnce);
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
		const FString Raised = Capture.GetCapturedMessage();
		// Logged separately: the expected-message filter would swallow it in the test description.
		if (!TestTrue(TEXT("Raised the expected error"), Raised.Contains(Expected)))
		{
			AddInfo(FString::Printf(TEXT("Raised: '%s'"), *Raised));
		}
	}

	void ExpectNoRaise(TFunction<void()>&& Call)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
		const FString Raised = Capture.GetCapturedMessage();
		if (!TestTrue(TEXT("Raised nothing"), Raised.IsEmpty()))
		{
			AddInfo(FString::Printf(TEXT("Raised: '%s'"), *Raised));
		}
	}

	void TestDefault(const TCHAR* What, const FMetaSoundGraphInputPageDefault* Default, float ExpectedValue, FName ExpectedPage)
	{
		if (!TestNotNull(What, Default))
		{
			return;
		}
		TestEqual(FString::Printf(TEXT("%s: input"), What), Default->InputName, InputName);
		TestEqual(FString::Printf(TEXT("%s: data type"), What), Default->DataType, FName("Float"));
		TestEqual(FString::Printf(TEXT("%s: value"), What), FloatOf(Default->Value), ExpectedValue);
		TestEqual(FString::Printf(TEXT("%s: page"), What), Default->PageName, ExpectedPage);
	}

	const FMetaSoundGraphInputPageDefault* FindResolved(const TArray<FMetaSoundGraphInputPageDefault>& Defaults)
	{
		return Defaults.FindByPredicate([this](const FMetaSoundGraphInputPageDefault& Default) { return Default.InputName == InputName; });
	}

	void SetDefault(FName Page, float Value)
	{
		ExpectNoRaise([this, Page, Value]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), Page, InputName, FString::SanitizeFloat(Value)); });
	}

	UMetaSoundBuilderBase& AssetBuilder()
	{
		return Metasound::Engine::FDocumentBuilderRegistry::GetChecked().FindOrBeginBuilding(*MetaSound);
	}

	bool AddInput(FName Name, FName DataType)
	{
		FMetasoundFrontendLiteral Default;
		Default.SetFromLiteral(Metasound::Frontend::IDataTypeRegistry::Get().CreateDefaultLiteral(DataType));
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		AssetBuilder().AddGraphInputNode(Name, DataType, Default, Result);
		return TestEqual(FString::Printf(TEXT("Added a %s input"), *DataType.ToString()), Result, EMetaSoundBuilderResult::Succeeded);
	}

	static FName FindEnumDataType(bool bArray)
	{
		using namespace Metasound::Frontend;
		const IDataTypeRegistry& Registry = IDataTypeRegistry::Get();
		TArray<FName> DataTypes;
		Registry.GetRegisteredDataTypeNames(DataTypes);
		const FName* Found = DataTypes.FindByPredicate([&Registry, bArray](FName DataType)
		{
			FDataTypeRegistryInfo Info;
			const FName ElementType = bArray ? Metasound::CreateElementTypeNameFromArrayTypeName(DataType) : DataType;
			return Registry.GetDataTypeInfo(DataType, Info) && Info.bIsArrayType == bArray
				&& Registry.GetEnumInterfaceForDataType(ElementType).IsValid();
		});
		return Found ? *Found : NAME_None;
	}

	FName ReadInputDataType(FName Name)
	{
		const FMetasoundFrontendClassInput* Input = AssetBuilder().GetConstBuilder().FindGraphInput(Name);
		return Input ? Input->TypeName : FName();
	}

	FName ReadOutputDataType(FName Name)
	{
		const FMetasoundFrontendClassOutput* Output = AssetBuilder().GetConstBuilder().FindGraphOutput(Name);
		return Output ? Output->TypeName : FName();
	}

	static FName FindVariableDataType()
	{
		using namespace Metasound::Frontend;
		const IDataTypeRegistry& Registry = IDataTypeRegistry::Get();
		TArray<FName> DataTypes;
		Registry.GetRegisteredDataTypeNames(DataTypes);
		const FName* Found = DataTypes.FindByPredicate([&Registry](FName DataType)
		{
			FDataTypeRegistryInfo Info;
			return Registry.GetDataTypeInfo(DataType, Info) && Info.bIsVariable;
		});
		return Found ? *Found : NAME_None;
	}

	FString ReadDefaultText(FName Name)
	{
		const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), Name);
		return Defaults.IsEmpty() ? FString() : Defaults[0].Value;
	}

	FMetasoundFrontendLiteral ReadStoredDefault(FName Name)
	{
		const FMetasoundFrontendClassInput* Input = AssetBuilder().GetConstBuilder().FindGraphInput(Name);
		const FMetasoundFrontendLiteral* Value = Input ? Input->FindConstDefault(Metasound::Frontend::DefaultPageID) : nullptr;
		return Value ? *Value : FMetasoundFrontendLiteral();
	}

	void TestDefaultRoundTrips(FName DataType, const FString& Written, const FString& ExpectedText)
	{
		const FString Type = DataType.ToString();
		const FName Name = *FString::Printf(TEXT("RoundTrip%s"), *Type.Replace(TEXT(":"), TEXT("")));
		if (!AddInput(Name, DataType))
		{
			return;
		}
		ExpectNoRaise([this, Name, &Written]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), Metasound::Frontend::DefaultPageName, Name, Written); });
		const FMetasoundFrontendLiteral Stored = ReadStoredDefault(Name);
		const FString Read = ReadDefaultText(Name);
		TestEqual(FString::Printf(TEXT("%s reads back"), *Type), Read, ExpectedText);

		ExpectNoRaise([this, Name, &Read]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), Metasound::Frontend::DefaultPageName, Name, Read); });
		TestTrue(FString::Printf(TEXT("%s stores the same value from the text it read"), *Type), ReadStoredDefault(Name).IsEqual(Stored));
		TestEqual(FString::Printf(TEXT("%s reads back the same text"), *Type), ReadDefaultText(Name), Read);
	}

	TMap<FGuid, TMap<FGuid, FVector2D>> ReadLocations(FName PageName = Metasound::Frontend::DefaultPageName)
	{
		TMap<FGuid, TMap<FGuid, FVector2D>> Locations;
		const FMetaSoundPageSettings* PageSettings = GetDefault<UMetaSoundSettings>()->FindPageSettings(PageName);
		const FMetasoundFrontendGraph* Graph = PageSettings
			? AssetBuilder().GetConstBuilder().GetConstDocumentChecked().RootGraph.FindConstGraph(PageSettings->UniqueId)
			: nullptr;
		if (!Graph)
		{
			AddError(FString::Printf(TEXT("No graph for page '%s'"), *PageName.ToString()));
			return Locations;
		}
		for (const FMetasoundFrontendNode& Node : Graph->Nodes)
		{
			Locations.Add(Node.GetID(), Node.Style.Display.Locations);
		}
		return Locations;
	}

	FGuid AddSineNode()
	{
		const TOptional<FMetasoundFrontendClass> Class = UMetaSoundEditorSubsystem::GetConstChecked().FindOrRegisterHighestClass(SineClass);
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundNodeHandle Node = AssetBuilder().AddNodeByClassName(SineClass, Result, Class.IsSet() ? Class->Metadata.GetVersion().Major : 1);
		TestEqual(TEXT("Added the sine node"), Result, EMetaSoundBuilderResult::Succeeded);
		return Node.NodeID;
	}

	FVector2D LocationOf(const FGuid& NodeID)
	{
		const TMap<FGuid, FVector2D> Locations = ReadLocations().FindRef(NodeID);
		return Locations.IsEmpty() ? FVector2D::ZeroVector : Locations.CreateConstIterator()->Value;
	}

	// Reuses the stored location GUID: a second one empties the node's location map.
	void SetLocation(const FGuid& NodeID, const FVector2D& Location)
	{
		FMetaSoundFrontendDocumentBuilder& DocBuilder = AssetBuilder().GetBuilder();
		const FMetasoundFrontendNode* Node = DocBuilder.FindConstBuildGraphChecked().Nodes.FindByPredicate(
			[&NodeID](const FMetasoundFrontendNode& Candidate) { return Candidate.GetID() == NodeID; });
		if (!Node || Node->Style.Display.Locations.IsEmpty())
		{
			AddError(TEXT("Node to move is missing or has no location"));
			return;
		}
		const FGuid LocationGuid = Node->Style.Display.Locations.CreateConstIterator()->Key;
		DocBuilder.SetNodeLocation(NodeID, Location, &LocationGuid);
	}

	void PlaceUnplacedNodes()
	{
		ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::PlaceUnplacedNodes(MetaSound.Get(), Metasound::Frontend::DefaultPageName); });
	}

	void ArrangeMetaSound()
	{
		ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::ArrangeMetaSound(MetaSound.Get(), Metasound::Frontend::DefaultPageName); });
	}

	const FMetasoundFrontendClassName SineClass { TEXT("UE"), TEXT("Sine"), TEXT("Audio") };
	const FName DefaultPage = Metasound::Frontend::DefaultPageName;

	FMetaSoundNodeInstance AddNode(FName PageName = Metasound::Frontend::DefaultPageName)
	{
		FMetaSoundNodeInstance Node;
		ExpectNoRaise([this, &Node, PageName]() { Node = UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), PageName, SineClass); });
		return Node;
	}

	TArray<FMetaSoundNodeInstance> GetNodes(FName PageName = Metasound::Frontend::DefaultPageName)
	{
		TArray<FMetaSoundNodeInstance> Nodes;
		ExpectNoRaise([this, &Nodes, PageName]() { Nodes = UMetaSoundEditorSubsystem::GetNodes(MetaSound.Get(), PageName); });
		return Nodes;
	}

	const FMetaSoundNodeInstance* FindListed(const TArray<FMetaSoundNodeInstance>& Nodes, const FGuid& NodeID)
	{
		return Nodes.FindByPredicate([&NodeID](const FMetaSoundNodeInstance& Node) { return Node.NodeID == NodeID; });
	}

	FMetaSoundNodeInstancePins GetNodePins(const FString& Node)
	{
		FMetaSoundNodeInstancePins Pins;
		ExpectNoRaise([this, &Pins, &Node]() { Pins = UMetaSoundEditorSubsystem::GetNodePins(MetaSound.Get(), DefaultPage, Node); });
		return Pins;
	}

	static const FMetaSoundNodeInstancePin* FindPin(const TArray<FMetaSoundNodeInstancePin>& Pins, FName PinName)
	{
		return Pins.FindByPredicate([PinName](const FMetaSoundNodeInstancePin& Pin) { return Pin.Name == PinName; });
	}

	FMetaSoundNodeInstance AddGraphInputNode(FName Input)
	{
		FMetaSoundNodeInstance Node;
		ExpectNoRaise([this, &Node, Input]() { Node = UMetaSoundEditorSubsystem::AddGraphInputNode(MetaSound.Get(), DefaultPage, Input); });
		return Node;
	}

	void RemoveGraphOutputNode(FName Output)
	{
		ExpectNoRaise([this, Output]() { UMetaSoundEditorSubsystem::RemoveGraphOutputNode(MetaSound.Get(), DefaultPage, Output); });
	}

	void Connect(const FString& FromNode, FName FromPin, const FString& ToNode, FName ToPin)
	{
		ExpectNoRaise([this, &FromNode, FromPin, &ToNode, ToPin]() { UMetaSoundEditorSubsystem::ConnectNodes(MetaSound.Get(), DefaultPage, FromNode, FromPin, ToNode, ToPin); });
	}

	bool HasEdge(const FString& FromNode, const FString& ToNode)
	{
		return GetEdges().ContainsByPredicate([&FromNode, &ToNode](const FMetaSoundGraphEdge& Edge) { return Edge.FromNode == FromNode && Edge.ToNode == ToNode; });
	}

	void TestDroppedEdge(const FMetaSoundPageEdges& PageEdges, FName ExpectedPage, const FString& FromNode, const FString& ToNode)
	{
		TestEqual(TEXT("Dropped edge page"), PageEdges.PageName, ExpectedPage);
		if (TestEqual(TEXT("Dropped edges on the page"), PageEdges.Edges.Num(), 1))
		{
			TestEqual(TEXT("Dropped edge from"), PageEdges.Edges[0].FromNode, FromNode);
			TestEqual(TEXT("Dropped edge to"), PageEdges.Edges[0].ToNode, ToNode);
			TestTrue(TEXT("Dropped edge resolves"), PageEdges.Edges[0].Problem.IsEmpty());
		}
	}

	TArray<FMetaSoundGraphEdge> GetEdges()
	{
		TArray<FMetaSoundGraphEdge> Edges;
		ExpectNoRaise([this, &Edges]() { Edges = UMetaSoundEditorSubsystem::GetEdges(MetaSound.Get(), DefaultPage); });
		return Edges;
	}

	// Writes the document directly: the builder asserts on an edge it can't resolve.
	FMetasoundFrontendGraph& MutableDefaultGraph()
	{
		TScriptInterface<IMetaSoundDocumentInterface> DocInterface(MetaSound.Get());
		return const_cast<FMetasoundFrontendDocument&>(DocInterface->GetConstDocument()).RootGraph.FindGraphChecked(Metasound::Frontend::DefaultPageID);
	}

	const FMetasoundFrontendVariable* FindVariable(FName Name)
	{
		return AssetBuilder().GetConstBuilder().FindGraphVariable(Name, &Metasound::Frontend::DefaultPageID);
	}

	bool AddVariable(FName Name, FName DataType)
	{
		FMetasoundFrontendLiteral Default;
		Default.SetFromLiteral(Metasound::Frontend::IDataTypeRegistry::Get().CreateDefaultLiteral(DataType));
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		AssetBuilder().AddGraphVariable(Name, DataType, Default, Result);
		return TestEqual(FString::Printf(TEXT("Added variable '%s'"), *Name.ToString()), Result, EMetaSoundBuilderResult::Succeeded);
	}

	const FMetasoundFrontendLiteral* FindSetNodeValue(FName VariableName)
	{
		const FMetasoundFrontendVariable* Variable = FindVariable(VariableName);
		if (!Variable)
		{
			return nullptr;
		}
		const FMetaSoundFrontendDocumentBuilder& DocBuilder = AssetBuilder().GetConstBuilder();
		const FMetasoundFrontendVertex* Input = DocBuilder.FindNodeInput(Variable->MutatorNodeID, FName("Value"));
		const FMetasoundFrontendVertexLiteral* VertexLiteral = Input ? DocBuilder.FindNodeInputDefault(Variable->MutatorNodeID, Input->VertexID) : nullptr;
		return VertexLiteral ? &VertexLiteral->Value : nullptr;
	}

	FMetasoundFrontendLiteral ReadVariableLiteral(FName Name)
	{
		const FMetasoundFrontendVariable* Variable = FindVariable(Name);
		return Variable ? Variable->Literal : FMetasoundFrontendLiteral();
	}

	int32 ReadVariableInt(FName Name)
	{
		const FMetasoundFrontendVariable* Variable = FindVariable(Name);
		int32 Value = INDEX_NONE;
		if (!Variable || !Variable->Literal.TryGet(Value))
		{
			AddError(FString::Printf(TEXT("Variable '%s' has no int value"), *Name.ToString()));
		}
		return Value;
	}

	TStrongObjectPtr<UPackage> PresetPackage;
	TStrongObjectPtr<UObject> Preset;
	TStrongObjectPtr<UPackage> PresetOfPresetPackage;
	TStrongObjectPtr<UObject> PresetOfPreset;

	void CreateSavedPresetOf(UObject* Parent, TStrongObjectPtr<UPackage>& OutPackage, TStrongObjectPtr<UObject>& OutPreset)
	{
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		UMetaSoundSourceBuilder* PresetBuilder = UMetaSoundBuilderSubsystem::GetChecked().CreateSourcePresetBuilder(
			"MetaSoundEditorSubsystemAssetPresetTest", TScriptInterface<IMetaSoundDocumentInterface>(Parent), Result);
		if (!TestNotNull(TEXT("Preset builder"), PresetBuilder))
		{
			return;
		}

		const FName AssetName(FString::Printf(TEXT("AssetPreset_%s"), *FGuid::NewGuid().ToString()));
		OutPackage.Reset(CreatePackage(*FString::Printf(TEXT("/Temp/MetaSoundEditorSubsystemAssetTest/%s"), *AssetName.ToString())));
		OutPreset.Reset(NewObject<UMetaSoundSource>(OutPackage.Get(), AssetName, RF_Public | RF_Standalone | RF_Transactional));

		FMetaSoundBuilderOptions Options;
		Options.Name = AssetName;
		Options.ExistingMetaSound = OutPreset.Get();
		Options.bForceUniqueClassName = true;
		Options.bAddToRegistry = true;
		PresetBuilder->Build(Options);
	}

	void CreateSavedPreset()
	{
		CreateSavedPresetOf(MetaSound.Get(), PresetPackage, Preset);
	}

	void SetRandomizerTemplate()
	{
		USoundWave* Sound = NewObject<USoundWave>();
		Sound->NumChannels = 1;
		TInstancedStruct<FMetaSoundFrontendDocumentTemplate> Template = TInstancedStruct<FMetaSoundFrontendDocumentTemplate>::Make<FMetaSoundRandomizerTemplate>();
		Template.GetMutable<FMetaSoundRandomizerTemplate>().Sounds.Add(Sound);
		AssetBuilder().SetTemplate(MoveTemp(Template));
	}

	static const UScriptStruct* FindTemplateStruct(UObject& Asset)
	{
		return Metasound::Engine::FDocumentBuilderRegistry::GetChecked().FindOrBeginBuilding(Asset).GetConstBuilder().GetConstDocumentTemplate().GetScriptStruct();
	}

	bool PresetOverridesDefault(FName Name)
	{
		return ReadMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), Name).bOverridesDefault;
	}

	float ReadPresetDefault(FName PageName)
	{
		const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(Preset.Get(), InputName);
		const FMetaSoundGraphInputPageDefault* Default = Defaults.FindByPredicate([PageName](const FMetaSoundGraphInputPageDefault& Candidate) { return Candidate.PageName == PageName; });
		if (!Default)
		{
			AddError(FString::Printf(TEXT("Preset stores no default on page '%s'"), *PageName.ToString()));
			return 0.0f;
		}
		return FloatOf(Default->Value);
	}

	void SetPresetDefault(FName PageName, float Value)
	{
		ExpectNoRaise([this, PageName, Value]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(Preset.Get(), PageName, InputName, FString::SanitizeFloat(Value)); });
	}

	void SetPresetOverridesDefault(FName Name, bool bOverridesDefault)
	{
		ExpectNoRaise([this, Name, bOverridesDefault]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(Preset.Get(), Name, bOverridesDefault); });
	}

	void RebuildPreset()
	{
		Metasound::Engine::FDocumentBuilderRegistry::GetChecked().FindOrBeginBuilding(*Preset).GetBuilder().ConfigureDocument();
	}

	static const FMetasoundFrontendClassInput* FindPresetDocumentInput(UObject& Asset, FName Name)
	{
		return Metasound::Engine::FDocumentBuilderRegistry::GetChecked().FindOrBeginBuilding(Asset).GetConstBuilder().FindGraphInput(Name);
	}

	TArray<FString> ReadPresetNodeRefs()
	{
		TArray<FString> Refs;
		Algo::Transform(UMetaSoundEditorSubsystem::GetNodes(Preset.Get(), DefaultPage), Refs, [](const FMetaSoundNodeInstance& Node) { return Node.Ref; });
		return Refs;
	}

	void SetPresetParent(UObject* Parent)
	{
		Metasound::Engine::FDocumentBuilderRegistry::GetChecked().FindOrBeginBuilding(*Preset).GetBuilder().SetTemplateProperties(
			[Parent](TStructView<FMetaSoundFrontendDocumentTemplate> Template)
			{
				if (FMetaSoundFrontendPresetTemplate* PresetTemplate = Template.GetPtr<FMetaSoundFrontendPresetTemplate>())
				{
					PresetTemplate->Parent = Parent;
				}
			});
	}

	void ClearPresetParent()
	{
		SetPresetParent(nullptr);
	}

	FMetaSoundGraphMember ReadMember(const TArray<FMetaSoundGraphMember>& Members, FName Name)
	{
		const FMetaSoundGraphMember* Member = Members.FindByPredicate([Name](const FMetaSoundGraphMember& Candidate) { return Candidate.Name == Name; });
		if (!Member)
		{
			AddError(FString::Printf(TEXT("No member '%s' listed"), *Name.ToString()));
			return FMetaSoundGraphMember();
		}
		return *Member;
	}

	FMetaSoundGraphMember ReadInput(FName Name)
	{
		return ReadMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), Name);
	}

	FMetaSoundGraphMember ReadOutput(FName Name)
	{
		return ReadMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), Name);
	}

	FMetaSoundGraphMember ReadVariable(FName Name)
	{
		return ReadMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), DefaultPage), Name);
	}

	UMetasoundEditorGraphMemberDefaultFloat* FindStoredFloatLiteral(FName Name)
	{
		const FMetasoundFrontendClassInput* Input = AssetBuilder().GetConstBuilder().FindGraphInput(Name);
		return Input ? Cast<UMetasoundEditorGraphMemberDefaultFloat>(AssetBuilder().GetConstBuilder().FindMemberMetadata(Input->NodeID)) : nullptr;
	}

	static FName OtherFloatWidget(FName Widget)
	{
		return Widget == FName("Slider") ? FName("Knob") : FName("Slider");
	}

	static FName ExpectedDefaultFloatWidget()
	{
		switch (GetDefault<UMetasoundEditorSettings>()->DefaultInputWidgetType)
		{
			case EMetasoundMemberDefaultWidget::Slider:
			{
				return "Slider";
			}
			case EMetasoundMemberDefaultWidget::RadialSlider:
			{
				return "Knob";
			}
			default:
			{
				return "None";
			}
		}
	}

	void TestFloatSettingsEqual(const TCHAR* What, const FMetaSoundFloatSettings& Actual, const FMetaSoundFloatSettings& Expected)
	{
		TestEqual(FString::Printf(TEXT("%s: clamp"), What), Actual.bClampDefault, Expected.bClampDefault);
		TestEqual(FString::Printf(TEXT("%s: range"), What), Actual.Range, Expected.Range);
		TestEqual(FString::Printf(TEXT("%s: widget"), What), Actual.Widget, Expected.Widget);
		TestEqual(FString::Printf(TEXT("%s: orientation"), What), static_cast<int32>(Actual.WidgetOrientation), static_cast<int32>(Expected.WidgetOrientation));
		TestEqual(FString::Printf(TEXT("%s: unit"), What), Actual.WidgetUnit, Expected.WidgetUnit);
		TestEqual(FString::Printf(TEXT("%s: linear output"), What), Actual.bVolumeOutputLinear, Expected.bVolumeOutputLinear);
		TestEqual(FString::Printf(TEXT("%s: dB range"), What), Actual.VolumeDecibelRange, Expected.VolumeDecibelRange);
	}

	void Undo()
	{
		if (TestNotNull(TEXT("Editor"), GEditor))
		{
			GEditor->UndoTransaction();
		}
	}

	static FString JoinAccessFlags(TConstArrayView<EMetasoundFrontendClassAccessFlags> AccessFlags)
	{
		return FString::JoinBy(AccessFlags, TEXT(", "), [](EMetasoundFrontendClassAccessFlags Flag) { return LexToString(Flag); });
	}

	void TestAccessFlags(const TCHAR* What, UObject* Asset, TConstArrayView<EMetasoundFrontendClassAccessFlags> Expected)
	{
		TestEqual(What, JoinAccessFlags(UMetaSoundEditorSubsystem::GetMetaSoundMetadata(Asset).AccessFlags), JoinAccessFlags(Expected));
	}

	void TestStoredAccessFlags(const TCHAR* What, EMetasoundFrontendClassAccessFlags Expected)
	{
		TestEqual(What, static_cast<uint32>(AssetBuilder().GetConstBuilder().GetAccessFlags()), static_cast<uint32>(Expected));
	}

	int32 GetUndoQueueLength()
	{
		return GEditor && GEditor->Trans ? GEditor->Trans->GetQueueLength() : INDEX_NONE;
	}

	int32 GetUndoableCount()
	{
		return GEditor && GEditor->Trans ? GEditor->Trans->GetQueueLength() - GEditor->Trans->GetUndoCount() : INDEX_NONE;
	}

	bool IsMemberModified(const FGuid& MemberNodeID)
	{
		const FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
		return AssetBase && AssetBase->GetConstModifyContext().GetMemberIDsModified().Contains(MemberNodeID);
	}

	void ResetModifyContext()
	{
		if (FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get()))
		{
			AssetBase->GetModifyContext().Reset();
		}
	}

	void WithPublicLock(TFunctionRef<void()> Body)
	{
		IConsoleVariable* LockCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.MetaSound.Editor.EnforceMetaverseCompliancePublicLock"));
		if (!TestNotNull(TEXT("Lock console variable"), LockCVar))
		{
			return;
		}
		const bool bWasLockEnforced = LockCVar->GetBool();
		UPackage* MetaSoundPackage = MetaSound->GetPackage();
		const EAssetAccessSpecifier PreviousSpecifier = MetaSoundPackage->GetAssetAccessSpecifier();
		IMetaSoundDocumentInterface* DocInterface = CastChecked<IMetaSoundDocumentInterface>(MetaSound.Get());
		const bool bWasPublished = DocInterface->HasBeenExplicitlyPublished();
		LockCVar->Set(true, ECVF_SetByCode);
		MetaSoundPackage->SetAssetAccessSpecifier(EAssetAccessSpecifier::Public);
		DocInterface->SetHasBeenExplicitlyPublished(true);
		ON_SCOPE_EXIT
		{
			DocInterface->SetHasBeenExplicitlyPublished(bWasPublished);
			MetaSoundPackage->SetAssetAccessSpecifier(PreviousSpecifier);
			LockCVar->Set(bWasLockEnforced, ECVF_SetByCode);
		};
		Body();
	}

	FString LockedError(const TCHAR* What)
	{
		return FString::Printf(TEXT("is %s, so its %s is locked. Duplicate it to make an editable copy"),
			*AssetAccessSpecifierAsText(EAssetAccessSpecifier::Public).ToString(), What);
	}

	bool IsUnconnectedPinsHidden(const FGuid& NodeID)
	{
		const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
		const FMetaSoundNodeInstance* Node = FindListed(Nodes, NodeID);
		if (!Node)
		{
			AddError(FString::Printf(TEXT("Node %s not listed"), *NodeID.ToString()));
			return false;
		}
		return Node->bUnconnectedPinsHidden;
	}

	FName FindInterfaceOutput()
	{
		const TArray<FMetaSoundGraphMember> Outputs = UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get());
		const FMetaSoundGraphMember* InterfaceOutput = Outputs.FindByPredicate([](const FMetaSoundGraphMember& Output) { return !Output.InterfaceName.IsNone(); });
		return InterfaceOutput ? InterfaceOutput->Name : NAME_None;
	}

	FMetaSoundGraphComment AddComment(FName PageName = Metasound::Frontend::DefaultPageName)
	{
		FMetaSoundGraphComment Comment;
		ExpectNoRaise([this, &Comment, PageName]()
		{
			Comment = UMetaSoundEditorSubsystem::AddGraphComment(MetaSound.Get(), PageName, TEXT("Oscillators"), FVector2D(100.4, -20.6), FVector2D(300.0, 150.0));
		});
		return Comment;
	}

	TOptional<FMetaSoundGraphComment> ReadComment(const FGuid& CommentID, FName PageName = Metasound::Frontend::DefaultPageName)
	{
		TArray<FMetaSoundGraphComment> Comments;
		ExpectNoRaise([this, &Comments, PageName]() { Comments = UMetaSoundEditorSubsystem::GetGraphComments(MetaSound.Get(), PageName); });
		if (const FMetaSoundGraphComment* Comment = Comments.FindByPredicate([&CommentID](const FMetaSoundGraphComment& Candidate) { return Candidate.CommentID == CommentID; }))
		{
			return *Comment;
		}
		return { };
	}

	FMetaSoundNodeInstance ReadNode(const FGuid& NodeID)
	{
		const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
		if (const FMetaSoundNodeInstance* Node = FindListed(Nodes, NodeID))
		{
			return *Node;
		}
		AddError(FString::Printf(TEXT("No node '%s' listed"), *NodeID.ToString()));
		return FMetaSoundNodeInstance();
	}

	FMetasoundAssetBase& AssetBaseChecked()
	{
		FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
		check(AssetBase);
		return *AssetBase;
	}

	TSharedPtr<const Metasound::FGraph> GetRegisteredGraph()
	{
		return Metasound::Frontend::INodeClassRegistry::GetChecked().GetGraph(AssetBaseChecked().GetGraphRegistryKey());
	}

	void TestReregisters(const TCHAR* What, TFunctionRef<void()> Edit)
	{
		const TSharedPtr<const Metasound::FGraph> Before = GetRegisteredGraph();
		Edit();
		const TSharedPtr<const Metasound::FGraph> After = GetRegisteredGraph();
		TestTrue(FString::Printf(TEXT("%s re-registers"), What), After.IsValid() && After != Before);
	}

	const FMetasoundFrontendClassInput* FindRegisteredInput(FMetasoundFrontendClass& OutClass, FName Name)
	{
		OutClass = FMetasoundFrontendClass();
		Metasound::Frontend::INodeClassRegistry::GetChecked().FindFrontendClassFromRegistered(AssetBaseChecked().GetGraphRegistryKey().NodeKey, OutClass);
		return OutClass.GetDefaultInterface().Inputs.FindByPredicate([Name](const FMetasoundFrontendClassInput& Input) { return Input.Name == Name; });
	}

	UMetasoundEditorGraph* SyncEditorGraph()
	{
		UMetasoundEditorGraph* Graph = nullptr;
		Metasound::Editor::FGraphBuilder::BindEditorGraph(AssetBuilder().GetConstBuilder(), &Graph);
		if (TestNotNull(TEXT("Editor graph"), Graph))
		{
			Metasound::Editor::FGraphBuilder::SynchronizeGraph(AssetBuilder().GetBuilder(), *Graph);
		}
		return Graph;
	}

	static UMetasoundEditorGraphCommentNode* FindEditorComment(UMetasoundEditorGraph& Graph, const FGuid& CommentID)
	{
		TArray<UMetasoundEditorGraphCommentNode*> CommentNodes;
		Graph.GetNodesOfClass(CommentNodes);
		UMetasoundEditorGraphCommentNode* const* Found = CommentNodes.FindByPredicate([&CommentID](const UMetasoundEditorGraphCommentNode* Node) { return Node->GetCommentID() == CommentID; });
		return Found ? *Found : nullptr;
	}

	static UMetasoundEditorGraphNode* FindEditorNode(UMetasoundEditorGraph& Graph, const FGuid& NodeID)
	{
		TArray<UMetasoundEditorGraphNode*> EditorNodes;
		Graph.GetNodesOfClass(EditorNodes);
		UMetasoundEditorGraphNode* const* Found = EditorNodes.FindByPredicate([&NodeID](const UMetasoundEditorGraphNode* Node) { return Node->GetNodeID() == NodeID; });
		return Found ? *Found : nullptr;
	}

	struct FCommentEdit
	{
		const TCHAR* Name;
		TFunction<void(UObject*, FName, const FGuid&)> Call;
		TFunction<bool(const FMetaSoundGraphComment&)> HasNewValue;
	};

	static TArray<FCommentEdit> MakeCommentEdits()
	{
		return {
			{ TEXT("SetGraphCommentText"),
				[](UObject* Asset, FName Page, const FGuid& ID) { UMetaSoundEditorSubsystem::SetGraphCommentText(Asset, Page, ID, TEXT("Filters")); },
				[](const FMetaSoundGraphComment& Comment) { return Comment.Text == TEXT("Filters"); } },
			{ TEXT("SetGraphCommentPosition"),
				[](UObject* Asset, FName Page, const FGuid& ID) { UMetaSoundEditorSubsystem::SetGraphCommentPosition(Asset, Page, ID, FVector2D(-400.0, 250.0)); },
				[](const FMetaSoundGraphComment& Comment) { return Comment.Position == FVector2D(-400.0, 250.0); } },
			{ TEXT("SetGraphCommentSize"),
				[](UObject* Asset, FName Page, const FGuid& ID) { UMetaSoundEditorSubsystem::SetGraphCommentSize(Asset, Page, ID, FVector2D(640.0, 480.0)); },
				[](const FMetaSoundGraphComment& Comment) { return Comment.Size == FVector2D(640.0, 480.0); } },
			{ TEXT("SetGraphCommentColor"),
				[](UObject* Asset, FName Page, const FGuid& ID) { UMetaSoundEditorSubsystem::SetGraphCommentColor(Asset, Page, ID, FLinearColor::Red); },
				[](const FMetaSoundGraphComment& Comment) { return Comment.Color == FLinearColor::Red; } },
			{ TEXT("SetGraphCommentFontSize"),
				[](UObject* Asset, FName Page, const FGuid& ID) { UMetaSoundEditorSubsystem::SetGraphCommentFontSize(Asset, Page, ID, 40); },
				[](const FMetaSoundGraphComment& Comment) { return Comment.FontSize == 40; } },
			{ TEXT("SetGraphCommentGroupMovement"),
				[](UObject* Asset, FName Page, const FGuid& ID) { UMetaSoundEditorSubsystem::SetGraphCommentGroupMovement(Asset, Page, ID, false); },
				[](const FMetaSoundGraphComment& Comment) { return !Comment.bGroupMovement; } },
			{ TEXT("SetGraphCommentColorBubble"),
				[](UObject* Asset, FName Page, const FGuid& ID) { UMetaSoundEditorSubsystem::SetGraphCommentColorBubble(Asset, Page, ID, true); },
				[](const FMetaSoundGraphComment& Comment) { return Comment.bColorBubble; } },
		};
	}

	static FMetaSoundGraphComment ToScriptComment(const FGuid& CommentID, const FMetaSoundFrontendGraphComment& Comment)
	{
		FMetaSoundGraphComment Entry;
		Entry.CommentID = CommentID;
		Entry.Text = Comment.Comment;
		Entry.Position = FVector2D(Comment.Position.X, Comment.Position.Y);
		Entry.Size = FVector2D(Comment.Size.X, Comment.Size.Y);
		Entry.Color = Comment.Color;
		Entry.FontSize = Comment.FontSize;
		Entry.bGroupMovement = Comment.MoveMode == EMetaSoundFrontendGraphCommentMoveMode::GroupMovement;
		Entry.bColorBubble = Comment.bColorBubble;
		return Entry;
	}

	static constexpr const TCHAR* CreateFolder = TEXT("/Game/MetaSoundEditorSubsystemAssetSpec");
	TArray<TStrongObjectPtr<UObject>> CreatedAssets;

	static FString MakeCreateAssetName()
	{
		return FString::Printf(TEXT("MS_Create_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short));
	}

	template <typename TCreated>
	TCreated* TrackCreated(TCreated* Asset)
	{
		if (Asset)
		{
			CreatedAssets.Emplace(Asset);
			TestFalse(FString::Printf(TEXT("'%s' isn't saved to disk"), *Asset->GetName()), FPackageName::DoesPackageExist(Asset->GetPackage()->GetName()));
		}
		return Asset;
	}

	void DestroyCreatedAssets()
	{
		for (int32 Index = CreatedAssets.Num() - 1; Index >= 0; --Index)
		{
			if (CreatedAssets[Index])
			{
				FAssetRegistryModule::AssetDeleted(CreatedAssets[Index].Get());
			}
			TStrongObjectPtr<UPackage> AssetPackage(CreatedAssets[Index] ? CreatedAssets[Index]->GetPackage() : nullptr);
			DestroySavedAsset(AssetPackage, CreatedAssets[Index]);
		}
		CreatedAssets.Reset();
	}

	static bool IsPreset(UObject& Asset)
	{
		return Asset.IsAsset() && Metasound::Engine::FDocumentBuilderRegistry::GetChecked().FindOrBeginBuilding(Asset).GetConstBuilder().IsPreset();
	}

	static bool HasMember(const TArray<FMetaSoundGraphMember>& Members, FName Name)
	{
		return Members.ContainsByPredicate([Name](const FMetaSoundGraphMember& Member) { return Member.Name == Name; });
	}

	static bool HasInterface(UObject* Asset, FName InterfaceName)
	{
		return UMetaSoundEditorSubsystem::GetMetaSoundInterfaces(Asset).ContainsByPredicate([InterfaceName](const FMetasoundFrontendVersion& Version) { return Version.Name == InterfaceName; });
	}

	static FName FirstInterfaceInput(FName InterfaceName)
	{
		FMetasoundFrontendInterface Interface;
		if (Metasound::Frontend::ISearchEngine::Get().FindInterfaceWithHighestVersion(InterfaceName, Interface) && !Interface.Inputs.IsEmpty())
		{
			return Interface.Inputs[0].Name;
		}
		return NAME_None;
	}

	void WithExperimentalClassesHidden(TFunctionRef<void()> Body)
	{
		IConsoleVariable* ShowCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.MetaSound.Editor.ShowExperimentalNodes"));
		if (!TestNotNull(TEXT("Experimental console variable"), ShowCVar))
		{
			return;
		}
		const bool bWasShown = ShowCVar->GetBool();
		ShowCVar->SetWithCurrentPriority(false);
		ON_SCOPE_EXIT
		{
			ShowCVar->SetWithCurrentPriority(bWasShown);
		};
		if (TestFalse(TEXT("Experimental classes hidden"), ShowCVar->GetBool()))
		{
			Body();
		}
	}

	const FMetasoundFrontendClassName VersionedClass { TEXT("Test"), MetaSoundEditorSubsystemAssetTestPrivate::VersionedName, TEXT("") };

	bool RegisterVersionedNodes()
	{
		using namespace MetaSoundEditorSubsystemAssetTestPrivate;
		return Metasound::Frontend::RegisterNode<FVersionedV1Node>(VersionedModuleInfo)
			&& Metasound::Frontend::RegisterNode<FVersionedV2Node>(VersionedModuleInfo)
			&& Metasound::Frontend::RegisterNode<FVersionedV3Node>(VersionedModuleInfo);
	}

	static void UnregisterVersionedNodes()
	{
		using namespace MetaSoundEditorSubsystemAssetTestPrivate;
		Metasound::Frontend::UnregisterNode<FVersionedV1Node>(VersionedModuleInfo);
		Metasound::Frontend::UnregisterNode<FVersionedV2Node>(VersionedModuleInfo);
		Metasound::Frontend::UnregisterNode<FVersionedV3Node>(VersionedModuleInfo);
	}

	FMetaSoundNodeInstance AddVersionedNode(int32 MajorVersion)
	{
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundNodeHandle Node = AssetBuilder().AddNodeByClassName(VersionedClass, Result, MajorVersion);
		TestEqual(FString::Printf(TEXT("Added a version %d node"), MajorVersion), Result, EMetaSoundBuilderResult::Succeeded);
		PlaceUnplacedNodes();
		return ReadNode(Node.NodeID);
	}

	TArray<FString> UpdateNodeClasses(const TArray<FString>& Nodes)
	{
		TArray<FString> Updated;
		ExpectNoRaise([this, &Nodes, &Updated]() { Updated = UMetaSoundEditorSubsystem::UpdateNodeClasses(MetaSound.Get(), DefaultPage, Nodes); });
		return Updated;
	}

	int32 CountVersionedDependencies(int32 MajorVersion)
	{
		const TArray<FMetasoundFrontendClass>& Dependencies = AssetBuilder().GetConstBuilder().GetConstDocumentChecked().Dependencies;
		return Algo::CountIf(Dependencies, [this, MajorVersion](const FMetasoundFrontendClass& Dependency)
		{
			return Dependency.Metadata.GetClassName() == VersionedClass && Dependency.Metadata.GetVersion().Major == MajorVersion;
		});
	}

	bool IsEligibleForUpgrade(const FGuid& NodeID)
	{
		UMetasoundEditorGraph* Graph = nullptr;
		Metasound::Editor::FGraphBuilder::BindEditorGraph(AssetBuilder().GetConstBuilder(), &Graph);
		if (!TestNotNull(TEXT("Editor graph"), Graph))
		{
			return false;
		}
		constexpr bool bSkipIfModifyContextUnchanged = false;
		Metasound::Editor::FGraphBuilder::SynchronizeGraph(AssetBuilder().GetBuilder(), *Graph, bSkipIfModifyContextUnchanged);
		UMetasoundEditorGraphExternalNode* Node = Cast<UMetasoundEditorGraphExternalNode>(FindEditorNode(*Graph, NodeID));
		if (!TestNotNull(TEXT("Editor node"), Node))
		{
			return false;
		}
		Metasound::Editor::FGraphNodeValidationResult Result(*Node);
		Node->Validate(AssetBuilder().GetConstBuilder(), Result);
		return Node->ErrorMsg.Contains(TEXT("Eligible for upgrade"));
	}

	float ReadPinValue(const FString& Node, FName PinName)
	{
		const FMetaSoundNodeInstancePins Pins = GetNodePins(Node);
		const FMetaSoundNodeInstancePin* Pin = FindPin(Pins.Inputs, PinName);
		return Pin ? FloatOf(Pin->Value) : -1.0f;
	}

	TOptional<FMetasoundFrontendClassName> AddPatchNodesThenRenamePatchInput()
	{
		UMetaSoundPatch* Patch = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName()));
		if (!TestNotNull(TEXT("Patch"), Patch))
		{
			return { };
		}
		ExpectNoRaise([Patch]()
		{
			UMetaSoundEditorSubsystem::CreateGraphInput(Patch, "Rate", "Float");
			UMetaSoundEditorSubsystem::CreateGraphInput(Patch, "Depth", "Float");
			UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(Patch, { EMetasoundFrontendClassAccessFlags::Referenceable });
		});

		FMetasoundFrontendClassName PatchClass;
		for (int32 Count = 0; Count < 2; ++Count)
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			const FMetaSoundNodeHandle Handle = AssetBuilder().AddNode(TScriptInterface<IMetaSoundDocumentInterface>(Patch), Result);
			if (!TestEqual(TEXT("Added a patch node"), Result, EMetaSoundBuilderResult::Succeeded))
			{
				return { };
			}
			PatchClass = ReadNode(Handle.NodeID).ClassName;
		}
		ExpectNoRaise([Patch]() { UMetaSoundEditorSubsystem::SetGraphInputName(Patch, "Rate", "Speed"); });
		return PatchClass;
	}

	FMetaSoundNodeInstance TestAddReturnsNewNode(TFunctionRef<FMetaSoundNodeInstance()> Add)
	{
		TSet<FGuid> NodeIDsBefore;
		for (const FMetaSoundNodeInstance& Node : GetNodes())
		{
			NodeIDsBefore.Add(Node.NodeID);
		}
		FMetaSoundNodeInstance Added;
		ExpectNoRaise([&Added, &Add]() { Added = Add(); });
		TestFalse(TEXT("Returned node existed before the add"), NodeIDsBefore.Contains(Added.NodeID));
		TestNotNull(TEXT("Returned node listed"), FindListed(GetNodes(), Added.NodeID));
		return Added;
	}

	void TestPatchNodesSynced(const FMetasoundFrontendClassName& PatchClass, int32 ExpectedCount)
	{
		int32 SyncedCount = 0;
		for (const FMetaSoundNodeInstance& Node : GetNodes())
		{
			if (Node.ClassName == PatchClass && FindPin(GetNodePins(Node.Ref).Inputs, "Speed"))
			{
				++SyncedCount;
			}
		}
		TestEqual(TEXT("Patch nodes with the renamed input"), SyncedCount, ExpectedCount);
	}

END_DEFINE_SPEC(FMetaSoundEditorSubsystemAssetSpec)

void FMetaSoundEditorSubsystemAssetSpec::Define()
{
	BeforeEach([this]()
	{
		DeclareTestPages();
		CreateSavedSource();
	});

	AfterEach([this]()
	{
		DestroySavedSource();
		RestorePageSettings();
	});

	Describe(TEXT("Members"), [this]()
	{
		It(TEXT("GetGraphInputs lists name, data type, constructor flag and interface"), [this]()
		{
			const TArray<FMetaSoundGraphMember> Inputs = UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get());
			const FMetaSoundGraphMember* Gain = Inputs.FindByPredicate([this](const FMetaSoundGraphMember& Member) { return Member.Name == InputName; });
			const FMetaSoundGraphMember* Seed = Inputs.FindByPredicate([](const FMetaSoundGraphMember& Member) { return Member.Name == "Seed"; });
			const FMetaSoundGraphMember* OnPlay = Inputs.FindByPredicate([](const FMetaSoundGraphMember& Member) { return Member.Name == "UE.Source.OnPlay"; });
			if (TestNotNull(TEXT("Gain listed"), Gain) && TestNotNull(TEXT("Seed listed"), Seed) && TestNotNull(TEXT("On Play listed"), OnPlay))
			{
				TestEqual(TEXT("Gain type"), Gain->DataType, FName("Float"));
				TestFalse(TEXT("Gain read every block"), Gain->bIsConstructor);
				TestTrue(TEXT("Seed read at construction"), Seed->bIsConstructor);
				TestTrue(TEXT("Authored input has no interface"), Gain->InterfaceName.IsNone());
				TestEqual(TEXT("On Play comes from the source interface"), OnPlay->InterfaceName, FName("UE.Source"));
			}
		});

		It(TEXT("GetGraphOutputs lists outputs, naming the interface each comes from"), [this]()
		{
			const TArray<FMetaSoundGraphMember> Outputs = UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get());
			TestTrue(TEXT("Source interface outputs listed"), Outputs.Num() > 1);
			TestTrue(TEXT("Authored output listed"), Outputs.ContainsByPredicate([](const FMetaSoundGraphMember& Output) { return Output.Name == "Level"; }));
			for (const FMetaSoundGraphMember& Output : Outputs)
			{
				if (Output.Name == "Level")
				{
					TestEqual(TEXT("Level type"), Output.DataType, FName("Float"));
					TestTrue(TEXT("Authored output has no interface"), Output.InterfaceName.IsNone());
				}
				else
				{
					TestFalse(FString::Printf(TEXT("'%s' names its interface"), *Output.Name.ToString()), Output.InterfaceName.IsNone());
				}
			}
		});

		It(TEXT("GetGraphVariables lists the page's variables"), [this]()
		{
			const TArray<FMetaSoundGraphMember> Variables = UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), Metasound::Frontend::DefaultPageName);
			if (TestEqual(TEXT("One variable"), Variables.Num(), 1))
			{
				TestEqual(TEXT("Name"), Variables[0].Name, FName("Count"));
				TestEqual(TEXT("Type"), Variables[0].DataType, FName("Int32"));
			}
		});

		It(TEXT("GetGraphVariables raises when the page has no graph"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), LowPage); });
		});
	});

	Describe(TEXT("Create and remove members"), [this]()
	{
		It(TEXT("CreateGraphInput adds an input with a node on every page"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			FMetaSoundGraphMember Created;
			ExpectNoRaise([this, &Created]() { Created = UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Freq", "Float"); });
			TestEqual(TEXT("Returned name"), Created.Name, FName("Freq"));
			TestEqual(TEXT("Returned type"), Created.DataType, FName("Float"));
			TestFalse(TEXT("Read every block"), Created.bIsConstructor);
			TestTrue(TEXT("No interface"), Created.InterfaceName.IsNone());
			TestTrue(TEXT("Listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "Freq"));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphInputNode(MetaSound.Get(), LowPage, "Freq"); });
			TestEqual(TEXT("Default page default"), UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), "Freq").Num(), 1);
		});

		It(TEXT("CreateGraphInput and CreateGraphOutput make constructor members"), [this]()
		{
			FMetaSoundGraphMember Input;
			FMetaSoundGraphMember Output;
			ExpectNoRaise([this, &Input]() { Input = UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Steps", "Int32", true); });
			ExpectNoRaise([this, &Output]() { Output = UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Steps", "Int32", true); });
			TestTrue(TEXT("Constructor input"), Input.bIsConstructor);
			TestTrue(TEXT("Constructor output"), Output.bIsConstructor);
		});

		It(TEXT("CreateGraphOutput adds an output whose node has no location"), [this]()
		{
			FMetaSoundGraphMember Created;
			ExpectNoRaise([this, &Created]() { Created = UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Out", "Audio"); });
			TestEqual(TEXT("Returned type"), Created.DataType, FName("Audio"));
			TestTrue(TEXT("Listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Out"));
			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			const FMetaSoundNodeInstance* OutputNode = Nodes.FindByPredicate([](const FMetaSoundNodeInstance& Node) { return Node.MemberName == "Out"; });
			if (TestNotNull(TEXT("Output node listed"), OutputNode))
			{
				TestFalse(TEXT("Not placed"), OutputNode->bHasLocation);
			}
		});

		It(TEXT("an input and an output may share a name"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), InputName, "Float"); });
		});

		It(TEXT("CreateGraphInput raises on a bad name"), [this]()
		{
			ExpectRaise(TEXT("CreateGraphInput: InputName must not be empty"), [this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), NAME_None, "Float"); });
			ExpectRaise(TEXT("'Bad,Name' can't be a graph input name"), [this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Bad,Name", "Float"); });
			ExpectRaise(TEXT("has a graph input named 'Gain' already"), [this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), InputName, "Float"); });
			ExpectRaise(TEXT("'Gain.Fine' can't use namespace 'Gain': a graph input has that name"), [this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Gain.Fine", "Float"); });
			ExpectRaise(TEXT("'UE.Source' is the namespace of graph input 'UE.Source.OnPlay'"), [this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "UE.Source", "Float"); });
			TestFalse(TEXT("Nothing added"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "Bad,Name"));
		});

		It(TEXT("CreateGraphOutput raises on a bad name"), [this]()
		{
			ExpectRaise(TEXT("CreateGraphOutput: OutputName must not be empty"), [this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), NAME_None, "Float"); });
			ExpectRaise(TEXT("has a graph output named 'Level' already"), [this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Level", "Float"); });
		});

		It(TEXT("create raises on a data type a member can't use"), [this]()
		{
			ExpectRaise(TEXT("CreateGraphInput: 'Nope' is not a data type a graph member can use"), [this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Freq", "Nope"); });
			ExpectRaise(TEXT("CreateGraphOutput: 'Nope' is not a data type a graph member can use"), [this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Out", "Nope"); });
			ExpectRaise(TEXT("CreateGraphVariable: 'Nope' is not a data type a graph member can use"), [this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), DefaultPage, "Pitch", "Nope"); });
		});

		It(TEXT("create raises on a constructor member of a type that has no constructor form"), [this]()
		{
			ExpectRaise(TEXT("'Audio' can't be the data type of a constructor input"), [this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "In", "Audio", true); });
			ExpectRaise(TEXT("'Audio' can't be the data type of a constructor output"), [this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Out", "Audio", true); });
		});

		It(TEXT("create and remove raise on a preset"), [this]()
		{
			CreateSavedPreset();
			const FString Expected = TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited");
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::CreateGraphInput(Preset.Get(), "Freq", "Float"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(Preset.Get(), "Out", "Float"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(Preset.Get(), DefaultPage, "Pitch", "Float"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::RemoveGraphInput(Preset.Get(), InputName); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::RemoveGraphOutput(Preset.Get(), "Level"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::RemoveGraphVariable(Preset.Get(), DefaultPage, "Count"); });
		});

		It(TEXT("graph edits raise on a MetaSound built from a template"), [this]()
		{
			USoundWave* Sound = NewObject<USoundWave>();
			Sound->NumChannels = 1;
			TInstancedStruct<FMetaSoundFrontendDocumentTemplate> Template = TInstancedStruct<FMetaSoundFrontendDocumentTemplate>::Make<FMetaSoundRandomizerTemplate>();
			Template.GetMutable<FMetaSoundRandomizerTemplate>().Sounds.Add(Sound);
			AssetBuilder().SetTemplate(MoveTemp(Template));

			const FString Expected = TEXT("uses the Randomizer template; its graph is rebuilt from the template, so it can't be edited");
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Freq", "Float"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Out", "Float"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), DefaultPage, "Pitch", "Float"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::RemoveGraphInput(MetaSound.Get(), "Freq"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::RemoveGraphOutput(MetaSound.Get(), "Out"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::RemoveGraphVariable(MetaSound.Get(), DefaultPage, "Pitch"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			TestFalse(TEXT("Nothing added"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "Freq"));
		});

		It(TEXT("CreateGraphInput undoes in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Freq", "Float"); });
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestFalse(TEXT("Gone after undo"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "Freq"));
		});

		It(TEXT("RemoveGraphInput removes the input, its canvas nodes and their edges"), [this]()
		{
			FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
			if (!TestNotNull(TEXT("Asset base"), AssetBase))
			{
				return;
			}
			const FMetaSoundNodeInstance Sine = AddNode();
			const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
			Connect(Gain.Ref, "Value", Sine.Ref, "Frequency");
			AssetBase->GetModifyContext().Reset();

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphInput(MetaSound.Get(), InputName); });
			TestFalse(TEXT("Not listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), InputName));
			TestNull(TEXT("Canvas node gone"), FindListed(GetNodes(), Gain.NodeID));
			TestFalse(TEXT("Edge gone"), GetEdges().ContainsByPredicate([&Sine](const FMetaSoundGraphEdge& Edge) { return Edge.ToNode == Sine.Ref; }));
			TestTrue(TEXT("Neighbour modified"), AssetBase->GetConstModifyContext().GetNodeIDsModified().Contains(Sine.NodeID));
		});

		It(TEXT("RemoveGraphInput leaves the package dirty when the document refuses after removing nodes"), [this]()
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			constexpr bool bDuplicateLastGraph = false;
			constexpr bool bSetAsBuildGraph = false;
			AssetBuilder().AddGraphPage(LowPage, bDuplicateLastGraph, bSetAsBuildGraph, Result);
			if (!TestEqual(TEXT("Empty page added"), Result, EMetaSoundBuilderResult::Succeeded))
			{
				return;
			}
			MetaSound->GetPackage()->SetDirtyFlag(false);

			ExpectRaise(FString::Printf(TEXT("The document refused to remove graph input '%s'"), *InputName.ToString()),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphInput(MetaSound.Get(), InputName); });
			TestTrue(TEXT("Still listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), InputName));
			TestTrue(TEXT("The refusal removed nodes, so the package stays dirty"), MetaSound->GetPackage()->IsDirty());
		});

		It(TEXT("RemoveGraphInput undoes in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphInput(MetaSound.Get(), InputName); });
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestTrue(TEXT("Back after undo"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), InputName));
		});

		It(TEXT("RemoveGraphOutput removes the output and its node"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphOutput(MetaSound.Get(), "Level"); });
			TestFalse(TEXT("Not listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Level"));
			TestFalse(TEXT("Node gone"), GetNodes().ContainsByPredicate([](const FMetaSoundNodeInstance& Node) { return Node.MemberName == "Level"; }));
		});

		It(TEXT("remove raises on an unknown member"), [this]()
		{
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::RemoveGraphInput(MetaSound.Get(), "Missing"); });
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::RemoveGraphOutput(MetaSound.Get(), "Missing"); });
			ExpectRaise(TEXT("RemoveGraphVariable: Page 'Default' has no variable 'Missing'. Variables: Count"),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphVariable(MetaSound.Get(), DefaultPage, "Missing"); });
		});

		It(TEXT("remove raises on an interface member"), [this]()
		{
			ExpectRaise(TEXT("RemoveGraphInput: 'UE.Source.OnPlay' belongs to interface 'UE.Source'. Remove the interface instead"),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphInput(MetaSound.Get(), "UE.Source.OnPlay"); });
			const TArray<FMetaSoundGraphMember> Outputs = UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get());
			const FMetaSoundGraphMember* InterfaceOutput = Outputs.FindByPredicate([](const FMetaSoundGraphMember& Output) { return !Output.InterfaceName.IsNone(); });
			if (TestNotNull(TEXT("Interface output"), InterfaceOutput))
			{
				const FName OutputName = InterfaceOutput->Name;
				ExpectRaise(FString::Printf(TEXT("RemoveGraphOutput: '%s' belongs to interface '%s'. Remove the interface instead"), *OutputName.ToString(), *InterfaceOutput->InterfaceName.ToString()),
					[this, OutputName]() { UMetaSoundEditorSubsystem::RemoveGraphOutput(MetaSound.Get(), OutputName); });
			}
			TestTrue(TEXT("Still listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "UE.Source.OnPlay"));
		});

		It(TEXT("CreateGraphVariable adds a variable to one page"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			FMetaSoundGraphMember Created;
			ExpectNoRaise([this, &Created]() { Created = UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), LowPage, "Pitch", "Float"); });
			TestEqual(TEXT("Returned name"), Created.Name, FName("Pitch"));
			TestEqual(TEXT("Returned type"), Created.DataType, FName("Float"));
			TestTrue(TEXT("Listed on its page"), HasMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), LowPage), "Pitch"));
			TestFalse(TEXT("Not on Default"), HasMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), DefaultPage), "Pitch"));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), LowPage, "Pitch"); });
		});

		It(TEXT("CreateGraphVariable raises on a bad name or a page without a graph"), [this]()
		{
			ExpectRaise(TEXT("CreateGraphVariable: VariableName must not be empty"), [this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), DefaultPage, NAME_None, "Float"); });
			ExpectRaise(TEXT("The page has a variable named 'Count' already"), [this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), DefaultPage, "Count", "Float"); });
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), LowPage, "Pitch", "Float"); });
		});

		It(TEXT("CreateGraphVariable undoes in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), DefaultPage, "Pitch", "Float"); });
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestFalse(TEXT("Gone after undo"), HasMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), DefaultPage), "Pitch"));
		});

		It(TEXT("RemoveGraphVariable removes the variable, its nodes and their edges"), [this]()
		{
			FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
			if (!TestNotNull(TEXT("Asset base"), AssetBase))
			{
				return;
			}
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), DefaultPage, "Pitch", "Float"); });
			const FMetaSoundNodeInstance Sine = AddNode();
			FMetaSoundNodeInstance Get;
			FMetaSoundNodeInstance Set;
			ExpectNoRaise([this, &Get]() { Get = UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, "Pitch"); });
			ExpectNoRaise([this, &Set]() { Set = UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, "Pitch"); });
			Connect(Get.Ref, "Value", Sine.Ref, "Frequency");
			AssetBase->GetModifyContext().Reset();

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphVariable(MetaSound.Get(), DefaultPage, "Pitch"); });
			TestFalse(TEXT("Not listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), DefaultPage), "Pitch"));
			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			TestNull(TEXT("Get node gone"), FindListed(Nodes, Get.NodeID));
			TestNull(TEXT("Set node gone"), FindListed(Nodes, Set.NodeID));
			TestFalse(TEXT("Edge gone"), GetEdges().ContainsByPredicate([&Sine](const FMetaSoundGraphEdge& Edge) { return Edge.ToNode == Sine.Ref; }));
			TestTrue(TEXT("Neighbour modified"), AssetBase->GetConstModifyContext().GetNodeIDsModified().Contains(Sine.NodeID));
			TestTrue(TEXT("Other variable kept"), HasMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), DefaultPage), "Count"));
		});

		It(TEXT("RemoveGraphVariable on a second page removes only that page's nodes"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), LowPage, "Pitch", "Float"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), LowPage, "Pitch"); });
			const FMetaSoundPageSettings* LowSettings = GetDefault<UMetaSoundSettings>()->FindPageSettings(LowPage);
			if (!TestNotNull(TEXT("Low page settings"), LowSettings))
			{
				return;
			}
			const FGuid LowPageID = LowSettings->UniqueId;
			const FMetasoundFrontendVariable* Variable = AssetBuilder().GetConstBuilder().FindGraphVariable("Pitch", &LowPageID);
			if (!TestNotNull(TEXT("Variable on the page"), Variable))
			{
				return;
			}
			TestTrue(TEXT("Set node made a mutator"), Variable->MutatorNodeID.IsValid());
			const TSet<FGuid> VariableNodeIDs = { Variable->VariableNodeID, Variable->MutatorNodeID };
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphVariable(MetaSound.Get(), LowPage, "Pitch"); });
			TScriptInterface<IMetaSoundDocumentInterface> DocInterface(MetaSound.Get());
			const FMetasoundFrontendGraph& LowGraph = DocInterface->GetConstDocument().RootGraph.FindConstGraphChecked(LowPageID);
			TestFalse(TEXT("No variable nodes left on the page"), LowGraph.Nodes.ContainsByPredicate([&VariableNodeIDs](const FMetasoundFrontendNode& Node) { return VariableNodeIDs.Contains(Node.GetID()); }));

			const FMetasoundFrontendVariable* DefaultCount = FindVariable("Count");
			if (!TestNotNull(TEXT("Default Count"), DefaultCount))
			{
				return;
			}
			const FGuid DefaultCountNodeID = DefaultCount->VariableNodeID;
			const FGuid CountID = DefaultCount->ID;
			UMetaSoundFrontendMemberMetadata* CountMetadata = NewObject<UMetaSoundFrontendMemberMetadata>(MetaSound.Get());
			CountMetadata->MemberID = CountID;
			AssetBuilder().GetBuilder().SetMemberMetadata(*CountMetadata);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphVariable(MetaSound.Get(), LowPage, "Count"); });
			TestFalse(TEXT("Low page loses Count"), HasMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), LowPage), "Count"));
			const FMetasoundFrontendGraph& DefaultGraph = DocInterface->GetConstDocument().RootGraph.FindConstGraphChecked(Metasound::Frontend::DefaultPageID);
			TestTrue(TEXT("Default page keeps its copy's node, which shares the ID"),
				DefaultGraph.Nodes.ContainsByPredicate([DefaultCountNodeID](const FMetasoundFrontendNode& Node) { return Node.GetID() == DefaultCountNodeID; }));
			TestTrue(TEXT("Default keeps Count"), HasMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), DefaultPage), "Count"));
			TestNotNull(TEXT("Default's Count keeps its metadata"), AssetBuilder().GetConstBuilder().FindMemberMetadata(CountID));

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphVariable(MetaSound.Get(), DefaultPage, "Count"); });
			TestNull(TEXT("Metadata cleared once no page has Count"), AssetBuilder().GetConstBuilder().FindMemberMetadata(CountID));
		});

		It(TEXT("CreateGraphOutput, RemoveGraphOutput and RemoveGraphVariable undo in one step"), [this]()
		{
			if (!TestNotNull(TEXT("Editor"), GEditor))
			{
				return;
			}
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Out", "Audio"); });
			GEditor->UndoTransaction();
			TestFalse(TEXT("Created output gone after undo"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Out"));

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphOutput(MetaSound.Get(), "Level"); });
			GEditor->UndoTransaction();
			TestTrue(TEXT("Removed output back after undo"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Level"));

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphVariable(MetaSound.Get(), DefaultPage, "Count"); });
			GEditor->UndoTransaction();
			TestTrue(TEXT("Removed variable back after undo"), HasMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), DefaultPage), "Count"));
		});

		It(TEXT("create and remove array members"), [this]()
		{
			FMetaSoundGraphMember Input;
			ExpectNoRaise([this, &Input]() { Input = UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Floats", "Float:Array"); });
			TestEqual(TEXT("Array input type"), Input.DataType, FName("Float:Array"));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Floats", "Float:Array"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), DefaultPage, "Floats", "Float:Array"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphInput(MetaSound.Get(), "Floats"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphOutput(MetaSound.Get(), "Floats"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphVariable(MetaSound.Get(), DefaultPage, "Floats"); });
			TestFalse(TEXT("Input gone"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "Floats"));
			TestFalse(TEXT("Output gone"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Floats"));
			TestFalse(TEXT("Variable gone"), HasMember(UMetaSoundEditorSubsystem::GetGraphVariables(MetaSound.Get(), DefaultPage), "Floats"));
		});
	});

	Describe(TEXT("Asset checks"), [this]()
	{
		It(TEXT("raise on None"), [this]()
		{
			ExpectRaise(TEXT("GetGraphInputs: MetaSound must not be None"), []() { UMetaSoundEditorSubsystem::GetGraphInputs(nullptr); });
		});

		It(TEXT("raise on an object that isn't a MetaSound"), [this]()
		{
			ExpectRaise(TEXT("not a MetaSound"), [this]() { UMetaSoundEditorSubsystem::GetGraphInputs(Package.Get()); });
		});

		It(TEXT("raise on a transient MetaSound"), [this]()
		{
			UMetaSoundPatch* Transient = NewObject<UMetaSoundPatch>(GetTransientPackage());
			ExpectRaise(TEXT("is not an asset"), [Transient]() { UMetaSoundEditorSubsystem::GetGraphInputs(Transient); });
		});
	});

	Describe(TEXT("InitAsset"), [this]()
	{
		It(TEXT("ensures and returns on an object that isn't a MetaSound"), [this]()
		{
			const TStrongObjectPtr<USoundWave> Wave(NewObject<USoundWave>(GetTransientPackage()));
			const FString Expected = FString::Printf(TEXT("InitAsset: '%s' is not a MetaSound"), *Wave->GetPathName());
			AddExpectedErrorPlain(Expected, EAutomationExpectedErrorFlags::Contains, -1);
			AddExpectedError(TEXT("Ensure condition failed"), EAutomationExpectedErrorFlags::Contains, -1);
			AddExpectedError(TEXT("Handled ensure"), EAutomationExpectedErrorFlags::Contains, -1);
			AddExpectedError(TEXT("Stack"), EAutomationExpectedErrorFlags::Contains, -1);
			AddExpectedError(TEXT("\\[Callstack\\]"), EAutomationExpectedErrorFlags::Contains, -1);
			AddExpectedError(TEXT("^$"), EAutomationExpectedErrorFlags::Contains, -1);

			int32 NumEnsures = 0;
			const FDelegateHandle EnsureHandle = FCoreDelegates::OnEnsureFailed.AddLambda(
				[&NumEnsures, &Expected](const ANSICHAR*, const ANSICHAR*, int32, const TCHAR* Msg, const TCHAR*)
				{
					if (FCString::Strstr(Msg, *Expected))
					{
						++NumEnsures;
					}
				});
			ON_SCOPE_EXIT
			{
				FCoreDelegates::OnEnsureFailed.Remove(EnsureHandle);
			};

			GEditor->GetEditorSubsystem<UMetaSoundEditorSubsystem>()->InitAsset(*Wave, UMetaSoundEditorSubsystem::FInitAssetArgs { });

			TestEqual(TEXT("One ensure names the wave"), NumEnsures, 1);
		});
	});

	Describe(TEXT("Create assets"), [this]()
	{
		BeforeEach([this]()
		{
			AssetBuilder().GetBuilder().AddAccessFlags(EMetasoundFrontendClassAccessFlags::Referenceable);
		});

		AfterEach([this]()
		{
			DestroyCreatedAssets();
		});

		It(TEXT("CreateMetaSoundSource creates a Source asset with the source interface"), [this]()
		{
			const FString AssetName = MakeCreateAssetName();
			UMetaSoundSource* Source = nullptr;
			ExpectNoRaise([this, &AssetName, &Source]() { Source = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(CreateFolder, AssetName)); });
			if (TestNotNull(TEXT("Created Source"), Source))
			{
				TestTrue(TEXT("Source is an asset"), Source->IsAsset());
				TestEqual(TEXT("Source is at the given path"), Source->GetPackage()->GetName(), FString(CreateFolder) / AssetName);
				TestFalse(TEXT("Source is not a preset"), IsPreset(*Source));
				TestTrue(TEXT("Source has On Play"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Source), "UE.Source.OnPlay"));
			}
		});

		It(TEXT("CreateMetaSoundSource gives On Play a canvas node that names it as its member"), [this]()
		{
			UMetaSoundSource* Source = nullptr;
			ExpectNoRaise([this, &Source]() { Source = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(CreateFolder, MakeCreateAssetName())); });
			if (!TestNotNull(TEXT("Created Source"), Source))
			{
				return;
			}
			TArray<FMetaSoundNodeInstance> Nodes;
			ExpectNoRaise([this, Source, &Nodes]() { Nodes = UMetaSoundEditorSubsystem::GetNodes(Source, DefaultPage); });
			const FMetaSoundNodeInstance* OnPlayTemplate = Nodes.FindByPredicate([](const FMetaSoundNodeInstance& Node)
			{
				return Node.ClassName == Metasound::Frontend::FInputNodeTemplate::ClassName;
			});
			if (TestNotNull(TEXT("On Play canvas node"), OnPlayTemplate))
			{
				TestEqual(TEXT("Member name"), OnPlayTemplate->MemberName, FName("UE.Source.OnPlay"));
				TestTrue(TEXT("Ref is generated from the class name"), OnPlayTemplate->Ref.StartsWith(TEXT("Input_")));
			}
		});

		It(TEXT("CreateMetaSoundPatch creates a Patch asset"), [this]()
		{
			const FString AssetName = MakeCreateAssetName();
			UMetaSoundPatch* Patch = nullptr;
			ExpectNoRaise([this, &AssetName, &Patch]() { Patch = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, AssetName)); });
			if (TestNotNull(TEXT("Created Patch"), Patch))
			{
				TestTrue(TEXT("Patch is an asset"), Patch->IsAsset());
				TestEqual(TEXT("Patch is at the given path"), Patch->GetPackage()->GetName(), FString(CreateFolder) / AssetName);
				TestFalse(TEXT("Patch is not a preset"), IsPreset(*Patch));
				TestFalse(TEXT("Patch has no On Play"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Patch), "UE.Source.OnPlay"));
			}
		});

		It(TEXT("CreateMetaSoundPreset makes a Source preset of a Source with its parent's inputs"), [this]()
		{
			UObject* NewPreset = nullptr;
			ExpectNoRaise([this, &NewPreset]() { NewPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), MetaSound.Get())); });
			if (TestNotNull(TEXT("Created preset"), NewPreset))
			{
				TestTrue(TEXT("Preset is a Source"), NewPreset->IsA<UMetaSoundSource>());
				TestTrue(TEXT("Preset is an asset"), NewPreset->IsAsset());
				TestTrue(TEXT("Preset is a preset"), IsPreset(*NewPreset));
				TestTrue(TEXT("Preset has the parent's input"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(NewPreset), InputName));
				TestTrue(TEXT("Preset package is dirty"), NewPreset->GetPackage()->IsDirty());
			}
		});

		It(TEXT("CreateMetaSoundPreset makes a Patch preset of a Patch"), [this]()
		{
			UMetaSoundPatch* Parent = nullptr;
			UObject* NewPreset = nullptr;
			ExpectNoRaise([this, &Parent, &NewPreset]()
			{
				Parent = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName()));
				NewPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), Parent));
			});
			if (TestNotNull(TEXT("Created preset"), NewPreset))
			{
				TestTrue(TEXT("Preset is a Patch"), NewPreset->IsA<UMetaSoundPatch>());
				TestTrue(TEXT("Preset is a preset"), IsPreset(*NewPreset));
			}
		});

		It(TEXT("CreateMetaSoundPreset makes a preset of a preset"), [this]()
		{
			UObject* First = nullptr;
			UObject* Second = nullptr;
			ExpectNoRaise([this, &First, &Second]()
			{
				First = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), MetaSound.Get()));
				if (First)
				{
					UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(First, { EMetasoundFrontendClassAccessFlags::Referenceable });
				}
				Second = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), First));
			});
			if (TestNotNull(TEXT("Created preset of a preset"), Second))
			{
				TestTrue(TEXT("Preset of a preset is a preset"), IsPreset(*Second));
				TestTrue(TEXT("Preset of a preset has the input"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Second), InputName));
			}
		});

		It(TEXT("IsRestrictedMode follows the editor's restricted (preset-only) mode"), [this]()
		{
			Metasound::Editor::IMetasoundEditorModule& EditorModule =
				FModuleManager::GetModuleChecked<Metasound::Editor::IMetasoundEditorModule>(Metasound::Editor::IMetasoundEditorModule::ModuleName);
			const bool bWasRestricted = EditorModule.IsRestrictedMode();
			ON_SCOPE_EXIT { EditorModule.SetRestrictedMode(bWasRestricted); };

			EditorModule.SetRestrictedMode(false);
			TestFalse(TEXT("Unrestricted"), UMetaSoundEditorSubsystem::IsRestrictedMode());
			EditorModule.SetRestrictedMode(true);
			TestTrue(TEXT("Restricted"), UMetaSoundEditorSubsystem::IsRestrictedMode());
		});

		It(TEXT("CreateMetaSoundPreset in restricted mode accepts a built-in parent and a preset of one"), [this]()
		{
			Metasound::Editor::IMetasoundEditorModule& EditorModule =
				FModuleManager::GetModuleChecked<Metasound::Editor::IMetasoundEditorModule>(Metasound::Editor::IMetasoundEditorModule::ModuleName);
			const bool bWasRestricted = EditorModule.IsRestrictedMode();
			EditorModule.SetRestrictedMode(true);
			ON_SCOPE_EXIT { EditorModule.SetRestrictedMode(bWasRestricted); };

			UMetaSoundSource* Parent = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(CreateFolder, MakeCreateAssetName()));
			if (!TestNotNull(TEXT("Created Source"), Parent))
			{
				return;
			}
			UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(Parent, { EMetasoundFrontendClassAccessFlags::Referenceable });

			UObject* First = nullptr;
			ExpectNoRaise([this, Parent, &First]() { First = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), Parent)); });
			if (!TestNotNull(TEXT("Created preset"), First))
			{
				return;
			}
			UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(First, { EMetasoundFrontendClassAccessFlags::Referenceable });

			UObject* Second = nullptr;
			ExpectNoRaise([this, First, &Second]() { Second = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), First)); });
			if (TestNotNull(TEXT("Created preset of a preset"), Second))
			{
				TestTrue(TEXT("Preset of a preset is a preset"), IsPreset(*Second));
			}
		});

		It(TEXT("CreateMetaSoundPreset in restricted mode raises on a parent outside a built-in mount point"), [this]()
		{
			Metasound::Editor::IMetasoundEditorModule& EditorModule =
				FModuleManager::GetModuleChecked<Metasound::Editor::IMetasoundEditorModule>(Metasound::Editor::IMetasoundEditorModule::ModuleName);
			const bool bWasRestricted = EditorModule.IsRestrictedMode();
			EditorModule.SetRestrictedMode(true);
			ON_SCOPE_EXIT { EditorModule.SetRestrictedMode(bWasRestricted); };

			UObject* NewPreset = nullptr;
			ExpectRaise(FString::Printf(TEXT("CreateMetaSoundPreset: '%s' can't be a preset parent in restricted (preset-only) mode. It isn't a built-in MetaSound"), *UE::Audio::EditorScripting::ToDisplayPath(MetaSound.Get())),
				[this, &NewPreset]() { NewPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), MetaSound.Get())); });
			TestNull(TEXT("Created preset"), NewPreset);
		});

		It(TEXT("CreateMetaSoundPreset in restricted mode raises on a preset whose chain ends outside a built-in mount point"), [this]()
		{
			Metasound::Editor::IMetasoundEditorModule& EditorModule =
				FModuleManager::GetModuleChecked<Metasound::Editor::IMetasoundEditorModule>(Metasound::Editor::IMetasoundEditorModule::ModuleName);
			const bool bWasRestricted = EditorModule.IsRestrictedMode();
			ON_SCOPE_EXIT { EditorModule.SetRestrictedMode(bWasRestricted); };

			EditorModule.SetRestrictedMode(false);
			UObject* TempPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), MetaSound.Get()));
			if (!TestNotNull(TEXT("Created preset of a Temp parent"), TempPreset))
			{
				return;
			}
			UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(TempPreset, { EMetasoundFrontendClassAccessFlags::Referenceable });

			EditorModule.SetRestrictedMode(true);
			UObject* NewPreset = nullptr;
			ExpectRaise(FString::Printf(TEXT("CreateMetaSoundPreset: '%s' can't be a preset parent in restricted (preset-only) mode. Its preset chain ends at '%s', which isn't a built-in MetaSound"),
					*UE::Audio::EditorScripting::ToDisplayPath(TempPreset), *UE::Audio::EditorScripting::ToDisplayPath(MetaSound.Get())),
				[this, TempPreset, &NewPreset]() { NewPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), TempPreset)); });
			TestNull(TEXT("Created preset"), NewPreset);
		});

		It(TEXT("CreateMetaSoundPreset raises on a parent the user can't see"), [this]()
		{
			const FString HiddenFolder = FString(CreateFolder) / TEXT("Hidden");
			UMetaSoundSource* Parent = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(HiddenFolder, MakeCreateAssetName()));
			if (!TestNotNull(TEXT("Created Source"), Parent))
			{
				return;
			}
			UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(Parent, { EMetasoundFrontendClassAccessFlags::Referenceable });

			const FName PermissionOwner("MetaSoundEditorSubsystemAssetCreateTest");
			const TSharedRef<FPathPermissionList> VisibleFolders = IAssetTools::Get().GetFolderPermissionList();
			VisibleFolders->AddDenyListItem(PermissionOwner, HiddenFolder);
			ON_SCOPE_EXIT { VisibleFolders->UnregisterOwner(PermissionOwner); };

			UObject* NewPreset = nullptr;
			ExpectRaise(FString::Printf(TEXT("CreateMetaSoundPreset: '%s' is not accessible"), *UE::Audio::EditorScripting::ToDisplayPath(Parent)),
				[this, Parent, &NewPreset]() { NewPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), Parent)); });
			TestNull(TEXT("Created preset"), NewPreset);
		});

		It(TEXT("CreateMetaSoundPreset in unrestricted mode accepts a parent outside a built-in mount point, a Game parent and a preset of one"), [this]()
		{
			Metasound::Editor::IMetasoundEditorModule& EditorModule =
				FModuleManager::GetModuleChecked<Metasound::Editor::IMetasoundEditorModule>(Metasound::Editor::IMetasoundEditorModule::ModuleName);
			const bool bWasRestricted = EditorModule.IsRestrictedMode();
			EditorModule.SetRestrictedMode(false);
			ON_SCOPE_EXIT { EditorModule.SetRestrictedMode(bWasRestricted); };

			UObject* TempPreset = nullptr;
			UObject* GamePreset = nullptr;
			UObject* NestedPreset = nullptr;
			ExpectNoRaise([this, &TempPreset, &GamePreset, &NestedPreset]()
			{
				TempPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), MetaSound.Get()));
				UMetaSoundSource* GameParent = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(CreateFolder, MakeCreateAssetName()));
				UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(GameParent, { EMetasoundFrontendClassAccessFlags::Referenceable });
				GamePreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), GameParent));
				UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(GamePreset, { EMetasoundFrontendClassAccessFlags::Referenceable });
				NestedPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), GamePreset));
			});
			TestNotNull(TEXT("Preset of a Temp parent"), TempPreset);
			TestNotNull(TEXT("Preset of a Game parent"), GamePreset);
			TestNotNull(TEXT("Preset of a preset"), NestedPreset);
		});

		It(TEXT("CreateMetaSoundPreset raises on a parent that is None, not a MetaSound, or not an asset"), [this]()
		{
			ExpectRaise(TEXT("CreateMetaSoundPreset: Parent must not be None"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), nullptr)); });
			ExpectRaise(TEXT("not a MetaSound Source or Patch"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), Package.Get())); });
			UMetaSoundPatch* Transient = NewObject<UMetaSoundPatch>(GetTransientPackage());
			ExpectRaise(TEXT("is not an asset"), [this, Transient]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), Transient)); });
		});

		It(TEXT("SetMetaSoundAccessFlags makes a new Source a preset parent"), [this]()
		{
			UMetaSoundSource* Parent = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(CreateFolder, MakeCreateAssetName()));
			if (!TestNotNull(TEXT("Created Source"), Parent))
			{
				return;
			}
			TestAccessFlags(TEXT("New Source has no access flags"), Parent, {});
			ExpectRaise(TEXT("doesn't have the Referenceable access flag"), [this, Parent]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), Parent)); });
			UObject* NewPreset = nullptr;
			ExpectNoRaise([this, Parent, &NewPreset]()
			{
				UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(Parent, { EMetasoundFrontendClassAccessFlags::Referenceable });
				NewPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), Parent));
			});
			if (TestNotNull(TEXT("Created preset"), NewPreset))
			{
				TestTrue(TEXT("Preset is a Source"), NewPreset->IsA<UMetaSoundSource>());
				TestTrue(TEXT("Preset is a preset"), IsPreset(*NewPreset));
				TestTrue(TEXT("Preset's parent"), UMetaSoundEditorSubsystem::GetMetaSoundPresetParent(NewPreset) == Parent);
			}
		});

		It(TEXT("CreateMetaSoundPreset raises on a parent without the Referenceable access flag"), [this]()
		{
			AssetBuilder().GetBuilder().RemoveAccessFlags(EMetasoundFrontendClassAccessFlags::Referenceable);
			UObject* NewPreset = nullptr;
			ExpectRaise(TEXT("doesn't have the Referenceable access flag"), [this, &NewPreset]() { NewPreset = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), MetaSound.Get())); });
			TestNull(TEXT("Created preset"), NewPreset);
		});

		It(TEXT("raise on a path the project doesn't allow"), [this]()
		{
			const FName PermissionOwner("MetaSoundEditorSubsystemAssetCreateTest");
			IAssetTools::Get().RegisterIsObjectPathAllowedDelegate(PermissionOwner, FIsObjectPathAllowed::CreateLambda([](const FString& Path, FText* OutReason)
			{
				if (Path.StartsWith(CreateFolder))
				{
					if (OutReason)
					{
						*OutReason = INVTEXT("blocked by the test");
					}
					return false;
				}
				return true;
			}));
			ON_SCOPE_EXIT { IAssetTools::Get().UnregisterIsObjectPathAllowedDelegate(PermissionOwner); };

			ExpectRaise(TEXT("CreateMetaSoundSource: the project doesn't allow an asset at"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(CreateFolder, MakeCreateAssetName())); });
			ExpectRaise(TEXT("CreateMetaSoundPatch: the project doesn't allow an asset at"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName())); });
			ExpectRaise(TEXT("blocked by the test"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), MetaSound.Get())); });
		});

		It(TEXT("raise on an existing asset, an invalid path or an empty name"), [this]()
		{
			UMetaSoundPatch* Existing = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName()));
			if (!TestNotNull(TEXT("Created the existing asset"), Existing))
			{
				return;
			}
			const FString ExistingName = Existing->GetName();
			ExpectRaise(TEXT("CreateMetaSoundSource: an asset already exists"), [this, &ExistingName]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(CreateFolder, ExistingName)); });
			ExpectRaise(TEXT("CreateMetaSoundPatch: an asset already exists"), [this, &ExistingName]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, ExistingName)); });
			ExpectRaise(TEXT("CreateMetaSoundPreset: an asset already exists"), [this, &ExistingName]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, ExistingName, MetaSound.Get())); });
			ExpectRaise(TEXT("not a valid asset path"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(TEXT("NotAPath"), MakeCreateAssetName())); });
			ExpectRaise(TEXT("must not be empty"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, FString())); });
		});

		It(TEXT("raise on a folder that is not writable"), [this]()
		{
			const FName PermissionOwner("MetaSoundEditorSubsystemAssetCreateTest");
			const TSharedRef<FPathPermissionList> WritableFolders = IAssetTools::Get().GetWritableFolderPermissionList();
			WritableFolders->AddDenyListItem(PermissionOwner, CreateFolder);
			ON_SCOPE_EXIT { WritableFolders->UnregisterOwner(PermissionOwner); };

			ExpectRaise(TEXT("cannot create assets in"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(CreateFolder, MakeCreateAssetName())); });
			ExpectRaise(TEXT("cannot create assets in"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName())); });
			ExpectRaise(TEXT("cannot create assets in"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), MetaSound.Get())); });
		});

		It(TEXT("raise where the project doesn't allow creating the class"), [this]()
		{
			const FName PermissionOwner("MetaSoundEditorSubsystemAssetCreateTest");
			const TSharedRef<FPathPermissionList> CreatePermissions = IAssetTools::Get().GetAssetClassPathPermissionList(EAssetClassAction::CreateAsset);
			CreatePermissions->AddDenyListItem(PermissionOwner, UMetaSoundSource::StaticClass()->GetClassPathName().ToString());
			CreatePermissions->AddDenyListItem(PermissionOwner, UMetaSoundPatch::StaticClass()->GetClassPathName().ToString());
			ON_SCOPE_EXIT { CreatePermissions->UnregisterOwner(PermissionOwner); };

			ExpectRaise(TEXT("does not allow creating MetaSoundSource assets"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundSource(CreateFolder, MakeCreateAssetName())); });
			ExpectRaise(TEXT("does not allow creating MetaSoundPatch assets"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName())); });
			ExpectRaise(TEXT("does not allow creating MetaSoundSource assets"), [this]() { TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPreset(CreateFolder, MakeCreateAssetName(), MetaSound.Get())); });
		});
	});

	Describe(TEXT("Graph pages"), [this]()
	{
		It(TEXT("GetGraphPageNames lists Default only on a new MetaSound"), [this]()
		{
			TestEqual(TEXT("Pages"), UMetaSoundEditorSubsystem::GetGraphPageNames(MetaSound.Get()), TArray<FName>{ Metasound::Frontend::DefaultPageName });
		});

		It(TEXT("AddGraphPage adds graphs, listed in project page order"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), HighPage); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			TestEqual(TEXT("Pages"), UMetaSoundEditorSubsystem::GetGraphPageNames(MetaSound.Get()),
				TArray<FName>{ Metasound::Frontend::DefaultPageName, LowPage, HighPage });
		});

		It(TEXT("AddGraphPage gives the new page the interface's input and output nodes"), [this]()
		{
			UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage);
			const TMap<FGuid, TMap<FGuid, FVector2D>> LowNodes = ReadLocations(LowPage);
			const FMetasoundFrontendClassInterface& Interface = AssetBuilder().GetConstBuilder().GetConstDocumentChecked().RootGraph.GetDefaultInterface();
			for (const FMetasoundFrontendClassInput& Input : Interface.Inputs)
			{
				TestTrue(FString::Printf(TEXT("Low page has input '%s'"), *Input.Name.ToString()), LowNodes.Contains(Input.NodeID));
			}
			for (const FMetasoundFrontendClassOutput& Output : Interface.Outputs)
			{
				TestTrue(FString::Printf(TEXT("Low page has output '%s'"), *Output.Name.ToString()), LowNodes.Contains(Output.NodeID));
			}
		});

		It(TEXT("edits raise in restricted (preset-only) mode, reads don't"), [this]()
		{
			Metasound::Editor::IMetasoundEditorModule& EditorModule =
				FModuleManager::GetModuleChecked<Metasound::Editor::IMetasoundEditorModule>(Metasound::Editor::IMetasoundEditorModule::ModuleName);
			const bool bWasRestricted = EditorModule.IsRestrictedMode();
			EditorModule.SetRestrictedMode(true);
			ON_SCOPE_EXIT { EditorModule.SetRestrictedMode(bWasRestricted); };

			ExpectRaise(TEXT("AddGraphPage: MetaSound graphs can't be edited in restricted (preset-only) mode"),
				[this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::GetGraphPageNames(MetaSound.Get()); });
		});

		It(TEXT("RemoveGraphPage removes a graph"), [this]()
		{
			UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphPage(MetaSound.Get(), LowPage); });
			TestEqual(TEXT("Pages"), UMetaSoundEditorSubsystem::GetGraphPageNames(MetaSound.Get()), TArray<FName>{ Metasound::Frontend::DefaultPageName });
		});

		It(TEXT("AddGraphPage leaves the build page alone"), [this]()
		{
			UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage);
			TestEqual(TEXT("Build page"), AssetBuilder().GetConstBuilder().GetBuildPageID(), Metasound::Frontend::DefaultPageID);
		});

		It(TEXT("AddGraphPage raises on an undeclared page"), [this]()
		{
			ExpectRaise(TEXT("AddGraphPage: 'Nowhere' is not a page declared in the MetaSound project settings"),
				[this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), "Nowhere"); });
		});

		It(TEXT("AddGraphPage raises when the page already has a graph"), [this]()
		{
			ExpectRaise(TEXT("already has a graph for page 'Default'"),
				[this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), Metasound::Frontend::DefaultPageName); });
		});

		It(TEXT("RemoveGraphPage raises on Default"), [this]()
		{
			ExpectRaise(TEXT("RemoveGraphPage: The Default page's graph can't be removed"),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphPage(MetaSound.Get(), Metasound::Frontend::DefaultPageName); });
		});

		It(TEXT("RemoveGraphPage raises when the page has no graph"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphPage(MetaSound.Get(), LowPage); });
		});

		It(TEXT("AddGraphPage raises on a preset"), [this]()
		{
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"), [this]() { UMetaSoundEditorSubsystem::AddGraphPage(Preset.Get(), LowPage); });
			TestEqual(TEXT("Pages"), UMetaSoundEditorSubsystem::GetGraphPageNames(Preset.Get()), TArray<FName>{ Metasound::Frontend::DefaultPageName });
		});

		It(TEXT("RemoveGraphPage raises on a preset"), [this]()
		{
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"), [this]() { UMetaSoundEditorSubsystem::RemoveGraphPage(Preset.Get(), LowPage); });
		});

	});

	Describe(TEXT("ConvertFromTemplate"), [this]()
	{
		It(TEXT("makes a preset standalone, and script edits on it work"), [this]()
		{
			CreateSavedPreset();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::ConvertFromTemplate(Preset.Get()); });
			TestNull(TEXT("No template"), FindTemplateStruct(*Preset));
			TestNull(TEXT("No preset parent"), UMetaSoundEditorSubsystem::GetMetaSoundPresetParent(Preset.Get()));
			TestTrue(TEXT("Keeps the parent's inputs"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), InputName));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphInput(Preset.Get(), "Freq", "Float"); });
			TestTrue(TEXT("Input added"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), "Freq"));
		});

		It(TEXT("removes a Randomizer template, and script edits work"), [this]()
		{
			SetRandomizerTemplate();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::ConvertFromTemplate(MetaSound.Get()); });
			TestNull(TEXT("No template"), FindTemplateStruct(*MetaSound));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Freq", "Float"); });
			TestTrue(TEXT("Input added"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "Freq"));
		});

		It(TEXT("raises on None, an object that isn't a MetaSound, and a transient MetaSound"), [this]()
		{
			UMetaSoundPatch* Transient = NewObject<UMetaSoundPatch>(GetTransientPackage());
			ExpectRaise(TEXT("ConvertFromTemplate: MetaSound must not be None"), []() { UMetaSoundEditorSubsystem::ConvertFromTemplate(nullptr); });
			ExpectRaise(TEXT("not a MetaSound"), [this]() { UMetaSoundEditorSubsystem::ConvertFromTemplate(Package.Get()); });
			ExpectRaise(TEXT("is not an asset"), [Transient]() { UMetaSoundEditorSubsystem::ConvertFromTemplate(Transient); });
		});

		It(TEXT("raises on a MetaSound with no template"), [this]()
		{
			ExpectRaise(TEXT("has no template to convert from"), [this]() { UMetaSoundEditorSubsystem::ConvertFromTemplate(MetaSound.Get()); });
		});

		It(TEXT("raises on a locked asset and keeps its template"), [this]()
		{
			SetRandomizerTemplate();
			WithPublicLock([this]()
			{
				ExpectRaise(FString::Printf(TEXT("is %s, so its template is locked. Duplicate it to make an editable copy"), *AssetAccessSpecifierAsText(EAssetAccessSpecifier::Public).ToString()),
					[this]() { UMetaSoundEditorSubsystem::ConvertFromTemplate(MetaSound.Get()); });
			});
			TestTrue(TEXT("Template kept"), FindTemplateStruct(*MetaSound) == FMetaSoundRandomizerTemplate::StaticStruct());
		});

		It(TEXT("raises in restricted (preset-only) mode and keeps the template"), [this]()
		{
			SetRandomizerTemplate();
			Metasound::Editor::IMetasoundEditorModule& EditorModule =
				FModuleManager::GetModuleChecked<Metasound::Editor::IMetasoundEditorModule>(Metasound::Editor::IMetasoundEditorModule::ModuleName);
			const bool bWasRestricted = EditorModule.IsRestrictedMode();
			EditorModule.SetRestrictedMode(true);
			ON_SCOPE_EXIT { EditorModule.SetRestrictedMode(bWasRestricted); };

			ExpectRaise(TEXT("ConvertFromTemplate: MetaSound templates can't be converted in restricted (preset-only) mode"),
				[this]() { UMetaSoundEditorSubsystem::ConvertFromTemplate(MetaSound.Get()); });
			TestTrue(TEXT("Template kept"), FindTemplateStruct(*MetaSound) == FMetaSoundRandomizerTemplate::StaticStruct());
		});

		It(TEXT("undo puts the preset template back, and redo removes it again"), [this]()
		{
			CreateSavedPreset();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::ConvertFromTemplate(Preset.Get()); });
			if (!TestNotNull(TEXT("Editor"), GEditor))
			{
				return;
			}

			GEditor->UndoTransaction();
			TestTrue(TEXT("Preset template after undo"), FindTemplateStruct(*Preset) == FMetaSoundFrontendPresetTemplate::StaticStruct());
			TestEqual(TEXT("Preset parent after undo"), UMetaSoundEditorSubsystem::GetMetaSoundPresetParent(Preset.Get()), MetaSound.Get());

			GEditor->RedoTransaction();
			TestNull(TEXT("Template after redo"), FindTemplateStruct(*Preset));
			TestNull(TEXT("Preset parent after redo"), UMetaSoundEditorSubsystem::GetMetaSoundPresetParent(Preset.Get()));
		});
	});

	Describe(TEXT("Preset inputs"), [this]()
	{
		const FName TriggerInput = "Fire";
		const FName AudioInput = "Sidechain";
		const FName ConstructorInput = "Rate";
		const FName Attenuation = Audio::AttenuationInterface::Name;

		BeforeEach([this, TriggerInput, AudioInput, ConstructorInput, Attenuation]()
		{
			ExpectNoRaise([this, TriggerInput, AudioInput, ConstructorInput, Attenuation]()
			{
				constexpr bool bIsConstructorInput = true;
				UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), ConstructorInput, "Int32", bIsConstructorInput);
				UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), TriggerInput, "Trigger");
				UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), AudioInput, "Audio");
				UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), Attenuation);
			});
			CreateSavedPreset();
		});

		It(TEXT("GetGraphInputs reports no override on a new preset or a source"), [this]()
		{
			TestFalse(TEXT("Preset input follows the parent"), PresetOverridesDefault(InputName));
			TestFalse(TEXT("Source input"), ReadMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), InputName).bOverridesDefault);
		});

		It(TEXT("SetGraphInputPageDefault on a preset overrides the input"), [this]()
		{
			SetPresetDefault(DefaultPage, 5.0f);
			TestTrue(TEXT("Overrides"), PresetOverridesDefault(InputName));
			SetDefault(DefaultPage, 2.0f);
			RebuildPreset();
			TestEqual(TEXT("Keeps its value after a parent change"), ReadPresetDefault(DefaultPage), 5.0f);
		});

		It(TEXT("SetGraphInputPageDefault on a preset overrides from a non-Default page"), [this]()
		{
			SetPresetDefault(LowPage, 3.0f);
			TestTrue(TEXT("Overrides"), PresetOverridesDefault(InputName));
			TestEqual(TEXT("Low value"), ReadPresetDefault(LowPage), 3.0f);
		});

		It(TEXT("SetGraphInputOverridesDefault False resets to the parent's value on every page"), [this]()
		{
			SetPresetDefault(DefaultPage, 5.0f);
			SetPresetDefault(LowPage, 3.0f);
			SetDefault(DefaultPage, 2.0f);
			SetPresetOverridesDefault(InputName, false);
			TestFalse(TEXT("Follows the parent"), PresetOverridesDefault(InputName));
			TestEqual(TEXT("Parent's value"), ReadPresetDefault(DefaultPage), 2.0f);
			TestEqual(TEXT("Pages"), UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(Preset.Get(), InputName).Num(), 1);
		});

		It(TEXT("SetGraphInputOverridesDefault True keeps the current value through a parent change"), [this]()
		{
			SetPresetOverridesDefault(InputName, true);
			TestTrue(TEXT("Overrides"), PresetOverridesDefault(InputName));
			TestEqual(TEXT("Current value"), ReadPresetDefault(DefaultPage), 1.0f);
			SetDefault(DefaultPage, 2.0f);
			RebuildPreset();
			TestEqual(TEXT("Keeps its value"), ReadPresetDefault(DefaultPage), 1.0f);
		});

		It(TEXT("SetGraphInputOverridesDefault works on a constructor input"), [this, ConstructorInput]()
		{
			SetPresetOverridesDefault(ConstructorInput, true);
			TestTrue(TEXT("Overrides"), PresetOverridesDefault(ConstructorInput));
			SetPresetOverridesDefault(ConstructorInput, false);
			TestFalse(TEXT("Follows the parent"), PresetOverridesDefault(ConstructorInput));
		});

		It(TEXT("SetGraphInputOverridesDefault does nothing in the current state"), [this]()
		{
			SetPresetOverridesDefault(InputName, false);
			TestFalse(TEXT("Still follows the parent"), PresetOverridesDefault(InputName));
			SetPresetOverridesDefault(InputName, true);
			SetPresetOverridesDefault(InputName, true);
			TestTrue(TEXT("Still overrides"), PresetOverridesDefault(InputName));
		});

		It(TEXT("SetGraphInputOverridesDefault undoes in one step"), [this]()
		{
			SetPresetOverridesDefault(InputName, true);
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestFalse(TEXT("Follows the parent after undo"), PresetOverridesDefault(InputName));
		});

		It(TEXT("SetGraphInputOverridesDefault False undoes in one step"), [this]()
		{
			SetPresetDefault(DefaultPage, 5.0f);
			SetPresetDefault(LowPage, 3.0f);
			SetDefault(DefaultPage, 2.0f);
			SetPresetOverridesDefault(InputName, false);
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestTrue(TEXT("Overrides after undo"), PresetOverridesDefault(InputName));
			TestEqual(TEXT("Own value after undo"), ReadPresetDefault(DefaultPage), 5.0f);
			TestEqual(TEXT("Low value after undo"), ReadPresetDefault(LowPage), 3.0f);
		});

		It(TEXT("SetGraphInputOverridesDefault raises on a MetaSound that isn't a preset, and on an unknown input"), [this]()
		{
			ExpectRaise(TEXT("isn't a preset, so its inputs have no parent value to follow"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(MetaSound.Get(), InputName, true); });
			ExpectRaise(TEXT("has no graph input 'Missing'"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(Preset.Get(), "Missing", true); });
		});

		It(TEXT("preset input writes raise on inputs the details panel can't override"), [this, TriggerInput, AudioInput, Attenuation]()
		{
			const FName InterfaceInput = FirstInterfaceInput(Attenuation);
			const FString TriggerError = TEXT("'Fire' is a Trigger input. A Trigger has no value, so it always follows the parent");
			const FString AudioError = TEXT("'Sidechain' stores no default value, so it always follows the parent");
			const FString InterfaceError = FString::Printf(TEXT("belongs to interface '%s', so it always follows the parent"), *Attenuation.ToString());
			for (const bool bOverridesDefault : { true, false })
			{
				ExpectRaise(TriggerError, [this, TriggerInput, bOverridesDefault]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(Preset.Get(), TriggerInput, bOverridesDefault); });
				ExpectRaise(AudioError, [this, AudioInput, bOverridesDefault]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(Preset.Get(), AudioInput, bOverridesDefault); });
				ExpectRaise(InterfaceError, [this, InterfaceInput, bOverridesDefault]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(Preset.Get(), InterfaceInput, bOverridesDefault); });
			}
			ExpectRaise(TriggerError, [this, TriggerInput]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(Preset.Get(), DefaultPage, TriggerInput, FString()); });
			ExpectRaise(InterfaceError, [this, InterfaceInput]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(Preset.Get(), DefaultPage, InterfaceInput, TEXT("1")); });
			ExpectRaise(InterfaceError, [this, InterfaceInput]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(Preset.Get(), LowPage, InterfaceInput); });
			TestFalse(TEXT("Interface input follows the parent"), PresetOverridesDefault(InterfaceInput));
		});

		It(TEXT("SetGraphInputOverridesDefault False raises when the parent is missing"), [this]()
		{
			SetPresetOverridesDefault(InputName, true);
			ClearPresetParent();
			ExpectRaise(TEXT("is a preset, but its parent is missing"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(Preset.Get(), InputName, false); });
			TestTrue(TEXT("Still overrides"), PresetOverridesDefault(InputName));
		});

		It(TEXT("SetGraphInputOverridesDefault False raises when the enforced Referenceable flag blocks the parent"), [this]()
		{
			IConsoleVariable* Enforce = IConsoleManager::Get().FindConsoleVariable(TEXT("au.MetaSound.EnforcePresetParentReferenceable"));
			if (!TestNotNull(TEXT("Cvar"), Enforce))
			{
				return;
			}
			const bool bWasEnforced = Enforce->GetBool();
			ON_SCOPE_EXIT { Enforce->SetWithCurrentPriority(bWasEnforced); };
			SetPresetOverridesDefault(InputName, true);
			AssetBuilder().GetBuilder().RemoveAccessFlags(EMetasoundFrontendClassAccessFlags::Referenceable);
			Enforce->SetWithCurrentPriority(true);
			ExpectRaise(TEXT("can't follow its parent: the parent doesn't have the Referenceable access flag"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(Preset.Get(), InputName, false); });
			TestTrue(TEXT("Still overrides"), PresetOverridesDefault(InputName));
			TestTrue(TEXT("Preset keeps its inputs"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), InputName));
		});

		It(TEXT("SetGraphInputOverridesDefault False raises when the parent has the wrong class"), [this]()
		{
			SetPresetOverridesDefault(InputName, true);
			SetPresetParent(NewObject<UMetaSoundPatch>(GetTransientPackage()));
			ExpectRaise(TEXT("can't follow its parent: a MetaSoundSource preset needs a MetaSoundSource parent"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(Preset.Get(), InputName, false); });
			TestTrue(TEXT("Preset keeps its inputs"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), InputName));
		});

		It(TEXT("SetGraphInputOverridesDefault False raises when the preset is its own parent"), [this]()
		{
			SetPresetOverridesDefault(InputName, true);
			SetPresetParent(Preset.Get());
			ExpectRaise(TEXT("can't follow its parent: it is its own parent"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputOverridesDefault(Preset.Get(), InputName, false); });
			TestTrue(TEXT("Still overrides"), PresetOverridesDefault(InputName));
			TestTrue(TEXT("Preset keeps its inputs"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), InputName));
		});

		It(TEXT("RemoveGraphInputPageDefault on an overriding preset input removes the page and keeps the override"), [this]()
		{
			SetPresetDefault(LowPage, 3.0f);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(Preset.Get(), LowPage, InputName); });
			TestEqual(TEXT("Pages"), UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(Preset.Get(), InputName).Num(), 1);
			TestTrue(TEXT("Still overrides"), PresetOverridesDefault(InputName));
		});

		It(TEXT("RemoveGraphInputPageDefault raises on a preset input that follows the parent"), [this]()
		{
			SetDefault(LowPage, 3.0f);
			RebuildPreset();
			ExpectRaise(TEXT("'Gain' follows the parent's value on every page. Call SetGraphInputOverridesDefault with True first"),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(Preset.Get(), LowPage, InputName); });
			TestEqual(TEXT("Pages"), UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(Preset.Get(), InputName).Num(), 2);
		});

		It(TEXT("RemoveGraphInputPageDefault on a preset's Default page names the reset"), [this]()
		{
			SetPresetOverridesDefault(InputName, true);
			ExpectRaise(TEXT("Set it instead, or call SetGraphInputOverridesDefault with False to follow the parent's value"),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(Preset.Get(), DefaultPage, InputName); });
		});

		It(TEXT("preset input writes work in restricted (preset-only) mode, source input writes don't"), [this]()
		{
			Metasound::Editor::IMetasoundEditorModule& EditorModule =
				FModuleManager::GetModuleChecked<Metasound::Editor::IMetasoundEditorModule>(Metasound::Editor::IMetasoundEditorModule::ModuleName);
			const bool bWasRestricted = EditorModule.IsRestrictedMode();
			EditorModule.SetRestrictedMode(true);
			ON_SCOPE_EXIT { EditorModule.SetRestrictedMode(bWasRestricted); };

			SetPresetDefault(LowPage, 3.0f);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(Preset.Get(), LowPage, InputName); });
			SetPresetOverridesDefault(InputName, false);
			const FString Expected = TEXT("MetaSound graphs can't be edited in restricted (preset-only) mode");
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), LowPage, InputName, TEXT("1")); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(MetaSound.Get(), LowPage, InputName); });
		});

		It(TEXT("GetMetaSoundPresetParent returns the parent, or None when the MetaSound isn't a preset"), [this]()
		{
			ExpectNoRaise([this]()
			{
				TestEqual(TEXT("Preset's parent"), UMetaSoundEditorSubsystem::GetMetaSoundPresetParent(Preset.Get()), MetaSound.Get());
				TestNull(TEXT("Source's parent"), UMetaSoundEditorSubsystem::GetMetaSoundPresetParent(MetaSound.Get()));
			});
		});

		It(TEXT("GetMetaSoundPresetParent raises when the parent is hidden"), [this]()
		{
			const FName PermissionOwner("MetaSoundEditorSubsystemAssetPresetParentTest");
			const TSharedRef<FNamePermissionList>& AssetPermissions = IAssetTools::Get().GetAssetPermissionList();
			AssetPermissions->AddDenyListItem(PermissionOwner, MetaSound->GetPackage()->GetFName());
			ON_SCOPE_EXIT { AssetPermissions->UnregisterOwner(PermissionOwner); };
			UObject* Parent = nullptr;
			ExpectRaise(TEXT("is not accessible"), [this, &Parent]() { Parent = UMetaSoundEditorSubsystem::GetMetaSoundPresetParent(Preset.Get()); });
			TestNull(TEXT("Parent"), Parent);
		});

		It(TEXT("GetMetaSoundPresetParent raises when the parent is missing"), [this]()
		{
			ClearPresetParent();
			ExpectRaise(TEXT("is a preset, but its parent is missing"), [this]() { UMetaSoundEditorSubsystem::GetMetaSoundPresetParent(Preset.Get()); });
		});
	});

	Describe(TEXT("Preset re-sync"), [this]()
	{
		const FName NewInput = "ReverbWet";

		BeforeEach([this]()
		{
			CreateSavedPreset();
		});

		It(TEXT("A read on a preset picks up an input the parent gained"), [this, NewInput]()
		{
			ExpectNoRaise([this, NewInput]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), NewInput, "Float"); });
			TestNull(TEXT("Preset is behind its parent before the call"), FindPresetDocumentInput(*Preset, NewInput));
			Preset->GetPackage()->SetDirtyFlag(false);
			TestTrue(TEXT("Listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), NewInput));
			TestFalse(TEXT("Preset package stays clean"), Preset->GetPackage()->IsDirty());
			const TArray<FString> Refs = ReadPresetNodeRefs();
			TestEqual(TEXT("Refs on the next call"), ReadPresetNodeRefs(), Refs);
		});

		It(TEXT("A write on a preset picks up an input the parent gained"), [this, NewInput]()
		{
			ExpectNoRaise([this, NewInput]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), NewInput, "Float"); });
			TestNull(TEXT("Preset is behind its parent before the call"), FindPresetDocumentInput(*Preset, NewInput));
			ExpectNoRaise([this, NewInput]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(Preset.Get(), DefaultPage, NewInput, TEXT("0.3")); });
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(Preset.Get(), NewInput);
			if (TestEqual(TEXT("Pages"), Defaults.Num(), 1))
			{
				TestEqual(TEXT("Value"), FloatOf(Defaults[0].Value), 0.3f);
			}
		});

		It(TEXT("A read on a preset picks up a parent input's new type"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, "Int32"); });
			const FMetasoundFrontendClassInput* StaleInput = FindPresetDocumentInput(*Preset, InputName);
			TestTrue(TEXT("Preset is behind its parent before the call"), StaleInput && StaleInput->TypeName == "Float");
			TestEqual(TEXT("Type"), ReadMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), InputName).DataType, FName("Int32"));
		});

		It(TEXT("A read on a preset picks up a parent input's constructor flag"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), InputName, true); });
			const FMetasoundFrontendClassInput* StaleInput = FindPresetDocumentInput(*Preset, InputName);
			TestTrue(TEXT("Preset is behind its parent before the call"), StaleInput && StaleInput->AccessType != EMetasoundFrontendVertexAccessType::Value);
			TestTrue(TEXT("Constructor"), ReadMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), InputName).bIsConstructor);
		});

		It(TEXT("A read on a preset picks up an output the parent gained"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Tail", "Float"); });
			TestNull(TEXT("Preset is behind its parent before the call"), Metasound::Engine::FDocumentBuilderRegistry::GetChecked().FindOrBeginBuilding(*Preset).GetConstBuilder().FindGraphOutput("Tail"));
			TestTrue(TEXT("Listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(Preset.Get()), "Tail"));
		});

		It(TEXT("A read on a preset picks up a parent input's display data"), [this]()
		{
			ExpectNoRaise([this]()
			{
				UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), InputName, INVTEXT("Gain (dB)"));
				UMetaSoundEditorSubsystem::SetGraphInputDescription(MetaSound.Get(), InputName, INVTEXT("Output level"));
				UMetaSoundEditorSubsystem::SetGraphInputSortOrder(MetaSound.Get(), InputName, 42);
				UMetaSoundEditorSubsystem::SetGraphInputAdvancedDisplay(MetaSound.Get(), InputName, true);
			});
			const FMetasoundFrontendClassInput* StaleInput = FindPresetDocumentInput(*Preset, InputName);
			TestTrue(TEXT("Preset is behind its parent before the call"), StaleInput && StaleInput->Metadata.SortOrderIndex != 42);
			const FMetaSoundGraphMember Input = ReadMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), InputName);
			TestEqual(TEXT("Display name"), Input.DisplayName.ToString(), FString(TEXT("Gain (dB)")));
			TestEqual(TEXT("Description"), Input.Description.ToString(), FString(TEXT("Output level")));
			TestEqual(TEXT("Sort order"), Input.SortOrder, 42);
			TestTrue(TEXT("Advanced display"), Input.bIsAdvancedDisplay);
			const TArray<FString> Refs = ReadPresetNodeRefs();
			TestEqual(TEXT("Refs on the next call"), ReadPresetNodeRefs(), Refs);
		});

		It(TEXT("A read on a preset picks up a parent output's display data"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Tail", "Float"); });
			TestTrue(TEXT("Listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(Preset.Get()), "Tail"));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputDisplayName(MetaSound.Get(), "Tail", INVTEXT("Reverb Tail")); });
			TestEqual(TEXT("Display name"), ReadMember(UMetaSoundEditorSubsystem::GetGraphOutputs(Preset.Get()), "Tail").DisplayName.ToString(), FString(TEXT("Reverb Tail")));
		});

		It(TEXT("A read on a preset picks up a parent default that it inherits"), [this]()
		{
			SetDefault(DefaultPage, 2.0f);
			SetDefault(LowPage, 3.0f);
			const FMetasoundFrontendClassInput* StaleInput = FindPresetDocumentInput(*Preset, InputName);
			const FMetasoundFrontendLiteral* StaleDefault = StaleInput ? StaleInput->FindConstDefault(Metasound::Frontend::DefaultPageID) : nullptr;
			TestTrue(TEXT("Preset is behind its parent before the call"), StaleDefault && *StaleDefault == FloatLiteral(1.0f));
			TestEqual(TEXT("Parent's new value"), ReadPresetDefault(DefaultPage), 2.0f);
			TestEqual(TEXT("Parent's Low value"), ReadPresetDefault(LowPage), 3.0f);
			const TArray<FString> Refs = ReadPresetNodeRefs();
			TestEqual(TEXT("Refs on the next call"), ReadPresetNodeRefs(), Refs);
			SetPresetOverridesDefault(InputName, true);
			TestEqual(TEXT("Override keeps the parent's new value"), ReadPresetDefault(DefaultPage), 2.0f);
		});

		It(TEXT("A re-sync keeps a preset's override"), [this, NewInput]()
		{
			SetPresetDefault(DefaultPage, 5.0f);
			ExpectNoRaise([this, NewInput]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), NewInput, "Float"); });
			TestNull(TEXT("Preset is behind its parent before the call"), FindPresetDocumentInput(*Preset, NewInput));
			TestTrue(TEXT("Listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), NewInput));
			TestTrue(TEXT("Overrides"), PresetOverridesDefault(InputName));
			TestEqual(TEXT("Own value"), ReadPresetDefault(DefaultPage), 5.0f);
		});

		It(TEXT("A read on a preset of a preset picks up an input the source gained"), [this, NewInput]()
		{
			CreateSavedPresetOf(Preset.Get(), PresetOfPresetPackage, PresetOfPreset);
			ExpectNoRaise([this, NewInput]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), NewInput, "Float"); });
			TestNull(TEXT("Middle preset is behind its parent before the call"), FindPresetDocumentInput(*Preset, NewInput));
			TestTrue(TEXT("Listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(PresetOfPreset.Get()), NewInput));
		});

		It(TEXT("A read on a preset that is its own parent returns"), [this]()
		{
			SetPresetParent(Preset.Get());
			TestTrue(TEXT("Listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(Preset.Get()), InputName));
		});

		It(TEXT("Script calls keep a preset's node refs while its parent's interface is unchanged"), [this]()
		{
			const TArray<FString> Refs = ReadPresetNodeRefs();
			TestTrue(TEXT("Has canvas input refs"), Refs.ContainsByPredicate([](const FString& Ref) { return Ref.StartsWith(TEXT("Input_")); }));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphVariable(MetaSound.Get(), DefaultPage, "Pitch", "Float"); });
			TestEqual(TEXT("Refs after a parent graph edit"), ReadPresetNodeRefs(), Refs);
		});
	});

	Describe(TEXT("Input page defaults"), [this]()
	{
		It(TEXT("GetGraphInputPageDefaults lists the Default page on a new input"), [this]()
		{
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName);
			if (TestEqual(TEXT("One default"), Defaults.Num(), 1))
			{
				TestDefault(TEXT("Default"), &Defaults[0], 1.0f, Metasound::Frontend::DefaultPageName);
			}
		});

		It(TEXT("GetGraphInputPageDefaults reads no value for a type without a default, which writes back"), [this]()
		{
			for (const FName DataType : { FName("Trigger"), FName("Audio") })
			{
				const FName Input(FString::Printf(TEXT("In_%s"), *DataType.ToString().Replace(TEXT(":"), TEXT("_"))));
				ExpectNoRaise([this, Input, DataType]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), Input, DataType); });
				const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), Input);
				if (TestEqual(FString::Printf(TEXT("%s: one default"), *DataType.ToString()), Defaults.Num(), 1))
				{
					TestTrue(FString::Printf(TEXT("%s: no value"), *DataType.ToString()), Defaults[0].Value.IsEmpty());
					ExpectNoRaise([this, &Defaults, Input]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), Defaults[0].PageName, Input, Defaults[0].Value); });
				}
			}
		});

		It(TEXT("CanDataTypeHaveDefault is false for Trigger and Audio, true for a NoneArray type"), [this]()
		{
			TestTrue(TEXT("Float"), Metasound::Editor::CanDataTypeHaveDefault("Float"));
			TestFalse(TEXT("Trigger"), Metasound::Editor::CanDataTypeHaveDefault("Trigger"));
			TestFalse(TEXT("Audio"), Metasound::Editor::CanDataTypeHaveDefault("Audio"));
			TArray<FName> DataTypes;
			Metasound::Frontend::IDataTypeRegistry::Get().GetRegisteredDataTypeNames(DataTypes);
			const FName* NoneArrayType = DataTypes.FindByPredicate([](FName DataType)
				{ return Metasound::Frontend::IDataTypeRegistry::Get().GetDesiredLiteralType(DataType) == Metasound::ELiteralType::NoneArray; });
			if (TestNotNull(TEXT("A NoneArray type is registered"), NoneArrayType))
			{
				TestTrue(NoneArrayType->ToString(), Metasound::Editor::CanDataTypeHaveDefault(*NoneArrayType));
			}
		});

		It(TEXT("GetGraphInputPageDefaults reads an empty literal as the type default, which writes back"), [this]()
		{
			AssetBuilder().GetBuilder().SetGraphInputDefault(InputName, FMetasoundFrontendLiteral(), &Metasound::Frontend::DefaultPageID);
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName);
			if (TestEqual(TEXT("One default"), Defaults.Num(), 1))
			{
				TestEqual(TEXT("Reads the Float default"), Defaults[0].Value, FString(TEXT("0")));
				ExpectNoRaise([this, &Defaults]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), Defaults[0].PageName, InputName, Defaults[0].Value); });
			}
		});

		It(TEXT("SetGraphInputPageDefault adds and overwrites, listed in project page order"), [this]()
		{
			SetDefault(HighPage, 3.0f);
			SetDefault(LowPage, 2.0f);
			SetDefault(LowPage, 2.5f);
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName);
			if (TestEqual(TEXT("Three defaults"), Defaults.Num(), 3))
			{
				TestDefault(TEXT("First"), &Defaults[0], 1.0f, Metasound::Frontend::DefaultPageName);
				TestDefault(TEXT("Second"), &Defaults[1], 2.5f, LowPage);
				TestDefault(TEXT("Third"), &Defaults[2], 3.0f, HighPage);
			}
		});

		It(TEXT("RemoveGraphInputPageDefault removes one page's default"), [this]()
		{
			SetDefault(LowPage, 2.0f);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(MetaSound.Get(), LowPage, InputName); });
			TestEqual(TEXT("Defaults left"), UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName).Num(), 1);
		});

		It(TEXT("SetGraphInputPageDefault undoes in one step"), [this]()
		{
			SetDefault(LowPage, 2.0f);
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestEqual(TEXT("Defaults after undo"), UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName).Num(), 1);
		});

		It(TEXT("raise on an unknown input"), [this]()
		{
			ExpectRaise(TEXT("GetGraphInputPageDefaults: '"), [this]() { UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), "Missing"); });
			ExpectRaise(TEXT("has no graph input 'Missing'"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), LowPage, "Missing", TEXT("1")); });
		});

		It(TEXT("SetGraphInputPageDefault raises on an undeclared page"), [this]()
		{
			ExpectRaise(TEXT("'Nowhere' is not a page declared"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), "Nowhere", InputName, TEXT("1")); });
		});

		It(TEXT("SetGraphInputPageDefault raises on a value the input's type can't read"), [this]()
		{
			ExpectRaise(TEXT("'loud' can't be the default of 'Gain', a Float input: expected a number"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), LowPage, InputName, TEXT("loud")); });
		});

		It(TEXT("reads a value back as the text that sets it"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), LowPage, InputName, TEXT("0.1")); });
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName);
			const FMetaSoundGraphInputPageDefault* Low = Defaults.FindByPredicate([this](const FMetaSoundGraphInputPageDefault& Default) { return Default.PageName == LowPage; });
			if (TestNotNull(TEXT("Low page default"), Low))
			{
				TestEqual(TEXT("Value text"), Low->Value, FString(TEXT("0.1")));
			}
		});

		It(TEXT("array defaults read back as the text that sets them"), [this]()
		{
			const TStrongObjectPtr<USoundWave> Wave(NewObject<USoundWave>(GetTransientPackage()));
			const FString WavePath = Wave->GetPathName();
			TestDefaultRoundTrips("Bool:Array", TEXT("[true, false]"), TEXT("[true, false]"));
			TestDefaultRoundTrips("Int32:Array", TEXT("[1,2, 3]"), TEXT("[1, 2, 3]"));
			TestDefaultRoundTrips("Float:Array", TEXT("[1.0, 2.5]"), TEXT("[1, 2.5]"));
			TestDefaultRoundTrips("String:Array", TEXT("[\"a, b\", \"say \\\"hi\\\"\"]"), TEXT("[\"a, b\", \"say \\\"hi\\\"\"]"));
			TestDefaultRoundTrips("WaveAsset:Array", FString::Printf(TEXT("[\"%s\"]"), *WavePath), FString::Printf(TEXT("[\"%s\"]"), *WavePath));
			TestDefaultRoundTrips("Float:Array", TEXT("[]"), TEXT("[]"));

			const FName EnumArrayType = FindEnumDataType(true);
			if (EnumArrayType.IsNone())
			{
				AddInfo(TEXT("No registered enum array type; enum arrays not checked"));
				return;
			}
			const TArrayView<const Metasound::FEnumEntry> Entries = Metasound::Frontend::IDataTypeRegistry::Get()
				.GetEnumInterfaceForDataType(Metasound::CreateElementTypeNameFromArrayTypeName(EnumArrayType))->GetAllEntries();
			if (TestTrue(TEXT("Enum has entries"), Entries.Num() > 0))
			{
				const FString Value = FString::Printf(TEXT("[%d, %d]"), Entries[0].Value, Entries.Last().Value);
				TestDefaultRoundTrips(EnumArrayType, Value, Value);
			}
		});

		It(TEXT("SetGraphInputPageDefault raises on an enum value the enum doesn't define"), [this]()
		{
			const FName EnumType = FindEnumDataType(false);
			if (!TestFalse(TEXT("Found an enum type"), EnumType.IsNone()) || !AddInput("Mode", EnumType))
			{
				return;
			}
			ExpectRaise(FString::Printf(TEXT("9999 isn't a %s value. Values: "), *EnumType.ToString()),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), LowPage, "Mode", TEXT("9999")); });
			TestEqual(TEXT("Defaults after the raise"), UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), "Mode").Num(), 1);
		});

		It(TEXT("SetGraphInputPageDefault stores an enum value given by entry name or integer"), [this]()
		{
			const FName EnumType = FindEnumDataType(false);
			if (!TestFalse(TEXT("Found an enum type"), EnumType.IsNone()) || !AddInput("Mode", EnumType))
			{
				return;
			}
			const TArrayView<const Metasound::FEnumEntry> Entries = Metasound::Frontend::IDataTypeRegistry::Get().GetEnumInterfaceForDataType(EnumType)->GetAllEntries();
			auto ReadDefault = [this]()
			{
				const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), "Mode");
				const FMetaSoundGraphInputPageDefault* Default = Defaults.FindByPredicate([this](const FMetaSoundGraphInputPageDefault& Each) { return Each.PageName == DefaultPage; });
				return Default ? Default->Value : FString();
			};
			const FString EntryName = Entries.Last().Name.ToString();
			ExpectNoRaise([this, &EntryName]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), DefaultPage, "Mode", EntryName); });
			TestEqual(TEXT("Default after the entry name"), ReadDefault(), LexToString(Entries.Last().Value));
			const FString FirstValue = LexToString(Entries[0].Value);
			ExpectNoRaise([this, &FirstValue]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), DefaultPage, "Mode", FirstValue); });
			TestEqual(TEXT("Default after the integer"), ReadDefault(), FirstValue);
		});

		It(TEXT("SetGraphInputPageDefault raises on an enum entry name the enum doesn't define"), [this]()
		{
			const FName EnumType = FindEnumDataType(false);
			if (!TestFalse(TEXT("Found an enum type"), EnumType.IsNone()) || !AddInput("Mode", EnumType))
			{
				return;
			}
			ExpectRaise(FString::Printf(TEXT("SetGraphInputPageDefault: 'Bogus' can't be the default of 'Mode', a %s input: 'Bogus' isn't a %s value. Values: "), *EnumType.ToString(), *EnumType.ToString()),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), DefaultPage, "Mode", TEXT("Bogus")); });
		});

		It(TEXT("SetGraphInputPageDefault raises on a Trigger input"), [this]()
		{
			if (!AddInput("Play", "Trigger"))
			{
				return;
			}
			ExpectRaise(TEXT("'Play' takes no value. Its type, Trigger, has none"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), LowPage, "Play", TEXT("true")); });
		});

		It(TEXT("SetGraphInputPageDefault raises on an Audio input"), [this]()
		{
			if (!AddInput("In", "Audio"))
			{
				return;
			}
			ExpectRaise(TEXT("'In' takes no value. Its type, Audio, has none"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), LowPage, "In", TEXT("1")); });
		});

		It(TEXT("SetGraphInputPageDefault with empty text stores no value, which reads as the type default"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), LowPage, InputName, FString()); });
			const FMetasoundFrontendClassInput* Input = AssetBuilder().GetConstBuilder().FindGraphInput(InputName);
			const FMetaSoundPageSettings* LowSettings = GetDefault<UMetaSoundSettings>()->FindPageSettings(LowPage);
			const FMetasoundFrontendLiteral* Stored = Input && LowSettings ? Input->FindConstDefault(LowSettings->UniqueId) : nullptr;
			TestTrue(TEXT("Stores an empty literal"), Stored && Stored->GetType() == EMetasoundFrontendLiteralType::None);
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName);
			const FMetaSoundGraphInputPageDefault* Low = Defaults.FindByPredicate([this](const FMetaSoundGraphInputPageDefault& Default) { return Default.PageName == LowPage; });
			if (TestNotNull(TEXT("Low page default"), Low))
			{
				TestEqual(TEXT("Reads the Float default"), Low->Value, FString(TEXT("0")));
			}
		});

		It(TEXT("SetGraphInputPageDefault raises on empty text for a type that needs a value"), [this]()
		{
			using namespace Metasound::Frontend;
			const IDataTypeRegistry& Registry = IDataTypeRegistry::Get();
			TArray<FName> DataTypes;
			Registry.GetRegisteredDataTypeNames(DataTypes);
			const FName* NeedsValueType = DataTypes.FindByPredicate([&Registry](FName DataType)
			{
				FDataTypeRegistryInfo Info;
				return Registry.GetDataTypeInfo(DataType, Info) && Info.bIsParsable && !Info.bIsDefaultParsable && !Info.bIsArrayType;
			});
			if (!NeedsValueType)
			{
				AddInfo(TEXT("No registered data type rejects an empty default; nothing to check"));
				return;
			}

			FMetasoundFrontendLiteral InitialDefault;
			InitialDefault.SetFromLiteral(Registry.CreateDefaultLiteral(*NeedsValueType));
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			AssetBuilder().AddGraphInputNode("NeedsValue", *NeedsValueType, InitialDefault, Result);
			if (!TestEqual(FString::Printf(TEXT("Added a %s input"), *NeedsValueType->ToString()), Result, EMetaSoundBuilderResult::Succeeded))
			{
				return;
			}
			ExpectRaise(FString::Printf(TEXT("a %s input can't store an empty default"), *NeedsValueType->ToString()),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputPageDefault(MetaSound.Get(), LowPage, "NeedsValue", FString()); });
		});

		It(TEXT("RemoveGraphInputPageDefault raises on Default"), [this]()
		{
			ExpectRaise(TEXT("The Default page's value is what other pages fall back to"),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(MetaSound.Get(), Metasound::Frontend::DefaultPageName, InputName); });
		});

		It(TEXT("RemoveGraphInputPageDefault raises when the page stores no default"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("'Gain' stores no default on page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(MetaSound.Get(), LowPage, InputName); });
		});
	});

	Describe(TEXT("Member data types"), [this]()
	{
		It(TEXT("SetGraphInputDataType changes the type and drops the input's page defaults"), [this]()
		{
			SetDefault(LowPage, 2.0f);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, "Int32"); });
			TestEqual(TEXT("Type"), ReadInputDataType(InputName), FName("Int32"));
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName);
			TestFalse(TEXT("Low page default dropped"), Defaults.ContainsByPredicate([this](const FMetaSoundGraphInputPageDefault& Default) { return Default.PageName == LowPage; }));
		});

		It(TEXT("SetGraphInputDataType takes an array type"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, "Float:Array"); });
			TestEqual(TEXT("Type"), ReadInputDataType(InputName), FName("Float:Array"));
		});

		It(TEXT("SetGraphOutputDataType changes the type"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputDataType(MetaSound.Get(), "Level", "Int32"); });
			TestEqual(TEXT("Type"), ReadOutputDataType("Level"), FName("Int32"));
		});

		It(TEXT("SetGraphInputDataType makes a constructor input a reference input when the type can't be a constructor"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), "Seed", "Trigger"); });
			const FMetasoundFrontendClassInput* Seed = AssetBuilder().GetConstBuilder().FindGraphInput("Seed");
			if (TestNotNull(TEXT("Seed"), Seed))
			{
				TestEqual(TEXT("Type"), Seed->TypeName, FName("Trigger"));
				TestEqual(TEXT("Access"), Seed->AccessType, EMetasoundFrontendVertexAccessType::Reference);
			}
		});

		It(TEXT("SetGraphInputDataType undoes in one step"), [this]()
		{
			SetDefault(LowPage, 2.0f);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, "Int32"); });
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestEqual(TEXT("Type after undo"), ReadInputDataType(InputName), FName("Float"));
			TestEqual(TEXT("Defaults after undo"), UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName).Num(), 2);
		});

		It(TEXT("SetGraphOutputDataType undoes in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputDataType(MetaSound.Get(), "Level", "Int32"); });
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestEqual(TEXT("Type after undo"), ReadOutputDataType("Level"), FName("Float"));
		});

		It(TEXT("SetGraphInputDataType to the current type changes nothing"), [this]()
		{
			SetDefault(LowPage, 2.0f);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, "Float"); });
			TestEqual(TEXT("Defaults kept"), UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), InputName).Num(), 2);
		});

		It(TEXT("SetGraphInputDataType returns the input and the edges it dropped on every page"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			const FMetaSoundNodeInstance Sine = AddNode();
			Connect(InputNode.Ref, "Value", Sine.Ref, "Frequency");
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });

			FMetaSoundDataTypeChange Change;
			ExpectNoRaise([this, &Change]() { Change = UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, "Int32"); });
			TestEqual(TEXT("Member name"), Change.Member.Name, InputName);
			TestEqual(TEXT("Member type"), Change.Member.DataType, FName("Int32"));
			if (TestEqual(TEXT("Pages with dropped edges"), Change.DroppedEdges.Num(), 2))
			{
				TestDroppedEdge(Change.DroppedEdges[0], DefaultPage, InputNode.Ref, Sine.Ref);
				TestDroppedEdge(Change.DroppedEdges[1], LowPage, InputNode.Ref, Sine.Ref);
				TestEqual(TEXT("Dropped edge pin"), Change.DroppedEdges[0].Edges[0].ToPin, FName("Frequency"));
			}
			TestFalse(TEXT("Edge gone"), HasEdge(InputNode.Ref, Sine.Ref));
		});

		It(TEXT("SetGraphOutputDataType returns the output and the edge it dropped"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			Connect(InputNode.Ref, "Value", TEXT("Level"), "Level");

			FMetaSoundDataTypeChange Change;
			ExpectNoRaise([this, &Change]() { Change = UMetaSoundEditorSubsystem::SetGraphOutputDataType(MetaSound.Get(), "Level", "Int32"); });
			TestEqual(TEXT("Member type"), Change.Member.DataType, FName("Int32"));
			if (TestEqual(TEXT("Pages with dropped edges"), Change.DroppedEdges.Num(), 1))
			{
				TestDroppedEdge(Change.DroppedEdges[0], DefaultPage, InputNode.Ref, TEXT("Level"));
			}
			TestFalse(TEXT("Edge gone"), HasEdge(InputNode.Ref, TEXT("Level")));
		});

		It(TEXT("SetGraphInputDataType returns a member that is no longer a constructor when the type can't be one"), [this]()
		{
			FMetaSoundDataTypeChange Change;
			ExpectNoRaise([this, &Change]() { Change = UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), "Seed", "Trigger"); });
			TestFalse(TEXT("Constructor flag cleared"), Change.Member.bIsConstructor);
			TestTrue(TEXT("No edges dropped"), Change.DroppedEdges.IsEmpty());
		});

		It(TEXT("SetGraphOutputDataType returns a member that is no longer a constructor when the type can't be one"), [this]()
		{
			constexpr bool bIsConstructorOutput = true;
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Steps", "Int32", bIsConstructorOutput); });
			FMetaSoundDataTypeChange Change;
			ExpectNoRaise([this, &Change]() { Change = UMetaSoundEditorSubsystem::SetGraphOutputDataType(MetaSound.Get(), "Steps", "Trigger"); });
			TestEqual(TEXT("Member type"), Change.Member.DataType, FName("Trigger"));
			TestFalse(TEXT("Constructor flag cleared"), Change.Member.bIsConstructor);
			const FMetasoundFrontendClassOutput* Steps = AssetBuilder().GetConstBuilder().FindGraphOutput("Steps");
			if (TestNotNull(TEXT("Steps"), Steps))
			{
				TestEqual(TEXT("Access"), Steps->AccessType, EMetasoundFrontendVertexAccessType::Reference);
			}
			TestTrue(TEXT("No edges dropped"), Change.DroppedEdges.IsEmpty());
		});

		It(TEXT("SetGraphInputDataType to the current type returns the member and drops nothing"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			const FMetaSoundNodeInstance Sine = AddNode();
			Connect(InputNode.Ref, "Value", Sine.Ref, "Frequency");

			FMetaSoundDataTypeChange Change;
			ExpectNoRaise([this, &Change]() { Change = UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, "Float"); });
			TestEqual(TEXT("Member type"), Change.Member.DataType, FName("Float"));
			TestTrue(TEXT("No edges dropped"), Change.DroppedEdges.IsEmpty());
			TestTrue(TEXT("Edge kept"), HasEdge(InputNode.Ref, Sine.Ref));
		});

		It(TEXT("raise on an unknown member"), [this]()
		{
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), "Missing", "Int32"); });
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputDataType(MetaSound.Get(), "Missing", "Int32"); });
			ExpectRaise(TEXT("has no variable 'Missing'. Variables: Count"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDataType(MetaSound.Get(), DefaultPage, "Missing", "Float"); });
		});

		It(TEXT("raise on an interface member"), [this]()
		{
			ExpectRaise(TEXT("'UE.Source.OnPlay' belongs to interface 'UE.Source', which sets its data type"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), "UE.Source.OnPlay", "Float"); });
			const TArray<FMetaSoundGraphMember> Outputs = UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get());
			const FMetaSoundGraphMember* InterfaceOutput = Outputs.FindByPredicate([](const FMetaSoundGraphMember& Output) { return !Output.InterfaceName.IsNone(); });
			if (TestNotNull(TEXT("An interface output"), InterfaceOutput))
			{
				const FName OutputName = InterfaceOutput->Name;
				ExpectRaise(FString::Printf(TEXT("'%s' belongs to interface '%s', which sets its data type"), *OutputName.ToString(), *InterfaceOutput->InterfaceName.ToString()),
					[this, OutputName]() { UMetaSoundEditorSubsystem::SetGraphOutputDataType(MetaSound.Get(), OutputName, "Float"); });
			}
			TestEqual(TEXT("On Play type"), ReadInputDataType("UE.Source.OnPlay"), FName("Trigger"));
		});

		It(TEXT("raise on a type a graph member can't use"), [this]()
		{
			const FName VariableType = FindVariableDataType();
			TestFalse(TEXT("A variable type is registered"), VariableType.IsNone());
			for (const FName DataType : { FName("NoSuchType"), FName("Audio:Mono"), VariableType })
			{
				ExpectRaise(FString::Printf(TEXT("SetGraphInputDataType: '%s' is not a data type a graph member can use. Call GetGraphMemberDataTypes"), *DataType.ToString()),
					[this, DataType]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, DataType); });
			}
			ExpectRaise(TEXT("SetGraphOutputDataType: 'NoSuchType' is not a data type"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphOutputDataType(MetaSound.Get(), "Level", "NoSuchType"); });
			ExpectRaise(FString::Printf(TEXT("SetGraphVariableDataType: '%s' is not a data type a graph member can use"), *VariableType.ToString()),
				[this, VariableType]() { UMetaSoundEditorSubsystem::SetGraphVariableDataType(MetaSound.Get(), DefaultPage, "Count", VariableType); });
			TestEqual(TEXT("Variable type"), FindVariable("Count")->TypeName, FName("Int32"));
			TestEqual(TEXT("Input type"), ReadInputDataType(InputName), FName("Float"));
			TestEqual(TEXT("Output type"), ReadOutputDataType("Level"), FName("Float"));
		});

		It(TEXT("raise on an array of a hidden type"), [this]()
		{
			using namespace Metasound::Frontend;
			const IDataTypeRegistry& Registry = IDataTypeRegistry::Get();
			TArray<FName> DataTypes;
			Registry.GetRegisteredDataTypeNames(DataTypes);
			const FName* HiddenArray = DataTypes.FindByPredicate([&Registry](FName DataType)
			{
				FDataTypeRegistryInfo Info;
				return Registry.GetDataTypeInfo(DataType, Info) && Info.bIsArrayType
					&& Metasound::Editor::FGraphBuilder::IsHiddenGraphMemberDataType(Metasound::CreateElementTypeNameFromArrayTypeName(DataType));
			});
			if (!HiddenArray)
			{
				AddInfo(TEXT("No array of a hidden type is registered; nothing to check"));
				return;
			}
			const FName DataType = *HiddenArray;
			ExpectRaise(FString::Printf(TEXT("SetGraphInputDataType: '%s' is not a data type a graph member can use"), *DataType.ToString()),
				[this, DataType]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, DataType); });
			TestEqual(TEXT("Input type"), ReadInputDataType(InputName), FName("Float"));
		});

		It(TEXT("raise on a preset"), [this]()
		{
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(Preset.Get(), InputName, "Int32"); });
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDataType(Preset.Get(), DefaultPage, "Count", "Float"); });
		});

		It(TEXT("raise on a MetaSound locked as externally referenceable"), [this]()
		{
			IConsoleVariable* LockCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.MetaSound.Editor.EnforceMetaverseCompliancePublicLock"));
			if (!TestNotNull(TEXT("Lock console variable"), LockCVar))
			{
				return;
			}
			const bool bWasLockEnforced = LockCVar->GetBool();
			UPackage* MetaSoundPackage = MetaSound->GetPackage();
			const EAssetAccessSpecifier PreviousSpecifier = MetaSoundPackage->GetAssetAccessSpecifier();
			IMetaSoundDocumentInterface* DocInterface = CastChecked<IMetaSoundDocumentInterface>(MetaSound.Get());
			const bool bWasPublished = DocInterface->HasBeenExplicitlyPublished();
			LockCVar->Set(true, ECVF_SetByCode);
			MetaSoundPackage->SetAssetAccessSpecifier(EAssetAccessSpecifier::Public);
			DocInterface->SetHasBeenExplicitlyPublished(true);
			ON_SCOPE_EXIT
			{
				DocInterface->SetHasBeenExplicitlyPublished(bWasPublished);
				MetaSoundPackage->SetAssetAccessSpecifier(PreviousSpecifier);
				LockCVar->Set(bWasLockEnforced, ECVF_SetByCode);
			};

			const FString Expected = FString::Printf(TEXT("is %s, so its graph is locked. Duplicate it to make an editable copy"),
				*AssetAccessSpecifierAsText(EAssetAccessSpecifier::Public).ToString());
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, "Int32"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphOutputDataType(MetaSound.Get(), "Level", "Int32"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphVariableDataType(MetaSound.Get(), DefaultPage, "Count", "Float"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()); });
			TestEqual(TEXT("Input type"), ReadInputDataType(InputName), FName("Float"));
			TestEqual(TEXT("Output type"), ReadOutputDataType("Level"), FName("Float"));
		});

		It(TEXT("does not raise on a MetaSound shared as Epic Internal"), [this]()
		{
			// Regression guard: Epic Internal must stay editable even with the Public lock enforced. A prior
			// version of the lock treated any non-Private specifier as locked, which wrongly caught this case
			// too - see "raise on a MetaSound locked as externally referenceable" above for the Public case,
			// which must keep raising.
			IConsoleVariable* LockCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.MetaSound.Editor.EnforceMetaverseCompliancePublicLock"));
			if (!TestNotNull(TEXT("Lock console variable"), LockCVar))
			{
				return;
			}
			const bool bWasLockEnforced = LockCVar->GetBool();
			UPackage* MetaSoundPackage = MetaSound->GetPackage();
			const EAssetAccessSpecifier PreviousSpecifier = MetaSoundPackage->GetAssetAccessSpecifier();
			IMetaSoundDocumentInterface* DocInterface = CastChecked<IMetaSoundDocumentInterface>(MetaSound.Get());
			const bool bWasPublished = DocInterface->HasBeenExplicitlyPublished();
			LockCVar->Set(true, ECVF_SetByCode);
			MetaSoundPackage->SetAssetAccessSpecifier(EAssetAccessSpecifier::EpicInternal);
			DocInterface->SetHasBeenExplicitlyPublished(true);
			ON_SCOPE_EXIT
			{
				DocInterface->SetHasBeenExplicitlyPublished(bWasPublished);
				MetaSoundPackage->SetAssetAccessSpecifier(PreviousSpecifier);
				LockCVar->Set(bWasLockEnforced, ECVF_SetByCode);
			};

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDataType(MetaSound.Get(), InputName, "Int32"); });
			TestEqual(TEXT("Input type"), ReadInputDataType(InputName), FName("Int32"));
		});
	});

	Describe(TEXT("Graph variables"), [this]()
	{
		It(TEXT("SetGraphVariableDataType changes the type, keeps the nodes and returns the edges it dropped"), [this]()
		{
			FMetaSoundNodeInstance GetDelayed;
			FMetaSoundNodeInstance Set;
			ExpectNoRaise([this, &GetDelayed]() { GetDelayed = UMetaSoundEditorSubsystem::AddVariableGetDelayedNode(MetaSound.Get(), DefaultPage, "Count"); });
			ExpectNoRaise([this, &Set]() { Set = UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, "Count"); });
			const FMetaSoundNodeInstancePins GetPins = GetNodePins(GetDelayed.Ref);
			const FMetaSoundNodeInstancePins SetPins = GetNodePins(Set.Ref);
			if (!TestEqual(TEXT("Get Delayed outputs"), GetPins.Outputs.Num(), 1) || !TestTrue(TEXT("Set has inputs"), SetPins.Inputs.Num() > 0))
			{
				return;
			}
			Connect(GetDelayed.Ref, GetPins.Outputs[0].Name, Set.Ref, SetPins.Inputs.Last().Name);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count", TEXT("5")); });
			FMetaSoundNodeInstance Get;
			ExpectNoRaise([this, &Get]() { Get = UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, "Count"); });
			PlaceUnplacedNodes();
			const FVector2D SetLocationBefore(320.0, 140.0);
			SetLocation(Set.NodeID, SetLocationBefore);
			const FGuid VariableID = FindVariable("Count")->ID;

			FMetaSoundDataTypeChange Change;
			ExpectNoRaise([this, &Change]() { Change = UMetaSoundEditorSubsystem::SetGraphVariableDataType(MetaSound.Get(), DefaultPage, "Count", "Float"); });
			TestEqual(TEXT("Member name"), Change.Member.Name, FName("Count"));
			TestEqual(TEXT("Member type"), Change.Member.DataType, FName("Float"));
			const FMetasoundFrontendVariable* Variable = FindVariable("Count");
			if (TestNotNull(TEXT("Variable"), Variable))
			{
				TestEqual(TEXT("Document type"), Variable->TypeName, FName("Float"));
				TestEqual(TEXT("Variable ID kept"), Variable->ID, VariableID);
			}
			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			for (const FMetaSoundNodeInstance* Before : { &GetDelayed, &Set, &Get })
			{
				const FMetaSoundNodeInstance* After = FindListed(Nodes, Before->NodeID);
				if (TestNotNull(TEXT("Variable node kept"), After))
				{
					TestEqual(TEXT("Node ref kept"), After->Ref, Before->Ref);
				}
			}
			if (const FMetaSoundNodeInstance* SetAfter = FindListed(Nodes, Set.NodeID))
			{
				TestEqual(TEXT("Moved node location kept"), SetAfter->Location, SetLocationBefore);
			}
			const FMetaSoundNodeInstancePins SetPinsAfter = GetNodePins(Set.Ref);
			if (TestTrue(TEXT("Set has inputs after"), SetPinsAfter.Inputs.Num() > 0))
			{
				TestEqual(TEXT("Set value pin type"), SetPinsAfter.Inputs.Last().DataType, FName("Float"));
				TestEqual(TEXT("Set value reset"), FloatOf(SetPinsAfter.Inputs.Last().Value), 0.0f);
			}
			const FMetaSoundNodeInstancePins GetPinsAfter = GetNodePins(Get.Ref);
			if (TestEqual(TEXT("Get outputs after"), GetPinsAfter.Outputs.Num(), 1))
			{
				TestEqual(TEXT("Get value pin type"), GetPinsAfter.Outputs[0].DataType, FName("Float"));
			}
			TestTrue(TEXT("Get Delayed to Set link kept"), HasEdge(GetDelayed.Ref, Set.Ref));
			TestTrue(TEXT("Set to Get link kept"), HasEdge(Set.Ref, Get.Ref));
			if (TestEqual(TEXT("Pages with dropped edges"), Change.DroppedEdges.Num(), 1))
			{
				TestDroppedEdge(Change.DroppedEdges[0], DefaultPage, GetDelayed.Ref, Set.Ref);
			}
			const FName FromPin = GetPins.Outputs[0].Name;
			const FName ToPin = SetPins.Inputs.Last().Name;
			TestFalse(TEXT("Edge gone"), GetEdges().ContainsByPredicate([&GetDelayed, &Set, FromPin, ToPin](const FMetaSoundGraphEdge& Edge)
			{
				return Edge.FromNode == GetDelayed.Ref && Edge.FromPin == FromPin && Edge.ToNode == Set.Ref && Edge.ToPin == ToPin;
			}));
			FString Default;
			ExpectNoRaise([this, &Default]() { Default = UMetaSoundEditorSubsystem::GetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count"); });
			TestEqual(TEXT("Default reset"), FloatOf(Default), 0.0f);
		});

		It(TEXT("SetGraphVariableDataType changes only the given page's variable"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDataType(MetaSound.Get(), LowPage, "Count", "Float"); });
			const FGuid LowPageID = GetDefault<UMetaSoundSettings>()->FindPageSettings(LowPage)->UniqueId;
			const FMetasoundFrontendVariable* LowVariable = AssetBuilder().GetConstBuilder().FindGraphVariable("Count", &LowPageID);
			if (TestNotNull(TEXT("Low page variable"), LowVariable))
			{
				TestEqual(TEXT("Low page type"), LowVariable->TypeName, FName("Float"));
			}
			TestEqual(TEXT("Default page type"), FindVariable("Count")->TypeName, FName("Int32"));
		});

		It(TEXT("SetGraphVariableDataType undoes in one step"), [this]()
		{
			FMetaSoundNodeInstance Get;
			ExpectNoRaise([this, &Get]() { Get = UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, "Count"); });
			const FGuid VariableID = FindVariable("Count")->ID;
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDataType(MetaSound.Get(), DefaultPage, "Count", "Float"); });
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			const FMetasoundFrontendVariable* Variable = FindVariable("Count");
			if (TestNotNull(TEXT("Variable after undo"), Variable))
			{
				TestEqual(TEXT("Type after undo"), Variable->TypeName, FName("Int32"));
				TestEqual(TEXT("ID after undo"), Variable->ID, VariableID);
			}
			TestNotNull(TEXT("Get node after undo"), FindListed(GetNodes(), Get.NodeID));
		});

		It(TEXT("SetGraphVariableDataType updates the editor member and its registered default"), [this]()
		{
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			const FGuid VariableID = FindVariable("Count")->ID;
			UMetasoundEditorGraphVariable* EditorVariable = Graph ? Graph->FindVariable(VariableID) : nullptr;
			if (!TestNotNull(TEXT("Editor variable"), EditorVariable))
			{
				return;
			}

			for (const FName DataType : { FName("Float"), FName("Time") })
			{
				ExpectNoRaise([this, DataType]() { UMetaSoundEditorSubsystem::SetGraphVariableDataType(MetaSound.Get(), DefaultPage, "Count", DataType); });
				SyncEditorGraph();
				TestEqual(FString::Printf(TEXT("Editor type after %s"), *DataType.ToString()), EditorVariable->GetDataType(), DataType);
				const UMetasoundEditorGraphMemberDefaultLiteral* Literal = EditorVariable->GetLiteral();
				if (TestNotNull(TEXT("Editor literal"), Literal))
				{
					TestEqual(TEXT("Literal member ID"), Literal->MemberID, VariableID);
					TestTrue(TEXT("Literal registered"), AssetBuilder().GetConstBuilder().FindMemberMetadata(VariableID) == Literal);
				}
			}
		});

		It(TEXT("SetGraphVariableDataType raises on a page with no graph"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDataType(MetaSound.Get(), LowPage, "Count", "Float"); });
		});

		It(TEXT("SetGraphVariableName renames and keeps the variable's nodes and edges"), [this]()
		{
			FMetaSoundNodeInstance GetDelayed;
			FMetaSoundNodeInstance Set;
			ExpectNoRaise([this, &GetDelayed]() { GetDelayed = UMetaSoundEditorSubsystem::AddVariableGetDelayedNode(MetaSound.Get(), DefaultPage, "Count"); });
			ExpectNoRaise([this, &Set]() { Set = UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, "Count"); });
			const FMetaSoundNodeInstancePins GetPins = GetNodePins(GetDelayed.Ref);
			const FMetaSoundNodeInstancePins SetPins = GetNodePins(Set.Ref);
			if (!TestEqual(TEXT("Get Delayed outputs"), GetPins.Outputs.Num(), 1) || !TestTrue(TEXT("Set has inputs"), SetPins.Inputs.Num() > 0))
			{
				return;
			}
			Connect(GetDelayed.Ref, GetPins.Outputs[0].Name, Set.Ref, SetPins.Inputs.Last().Name);
			const int32 EdgeCount = GetEdges().Num();

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), DefaultPage, "Count", "Total"); });
			TestNull(TEXT("Old name gone"), FindVariable("Count"));
			TestNotNull(TEXT("New name listed"), FindVariable("Total"));
			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			for (const FGuid& NodeID : { GetDelayed.NodeID, Set.NodeID })
			{
				const FMetaSoundNodeInstance* Node = FindListed(Nodes, NodeID);
				if (TestNotNull(TEXT("Variable node kept"), Node))
				{
					TestEqual(TEXT("Node member name"), Node->MemberName, FName("Total"));
				}
			}
			TestEqual(TEXT("Edges kept"), GetEdges().Num(), EdgeCount);
		});

		It(TEXT("SetGraphVariableName undoes in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), DefaultPage, "Count", "Total"); });
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestNotNull(TEXT("Name after undo"), FindVariable("Count"));
		});

		It(TEXT("SetGraphVariableName changes case only"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), DefaultPage, "Count", "COUNT"); });
			const FMetasoundFrontendVariable* Variable = FindVariable("COUNT");
			if (TestNotNull(TEXT("Variable"), Variable))
			{
				TestEqual(TEXT("Stored name"), Variable->Name.ToString(), FString(TEXT("COUNT")));
			}
		});

		It(TEXT("SetGraphVariableName raises on an unknown variable or a page with no graph"), [this]()
		{
			ExpectRaise(TEXT("SetGraphVariableName: Page 'Default' has no variable 'Nope'. Variables: Count"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), DefaultPage, "Nope", "Total"); });
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), LowPage, "Count", "Total"); });
		});

		It(TEXT("SetGraphVariableName raises on an empty or invalid name"), [this]()
		{
			ExpectRaise(TEXT("SetGraphVariableName: NewName must not be empty"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), DefaultPage, "Count", NAME_None); });
			const FString InvalidCharacters = Metasound::Frontend::GetInvalidMemberNameCharacters();
			if (TestFalse(TEXT("Some characters are invalid"), InvalidCharacters.IsEmpty()))
			{
				const FString BadName = FString::Printf(TEXT("Bad%cName"), InvalidCharacters[0]);
				ExpectRaise(FString::Printf(TEXT("SetGraphVariableName: '%s' can't be a variable name: "), *BadName),
					[this, &BadName]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), DefaultPage, "Count", FName(*BadName)); });
			}
			TestNotNull(TEXT("Name kept"), FindVariable("Count"));
		});

		It(TEXT("SetGraphVariableName raises on a name or namespace another variable uses"), [this]()
		{
			if (!AddVariable("Total", "Int32") || !AddVariable("Mix.Level", "Float"))
			{
				return;
			}
			ExpectRaise(TEXT("SetGraphVariableName: The page has a variable named 'Total' already"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), DefaultPage, "Count", "Total"); });
			ExpectRaise(TEXT("SetGraphVariableName: 'Total.Gain' can't use namespace 'Total': a variable has that name"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), DefaultPage, "Count", "Total.Gain"); });
			ExpectRaise(TEXT("SetGraphVariableName: 'Mix' is the namespace of variable 'Mix.Level'"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(MetaSound.Get(), DefaultPage, "Count", "Mix"); });
			TestNotNull(TEXT("Name kept"), FindVariable("Count"));
		});

		It(TEXT("SetGraphVariableName raises on a preset"), [this]()
		{
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableName(Preset.Get(), DefaultPage, "Count", "Total"); });
		});

		It(TEXT("SetGraphVariableDefault sets the variable's default and its Set node's value"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, "Count"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count", TEXT("7")); });
			TestEqual(TEXT("Variable default"), ReadVariableInt("Count"), 7);
			const FMetasoundFrontendLiteral* SetValue = FindSetNodeValue("Count");
			int32 StoredValue = INDEX_NONE;
			if (TestNotNull(TEXT("Set node value stored"), SetValue) && TestTrue(TEXT("Set node value is an int"), SetValue->TryGet(StoredValue)))
			{
				TestEqual(TEXT("Set node value"), StoredValue, 7);
			}

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count", TEXT("0")); });
			TestEqual(TEXT("Variable default back to the type default"), ReadVariableInt("Count"), 0);
			TestNull(TEXT("Set node value cleared at the type default"), FindSetNodeValue("Count"));
		});

		It(TEXT("GetGraphVariableDefault reads back what SetGraphVariableDefault stores"), [this]()
		{
			if (!AddVariable("Label", "String") || !AddVariable("Fire", "Trigger"))
			{
				return;
			}
			FString FireDefault = TEXT("unread");
			ExpectNoRaise([this, &FireDefault]() { FireDefault = UMetaSoundEditorSubsystem::GetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Fire"); });
			TestTrue(TEXT("A new Trigger variable reads no value"), FireDefault.IsEmpty());
			const TArray<TPair<FName, FString>> Writes = { { "Count", TEXT("7") }, { "Label", FString() }, { "Label", TEXT("Hi") }, { "Fire", FString() } };
			for (const TPair<FName, FString>& Write : Writes)
			{
				ExpectNoRaise([this, &Write]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, Write.Key, Write.Value); });
				FString Read;
				ExpectNoRaise([this, &Write, &Read]() { Read = UMetaSoundEditorSubsystem::GetGraphVariableDefault(MetaSound.Get(), DefaultPage, Write.Key); });
				TestEqual(FString::Printf(TEXT("'%s' reads back"), *Write.Key.ToString()), Read, Write.Value);
				ExpectNoRaise([this, &Write, &Read]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, Write.Key, Read); });
			}
		});

		It(TEXT("GetGraphVariableDefault reads an empty literal as the type default, which writes back"), [this]()
		{
			TestEqual(TEXT("Count stores an empty literal"), ReadVariableLiteral("Count").GetType(), EMetasoundFrontendLiteralType::None);
			FString Read;
			ExpectNoRaise([this, &Read]() { Read = UMetaSoundEditorSubsystem::GetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count"); });
			TestEqual(TEXT("Reads the Int32 default"), Read, FString(TEXT("0")));
			ExpectNoRaise([this, &Read]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count", Read); });
		});

		It(TEXT("GetGraphVariableDefault reads back an object array with an empty entry"), [this]()
		{
			if (!AddVariable("Waves", "WaveAsset:Array"))
			{
				return;
			}
			const FString Written = TEXT("[\"\"]");
			ExpectNoRaise([this, &Written]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Waves", Written); });
			FString Read;
			ExpectNoRaise([this, &Read]() { Read = UMetaSoundEditorSubsystem::GetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Waves"); });
			TestEqual(TEXT("Reads back"), Read, Written);
			TArray<UObject*> Stored;
			TestTrue(TEXT("Stores one null entry"), ReadVariableLiteral("Waves").TryGet(Stored) && Stored.Num() == 1 && Stored[0] == nullptr);

			ExpectRaise(TEXT("No asset at '' for 'WaveAsset'"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Waves", TEXT("[{}]")); });
		});

		It(TEXT("GetGraphVariableDefault raises on an unknown variable"), [this]()
		{
			ExpectRaise(TEXT("GetGraphVariableDefault: Page 'Default' has no variable 'Nope'. Variables: Count"),
				[this]() { UMetaSoundEditorSubsystem::GetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Nope"); });
		});

		It(TEXT("GetGraphVariableDefault raises when the page has no graph"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::GetGraphVariableDefault(MetaSound.Get(), LowPage, "Count"); });
		});

		It(TEXT("SetGraphVariableDefault works without a Set node"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count", TEXT("3")); });
			TestEqual(TEXT("Variable default"), ReadVariableInt("Count"), 3);
		});

		It(TEXT("SetGraphVariableDefault undoes in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, "Count"); });
			const FMetasoundFrontendLiteral DefaultBefore = ReadVariableLiteral("Count");
			const FMetasoundFrontendLiteral* SetValue = FindSetNodeValue("Count");
			const TOptional<FMetasoundFrontendLiteral> SetValueBefore = SetValue ? TOptional<FMetasoundFrontendLiteral>(*SetValue) : TOptional<FMetasoundFrontendLiteral>();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count", TEXT("7")); });
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestTrue(TEXT("Variable default after undo"), ReadVariableLiteral("Count").IsEqual(DefaultBefore));
			const FMetasoundFrontendLiteral* SetValueAfter = FindSetNodeValue("Count");
			TestEqual(TEXT("Set node value stored after undo"), SetValueAfter != nullptr, SetValueBefore.IsSet());
			if (SetValueAfter && SetValueBefore.IsSet())
			{
				TestTrue(TEXT("Set node value after undo"), SetValueAfter->IsEqual(*SetValueBefore));
			}
		});

		It(TEXT("SetGraphVariableDefault stores empty text on a String variable"), [this]()
		{
			if (!AddVariable("Label", "String"))
			{
				return;
			}
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Label", FString()); });
			const FMetasoundFrontendVariable* Variable = FindVariable("Label");
			FString Stored = TEXT("unset");
			if (TestNotNull(TEXT("Variable"), Variable) && TestTrue(TEXT("Stores a string"), Variable->Literal.TryGet(Stored)))
			{
				TestTrue(TEXT("Empty string"), Stored.IsEmpty());
			}
		});

		It(TEXT("SetGraphVariableDefault stores empty text on an object variable as no object"), [this]()
		{
			if (!AddVariable("Wave", "WaveAsset"))
			{
				return;
			}
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Wave", FString()); });
			const FMetasoundFrontendVariable* Variable = FindVariable("Wave");
			UObject* Stored = GetTransientPackage();
			if (TestNotNull(TEXT("Variable"), Variable) && TestTrue(TEXT("Stores an object"), Variable->Literal.TryGet(Stored)))
			{
				TestNull(TEXT("No object"), Stored);
			}
		});

		It(TEXT("SetGraphVariableDefault raises on an unknown variable"), [this]()
		{
			ExpectRaise(TEXT("SetGraphVariableDefault: Page 'Default' has no variable 'Nope'. Variables: Count"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Nope", TEXT("1")); });
		});

		It(TEXT("SetGraphVariableDefault raises on text the type can't read"), [this]()
		{
			const FMetasoundFrontendLiteral DefaultBefore = ReadVariableLiteral("Count");
			ExpectRaise(TEXT("SetGraphVariableDefault: 'abc' can't be the default of variable 'Count', a Int32 variable: "),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count", TEXT("abc")); });
			TestTrue(TEXT("Default kept"), ReadVariableLiteral("Count").IsEqual(DefaultBefore));
		});

		It(TEXT("SetGraphVariableDefault raises on empty text for a type that needs a value"), [this]()
		{
			ExpectRaise(TEXT("SetGraphVariableDefault: Value is empty, which variable 'Count', a Int32 variable, can't store"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Count", FString()); });
		});

		It(TEXT("SetGraphVariableDefault raises on a value for a Trigger variable"), [this]()
		{
			if (!AddVariable("Fire", "Trigger"))
			{
				return;
			}
			ExpectRaise(TEXT("SetGraphVariableDefault: Variable 'Fire' takes no value. Its type, Trigger, has none"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Fire", TEXT("true")); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Fire", FString()); });
		});

		It(TEXT("SetGraphVariableDefault raises on an enum value the enum doesn't define"), [this]()
		{
			const FName EnumType = FindEnumDataType(false);
			if (!TestFalse(TEXT("Found an enum type"), EnumType.IsNone()) || !AddVariable("Mode", EnumType))
			{
				return;
			}
			ExpectRaise(FString::Printf(TEXT("SetGraphVariableDefault: '9999' can't be the default of variable 'Mode', a %s variable: 9999 isn't a %s value. Values: "), *EnumType.ToString(), *EnumType.ToString()),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Mode", TEXT("9999")); });
			ExpectRaise(FString::Printf(TEXT("'Bogus' isn't a %s value. Values: "), *EnumType.ToString()),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Mode", TEXT("Bogus")); });
		});

		It(TEXT("SetGraphVariableDefault stores an enum value given by entry name"), [this]()
		{
			const FName EnumType = FindEnumDataType(false);
			if (!TestFalse(TEXT("Found an enum type"), EnumType.IsNone()) || !AddVariable("Mode", EnumType))
			{
				return;
			}
			const Metasound::FEnumEntry& Entry = Metasound::Frontend::IDataTypeRegistry::Get().GetEnumInterfaceForDataType(EnumType)->GetAllEntries().Last();
			const FString EntryName = Entry.Name.ToString();
			ExpectNoRaise([this, &EntryName]() { UMetaSoundEditorSubsystem::SetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Mode", EntryName); });
			TestEqual(TEXT("Default after the entry name"), UMetaSoundEditorSubsystem::GetGraphVariableDefault(MetaSound.Get(), DefaultPage, "Mode"), LexToString(Entry.Value));
		});
	});

	Describe(TEXT("ResolveGraphInputDefaults"), [this]()
	{
		It(TEXT("plays the target page's own default"), [this]()
		{
			SetDefault(LowPage, 2.0f);
			SetDefault(HighPage, 3.0f);
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::ResolveGraphInputDefaults(
				MetaSound.Get(), HighPage, UMetasoundEditorSettings::EditorAuditionPlatform);
			TestDefault(TEXT("High"), FindResolved(Defaults), 3.0f, HighPage);
		});

		It(TEXT("falls back to the nearest earlier page with a default"), [this]()
		{
			SetDefault(LowPage, 2.0f);
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::ResolveGraphInputDefaults(
				MetaSound.Get(), HighPage, UMetasoundEditorSettings::EditorAuditionPlatform);
			TestDefault(TEXT("Fallback"), FindResolved(Defaults), 2.0f, LowPage);
		});

		It(TEXT("skips a page the platform can't target and excludes from cook"), [this]()
		{
			SetDefault(LowPage, 2.0f);
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::ResolveGraphInputDefaults(MetaSound.Get(), HighPage, Android);
			TestDefault(TEXT("Excluded page skipped"), FindResolved(Defaults), 1.0f, Metasound::Frontend::DefaultPageName);
		});

		It(TEXT("raises on an undeclared target page"), [this]()
		{
			ExpectRaise(TEXT("ResolveGraphInputDefaults: 'Nowhere' is not a page declared"),
				[this]() { UMetaSoundEditorSubsystem::ResolveGraphInputDefaults(MetaSound.Get(), "Nowhere", UMetasoundEditorSettings::EditorAuditionPlatform); });
		});

		It(TEXT("raises on an unknown platform"), [this]()
		{
			ExpectRaise(TEXT("'Atari' is not a platform the MetaSound page settings know"),
				[this]() { UMetaSoundEditorSubsystem::ResolveGraphInputDefaults(MetaSound.Get(), HighPage, "Atari"); });
		});
	});

	Describe(TEXT("PlaceUnplacedNodes and ArrangeMetaSound"), [this]()
	{
		It(TEXT("places a node a script added and moves nothing else"), [this]()
		{
			PlaceUnplacedNodes();
			const TMap<FGuid, TMap<FGuid, FVector2D>> Before = ReadLocations();
			const FGuid Added = AddSineNode();
			TestTrue(TEXT("Added node starts with no location"), ReadLocations().FindRef(Added).IsEmpty());

			PlaceUnplacedNodes();
			const TMap<FGuid, TMap<FGuid, FVector2D>> After = ReadLocations();
			TestFalse(TEXT("Added node placed"), After.FindRef(Added).IsEmpty());
			for (const TPair<FGuid, TMap<FGuid, FVector2D>>& Pair : Before)
			{
				TestTrue(FString::Printf(TEXT("Node %s kept its location"), *Pair.Key.ToString()), Pair.Value.OrderIndependentCompareEqual(After.FindRef(Pair.Key)));
			}
		});

		It(TEXT("marks the placed nodes modified, so an open editor redraws"), [this]()
		{
			const FGuid Added = AddSineNode();
			FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
			if (!TestNotNull(TEXT("Asset base"), AssetBase))
			{
				return;
			}
			AssetBase->GetModifyContext().Reset();

			PlaceUnplacedNodes();
			TestTrue(TEXT("Document modified"), AssetBase->GetConstModifyContext().GetDocumentModified());
			TestTrue(TEXT("Added node modified"), AssetBase->GetConstModifyContext().GetNodeIDsModified().Contains(Added));
		});

		It(TEXT("ArrangeMetaSound moves a placed node back into the arrangement"), [this]()
		{
			const FGuid Added = AddSineNode();
			ArrangeMetaSound();
			const FVector2D Arranged = LocationOf(Added);
			const FVector2D Away(99999.0, 99999.0);
			SetLocation(Added, Away);

			PlaceUnplacedNodes();
			TestEqual(TEXT("Placed node left alone by PlaceUnplacedNodes"), LocationOf(Added), Away);
			ArrangeMetaSound();
			TestEqual(TEXT("Placed node rearranged"), LocationOf(Added), Arranged);
		});

		It(TEXT("undoes in one step"), [this]()
		{
			const FGuid Added = AddSineNode();
			PlaceUnplacedNodes();
			const FVector2D Away(99999.0, 99999.0);
			SetLocation(Added, Away);

			ArrangeMetaSound();
			TestNotEqual(TEXT("Arranged"), LocationOf(Added), Away);
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestEqual(TEXT("Location after undo"), LocationOf(Added), Away);
		});

		It(TEXT("leaves no undo entry or unsaved change when nothing needs a location"), [this]()
		{
			PlaceUnplacedNodes();
			if (!TestNotNull(TEXT("Editor"), GEditor) || !TestNotNull(TEXT("Transaction buffer"), GEditor->Trans.Get()))
			{
				return;
			}
			const int32 QueueLength = GEditor->Trans->GetQueueLength();
			Package->SetDirtyFlag(false);

			PlaceUnplacedNodes();
			TestEqual(TEXT("Undo queue length"), GEditor->Trans->GetQueueLength(), QueueLength);
			TestFalse(TEXT("Package dirty"), Package->IsDirty());
		});

		It(TEXT("leaves a dirty package dirty when nothing needs a location"), [this]()
		{
			PlaceUnplacedNodes();
			Package->SetDirtyFlag(true);

			PlaceUnplacedNodes();
			TestTrue(TEXT("Package dirty"), Package->IsDirty());
		});

		It(TEXT("PlaceUnplacedNodes edits only the named page"), [this]()
		{
			const FGuid Added = AddSineNode();
			UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage);
			const TMap<FGuid, TMap<FGuid, FVector2D>> Before = ReadLocations();
			const TMap<FGuid, TMap<FGuid, FVector2D>> LowBefore = ReadLocations(LowPage);

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::PlaceUnplacedNodes(MetaSound.Get(), LowPage); });
			const TMap<FGuid, TMap<FGuid, FVector2D>> After = ReadLocations();
			const TMap<FGuid, TMap<FGuid, FVector2D>> LowAfter = ReadLocations(LowPage);
			TestTrue(TEXT("Low page had an unplaced node"), LowBefore.Contains(Added) && LowBefore.FindRef(Added).IsEmpty());
			TestFalse(TEXT("Low page's copy placed"), LowAfter.FindRef(Added).IsEmpty());
			TestTrue(TEXT("Default page's added node still unplaced"), After.FindRef(Added).IsEmpty());
			for (const TPair<FGuid, TMap<FGuid, FVector2D>>& Pair : Before)
			{
				TestTrue(FString::Printf(TEXT("Default page node %s kept its location"), *Pair.Key.ToString()), Pair.Value.OrderIndependentCompareEqual(After.FindRef(Pair.Key)));
			}
		});

		It(TEXT("PlaceUnplacedNodes placing nothing keeps an enclosing transaction undoable"), [this]()
		{
			FMetaSoundNodeInstance Added;
			{
				const FScopedTransaction ScriptTransaction(INVTEXT("Script"));
				Added = AddNode();
				PlaceUnplacedNodes();
				TestTrue(TEXT("The script's transaction is still open"), GEditor && GEditor->IsTransactionActive());
			}
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestNull(TEXT("Undo removed the script's node"), FindListed(GetNodes(), Added.NodeID));
		});

		It(TEXT("PlaceUnplacedNodes raises when the page has no graph"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::PlaceUnplacedNodes(MetaSound.Get(), LowPage); });
		});

		It(TEXT("PlaceUnplacedNodes raises on a preset"), [this]()
		{
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"), [this]() { UMetaSoundEditorSubsystem::PlaceUnplacedNodes(Preset.Get(), Metasound::Frontend::DefaultPageName); });
		});

		It(TEXT("ArrangeMetaSound raises on a preset"), [this]()
		{
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"), [this]() { UMetaSoundEditorSubsystem::ArrangeMetaSound(Preset.Get(), Metasound::Frontend::DefaultPageName); });
		});

		It(TEXT("PlaceUnplacedNodes raises on a read-only MetaSound"), [this]()
		{
			const FName PermissionOwner("MetaSoundEditorSubsystemAssetLayoutTest");
			const TSharedRef<FPathPermissionList> WritableFolders = IAssetTools::Get().GetWritableFolderPermissionList();
			WritableFolders->AddDenyListItem(PermissionOwner, TEXT("/Temp/MetaSoundEditorSubsystemAssetTest"));
			ON_SCOPE_EXIT { WritableFolders->UnregisterOwner(PermissionOwner); };

			ExpectRaise(TEXT("is read-only"), [this]() { UMetaSoundEditorSubsystem::PlaceUnplacedNodes(MetaSound.Get(), Metasound::Frontend::DefaultPageName); });
		});

		It(TEXT("ArrangeMetaSound raises on a read-only MetaSound"), [this]()
		{
			const FName PermissionOwner("MetaSoundEditorSubsystemAssetLayoutTest");
			const TSharedRef<FPathPermissionList> WritableFolders = IAssetTools::Get().GetWritableFolderPermissionList();
			WritableFolders->AddDenyListItem(PermissionOwner, TEXT("/Temp/MetaSoundEditorSubsystemAssetTest"));
			ON_SCOPE_EXIT { WritableFolders->UnregisterOwner(PermissionOwner); };

			ExpectRaise(TEXT("is read-only"), [this]() { UMetaSoundEditorSubsystem::ArrangeMetaSound(MetaSound.Get(), Metasound::Frontend::DefaultPageName); });
		});
	});

	Describe(TEXT("Nodes"), [this]()
	{
		It(TEXT("GetNodes names graph input and output nodes by member name"), [this]()
		{
			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			const FMetaSoundNodeInstance* Gain = Nodes.FindByPredicate([this](const FMetaSoundNodeInstance& Node) { return Node.Ref == InputName.ToString(); });
			const FMetaSoundNodeInstance* Level = Nodes.FindByPredicate([](const FMetaSoundNodeInstance& Node) { return Node.Ref == TEXT("Level"); });
			if (TestNotNull(TEXT("Gain input node"), Gain))
			{
				TestEqual(TEXT("Gain member name"), Gain->MemberName, InputName);
			}
			TestNotNull(TEXT("Level output node"), Level);
			TestTrue(TEXT("Sorted by ref"), Algo::IsSortedBy(Nodes, &FMetaSoundNodeInstance::Ref));
		});

		It(TEXT("AddNode adds the highest version with a ref, a location and the class's names"), [this]()
		{
			const FMetaSoundNodeInstance Added = AddNode();
			TestTrue(TEXT("Ref prefix"), Added.Ref.StartsWith(TEXT("Sine_")));
			TestEqual(TEXT("Ref length"), Added.Ref.Len(), FString(TEXT("Sine_")).Len() + 4);
			TestTrue(TEXT("Has a location"), Added.bHasLocation);
			TestTrue(TEXT("Class name"), Added.ClassName == SineClass);
			TestEqual(TEXT("Display name"), Added.DisplayName, FString(TEXT("Sine")));
			const TOptional<FMetasoundFrontendClass> Highest = UMetaSoundEditorSubsystem::GetConstChecked().FindOrRegisterHighestClass(SineClass);
			if (TestTrue(TEXT("Sine registered"), Highest.IsSet()))
			{
				TestEqual(TEXT("Highest major version"), Added.Version.Major, Highest->Metadata.GetVersion().Major);
			}
			TestNotNull(TEXT("Listed"), FindListed(GetNodes(), Added.NodeID));
		});

		It(TEXT("AddNode undoes in one step"), [this]()
		{
			const FMetaSoundNodeInstance Added = AddNode();
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestNull(TEXT("Listed after undo"), FindListed(GetNodes(), Added.NodeID));
		});

		It(TEXT("AddNode edits only the named page"), [this]()
		{
			UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage);
			const FMetaSoundNodeInstance Added = AddNode(LowPage);
			TestNotNull(TEXT("Listed on the low page"), FindListed(GetNodes(LowPage), Added.NodeID));
			TestNull(TEXT("Listed on the default page"), FindListed(GetNodes(), Added.NodeID));
		});

		It(TEXT("a duplicated page gives its copies the same refs"), [this]()
		{
			const FMetaSoundNodeInstance Added = AddNode();
			UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage);
			const TArray<FMetaSoundNodeInstance> LowNodes = GetNodes(LowPage);
			const FMetaSoundNodeInstance* Copy = FindListed(LowNodes, Added.NodeID);
			if (TestNotNull(TEXT("Copied to the low page"), Copy))
			{
				TestEqual(TEXT("Copy's ref"), Copy->Ref, Added.Ref);
			}
		});

		It(TEXT("refs stay fixed when another node of the class is removed"), [this]()
		{
			const FMetaSoundNodeInstance First = AddNode();
			const FMetaSoundNodeInstance Second = AddNode();
			const FMetaSoundNodeInstance Third = AddNode();
			ExpectNoRaise([this, &First]() { UMetaSoundEditorSubsystem::RemoveNode(MetaSound.Get(), DefaultPage, First.Ref); });
			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			TestNull(TEXT("Removed node listed"), FindListed(Nodes, First.NodeID));
			const FMetaSoundNodeInstance* SecondAfter = FindListed(Nodes, Second.NodeID);
			const FMetaSoundNodeInstance* ThirdAfter = FindListed(Nodes, Third.NodeID);
			TestTrue(TEXT("Second node keeps its ref"), SecondAfter && SecondAfter->Ref == Second.Ref);
			TestTrue(TEXT("Third node keeps its ref"), ThirdAfter && ThirdAfter->Ref == Third.Ref);
		});

		It(TEXT("colliding refs widen by node ID order, whatever the document order"), [this]()
		{
			const TOptional<FMetasoundFrontendClass> Highest = UMetaSoundEditorSubsystem::GetConstChecked().FindOrRegisterHighestClass(SineClass);
			if (!TestTrue(TEXT("Sine registered"), Highest.IsSet()))
			{
				return;
			}
			const FGuid LowerID(1, 0, 0, 0x0001ABCD);
			const FGuid HigherID(2, 0, 0, 0x0002ABCD);
			FMetaSoundFrontendDocumentBuilder& DocBuilder = AssetBuilder().GetBuilder();
			DocBuilder.AddNodeByClassName(SineClass, Highest->Metadata.GetVersion().Major, HigherID, &Metasound::Frontend::DefaultPageID);
			DocBuilder.AddNodeByClassName(SineClass, Highest->Metadata.GetVersion().Major, LowerID, &Metasound::Frontend::DefaultPageID);

			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			const FMetaSoundNodeInstance* Lower = FindListed(Nodes, LowerID);
			const FMetaSoundNodeInstance* Higher = FindListed(Nodes, HigherID);
			TestTrue(TEXT("Lower ID takes the short ref"), Lower && Lower->Ref == TEXT("Sine_abcd"));
			TestTrue(TEXT("Higher ID widens"), Higher && Higher->Ref == TEXT("Sine_0002abcd"));
		});

		It(TEXT("node IDs that share a UUIDv7 timestamp get short refs"), [this]()
		{
			const TOptional<FMetasoundFrontendClass> Highest = UMetaSoundEditorSubsystem::GetConstChecked().FindOrRegisterHighestClass(SineClass);
			if (!TestTrue(TEXT("Sine registered"), Highest.IsSet()))
			{
				return;
			}
			const FGuid FirstID(0x019AE3F2, 0x7C417A10, 0x8E2B4D61, 0x5F0A3C11);
			const FGuid SecondID(0x019AE3F2, 0x7C417A11, 0x9B70C2E8, 0xD3417E22);
			FMetaSoundFrontendDocumentBuilder& DocBuilder = AssetBuilder().GetBuilder();
			DocBuilder.AddNodeByClassName(SineClass, Highest->Metadata.GetVersion().Major, FirstID, &Metasound::Frontend::DefaultPageID);
			DocBuilder.AddNodeByClassName(SineClass, Highest->Metadata.GetVersion().Major, SecondID, &Metasound::Frontend::DefaultPageID);

			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			const FMetaSoundNodeInstance* First = FindListed(Nodes, FirstID);
			const FMetaSoundNodeInstance* Second = FindListed(Nodes, SecondID);
			TestTrue(TEXT("First ref"), First && First->Ref == TEXT("Sine_3c11"));
			TestTrue(TEXT("Second ref"), Second && Second->Ref == TEXT("Sine_7e22"));
		});

		It(TEXT("a node is found by ref, by node ID or by member name"), [this]()
		{
			const FMetaSoundNodeInstance Added = AddNode();
			TestEqual(TEXT("By ref"), GetNodePins(Added.Ref).Outputs.Num(), 1);
			TestEqual(TEXT("By node ID"), GetNodePins(Added.NodeID.ToString()).Outputs.Num(), 1);
			TestEqual(TEXT("By member name"), GetNodePins(InputName.ToString()).Outputs.Num(), 1);
		});

		It(TEXT("an unknown node raises, listing the page's refs"), [this]()
		{
			ExpectRaise(TEXT("No node 'Nope' on this page. Nodes: "), [this]() { UMetaSoundEditorSubsystem::GetNodePins(MetaSound.Get(), DefaultPage, TEXT("Nope")); });
		});

		It(TEXT("GetNodePins lists pins with type, constructor flag, value and connection"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Phase Offset", TEXT("90")); });
			Connect(AddGraphInputNode(InputName).Ref, "Value", Sine.Ref, "Frequency");

			const FMetaSoundNodeInstancePins Pins = GetNodePins(Sine.Ref);
			const FMetaSoundNodeInstancePin* Frequency = FindPin(Pins.Inputs, "Frequency");
			const FMetaSoundNodeInstancePin* PhaseOffset = FindPin(Pins.Inputs, "Phase Offset");
			const FMetaSoundNodeInstancePin* Audio = FindPin(Pins.Outputs, "Audio");
			if (TestNotNull(TEXT("Frequency pin"), Frequency))
			{
				TestEqual(TEXT("Frequency type"), Frequency->DataType, FName("Float"));
				TestTrue(TEXT("Frequency connected"), Frequency->bIsConnected);
				TestFalse(TEXT("Frequency read every block"), Frequency->bIsConstructor);
			}
			if (TestNotNull(TEXT("Phase Offset pin"), PhaseOffset))
			{
				TestEqual(TEXT("Phase Offset value"), FloatOf(PhaseOffset->Value), 90.0f);
				TestFalse(TEXT("Phase Offset connected"), PhaseOffset->bIsConnected);
			}
			if (TestNotNull(TEXT("Audio output"), Audio))
			{
				TestEqual(TEXT("Audio type"), Audio->DataType, FName("Audio"));
				TestTrue(TEXT("Output value empty"), Audio->Value.IsEmpty());
			}
		});

		It(TEXT("GetEdges lists each edge by ref and pin name"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
			Connect(Gain.Ref, "Value", Sine.Ref, "Frequency");
			const TArray<FMetaSoundGraphEdge> Edges = GetEdges();
			const FMetaSoundGraphEdge* Edge = Edges.FindByPredicate([&Sine](const FMetaSoundGraphEdge& Candidate) { return Candidate.ToNode == Sine.Ref; });
			if (TestNotNull(TEXT("Edge"), Edge))
			{
				TestEqual(TEXT("From node"), Edge->FromNode, Gain.Ref);
				TestEqual(TEXT("From pin"), Edge->FromPin, FName("Value"));
				TestEqual(TEXT("To pin"), Edge->ToPin, FName("Frequency"));
				TestTrue(TEXT("No problem"), Edge->Problem.IsEmpty());
			}
		});

		It(TEXT("GetEdges reports an edge whose node or pin is missing"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const FGuid MissingNodeID(0xDEAD0001, 0, 0, 1);
			const FGuid MissingVertexID(0xDEAD0002, 0, 0, 1);
			FMetasoundFrontendGraph& Graph = MutableDefaultGraph();
			Graph.Edges.Add({ MissingNodeID, MissingVertexID, Sine.NodeID, MissingVertexID });
			ON_SCOPE_EXIT { MutableDefaultGraph().Edges.Pop(); };

			const TArray<FMetaSoundGraphEdge> Edges = GetEdges();
			const FMetaSoundGraphEdge* Edge = Edges.FindByPredicate([&MissingNodeID](const FMetaSoundGraphEdge& Candidate) { return Candidate.FromNode == MissingNodeID.ToString(EGuidFormats::DigitsWithHyphens); });
			if (TestNotNull(TEXT("Unresolved edge listed"), Edge))
			{
				TestEqual(TEXT("To node"), Edge->ToNode, Sine.Ref);
				TestTrue(TEXT("Pins unresolved"), Edge->FromPin.IsNone() && Edge->ToPin.IsNone());
				TestTrue(TEXT("Names the missing node"), Edge->Problem.Contains(TEXT("the page has no node")));
				TestTrue(TEXT("Names the missing input"), Edge->Problem.Contains(FString::Printf(TEXT("'%s' has no input with vertex ID"), *Sine.Ref)));
			}
		});

		It(TEXT("ConnectNodes replaces the input's existing edge"), [this]()
		{
			const FMetaSoundNodeInstance First = AddNode();
			const FMetaSoundNodeInstance Second = AddNode();
			const FMetaSoundNodeInstance Target = AddNode();
			Connect(First.Ref, "Audio", Target.Ref, "Modulation");
			Connect(Second.Ref, "Audio", Target.Ref, "Modulation");
			const TArray<FMetaSoundGraphEdge> Edges = GetEdges().FilterByPredicate([&Target](const FMetaSoundGraphEdge& Edge) { return Edge.ToNode == Target.Ref; });
			if (TestEqual(TEXT("Edges into the target"), Edges.Num(), 1))
			{
				TestEqual(TEXT("Edge from the second node"), Edges[0].FromNode, Second.Ref);
			}
		});

		It(TEXT("ConnectNodes marks both nodes modified, so an open editor redraws"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
			if (!TestNotNull(TEXT("Asset base"), AssetBase))
			{
				return;
			}
			const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
			AssetBase->GetModifyContext().Reset();

			Connect(Gain.Ref, "Value", Sine.Ref, "Frequency");
			const TSet<FGuid>& Modified = AssetBase->GetConstModifyContext().GetNodeIDsModified();
			TestTrue(TEXT("Target modified"), Modified.Contains(Sine.NodeID));
			TestTrue(TEXT("Source modified"), Modified.Contains(Gain.NodeID));
		});

		It(TEXT("RemoveNode marks the nodes its edges connected, so an open editor redraws them"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
			if (!TestNotNull(TEXT("Asset base"), AssetBase))
			{
				return;
			}
			const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
			Connect(Gain.Ref, "Value", Sine.Ref, "Frequency");
			AssetBase->GetModifyContext().Reset();

			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::RemoveNode(MetaSound.Get(), DefaultPage, Sine.Ref); });
			TestTrue(TEXT("Source modified"), AssetBase->GetConstModifyContext().GetNodeIDsModified().Contains(Gain.NodeID));
		});

		It(TEXT("ConnectNodes raises on a pin the node lacks, listing its pins"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
			ExpectRaise(FString::Printf(TEXT("'%s' has no input 'Freq'. Inputs: "), *Sine.Ref),
				[this, &Sine, &Gain]() { UMetaSoundEditorSubsystem::ConnectNodes(MetaSound.Get(), DefaultPage, Gain.Ref, "Value", Sine.Ref, "Freq"); });
		});

		It(TEXT("ConnectNodes raises on an empty pin when the node has several"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
			ExpectRaise(FString::Printf(TEXT("ConnectNodes: ToPin can't be empty. Name a pin of '%s'. Inputs: "), *Sine.Ref),
				[this, &Sine, &Gain]() { UMetaSoundEditorSubsystem::ConnectNodes(MetaSound.Get(), DefaultPage, Gain.Ref, "Value", Sine.Ref, NAME_None); });
		});

		It(TEXT("ConnectNodes raises on an empty FromPin when the node has one output"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
			ExpectRaise(FString::Printf(TEXT("ConnectNodes: FromPin can't be empty. Name a pin of '%s'. Outputs: 'Value' (Float)"), *Gain.Ref),
				[this, &Sine, &Gain]() { UMetaSoundEditorSubsystem::ConnectNodes(MetaSound.Get(), DefaultPage, Gain.Ref, NAME_None, Sine.Ref, "Frequency"); });
			TestFalse(TEXT("No edge added"), HasEdge(Gain.Ref, Sine.Ref));
		});

		It(TEXT("ConnectNodes raises on an empty ToPin when the node has one input"), [this]()
		{
			const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
			ExpectRaise(TEXT("ConnectNodes: ToPin can't be empty. Name a pin of 'Level'. Inputs: 'Level' (Float)"),
				[this, &Gain]() { UMetaSoundEditorSubsystem::ConnectNodes(MetaSound.Get(), DefaultPage, Gain.Ref, "Value", TEXT("Level"), NAME_None); });
			TestFalse(TEXT("No edge added"), HasEdge(Gain.Ref, TEXT("Level")));
		});

		It(TEXT("DisconnectNodes raises on an empty ToPin when the node has one input"), [this]()
		{
			const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
			Connect(Gain.Ref, "Value", TEXT("Level"), "Level");
			ExpectRaise(TEXT("DisconnectNodes: ToPin can't be empty. Name a pin of 'Level'. Inputs: 'Level' (Float)"),
				[this]() { UMetaSoundEditorSubsystem::DisconnectNodes(MetaSound.Get(), DefaultPage, TEXT("Level"), NAME_None); });
			TestTrue(TEXT("Edge kept"), HasEdge(Gain.Ref, TEXT("Level")));
		});

		It(TEXT("SetNodeInputDefault and RemoveNodeInputDefault raise on an empty PinName when the node has one input"), [this]()
		{
			ExpectRaise(TEXT("SetNodeInputDefault: PinName can't be empty. Name a pin of 'Level'. Inputs: 'Level' (Float)"),
				[this]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, TEXT("Level"), NAME_None, TEXT("0.5")); });
			const FMetaSoundNodeInstancePins Unset = GetNodePins(TEXT("Level"));
			TestTrue(TEXT("No value stored"), Unset.Inputs.Num() == 1 && !Unset.Inputs[0].bHasValue);

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, TEXT("Level"), "Level", TEXT("0.5")); });
			ExpectRaise(TEXT("RemoveNodeInputDefault: PinName can't be empty. Name a pin of 'Level'. Inputs: 'Level' (Float)"),
				[this]() { UMetaSoundEditorSubsystem::RemoveNodeInputDefault(MetaSound.Get(), DefaultPage, TEXT("Level"), NAME_None); });
			const FMetaSoundNodeInstancePins Stored = GetNodePins(TEXT("Level"));
			TestTrue(TEXT("Value kept"), Stored.Inputs.Num() == 1 && Stored.Inputs[0].bHasValue);
		});

		It(TEXT("ConnectNodes raises on mismatched data types"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectRaise(FString::Printf(TEXT("Can't connect '%s' output 'Audio' (Audio) to 'Level' input 'Level' (Float)"), *Sine.Ref),
				[this, &Sine]() { UMetaSoundEditorSubsystem::ConnectNodes(MetaSound.Get(), DefaultPage, Sine.Ref, "Audio", TEXT("Level"), "Level"); });
		});

		It(TEXT("ConnectNodes raises on an edge that would make a loop"), [this]()
		{
			const FMetaSoundNodeInstance First = AddNode();
			const FMetaSoundNodeInstance Second = AddNode();
			Connect(First.Ref, "Audio", Second.Ref, "Modulation");
			ExpectRaise(TEXT("would make a loop"),
				[this, &First, &Second]() { UMetaSoundEditorSubsystem::ConnectNodes(MetaSound.Get(), DefaultPage, Second.Ref, "Audio", First.Ref, "Modulation"); });
			ExpectRaise(FString::Printf(TEXT("'%s' can't feed its own input"), *First.Ref),
				[this, &First]() { UMetaSoundEditorSubsystem::ConnectNodes(MetaSound.Get(), DefaultPage, First.Ref, "Audio", First.Ref, "Modulation"); });
		});

		It(TEXT("DisconnectNodes removes the input's edge"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			Connect(AddGraphInputNode(InputName).Ref, "Value", Sine.Ref, "Frequency");
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::DisconnectNodes(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency"); });
			const FMetaSoundNodeInstancePins Pins = GetNodePins(Sine.Ref);
			const FMetaSoundNodeInstancePin* Frequency = FindPin(Pins.Inputs, "Frequency");
			TestTrue(TEXT("Frequency disconnected"), Frequency && !Frequency->bIsConnected);
		});

		It(TEXT("DisconnectNodes raises when no edge connects the input"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectRaise(FString::Printf(TEXT("No edge connects '%s' input 'Frequency'"), *Sine.Ref),
				[this, &Sine]() { UMetaSoundEditorSubsystem::DisconnectNodes(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency"); });
		});

		It(TEXT("RemoveNodeInputDefault removes the stored value, and raises when none is stored"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency", TEXT("220")); });
			const FMetaSoundNodeInstancePins StoredPins = GetNodePins(Sine.Ref);
			const FMetaSoundNodeInstancePin* Stored = FindPin(StoredPins.Inputs, "Frequency");
			TestTrue(TEXT("Value stored"), Stored && Stored->bHasValue);

			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::RemoveNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency"); });
			const FMetaSoundNodeInstancePins Pins = GetNodePins(Sine.Ref);
			const FMetaSoundNodeInstancePin* Frequency = FindPin(Pins.Inputs, "Frequency");
			TestTrue(TEXT("No stored value"), Frequency && !Frequency->bHasValue && Frequency->Value.IsEmpty());

			ExpectRaise(FString::Printf(TEXT("'%s' stores no value for input 'Frequency'"), *Sine.Ref),
				[this, &Sine]() { UMetaSoundEditorSubsystem::RemoveNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency"); });
		});

		It(TEXT("GetNodePins and RemoveNodeInputDefault treat a value stored on a Trigger pin as no value"), [this]()
		{
			if (!AddVariable("Fire", "Trigger"))
			{
				return;
			}
			FMetaSoundNodeInstance Set;
			ExpectNoRaise([this, &Set]() { Set = UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, "Fire"); });
			FMetaSoundFrontendDocumentBuilder& DocBuilder = AssetBuilder().GetBuilder();
			const FMetasoundFrontendVertex* Input = DocBuilder.FindNodeInput(Set.NodeID, FName("Value"));
			if (!TestNotNull(TEXT("Value input"), Input) || !TestEqual(TEXT("Value is a Trigger pin"), Input->TypeName, FName("Trigger")))
			{
				return;
			}
			FMetasoundFrontendLiteral Stored;
			Stored.Set(true);
			if (!TestTrue(TEXT("Bool stored on the Trigger pin"), DocBuilder.SetNodeInputDefault(Set.NodeID, Input->VertexID, Stored)))
			{
				return;
			}

			const FMetaSoundNodeInstancePins Pins = GetNodePins(Set.Ref);
			const FMetaSoundNodeInstancePin* Value = FindPin(Pins.Inputs, "Value");
			TestTrue(TEXT("No value reported"), Value && !Value->bHasValue && Value->Value.IsEmpty());
			ExpectRaise(FString::Printf(TEXT("'%s' stores no value for input 'Value'"), *Set.Ref),
				[this, &Set]() { UMetaSoundEditorSubsystem::RemoveNodeInputDefault(MetaSound.Get(), DefaultPage, Set.Ref, "Value"); });
		});

		It(TEXT("GetNodePins and RemoveNodeInputDefault treat a stored empty literal as no value"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			FMetaSoundFrontendDocumentBuilder& DocBuilder = AssetBuilder().GetBuilder();
			const FMetasoundFrontendVertex* Input = DocBuilder.FindNodeInput(Sine.NodeID, FName("Frequency"));
			if (!TestNotNull(TEXT("Frequency input"), Input))
			{
				return;
			}
			if (!TestTrue(TEXT("Empty literal stored"), DocBuilder.SetNodeInputDefault(Sine.NodeID, Input->VertexID, FMetasoundFrontendLiteral())))
			{
				return;
			}

			const FMetaSoundNodeInstancePins Pins = GetNodePins(Sine.Ref);
			const FMetaSoundNodeInstancePin* Frequency = FindPin(Pins.Inputs, "Frequency");
			TestTrue(TEXT("No value reported"), Frequency && !Frequency->bHasValue && Frequency->Value.IsEmpty());
			ExpectRaise(FString::Printf(TEXT("'%s' stores no value for input 'Frequency'"), *Sine.Ref),
				[this, &Sine]() { UMetaSoundEditorSubsystem::RemoveNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency"); });
		});

		It(TEXT("SetNodeInputDefault stores an empty string on a String input and raises on others"), [this]()
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			AssetBuilder().AddGraphOutputNode("Label", "String", FMetasoundFrontendLiteral(), Result);
			TestEqual(TEXT("Added the string output"), Result, EMetaSoundBuilderResult::Succeeded);

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, TEXT("Label"), "Label", FString()); });
			const FMetaSoundNodeInstancePins Pins = GetNodePins(TEXT("Label"));
			const FMetaSoundNodeInstancePin* Label = Pins.Inputs.IsEmpty() ? nullptr : &Pins.Inputs[0];
			TestTrue(TEXT("Empty string stored"), Label && Label->bHasValue && Label->Value.IsEmpty());

			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectRaise(FString::Printf(TEXT("Value is empty, which '%s' input 'Frequency', a Float pin, can't store"), *Sine.Ref),
				[this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency", FString()); });
		});

		It(TEXT("SetNodeInputDefault raises on a pin whose type takes no value"), [this]()
		{
			FString AudioNode;
			FName AudioPin;
			for (const FMetaSoundNodeInstance& Node : GetNodes())
			{
				for (const FMetaSoundNodeInstancePin& Pin : GetNodePins(Node.Ref).Inputs)
				{
					if (Pin.DataType == "Audio")
					{
						AudioNode = Node.Ref;
						AudioPin = Pin.Name;
					}
				}
			}
			if (!TestFalse(TEXT("Found an Audio input"), AudioNode.IsEmpty()))
			{
				return;
			}
			ExpectRaise(FString::Printf(TEXT("'%s' input '%s' takes no value. Its type, Audio, has none"), *AudioNode, *AudioPin.ToString()),
				[this, &AudioNode, AudioPin]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, AudioNode, AudioPin, TEXT("1")); });
		});

		It(TEXT("SetNodeInputDefault raises on a Trigger pin"), [this]()
		{
			FString TriggerNode;
			FName TriggerPin;
			for (const FMetaSoundNodeInstance& Node : GetNodes())
			{
				for (const FMetaSoundNodeInstancePin& Pin : GetNodePins(Node.Ref).Inputs)
				{
					if (Pin.DataType == "Trigger")
					{
						TriggerNode = Node.Ref;
						TriggerPin = Pin.Name;
					}
				}
			}
			if (!TestFalse(TEXT("Found a Trigger input"), TriggerNode.IsEmpty()))
			{
				return;
			}
			ExpectRaise(FString::Printf(TEXT("'%s' input '%s' takes no value. Its type, Trigger, has none"), *TriggerNode, *TriggerPin.ToString()),
				[this, &TriggerNode, TriggerPin]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, TriggerNode, TriggerPin, TEXT("true")); });
		});

		It(TEXT("SetNodeInputDefault raises on a class node's array input, and RemoveNodeInputDefault clears a stored array"), [this]()
		{
			const FMetasoundFrontendClassName ArrayNumClass { TEXT("Array"), TEXT("Num"), TEXT("Float:Array") };
			FMetaSoundNodeInstance ArrayNum;
			ExpectNoRaise([this, &ArrayNum, &ArrayNumClass]() { ArrayNum = UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), DefaultPage, ArrayNumClass); });
			const FMetaSoundNodeInstancePins Pins = GetNodePins(ArrayNum.Ref);
			const FMetaSoundNodeInstancePin* ArrayPin = Pins.Inputs.FindByPredicate([](const FMetaSoundNodeInstancePin& Pin) { return Pin.DataType == "Float:Array"; });
			if (!TestNotNull(TEXT("Found the array input"), ArrayPin))
			{
				return;
			}
			const FName ArrayPinName = ArrayPin->Name;

			ExpectRaise(FString::Printf(TEXT("'%s' input '%s' takes an array value"), *ArrayNum.Ref, *ArrayPinName.ToString()),
				[this, &ArrayNum, ArrayPinName]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, ArrayNum.Ref, ArrayPinName, TEXT("[0.5]")); });
			const FMetaSoundNodeInstancePins RefusedPins = GetNodePins(ArrayNum.Ref);
			const FMetaSoundNodeInstancePin* RefusedPin = FindPin(RefusedPins.Inputs, ArrayPinName);
			TestTrue(TEXT("Refused array not stored"), RefusedPin && !RefusedPin->bHasValue);

			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			const FMetaSoundBuilderNodeInputHandle InputHandle = AssetBuilder().FindNodeInputByName(FMetaSoundNodeHandle(ArrayNum.NodeID), ArrayPinName, Result);
			FMetasoundFrontendLiteral ArrayLiteral;
			ArrayLiteral.Set(TArray<float>{ 0.5f });
			AssetBuilder().SetNodeInputDefault(InputHandle, ArrayLiteral, Result);
			TestEqual(TEXT("Stored an array through the builder"), Result, EMetaSoundBuilderResult::Succeeded);

			ExpectNoRaise([this, &ArrayNum, ArrayPinName]() { UMetaSoundEditorSubsystem::RemoveNodeInputDefault(MetaSound.Get(), DefaultPage, ArrayNum.Ref, ArrayPinName); });
			const FMetaSoundNodeInstancePins ClearedPins = GetNodePins(ArrayNum.Ref);
			const FMetaSoundNodeInstancePin* ClearedPin = FindPin(ClearedPins.Inputs, ArrayPinName);
			TestTrue(TEXT("Array value cleared"), ClearedPin && !ClearedPin->bHasValue);
		});

		It(TEXT("SetNodeInputDefault raises on a class node's WaveTable input, whose value is an array"), [this]()
		{
			const FMetasoundFrontendClassName WaveTableOscillatorClass { TEXT("UE"), TEXT("WaveTableOscillator"), FName() };
			FMetaSoundNodeInstance Oscillator;
			ExpectNoRaise([this, &Oscillator, &WaveTableOscillatorClass]() { Oscillator = UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), DefaultPage, WaveTableOscillatorClass); });

			ExpectRaise(FString::Printf(TEXT("'%s' input 'WaveTable' takes an array value"), *Oscillator.Ref),
				[this, &Oscillator]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Oscillator.Ref, "WaveTable", TEXT("[0, 1, 0, -1]")); });
			const FMetaSoundNodeInstancePins Pins = GetNodePins(Oscillator.Ref);
			const FMetaSoundNodeInstancePin* WaveTablePin = FindPin(Pins.Inputs, "WaveTable");
			TestTrue(TEXT("Refused WaveTable not stored"), WaveTablePin && !WaveTablePin->bHasValue);
		});

		It(TEXT("SetNodeInputDefault stores an array on a graph output"), [this]()
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			AssetBuilder().AddGraphOutputNode("Levels", "Float:Array", FMetasoundFrontendLiteral(), Result);
			TestEqual(TEXT("Added the array output"), Result, EMetaSoundBuilderResult::Succeeded);

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, TEXT("Levels"), "Levels", TEXT("[0.5]")); });
			const FMetaSoundNodeInstancePins Pins = GetNodePins(TEXT("Levels"));
			const FMetaSoundNodeInstancePin* Levels = Pins.Inputs.IsEmpty() ? nullptr : &Pins.Inputs[0];
			TestTrue(TEXT("Array stored on the output"), Levels && Levels->bHasValue);
		});

		It(TEXT("SetNodeInputDefault raises on an enum value the enum doesn't define"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const FMetaSoundNodeInstancePins Pins = GetNodePins(Sine.Ref);
			const FMetaSoundNodeInstancePin* EnumPin = Pins.Inputs.FindByPredicate([](const FMetaSoundNodeInstancePin& Pin)
			{
				return Metasound::Frontend::IDataTypeRegistry::Get().GetEnumInterfaceForDataType(Pin.DataType).IsValid();
			});
			if (!TestNotNull(TEXT("Sine has an enum input"), EnumPin))
			{
				return;
			}
			const FName PinName = EnumPin->Name;
			ExpectRaise(FString::Printf(TEXT("9999 isn't a %s value. Values: "), *EnumPin->DataType.ToString()),
				[this, &Sine, PinName]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, PinName, TEXT("9999")); });
			ExpectRaise(FString::Printf(TEXT("'Bogus' isn't a %s value. Values: "), *EnumPin->DataType.ToString()),
				[this, &Sine, PinName]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, PinName, TEXT("Bogus")); });
		});

		It(TEXT("SetNodeInputDefault stores an enum value given by entry name or integer"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const FMetaSoundNodeInstancePins Pins = GetNodePins(Sine.Ref);
			const FMetaSoundNodeInstancePin* EnumPin = Pins.Inputs.FindByPredicate([](const FMetaSoundNodeInstancePin& Pin)
			{
				return Metasound::Frontend::IDataTypeRegistry::Get().GetEnumInterfaceForDataType(Pin.DataType).IsValid();
			});
			if (!TestNotNull(TEXT("Sine has an enum input"), EnumPin))
			{
				return;
			}
			const FName PinName = EnumPin->Name;
			const TArrayView<const Metasound::FEnumEntry> Entries = Metasound::Frontend::IDataTypeRegistry::Get().GetEnumInterfaceForDataType(EnumPin->DataType)->GetAllEntries();
			auto ReadValue = [this, &Sine, PinName]()
			{
				const FMetaSoundNodeInstancePins Read = GetNodePins(Sine.Ref);
				const FMetaSoundNodeInstancePin* Pin = FindPin(Read.Inputs, PinName);
				return Pin ? Pin->Value : FString();
			};
			const FString EntryName = Entries.Last().Name.ToString();
			ExpectNoRaise([this, &Sine, PinName, &EntryName]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, PinName, EntryName); });
			TestEqual(TEXT("Value after the entry name"), ReadValue(), LexToString(Entries.Last().Value));
			const FString FirstValue = LexToString(Entries[0].Value);
			ExpectNoRaise([this, &Sine, PinName, &FirstValue]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, PinName, FirstValue); });
			TestEqual(TEXT("Value after the integer"), ReadValue(), FirstValue);
		});

		It(TEXT("pin functions skip the pins the editor doesn't draw"), [this]()
		{
			TestEqual(TEXT("Graph input node lists no inputs"), GetNodePins(InputName.ToString()).Inputs.Num(), 0);
			ExpectRaise(TEXT("'Gain' has no input 'Gain'. Inputs: (none)"),
				[this]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, TEXT("Gain"), InputName, TEXT("0.5")); });
		});

		It(TEXT("AddNode raises on the MetaSound's own class"), [this]()
		{
			const FMetasoundFrontendClassName OwnClass = TScriptInterface<IMetaSoundDocumentInterface>(MetaSound.Get())->GetConstDocument().RootGraph.Metadata.GetClassName();
			ExpectRaise(FString::Printf(TEXT("A '%s' node would make"), *OwnClass.ToString()),
				[this, &OwnClass]() { UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), DefaultPage, OwnClass); });
		});

		It(TEXT("SetNodeInputDefault raises on a value the pin's type can't read"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectRaise(FString::Printf(TEXT("'loud' can't be the value of '%s' input 'Frequency', a Float pin"), *Sine.Ref),
				[this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency", TEXT("loud")); });
		});

		It(TEXT("AddNode raises on a class that can't be added"), [this]()
		{
			ExpectRaise(TEXT("No node class 'UE.NoSuchNode.Audio' can be added. GetAllNodeClasses lists the classes; pick one with bIsAddable set"),
				[this]() { UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), DefaultPage, FMetasoundFrontendClassName(TEXT("UE"), TEXT("NoSuchNode"), TEXT("Audio"))); });
		});

		It(TEXT("AddNode raises on a template class"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("No node class '%s' can be added. GetAllNodeClasses lists the classes; pick one with bIsAddable set"), *Metasound::Frontend::FAudioAnalyzerNodeTemplate::ClassName.ToString()),
				[this]() { UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), DefaultPage, Metasound::Frontend::FAudioAnalyzerNodeTemplate::ClassName); });
		});

		It(TEXT("AddNode raises on a suffix group's name"), [this]()
		{
			ExpectRaise(TEXT("No node class 'AudioMixer.Audio Mixer' can be added. GetAllNodeClasses lists the classes; pick one with bIsAddable set"),
				[this]() { UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), DefaultPage, FMetasoundFrontendClassName(TEXT("AudioMixer"), TEXT("Audio Mixer"))); });
		});

		It(TEXT("AddNode adds a class a suffix group lists"), [this]()
		{
			const FMetasoundFrontendClassName StereoMixer(TEXT("AudioMixer"), TEXT("Audio Mixer (Stereo, 2)"));
			FMetaSoundNodeInstance Added;
			ExpectNoRaise([this, &Added, &StereoMixer]() { Added = UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), DefaultPage, StereoMixer); });
			TestEqual(TEXT("Class"), Added.ClassName.ToString(), StereoMixer.ToString());
		});

		It(TEXT("AddNode raises when the page has no graph"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), LowPage, SineClass); });
		});

		It(TEXT("edits raise on a preset"), [this]()
		{
			CreateSavedPreset();
			const FString Expected = TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited");
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::AddNode(Preset.Get(), DefaultPage, SineClass); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::RemoveNode(Preset.Get(), DefaultPage, TEXT("Gain")); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::DisconnectNodes(Preset.Get(), DefaultPage, TEXT("Level"), "Level"); });
		});

		It(TEXT("edits raise on a read-only MetaSound, reads don't"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const FName PermissionOwner("MetaSoundEditorSubsystemAssetNodeTest");
			const TSharedRef<FPathPermissionList> WritableFolders = IAssetTools::Get().GetWritableFolderPermissionList();
			WritableFolders->AddDenyListItem(PermissionOwner, TEXT("/Temp/MetaSoundEditorSubsystemAssetTest"));
			ON_SCOPE_EXIT { WritableFolders->UnregisterOwner(PermissionOwner); };

			ExpectRaise(TEXT("is read-only"), [this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency", TEXT("220")); });
			TestNotNull(TEXT("Reads still list the node"), FindListed(GetNodes(), Sine.NodeID));
		});

		It(TEXT("RemoveNode raises on a graph member's own node"), [this]()
		{
			ExpectRaise(TEXT("'Gain' is the node of graph member 'Gain'. Remove the member instead"),
				[this]() { UMetaSoundEditorSubsystem::RemoveNode(MetaSound.Get(), DefaultPage, TEXT("Gain")); });
		});
	});

	Describe(TEXT("Update node classes"), [this]()
	{
		using namespace MetaSoundEditorSubsystemAssetTestPrivate;

		BeforeEach([this]()
		{
			TestTrue(TEXT("Registered the versioned test nodes"), RegisterVersionedNodes());
		});

		AfterEach([this]()
		{
			DestroyCreatedAssets();
			Metasound::Frontend::INodeClassRegistry::Get()->WaitForAsyncGraphRegistration(AssetBaseChecked().GetGraphRegistryKey());
			UnregisterVersionedNodes();
		});

		It(TEXT("UpdateNodeClasses moves an older node to the newest offered version, keeping its edge and pin value"), [this]()
		{
			WithExperimentalClassesHidden([this]()
			{
				const FMetaSoundNodeInstance Old = AddVersionedNode(1);
				TestTrue(TEXT("Version 1 reports a newer version"), Old.bHasNewerVersion);
				TestTrue(TEXT("Version 1 is eligible for upgrade on the canvas"), IsEligibleForUpgrade(Old.NodeID));

				const FMetaSoundNodeInstance Gain = AddGraphInputNode(InputName);
				Connect(Gain.Ref, "Value", Old.Ref, WiredInputName);
				ExpectNoRaise([this, &Old]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Old.Ref, ValueInputName, TEXT("0.25")); });

				const TArray<FString> Updated = UpdateNodeClasses({ Old.Ref });
				if (TestEqual(TEXT("Updated count"), Updated.Num(), 1))
				{
					TestEqual(TEXT("Updated ref"), Updated[0], Old.Ref);
				}

				const FMetaSoundNodeInstance New = ReadNode(Old.NodeID);
				TestEqual(TEXT("Updated to version 2"), New.Version.Major, 2);
				TestFalse(TEXT("Version 2 reports no newer version"), New.bHasNewerVersion);
				TestTrue(TEXT("Edge kept"), GetEdges().ContainsByPredicate([&Gain, &New](const FMetaSoundGraphEdge& Edge)
				{
					return Edge.FromNode == Gain.Ref && Edge.ToNode == New.Ref && Edge.ToPin == WiredInputName;
				}));
				TestEqual(TEXT("Pin value kept"), ReadPinValue(New.Ref, ValueInputName), 0.25f);
				TestFalse(TEXT("No longer eligible for upgrade on the canvas"), IsEligibleForUpgrade(Old.NodeID));
				TestEqual(TEXT("Version 1 dependency removed"), CountVersionedDependencies(1), 0);
				TestEqual(TEXT("Version 2 dependency added"), CountVersionedDependencies(2), 1);
			});
		});

		It(TEXT("UpdateNodeClasses skips a template node, raising nothing and adding no undo step"), [this]()
		{
			const FMetaSoundNodeInstance TemplateNode = AddGraphInputNode(InputName);
			const FMetaSoundFrontendDocumentBuilder& DocBuilder = AssetBuilder().GetConstBuilder();
			const FMetasoundFrontendNode* FrontendNode = DocBuilder.FindNode(TemplateNode.NodeID);
			const FMetasoundFrontendClass* Class = FrontendNode ? DocBuilder.FindDependency(FrontendNode->ClassID) : nullptr;
			if (!TestNotNull(TEXT("Template node class"), Class))
			{
				return;
			}
			TestEqual(TEXT("Template node class type"), static_cast<int32>(Class->Metadata.GetType()), static_cast<int32>(EMetasoundFrontendClassType::Template));
			Metasound::Frontend::FMetaSoundClassInfo HighestOffered;
			HighestOffered.Version = FMetasoundFrontendVersionNumber::GetInvalid();
			Metasound::Frontend::ISearchEngine::Get().FindClassWithHighestOfferedVersion(TemplateNode.ClassName, HighestOffered);
			constexpr bool bSortByVersion = true;
			AddInfo(FString::Printf(TEXT("Template node version %s, highest offered version %s, registered versions %d"),
				*TemplateNode.Version.ToString(),
				*HighestOffered.Version.ToString(),
				Metasound::Frontend::ISearchEngine::Get().FindClassesWithName(TemplateNode.ClassName.ToNodeClassName(), bSortByVersion).Num()));

			const int32 QueueLength = GetUndoQueueLength();
			TestEqual(TEXT("Nothing updated"), UpdateNodeClasses({ TemplateNode.Ref }).Num(), 0);
			TestEqual(TEXT("No undo step"), GetUndoQueueLength(), QueueLength);
			TestEqual(TEXT("Template node version kept"), ReadNode(TemplateNode.NodeID).Version.ToString(), TemplateNode.Version.ToString());
		});

		It(TEXT("UpdateNodeClasses skips a native node at its newest version, raising nothing and adding no undo step"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			TestFalse(TEXT("Sine reports no newer version"), Sine.bHasNewerVersion);
			const int32 QueueLength = GetUndoQueueLength();
			const TArray<FString> Updated = UpdateNodeClasses({ Sine.Ref });
			TestEqual(TEXT("Nothing updated"), Updated.Num(), 0);
			TestEqual(TEXT("No undo step"), GetUndoQueueLength(), QueueLength);
			TestEqual(TEXT("Sine version kept"), ReadNode(Sine.NodeID).Version.ToString(), Sine.Version.ToString());
		});

		It(TEXT("UpdateNodeClasses refreshes a MetaSound asset's node at its current version"), [this]()
		{
			UMetaSoundPatch* Patch = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName()));
			if (!TestNotNull(TEXT("Patch"), Patch))
			{
				return;
			}
			ExpectNoRaise([Patch]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(Patch, { EMetasoundFrontendClassAccessFlags::Referenceable }); });
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			const FMetaSoundNodeHandle Handle = AssetBuilder().AddNode(TScriptInterface<IMetaSoundDocumentInterface>(Patch), Result);
			if (!TestEqual(TEXT("Added the patch node"), Result, EMetaSoundBuilderResult::Succeeded))
			{
				return;
			}

			const FMetaSoundNodeInstance PatchNode = ReadNode(Handle.NodeID);
			TestFalse(TEXT("Patch node reports no newer version"), PatchNode.bHasNewerVersion);
			const TArray<FString> Updated = UpdateNodeClasses({ PatchNode.Ref });
			if (TestEqual(TEXT("Updated count"), Updated.Num(), 1))
			{
				TestEqual(TEXT("Updated ref"), Updated[0], PatchNode.Ref);
			}
			TestEqual(TEXT("Patch node version kept"), ReadNode(Handle.NodeID).Version.ToString(), PatchNode.Version.ToString());
		});

		It(TEXT("UpdateNodeClasses undoes in one step, restoring every node's old version and dependency"), [this]()
		{
			WithExperimentalClassesHidden([this]()
			{
				const FMetaSoundNodeInstance First = AddVersionedNode(1);
				const FMetaSoundNodeInstance Second = AddVersionedNode(1);
				const TArray<FString> Updated = UpdateNodeClasses({ First.Ref, Second.Ref });
				TestEqual(TEXT("Updated count"), Updated.Num(), 2);
				TestEqual(TEXT("First updated"), ReadNode(First.NodeID).Version.Major, 2);
				TestEqual(TEXT("Second updated"), ReadNode(Second.NodeID).Version.Major, 2);

				Undo();
				TestEqual(TEXT("First restored"), ReadNode(First.NodeID).Version.Major, 1);
				TestEqual(TEXT("Second restored"), ReadNode(Second.NodeID).Version.Major, 1);
				TestTrue(TEXT("First reports a newer version again"), ReadNode(First.NodeID).bHasNewerVersion);
				TestEqual(TEXT("Version 1 dependency restored"), CountVersionedDependencies(1), 1);
				TestEqual(TEXT("Version 2 dependency gone"), CountVersionedDependencies(2), 0);
			});
		});

		It(TEXT("UpdateNodeClasses raises on an unknown page, an unknown node or a locked MetaSound"), [this]()
		{
			WithExperimentalClassesHidden([this]()
			{
				const FMetaSoundNodeInstance Old = AddVersionedNode(1);
				ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
					[this, &Old]() { UMetaSoundEditorSubsystem::UpdateNodeClasses(MetaSound.Get(), LowPage, { Old.Ref }); });
				const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
				const FString FirstRef = Nodes.IsEmpty() ? FString() : Nodes[0].Ref;
				ExpectRaise(FString::Printf(TEXT("UpdateNodeClasses: No node 'Missing' on this page. Nodes: %s, "), *FirstRef),
					[this, &Old]() { UMetaSoundEditorSubsystem::UpdateNodeClasses(MetaSound.Get(), DefaultPage, { Old.Ref, TEXT("Missing") }); });
				TestEqual(TEXT("An unknown node updates nothing"), ReadNode(Old.NodeID).Version.Major, 1);
				WithPublicLock([this, &Old]()
				{
					ExpectRaise(LockedError(TEXT("graph")), [this, &Old]() { UMetaSoundEditorSubsystem::UpdateNodeClasses(MetaSound.Get(), DefaultPage, { Old.Ref }); });
				});
				TestEqual(TEXT("A locked MetaSound updates nothing"), ReadNode(Old.NodeID).Version.Major, 1);
			});
		});

		It(TEXT("bHasNewerVersion and UpdateNodeClasses skip a node whose only newer version is experimental while experimental classes are hidden"), [this]()
		{
			const FMetaSoundNodeInstance Current = AddVersionedNode(2);
			WithExperimentalClassesHidden([this, &Current]()
			{
				TestFalse(TEXT("Hidden: no newer version"), ReadNode(Current.NodeID).bHasNewerVersion);
				TestEqual(TEXT("Hidden: nothing updated"), UpdateNodeClasses({ Current.Ref }).Num(), 0);
				TestEqual(TEXT("Hidden: version kept"), ReadNode(Current.NodeID).Version.Major, 2);
			});

			IConsoleVariable* ShowCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.MetaSound.Editor.ShowExperimentalNodes"));
			if (!TestNotNull(TEXT("Experimental console variable"), ShowCVar))
			{
				return;
			}
			const bool bWasShown = ShowCVar->GetBool();
			ShowCVar->SetWithCurrentPriority(true);
			ON_SCOPE_EXIT
			{
				ShowCVar->SetWithCurrentPriority(bWasShown);
			};
			TestTrue(TEXT("Shown: the experimental version 3 is newer"), ReadNode(Current.NodeID).bHasNewerVersion);
		});
	});

	Describe(TEXT("Graph input template nodes"), [this]()
	{
		It(TEXT("AddGraphInputNode adds an input template node fed by the input, with a location"), [this]()
		{
			const FMetaSoundNodeInstance Placed = AddGraphInputNode(InputName);
			TestTrue(TEXT("Class name"), Placed.ClassName == Metasound::Frontend::FInputNodeTemplate::ClassName);
			TestTrue(TEXT("Has a location"), Placed.bHasLocation);
			TestNotNull(TEXT("Listed"), FindListed(GetNodes(), Placed.NodeID));
			const TArray<FMetaSoundGraphEdge> Edges = GetEdges();
			TestTrue(TEXT("Fed by the input's own node"), Edges.ContainsByPredicate([this, &Placed](const FMetaSoundGraphEdge& Edge)
			{
				return Edge.FromNode == InputName.ToString() && Edge.ToNode == Placed.Ref;
			}));
		});

		It(TEXT("AddGraphInputNode returns a node that names its input as its member and keeps a generated ref"), [this]()
		{
			const FMetaSoundNodeInstance Placed = AddGraphInputNode(InputName);
			TestEqual(TEXT("Returned member name"), Placed.MemberName, InputName);
			TestTrue(TEXT("Ref is generated from the class name"), Placed.Ref.StartsWith(TEXT("Input_")));
			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			if (const FMetaSoundNodeInstance* Listed = FindListed(Nodes, Placed.NodeID); TestNotNull(TEXT("Listed"), Listed))
			{
				TestEqual(TEXT("Listed member name"), Listed->MemberName, InputName);
			}
		});

		It(TEXT("AddGraphInputNode adds another node each call, at another position"), [this]()
		{
			const FMetaSoundNodeInstance First = AddGraphInputNode(InputName);
			const FMetaSoundNodeInstance Second = AddGraphInputNode(InputName);
			TestTrue(TEXT("Different nodes"), First.NodeID != Second.NodeID);
			TestTrue(TEXT("Different positions"), First.Location != Second.Location);
		});

		It(TEXT("AddGraphInputNode places a constructor input"), [this]()
		{
			const FMetaSoundNodeInstance Placed = AddGraphInputNode("Seed");
			TestTrue(TEXT("Has a location"), Placed.bHasLocation);
		});

		It(TEXT("AddGraphInputNode marks the node modified, so an open editor redraws"), [this]()
		{
			FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
			if (!TestNotNull(TEXT("Asset base"), AssetBase))
			{
				return;
			}
			AssetBase->GetModifyContext().Reset();
			const FMetaSoundNodeInstance Placed = AddGraphInputNode(InputName);
			TestTrue(TEXT("Placed node modified"), AssetBase->GetConstModifyContext().GetNodeIDsModified().Contains(Placed.NodeID));
		});

		It(TEXT("AddGraphInputNode undoes in one step"), [this]()
		{
			const FMetaSoundNodeInstance Placed = AddGraphInputNode(InputName);
			if (TestNotNull(TEXT("Editor"), GEditor))
			{
				GEditor->UndoTransaction();
			}
			TestNull(TEXT("Listed after undo"), FindListed(GetNodes(), Placed.NodeID));
		});

		It(TEXT("AddGraphInputNode edits only the named page"), [this]()
		{
			UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage);
			FMetaSoundNodeInstance Placed;
			ExpectNoRaise([this, &Placed]() { Placed = UMetaSoundEditorSubsystem::AddGraphInputNode(MetaSound.Get(), LowPage, InputName); });
			TestNotNull(TEXT("Listed on the low page"), FindListed(GetNodes(LowPage), Placed.NodeID));
			TestNull(TEXT("Listed on the default page"), FindListed(GetNodes(), Placed.NodeID));
		});

		It(TEXT("AddGraphInputNode places on a page when the build page lacks the input's node"), [this]()
		{
			UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage);
			FMetaSoundFrontendDocumentBuilder& DocBuilder = AssetBuilder().GetBuilder();
			const FMetasoundFrontendNode* DefaultInputNode = DocBuilder.FindGraphInputNode(InputName, &Metasound::Frontend::DefaultPageID);
			if (!TestNotNull(TEXT("Input node on the build page"), DefaultInputNode))
			{
				return;
			}
			DocBuilder.RemoveNode(DefaultInputNode->GetID(), &Metasound::Frontend::DefaultPageID);

			FMetaSoundNodeInstance Placed;
			ExpectNoRaise([this, &Placed]() { Placed = UMetaSoundEditorSubsystem::AddGraphInputNode(MetaSound.Get(), LowPage, InputName); });
			TestNotNull(TEXT("Listed on the low page"), FindListed(GetNodes(LowPage), Placed.NodeID));
		});

		It(TEXT("AddGraphInputNode raises on an unknown input"), [this]()
		{
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::AddGraphInputNode(MetaSound.Get(), DefaultPage, "Missing"); });
		});

		It(TEXT("AddGraphInputNode raises when the page has no graph"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::AddGraphInputNode(MetaSound.Get(), LowPage, InputName); });
		});

		It(TEXT("ConnectNodes raises on a graph input's own node, naming AddGraphInputNode"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectRaise(TEXT("ConnectNodes: 'Gain' is the node of graph input 'Gain', which the editor doesn't draw. Call AddGraphInputNode"),
				[this, &Sine]() { UMetaSoundEditorSubsystem::ConnectNodes(MetaSound.Get(), DefaultPage, InputName.ToString(), InputName, Sine.Ref, "Frequency"); });
			const FMetaSoundNodeInstancePins Pins = GetNodePins(Sine.Ref);
			const FMetaSoundNodeInstancePin* Frequency = FindPin(Pins.Inputs, "Frequency");
			TestTrue(TEXT("Frequency left unconnected"), Frequency && !Frequency->bIsConnected);
		});

		It(TEXT("AddGraphInputNode raises on a preset"), [this]()
		{
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"), [this]() { UMetaSoundEditorSubsystem::AddGraphInputNode(Preset.Get(), DefaultPage, InputName); });
		});

		It(TEXT("AddGraphInputNode raises on a read-only MetaSound"), [this]()
		{
			const FName PermissionOwner("MetaSoundEditorSubsystemAssetInputTemplateTest");
			const TSharedRef<FPathPermissionList> WritableFolders = IAssetTools::Get().GetWritableFolderPermissionList();
			WritableFolders->AddDenyListItem(PermissionOwner, TEXT("/Temp/MetaSoundEditorSubsystemAssetTest"));
			ON_SCOPE_EXIT { WritableFolders->UnregisterOwner(PermissionOwner); };

			ExpectRaise(TEXT("is read-only"), [this]() { UMetaSoundEditorSubsystem::AddGraphInputNode(MetaSound.Get(), DefaultPage, InputName); });
		});
	});

	Describe(TEXT("Variable nodes"), [this]()
	{
		const FName VariableName = "Count";

		It(TEXT("AddVariableGetNode adds a Get node named after its variable"), [this, VariableName]()
		{
			FMetaSoundNodeInstance Added;
			ExpectNoRaise([this, &Added, VariableName]() { Added = UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, VariableName); });
			TestTrue(TEXT("Ref prefix"), Added.Ref.StartsWith(TEXT("Variable.Get.Count_")));
			TestEqual(TEXT("Member name"), Added.MemberName, VariableName);
			TestTrue(TEXT("Has a location"), Added.bHasLocation);
		});

		It(TEXT("a Get node's variable stack pins can't be named or disconnected"), [this, VariableName]()
		{
			FMetaSoundNodeInstance Get;
			ExpectNoRaise([this, &Get, VariableName]() { Get = UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, VariableName); });
			const FMetaSoundNodeInstancePins Pins = GetNodePins(Get.Ref);
			TestEqual(TEXT("No inputs listed"), Pins.Inputs.Num(), 0);
			TestEqual(TEXT("Only the value output listed"), Pins.Outputs.Num(), 1);
			ExpectRaise(FString::Printf(TEXT("'%s' has no input 'Variable'. Inputs: (none)"), *Get.Ref),
				[this, &Get]() { UMetaSoundEditorSubsystem::DisconnectNodes(MetaSound.Get(), DefaultPage, Get.Ref, "Variable"); });
		});

		It(TEXT("AddVariableGetDelayedNode adds a Get Delayed node named after its variable"), [this, VariableName]()
		{
			FMetaSoundNodeInstance Added;
			ExpectNoRaise([this, &Added, VariableName]() { Added = UMetaSoundEditorSubsystem::AddVariableGetDelayedNode(MetaSound.Get(), DefaultPage, VariableName); });
			TestTrue(TEXT("Ref prefix"), Added.Ref.StartsWith(TEXT("Variable.GetDelayed.Count_")));
			TestEqual(TEXT("Member name"), Added.MemberName, VariableName);
		});

		It(TEXT("AddVariableSetNode raises on a second Set node"), [this, VariableName]()
		{
			ExpectNoRaise([this, VariableName]() { UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, VariableName); });
			ExpectRaise(TEXT("Variable 'Count' has a Set node already, and can have only one"),
				[this, VariableName]() { UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, VariableName); });
		});

		It(TEXT("AddVariableGetNode raises on an unknown variable, listing the page's variables"), [this]()
		{
			ExpectRaise(TEXT("Page 'Default' has no variable 'Nope'. Variables: Count"),
				[this]() { UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, "Nope"); });
		});

		It(TEXT("RemoveNode removes a Get node and raises on the variable's own node"), [this, VariableName]()
		{
			FMetaSoundNodeInstance Get;
			ExpectNoRaise([this, &Get, VariableName]() { Get = UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, VariableName); });
			ExpectNoRaise([this, &Get]() { UMetaSoundEditorSubsystem::RemoveNode(MetaSound.Get(), DefaultPage, Get.Ref); });
			TestNull(TEXT("Get node listed"), FindListed(GetNodes(), Get.NodeID));

			const TArray<FMetaSoundNodeInstance> Nodes = GetNodes();
			const FMetaSoundNodeInstance* Own = Nodes.FindByPredicate([](const FMetaSoundNodeInstance& Node) { return Node.Ref.StartsWith(TEXT("Variable.Count_")); });
			if (TestNotNull(TEXT("Variable's own node"), Own))
			{
				const FString OwnRef = Own->Ref;
				ExpectRaise(FString::Printf(TEXT("'%s' holds the value of variable 'Count'. Remove the variable instead"), *OwnRef),
					[this, &OwnRef]() { UMetaSoundEditorSubsystem::RemoveNode(MetaSound.Get(), DefaultPage, OwnRef); });
			}
		});
	});

	Describe(TEXT("Adds that sync other nodes"), [this]()
	{
		const FName VariableName = "Count";

		AfterEach([this]()
		{
			DestroyCreatedAssets();
			Metasound::Frontend::INodeClassRegistry::Get()->WaitForAsyncGraphRegistration(AssetBaseChecked().GetGraphRegistryKey());
		});

		It(TEXT("AddNode returns the node it added when the add syncs nodes of a patch whose input was renamed"), [this]()
		{
			const TOptional<FMetasoundFrontendClassName> PatchClass = AddPatchNodesThenRenamePatchInput();
			if (!PatchClass.IsSet())
			{
				return;
			}
			const FMetaSoundNodeInstance Added = TestAddReturnsNewNode([this, &PatchClass]() { return UMetaSoundEditorSubsystem::AddNode(MetaSound.Get(), DefaultPage, *PatchClass); });
			TestTrue(TEXT("Returned node's class"), Added.ClassName == *PatchClass);
			TestPatchNodesSynced(*PatchClass, 3);
		});

		It(TEXT("AddVariableGetNode returns the node it added when the add syncs other nodes"), [this, VariableName]()
		{
			const TOptional<FMetasoundFrontendClassName> PatchClass = AddPatchNodesThenRenamePatchInput();
			if (!PatchClass.IsSet())
			{
				return;
			}
			const FMetaSoundNodeInstance Added = TestAddReturnsNewNode([this, VariableName]() { return UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, VariableName); });
			TestTrue(TEXT("Returned a Get node"), Added.Ref.StartsWith(TEXT("Variable.Get.Count_")));
			TestPatchNodesSynced(*PatchClass, 2);
		});

		It(TEXT("AddVariableGetDelayedNode returns the node it added when the add syncs other nodes"), [this, VariableName]()
		{
			const TOptional<FMetasoundFrontendClassName> PatchClass = AddPatchNodesThenRenamePatchInput();
			if (!PatchClass.IsSet())
			{
				return;
			}
			const FMetaSoundNodeInstance Added = TestAddReturnsNewNode([this, VariableName]() { return UMetaSoundEditorSubsystem::AddVariableGetDelayedNode(MetaSound.Get(), DefaultPage, VariableName); });
			TestTrue(TEXT("Returned a Get Delayed node"), Added.Ref.StartsWith(TEXT("Variable.GetDelayed.Count_")));
			TestPatchNodesSynced(*PatchClass, 2);
		});

		It(TEXT("AddVariableSetNode returns the node it added when the add syncs other nodes"), [this, VariableName]()
		{
			const TOptional<FMetasoundFrontendClassName> PatchClass = AddPatchNodesThenRenamePatchInput();
			if (!PatchClass.IsSet())
			{
				return;
			}
			const FMetaSoundNodeInstance Added = TestAddReturnsNewNode([this, VariableName]() { return UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, VariableName); });
			TestTrue(TEXT("Returned a Set node"), Added.Ref.StartsWith(TEXT("Variable.Set.Count_")));
			TestPatchNodesSynced(*PatchClass, 2);
		});
	});

	Describe(TEXT("Member display metadata"), [this]()
	{
		It(TEXT("input setters read back through GetGraphInputs"), [this]()
		{
			ExpectNoRaise([this]()
			{
				UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), InputName, INVTEXT("My Gain"));
				UMetaSoundEditorSubsystem::SetGraphInputDescription(MetaSound.Get(), InputName, INVTEXT("Output level"));
				UMetaSoundEditorSubsystem::SetGraphInputSortOrder(MetaSound.Get(), InputName, 5);
				UMetaSoundEditorSubsystem::SetGraphInputAdvancedDisplay(MetaSound.Get(), InputName, true);
			});
			const FMetaSoundGraphMember Gain = ReadInput(InputName);
			TestEqual(TEXT("Display name"), Gain.DisplayName.ToString(), FString(TEXT("My Gain")));
			TestEqual(TEXT("Description"), Gain.Description.ToString(), FString(TEXT("Output level")));
			TestEqual(TEXT("Sort order"), Gain.SortOrder, 5);
			TestTrue(TEXT("Advanced display"), Gain.bIsAdvancedDisplay);
		});

		It(TEXT("output setters read back through GetGraphOutputs"), [this]()
		{
			ExpectNoRaise([this]()
			{
				UMetaSoundEditorSubsystem::SetGraphOutputDisplayName(MetaSound.Get(), "Level", INVTEXT("Out Level"));
				UMetaSoundEditorSubsystem::SetGraphOutputDescription(MetaSound.Get(), "Level", INVTEXT("Peak level"));
				UMetaSoundEditorSubsystem::SetGraphOutputSortOrder(MetaSound.Get(), "Level", 7);
				UMetaSoundEditorSubsystem::SetGraphOutputAdvancedDisplay(MetaSound.Get(), "Level", true);
			});
			const FMetaSoundGraphMember Level = ReadOutput("Level");
			TestEqual(TEXT("Display name"), Level.DisplayName.ToString(), FString(TEXT("Out Level")));
			TestEqual(TEXT("Description"), Level.Description.ToString(), FString(TEXT("Peak level")));
			TestEqual(TEXT("Sort order"), Level.SortOrder, 7);
			TestTrue(TEXT("Advanced display"), Level.bIsAdvancedDisplay);
		});

		It(TEXT("setters mark the member modified, so an open editor resyncs it"), [this]()
		{
			const FMetasoundFrontendClassInput* Input = AssetBuilder().GetConstBuilder().FindGraphInput(InputName);
			if (!TestNotNull(TEXT("Gain input"), Input))
			{
				return;
			}
			const FGuid MemberNodeID = Input->NodeID;
			ResetModifyContext();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), InputName, INVTEXT("My Gain")); });
			TestTrue(TEXT("Display name marks the member"), IsMemberModified(MemberNodeID));
			ResetModifyContext();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputAdvancedDisplay(MetaSound.Get(), InputName, true); });
			TestTrue(TEXT("Advanced display marks the member"), IsMemberModified(MemberNodeID));
		});

		It(TEXT("SetGraphInputSortOrder updates the interface's sort order style"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputSortOrder(MetaSound.Get(), InputName, 9); });
			const FMetasoundFrontendClassInterface& Interface = AssetBuilder().GetConstBuilder().GetConstDocumentChecked().RootGraph.GetDefaultInterface();
			const int32 InputIndex = Interface.Inputs.IndexOfByPredicate([this](const FMetasoundFrontendClassInput& Input) { return Input.Name == InputName; });
			const TArray<int32>& SortOrder = Interface.GetInputStyle().DefaultSortOrder;
			if (TestTrue(TEXT("Style lists the input"), SortOrder.IsValidIndex(InputIndex)))
			{
				TestEqual(TEXT("Style sort order"), SortOrder[InputIndex], 9);
			}
		});

		It(TEXT("each setter undoes in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), InputName, INVTEXT("My Gain")); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputSortOrder(MetaSound.Get(), InputName, 5); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputAdvancedDisplay(MetaSound.Get(), "Level", true); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputDescription(MetaSound.Get(), "Level", INVTEXT("Peak level")); });
			Undo();
			TestTrue(TEXT("Description undone"), ReadOutput("Level").Description.IsEmpty());
			TestTrue(TEXT("Advanced display kept"), ReadOutput("Level").bIsAdvancedDisplay);
			Undo();
			TestFalse(TEXT("Advanced display undone"), ReadOutput("Level").bIsAdvancedDisplay);
			Undo();
			TestEqual(TEXT("Sort order undone"), ReadInput(InputName).SortOrder, 0);
			TestEqual(TEXT("Display name kept"), ReadInput(InputName).DisplayName.ToString(), FString(TEXT("My Gain")));
			Undo();
			TestTrue(TEXT("Display name undone"), ReadInput(InputName).DisplayName.IsEmpty());
		});

		It(TEXT("texts are stored localizable under the package namespace, with a new key for each new text"), [this]()
		{
			const FString PackageNamespace = TextNamespaceUtil::BuildFullNamespace(FString(), TextNamespaceUtil::EnsurePackageNamespace(MetaSound.Get()), true);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), InputName, FText::FromString(TEXT("My Gain"))); });
			const FText First = ReadInput(InputName).DisplayName;
			TestEqual(TEXT("Namespace"), FTextInspector::GetNamespace(First).Get(FString()), PackageNamespace);
			TestTrue(TEXT("Gathered for localization"), First.ShouldGatherForLocalization());

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), InputName, FText::FromString(TEXT("Your Gain"))); });
			const FText Second = ReadInput(InputName).DisplayName;
			TestEqual(TEXT("Text"), Second.ToString(), FString(TEXT("Your Gain")));
			TestNotEqual(TEXT("New key"), FTextInspector::GetKey(Second).Get(FString()), FTextInspector::GetKey(First).Get(FString()));
		});

		It(TEXT("keywords read back and set again keep their keys, in any order"), [this]()
		{
			const FString PackageNamespace = TextNamespaceUtil::BuildFullNamespace(FString(), TextNamespaceUtil::EnsurePackageNamespace(MetaSound.Get()), true);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundKeywords(MetaSound.Get(), { FText::FromString(TEXT("laser")), FText::FromString(TEXT("impact")) }); });
			const TArray<FText> Stored = UMetaSoundEditorSubsystem::GetMetaSoundMetadata(MetaSound.Get()).Keywords;
			if (!TestEqual(TEXT("Keyword count"), Stored.Num(), 2))
			{
				return;
			}
			TestEqual(TEXT("Keyword namespace"), FTextInspector::GetNamespace(Stored[0]).Get(FString()), PackageNamespace);

			ExpectNoRaise([this, &Stored]() { UMetaSoundEditorSubsystem::SetMetaSoundKeywords(MetaSound.Get(), { Stored[1], Stored[0], FText::FromString(TEXT("beam")) }); });
			const TArray<FText> Reordered = UMetaSoundEditorSubsystem::GetMetaSoundMetadata(MetaSound.Get()).Keywords;
			if (TestEqual(TEXT("Keyword count after reorder"), Reordered.Num(), 3))
			{
				TestEqual(TEXT("First keyword"), Reordered[0].ToString(), FString(TEXT("impact")));
				TestEqual(TEXT("Impact keeps its key"), FTextInspector::GetKey(Reordered[0]).Get(FString()), FTextInspector::GetKey(Stored[1]).Get(FString()));
				TestEqual(TEXT("Laser keeps its key"), FTextInspector::GetKey(Reordered[1]).Get(FString()), FTextInspector::GetKey(Stored[0]).Get(FString()));
				TestEqual(TEXT("New keyword namespace"), FTextInspector::GetNamespace(Reordered[2]).Get(FString()), PackageNamespace);
			}
		});

		It(TEXT("setting the current value leaves no undo entry"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), InputName, INVTEXT("My Gain")); });
			const int32 QueueLength = GetUndoQueueLength();
			ExpectNoRaise([this]()
			{
				UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), InputName, INVTEXT("My Gain"));
				UMetaSoundEditorSubsystem::SetGraphInputDescription(MetaSound.Get(), InputName, FText::GetEmpty());
				UMetaSoundEditorSubsystem::SetGraphInputSortOrder(MetaSound.Get(), InputName, 0);
				UMetaSoundEditorSubsystem::SetGraphInputAdvancedDisplay(MetaSound.Get(), InputName, false);
			});
			TestEqual(TEXT("Undo queue length"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("raise on an unknown member"), [this]()
		{
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), "Missing", INVTEXT("X")); });
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputDescription(MetaSound.Get(), "Missing", INVTEXT("X")); });
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputSortOrder(MetaSound.Get(), "Missing", 1); });
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputAdvancedDisplay(MetaSound.Get(), "Missing", true); });
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputDisplayName(MetaSound.Get(), "Missing", INVTEXT("X")); });
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputDescription(MetaSound.Get(), "Missing", INVTEXT("X")); });
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputSortOrder(MetaSound.Get(), "Missing", 1); });
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputAdvancedDisplay(MetaSound.Get(), "Missing", true); });
		});

		It(TEXT("raise on an interface member, except sort order"), [this]()
		{
			const FName OnPlay = "UE.Source.OnPlay";
			ExpectRaise(TEXT("'UE.Source.OnPlay' belongs to interface 'UE.Source', which sets its display name"),
				[this, OnPlay]() { UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), OnPlay, INVTEXT("Play")); });
			ExpectRaise(TEXT("'UE.Source.OnPlay' belongs to interface 'UE.Source', which sets its description"),
				[this, OnPlay]() { UMetaSoundEditorSubsystem::SetGraphInputDescription(MetaSound.Get(), OnPlay, INVTEXT("Play")); });
			ExpectRaise(TEXT("'UE.Source.OnPlay' belongs to interface 'UE.Source', which sets its advanced display"),
				[this, OnPlay]() { UMetaSoundEditorSubsystem::SetGraphInputAdvancedDisplay(MetaSound.Get(), OnPlay, true); });
			ExpectNoRaise([this, OnPlay]() { UMetaSoundEditorSubsystem::SetGraphInputSortOrder(MetaSound.Get(), OnPlay, 3); });
			TestEqual(TEXT("Interface input sort order"), ReadInput(OnPlay).SortOrder, 3);
			TestFalse(TEXT("Interface input not advanced"), ReadInput(OnPlay).bIsAdvancedDisplay);

			const FName InterfaceOutput = FindInterfaceOutput();
			if (TestFalse(TEXT("An interface output"), InterfaceOutput.IsNone()))
			{
				ExpectRaise(TEXT("which sets its display name"),
					[this, InterfaceOutput]() { UMetaSoundEditorSubsystem::SetGraphOutputDisplayName(MetaSound.Get(), InterfaceOutput, INVTEXT("Out")); });
				ExpectRaise(TEXT("which sets its description"),
					[this, InterfaceOutput]() { UMetaSoundEditorSubsystem::SetGraphOutputDescription(MetaSound.Get(), InterfaceOutput, INVTEXT("Out")); });
				ExpectRaise(TEXT("which sets its advanced display"),
					[this, InterfaceOutput]() { UMetaSoundEditorSubsystem::SetGraphOutputAdvancedDisplay(MetaSound.Get(), InterfaceOutput, true); });
				ExpectNoRaise([this, InterfaceOutput]() { UMetaSoundEditorSubsystem::SetGraphOutputSortOrder(MetaSound.Get(), InterfaceOutput, 4); });
				TestEqual(TEXT("Interface output sort order"), ReadOutput(InterfaceOutput).SortOrder, 4);
			}
		});

		It(TEXT("raise on a preset"), [this]()
		{
			CreateSavedPreset();
			const FString Expected = TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited");
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputDisplayName(Preset.Get(), InputName, INVTEXT("X")); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputDescription(Preset.Get(), InputName, INVTEXT("X")); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputSortOrder(Preset.Get(), InputName, 1); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputAdvancedDisplay(Preset.Get(), InputName, true); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphOutputDisplayName(Preset.Get(), "Level", INVTEXT("X")); });
		});

		It(TEXT("raise on a MetaSound locked as externally referenceable"), [this]()
		{
			WithPublicLock([this]()
			{
				const FString Expected = LockedError(TEXT("graph"));
				ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputDisplayName(MetaSound.Get(), InputName, INVTEXT("X")); });
				ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphOutputSortOrder(MetaSound.Get(), "Level", 1); });
			});
			TestTrue(TEXT("Display name unchanged"), ReadInput(InputName).DisplayName.IsEmpty());
		});

		It(TEXT("variable setters read back through GetGraphVariables and undo in one step"), [this]()
		{
			ExpectNoRaise([this]()
			{
				UMetaSoundEditorSubsystem::SetGraphVariableDisplayName(MetaSound.Get(), DefaultPage, "Count", INVTEXT("Counter"));
				UMetaSoundEditorSubsystem::SetGraphVariableDescription(MetaSound.Get(), DefaultPage, "Count", INVTEXT("Hits so far"));
			});
			TestEqual(TEXT("Display name"), ReadVariable("Count").DisplayName.ToString(), FString(TEXT("Counter")));
			TestEqual(TEXT("Description"), ReadVariable("Count").Description.ToString(), FString(TEXT("Hits so far")));
			Undo();
			TestTrue(TEXT("Description undone"), ReadVariable("Count").Description.IsEmpty());
			TestEqual(TEXT("Display name kept"), ReadVariable("Count").DisplayName.ToString(), FString(TEXT("Counter")));
		});

		It(TEXT("variable setters raise on an unknown variable, a page with no graph, or a preset"), [this]()
		{
			ExpectRaise(TEXT("SetGraphVariableDisplayName: Page 'Default' has no variable 'Missing'. Variables: Count"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDisplayName(MetaSound.Get(), DefaultPage, "Missing", INVTEXT("X")); });
			ExpectRaise(TEXT("SetGraphVariableDescription: Page 'Default' has no variable 'Missing'"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDescription(MetaSound.Get(), DefaultPage, "Missing", INVTEXT("X")); });
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::SetGraphVariableDisplayName(MetaSound.Get(), LowPage, "Count", INVTEXT("X")); });
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset"), [this]() { UMetaSoundEditorSubsystem::SetGraphVariableDescription(Preset.Get(), DefaultPage, "Count", INVTEXT("X")); });
		});
	});

	Describe(TEXT("Member float and bool settings"), [this]()
	{
		It(TEXT("GetGraphInputWidgetNames and GetWidgetUnitNames list the names each type takes"), [this]()
		{
			const auto JoinNames = [](const TArray<FName>& Names) { return FString::JoinBy(Names, TEXT(", "), [](FName Name) { return Name.ToString(); }); };
			TestEqual(TEXT("Float"), JoinNames(UMetaSoundEditorSubsystem::GetGraphInputWidgetNames("Float")), FString(TEXT("None, Slider, Knob")));
			TestEqual(TEXT("Time"), JoinNames(UMetaSoundEditorSubsystem::GetGraphInputWidgetNames("Time")), FString(TEXT("None, Slider, Knob")));
			TestEqual(TEXT("Bool"), JoinNames(UMetaSoundEditorSubsystem::GetGraphInputWidgetNames("Bool")), FString(TEXT("None, Button")));
			TestTrue(TEXT("Trigger"), UMetaSoundEditorSubsystem::GetGraphInputWidgetNames("Trigger").IsEmpty());
			TestTrue(TEXT("Int32"), UMetaSoundEditorSubsystem::GetGraphInputWidgetNames("Int32").IsEmpty());
			TestTrue(TEXT("Float array"), UMetaSoundEditorSubsystem::GetGraphInputWidgetNames("Float:Array").IsEmpty());
			TestEqual(TEXT("Units"), JoinNames(UMetaSoundEditorSubsystem::GetWidgetUnitNames()), FString(TEXT("Linear, Frequency, Volume")));
			ExpectRaise(TEXT("GetGraphInputWidgetNames: 'Nope' is not a data type a graph member can use"),
				[]() { UMetaSoundEditorSubsystem::GetGraphInputWidgetNames("Nope"); });
		});

		It(TEXT("every listed name is one the setters take"), [this]()
		{
			if (!AddInput("Toggle", "Bool"))
			{
				return;
			}
			for (const FName Widget : UMetaSoundEditorSubsystem::GetGraphInputWidgetNames("Float"))
			{
				for (const FName Unit : UMetaSoundEditorSubsystem::GetWidgetUnitNames())
				{
					FMetaSoundFloatSettings Settings;
					const bool bRangeFromDecibels = Widget != FName("None") && Unit == FName("Volume");
					Settings.Range = bRangeFromDecibels ? FVector2D(0.0f, 1.0f) : FVector2D(1.0f, 20000.0f);
					Settings.Widget = Widget;
					Settings.WidgetUnit = Unit;
					ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
					TestFloatSettingsEqual(*FString::Printf(TEXT("%s %s"), *Widget.ToString(), *Unit.ToString()),
						UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), Settings);
				}
			}
			for (const FName Widget : UMetaSoundEditorSubsystem::GetGraphInputWidgetNames("Bool"))
			{
				ExpectNoRaise([this, Widget]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), "Toggle", Widget); });
				TestEqual(*Widget.ToString(), UMetaSoundEditorSubsystem::GetGraphInputBoolWidget(MetaSound.Get(), "Toggle"), Widget);
			}
		});

		It(TEXT("GetGraphInputFloatSettings reads what the editor stores when it first opens the input"), [this]()
		{
			const FName ExpectedWidget = ExpectedDefaultFloatWidget();
			FMetaSoundFloatSettings Before;
			ExpectNoRaise([this, &Before]() { Before = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName); });
			TestNull(TEXT("No settings stored yet"), FindStoredFloatLiteral(InputName));
			TestEqual(TEXT("Widget from the editor settings"), Before.Widget, ExpectedWidget);

			SyncEditorGraph();
			TestNotNull(TEXT("Editor stored settings"), FindStoredFloatLiteral(InputName));
			TestFloatSettingsEqual(TEXT("Editor stored the same"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), Before);
		});

		It(TEXT("SetGraphInputFloatSettings stores every field and reads it back, both ways"), [this]()
		{
			FMetaSoundFloatSettings Settings;
			Settings.bClampDefault = true;
			Settings.Range = FVector2D(-2.0f, 3.0f);
			Settings.Widget = "Knob";
			Settings.WidgetOrientation = EOrientation::Orient_Vertical;
			Settings.WidgetUnit = "Volume";
			Settings.bVolumeOutputLinear = false;
			Settings.VolumeDecibelRange = FVector2D(-60.0f, -6.0f);
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			TestFloatSettingsEqual(TEXT("First set"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), Settings);
			if (const UMetasoundEditorGraphMemberDefaultFloat* Stored = FindStoredFloatLiteral(InputName); TestNotNull(TEXT("Stored settings"), Stored))
			{
				TestTrue(TEXT("Stored knob"), Stored->WidgetType == EMetasoundMemberDefaultWidget::RadialSlider);
				TestTrue(TEXT("Stored volume"), Stored->WidgetUnitValueType == EAudioUnitsValueType::Volume);
				TestTrue(TEXT("Transactional"), Stored->HasAnyFlags(RF_Transactional));
			}

			Settings.bClampDefault = false;
			Settings.Range = FVector2D(1.0f, 20000.0f);
			Settings.Widget = "Slider";
			Settings.WidgetOrientation = EOrientation::Orient_Horizontal;
			Settings.WidgetUnit = "Frequency";
			Settings.bVolumeOutputLinear = true;
			Settings.VolumeDecibelRange = FVector2D(-100.0f, 0.0f);
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			TestFloatSettingsEqual(TEXT("Second set"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), Settings);

			Settings.Widget = "None";
			Settings.WidgetUnit = "Linear";
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			TestFloatSettingsEqual(TEXT("No widget"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), Settings);
		});

		It(TEXT("SetGraphInputFloatSettings widens a Range that misses the default, as the editor does, and never changes the default"), [this]()
		{
			FMetaSoundFloatSettings Missing;
			Missing.bClampDefault = true;
			Missing.Range = FVector2D(2.0f, 3.0f);
			Missing.Widget = "Slider";
			ExpectNoRaise([this, &Missing]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Missing); });
			const UMetasoundEditorGraphMemberDefaultFloat* Stored = FindStoredFloatLiteral(InputName);
			if (TestNotNull(TEXT("Stored settings"), Stored))
			{
				TestEqual(TEXT("Stored range widened to cover the default"), Stored->GetRange(), FVector2D(0.0f, 1.0f));
			}
			TestEqual(TEXT("Default unchanged"), FloatOf(ReadDefaultText(InputName)), 1.0f);

			FMetaSoundFloatSettings Covering = Missing;
			Covering.Range = FVector2D(0.5f, 1.0f);
			ExpectNoRaise([this, &Covering]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Covering); });
			SyncEditorGraph();
			Stored = FindStoredFloatLiteral(InputName);
			if (TestNotNull(TEXT("Stored settings after sync"), Stored))
			{
				TestEqual(TEXT("Editor keeps a covering range"), Stored->GetRange(), FVector2D(0.5f, 1.0f));
			}
		});

		It(TEXT("writing back the settings Get returned stores the widened range"), [this]()
		{
			FMetaSoundFloatSettings Settings;
			Settings.Range = FVector2D(0.0f, 1.0f);
			Settings.Widget = "Slider";
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			SetDefault(DefaultPage, 5.0f);
			const UMetasoundEditorGraphMemberDefaultFloat* Stored = FindStoredFloatLiteral(InputName);
			if (!TestNotNull(TEXT("Stored settings"), Stored))
			{
				return;
			}
			TestEqual(TEXT("A default change leaves the stored range"), Stored->GetRange(), FVector2D(0.0f, 1.0f));

			const FMetaSoundFloatSettings Read = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			ExpectNoRaise([this, &Read]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Read); });
			Stored = FindStoredFloatLiteral(InputName);
			if (TestNotNull(TEXT("Stored settings after write back"), Stored))
			{
				TestEqual(TEXT("Write back stores the widened range"), Stored->GetRange(), FVector2D(0.0f, 5.0f));
			}
			const int32 UndoableCount = GetUndoableCount();
			ExpectNoRaise([this, &Read]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Read); });
			TestEqual(TEXT("A second write back is a no-op"), GetUndoableCount(), UndoableCount);
		});

		It(TEXT("SetGraphInputFloatSettings raises on a range that doesn't fit in a float"), [this]()
		{
			FMetaSoundFloatSettings HugeRange;
			HugeRange.Range = FVector2D(0.0, 1.e100);
			ExpectRaise(TEXT("Range (0, 1e+100) must be finite and fit in a float"),
				[this, &HugeRange]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, HugeRange); });
		});

		It(TEXT("settings read after a script default change write back without raising"), [this]()
		{
			FMetaSoundFloatSettings Settings;
			Settings.Range = FVector2D(0.0f, 1.0f);
			Settings.Widget = "None";
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			SetDefault(DefaultPage, 5.0f);

			FMetaSoundFloatSettings Read = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			TestEqual(TEXT("Read shows the range the editor would widen to"), Read.Range, FVector2D(0.0f, 5.0f));
			Read.Widget = "Slider";
			ExpectNoRaise([this, &Read]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Read); });
			TestFloatSettingsEqual(TEXT("Written back"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), Read);
			SyncEditorGraph();
			TestFloatSettingsEqual(TEXT("Editor keeps it"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), Read);

			FMetaSoundFloatSettings Volume;
			Volume.Widget = "Knob";
			Volume.WidgetUnit = "Volume";
			Volume.Range = FVector2D(0.0f, 1.0f);
			SetDefault(DefaultPage, 1.0f);
			ExpectNoRaise([this, &Volume]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Volume); });
			SetDefault(DefaultPage, -0.5f);
			FMetaSoundFloatSettings VolumeRead = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			TestEqual(TEXT("Volume read X covers the negative default"), VolumeRead.Range.X, -0.5, 1.e-6);
			TestEqual(TEXT("Volume read Y"), VolumeRead.Range.Y, 0.0, 1.e-6);
			VolumeRead.bClampDefault = !VolumeRead.bClampDefault;
			ExpectNoRaise([this, &VolumeRead]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, VolumeRead); });
			TestFloatSettingsEqual(TEXT("Volume written back"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), VolumeRead);

			FMetaSoundFloatSettings Decibels;
			Decibels.Widget = "Knob";
			Decibels.WidgetUnit = "Volume";
			Decibels.bVolumeOutputLinear = false;
			Decibels.Range = FVector2D(-60.0f, 0.0f);
			SetDefault(DefaultPage, -10.0f);
			ExpectNoRaise([this, &Decibels]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Decibels); });
			SetDefault(DefaultPage, -200.0f);
			FMetaSoundFloatSettings DecibelsRead = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			TestEqual(TEXT("dB read X covers a default below the widget's limit"), DecibelsRead.Range.X, -200.0, 1.e-6);
			DecibelsRead.bClampDefault = !DecibelsRead.bClampDefault;
			ExpectNoRaise([this, &DecibelsRead]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, DecibelsRead); });
			TestFloatSettingsEqual(TEXT("dB written back"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), DecibelsRead);

			FMetaSoundFloatSettings Frequency;
			Frequency.Widget = "Knob";
			Frequency.WidgetUnit = "Frequency";
			Frequency.Range = FVector2D(20.0f, 20000.0f);
			SetDefault(DefaultPage, 100.0f);
			ExpectNoRaise([this, &Frequency]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Frequency); });
			SetDefault(DefaultPage, 0.0f);
			FMetaSoundFloatSettings FrequencyRead = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			TestTrue(TEXT("Frequency read X covers a default below 1"), FrequencyRead.Range.X < 1.0);
			FrequencyRead.bClampDefault = !FrequencyRead.bClampDefault;
			ExpectNoRaise([this, &FrequencyRead]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, FrequencyRead); });
			TestFloatSettingsEqual(TEXT("Frequency written back"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), FrequencyRead);
			FrequencyRead.Range.Y = 10000.0f;
			ExpectRaise(TEXT("A Frequency widget needs a Range starting at 1 or above, such as (20, 20000)"),
				[this, &FrequencyRead]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, FrequencyRead); });
		});

		It(TEXT("GetGraphInputFloatSettings reads a range covering the default before the editor stores settings"), [this]()
		{
			SetDefault(DefaultPage, 10.0f);
			const FMetaSoundFloatSettings Before = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			TestEqual(TEXT("Range covers the default"), Before.Range, FVector2D(0.0f, 10.0f));
			SyncEditorGraph();
			TestFloatSettingsEqual(TEXT("Editor stored the same"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), Before);
		});

		It(TEXT("a Volume widget with linear output takes Range from VolumeDecibelRange"), [this]()
		{
			FMetaSoundFloatSettings Settings;
			Settings.Widget = "Knob";
			Settings.WidgetUnit = "Volume";
			Settings.bVolumeOutputLinear = true;
			Settings.Range = FVector2D(5.0f, 6.0f);
			Settings.VolumeDecibelRange = FVector2D(-160.0f, 0.0f);
			ExpectRaise(TEXT("With linear output, a Volume widget computes Range from VolumeDecibelRange: (0, 1)"),
				[this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			Settings.Range = FVector2D(0.0f, 1.0f);
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			TestEqual(TEXT("-160 dB maps to 0"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName).Range, FVector2D(0.0f, 1.0f));

			Settings.VolumeDecibelRange = FVector2D(-60.0f, 6.0f);
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			const FVector2D Range = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName).Range;
			TestEqual(TEXT("Linear X"), Range.X, 0.001, 1.e-6);
			TestEqual(TEXT("Linear Y"), Range.Y, 1.9953, 1.e-3);

			Settings.Range = Range;
			Settings.VolumeDecibelRange = FVector2D(-30.0f, -6.0f);
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			TestEqual(TEXT("Computed range widened to cover the default"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName).Range, FVector2D(0.0f, 1.0f));
			Settings.Range = FVector2D(0.0f, 1.0f);
			Settings.VolumeDecibelRange = FVector2D(-200.0f, 0.0f);
			ExpectRaise(TEXT("VolumeDecibelRange (-200, 0) is outside the Volume widget's limits (-160, 770)"),
				[this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });

			Settings.bVolumeOutputLinear = false;
			Settings.Range = FVector2D(-60.0f, 6.0f);
			SetDefault(DefaultPage, 0.0f);
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			TestEqual(TEXT("dB output keeps Range"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName).Range, FVector2D(-60.0f, 6.0f));
			Settings.Range = FVector2D(-200.0f, 0.0f);
			ExpectRaise(TEXT("SetGraphInputFloatSettings: Range (-200, 0) is outside the Volume widget's limits (-160, 770) dB"),
				[this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });

			FMetaSoundFloatSettings ToLinear = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			ToLinear.bVolumeOutputLinear = true;
			ToLinear.VolumeDecibelRange = FVector2D(-60.0f, 0.0f);
			ExpectNoRaise([this, &ToLinear]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, ToLinear); });
			const FVector2D LinearRange = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName).Range;
			TestTrue(TEXT("Switching to linear output stores a linear range, not the dB one"), LinearRange.X >= 0.0 && LinearRange.Y <= 1.0);
		});

		It(TEXT("SetGraphInputFloatSettings works on an interface input"), [this]()
		{
			const FName Distance = "UE.Attenuation.Distance";
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), Audio::AttenuationInterface::Name); });
			FMetaSoundFloatSettings Settings = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), Distance);
			Settings.Widget = OtherFloatWidget(Settings.Widget);
			ExpectNoRaise([this, &Settings, Distance]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), Distance, Settings); });
			TestFloatSettingsEqual(TEXT("Interface input"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), Distance), Settings);
		});

		It(TEXT("SetGraphInputFloatSettings updates an open editor's member and marks its node"), [this]()
		{
			const FMetaSoundNodeInstance Placed = AddGraphInputNode(InputName);
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			const FMetasoundFrontendClassInput* Input = AssetBuilder().GetConstBuilder().FindGraphInput(InputName);
			if (!Graph || !TestNotNull(TEXT("Gain input"), Input))
			{
				return;
			}
			const FGuid NodeID = Input->NodeID;
			ResetModifyContext();
			FMetaSoundFloatSettings Settings = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			Settings.Widget = OtherFloatWidget(Settings.Widget);
			ExpectNoRaise([this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
			TestTrue(TEXT("Member marked"), IsMemberModified(NodeID));
			const FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
			TestTrue(TEXT("Canvas node marked"), AssetBase && AssetBase->GetConstModifyContext().GetNodeIDsModified().Contains(Placed.NodeID));

			SyncEditorGraph();
			const UMetasoundEditorGraphMember* EditorMember = Graph->FindMember(NodeID);
			TestTrue(TEXT("Editor member uses the stored settings"), EditorMember && EditorMember->GetLiteral() == FindStoredFloatLiteral(InputName));
			TestEqual(TEXT("Widget after sync"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName).Widget, Settings.Widget);
		});

		It(TEXT("SetGraphInputFloatSettings undoes in one step, back to no stored settings"), [this]()
		{
			const FMetaSoundFloatSettings Before = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			FMetaSoundFloatSettings First = Before;
			First.Range = FVector2D(0.0f, 10.0f);
			ExpectNoRaise([this, &First]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, First); });
			FMetaSoundFloatSettings Second = First;
			Second.Widget = OtherFloatWidget(First.Widget);
			ExpectNoRaise([this, &Second]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Second); });
			Undo();
			TestFloatSettingsEqual(TEXT("Second undone"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), First);
			Undo();
			TestFloatSettingsEqual(TEXT("First undone"), UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName), Before);
			TestNull(TEXT("Created settings undone"), FindStoredFloatLiteral(InputName));
		});

		It(TEXT("setting the current settings leaves no undo entry"), [this]()
		{
			if (!AddInput("Toggle", "Bool"))
			{
				return;
			}
			const FMetaSoundFloatSettings Current = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), InputName);
			const int32 UndoableCount = GetUndoableCount();
			ExpectNoRaise([this, &Current]()
			{
				UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Current);
				UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), "Toggle", "None");
			});
			TestEqual(TEXT("Undoable transactions"), GetUndoableCount(), UndoableCount);
			TestNull(TEXT("No float settings stored"), FindStoredFloatLiteral(InputName));
			const FMetasoundFrontendClassInput* Toggle = AssetBuilder().GetConstBuilder().FindGraphInput("Toggle");
			TestTrue(TEXT("No bool widget stored"), Toggle && !AssetBuilder().GetConstBuilder().FindMemberMetadata(Toggle->NodeID));
		});

		It(TEXT("float input functions raise on a bad member, name or range"), [this]()
		{
			FMetaSoundFloatSettings Settings;
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), "Missing"); });
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), "Missing", Settings); });
			ExpectRaise(TEXT("GetGraphInputFloatSettings: 'Seed' is a Int32 input, and its default isn't a float"),
				[this]() { UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(MetaSound.Get(), "Seed"); });
			ExpectRaise(TEXT("SetGraphInputFloatSettings: 'Seed' is a Int32 input, and its default isn't a float"),
				[this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), "Seed", Settings); });

			FMetaSoundFloatSettings BadWidget;
			BadWidget.Widget = "Dial";
			ExpectRaise(TEXT("'Dial' is not a float widget. Use one of: None, Slider, Knob"),
				[this, &BadWidget]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, BadWidget); });
			FMetaSoundFloatSettings BadUnit;
			BadUnit.WidgetUnit = "Decibel";
			ExpectRaise(TEXT("'Decibel' is not a widget unit. Use one of: Linear, Frequency, Volume"),
				[this, &BadUnit]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, BadUnit); });
			FMetaSoundFloatSettings BadRange;
			BadRange.Range = FVector2D(2.0f, 1.0f);
			ExpectRaise(TEXT("Range's X (2) is above its Y (1)"),
				[this, &BadRange]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, BadRange); });
			FMetaSoundFloatSettings BadDecibelRange;
			BadDecibelRange.VolumeDecibelRange = FVector2D(0.0f, -6.0f);
			ExpectRaise(TEXT("VolumeDecibelRange's X (0) is above its Y (-6)"),
				[this, &BadDecibelRange]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, BadDecibelRange); });
			FMetaSoundFloatSettings NaNRange;
			NaNRange.Range = FVector2D(std::numeric_limits<double>::quiet_NaN(), 1.0);
			ExpectRaise(TEXT(") must be finite"),
				[this, &NaNRange]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, NaNRange); });
			FMetaSoundFloatSettings InfiniteRange;
			InfiniteRange.Range = FVector2D(0.0, std::numeric_limits<double>::infinity());
			ExpectRaise(TEXT(") must be finite"),
				[this, &InfiniteRange]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, InfiniteRange); });
			FMetaSoundFloatSettings Frequency;
			Frequency.Widget = "Slider";
			Frequency.WidgetUnit = "Frequency";
			Frequency.Range = FVector2D(0.5f, 2.0f);
			ExpectRaise(TEXT("A Frequency widget needs a Range starting at 1 or above, such as (20, 20000). Range's X is 0.5"),
				[this, &Frequency]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Frequency); });
			TestNull(TEXT("Nothing stored"), FindStoredFloatLiteral(InputName));
		});

		It(TEXT("float input settings read None on a preset, and raise on a preset or a locked MetaSound"), [this]()
		{
			CreateSavedPreset();
			FMetaSoundFloatSettings Settings;
			ExpectNoRaise([this, &Settings]() { Settings = UMetaSoundEditorSubsystem::GetGraphInputFloatSettings(Preset.Get(), InputName); });
			TestEqual(TEXT("Preset widget"), Settings.Widget, FName("None"));
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"),
				[this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(Preset.Get(), InputName, Settings); });
			TestNull(TEXT("Nothing stored on the parent"), FindStoredFloatLiteral(InputName));
			WithPublicLock([this, &Settings]()
			{
				const FString Expected = LockedError(TEXT("graph"));
				ExpectRaise(Expected, [this, &Settings]() { UMetaSoundEditorSubsystem::SetGraphInputFloatSettings(MetaSound.Get(), InputName, Settings); });
				ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), InputName, "None"); });
			});
		});

		It(TEXT("SetGraphInputBoolWidget stores the widget both ways and undoes"), [this]()
		{
			if (!AddInput("Toggle", "Bool"))
			{
				return;
			}
			TestEqual(TEXT("Before"), UMetaSoundEditorSubsystem::GetGraphInputBoolWidget(MetaSound.Get(), "Toggle"), FName("None"));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), "Toggle", "Button"); });
			TestEqual(TEXT("Button"), UMetaSoundEditorSubsystem::GetGraphInputBoolWidget(MetaSound.Get(), "Toggle"), FName("Button"));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), "Toggle", "None"); });
			TestEqual(TEXT("None again"), UMetaSoundEditorSubsystem::GetGraphInputBoolWidget(MetaSound.Get(), "Toggle"), FName("None"));
			Undo();
			TestEqual(TEXT("Undone to Button"), UMetaSoundEditorSubsystem::GetGraphInputBoolWidget(MetaSound.Get(), "Toggle"), FName("Button"));
		});

		It(TEXT("bool widget functions raise on a bad member or name"), [this]()
		{
			if (!AddInput("Toggle", "Bool") || !AddInput("Fire", "Trigger"))
			{
				return;
			}
			ExpectRaise(TEXT("'Switch' is not a bool widget. Use one of: None, Button"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), "Toggle", "Switch"); });
			ExpectRaise(TEXT("SetGraphInputBoolWidget: 'Gain' is a Float input, and its default isn't a bool"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), InputName, "Button"); });
			ExpectRaise(TEXT("GetGraphInputBoolWidget: 'Gain' is a Float input, and its default isn't a bool"),
				[this]() { UMetaSoundEditorSubsystem::GetGraphInputBoolWidget(MetaSound.Get(), InputName); });
			ExpectRaise(TEXT("SetGraphInputBoolWidget: 'Fire' is a Trigger input, and triggers have no widget"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), "Fire", "Button"); });
			ExpectRaise(TEXT("GetGraphInputBoolWidget: 'Fire' is a Trigger input, and triggers have no widget"),
				[this]() { UMetaSoundEditorSubsystem::GetGraphInputBoolWidget(MetaSound.Get(), "Fire"); });
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), "Missing", "None"); });
			WithPublicLock([this]()
			{
				ExpectRaise(LockedError(TEXT("graph")), [this]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(MetaSound.Get(), "Toggle", "Button"); });
			});
			TestEqual(TEXT("Lock left the widget"), UMetaSoundEditorSubsystem::GetGraphInputBoolWidget(MetaSound.Get(), "Toggle"), FName("None"));
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputBoolWidget(Preset.Get(), "Toggle", "Button"); });
		});
	});

	Describe(TEXT("Asset metadata"), [this]()
	{
		It(TEXT("setters read back through GetMetaSoundMetadata"), [this]()
		{
			ExpectNoRaise([this]()
			{
				UMetaSoundEditorSubsystem::SetMetaSoundDisplayName(MetaSound.Get(), INVTEXT("Laser Hit"));
				UMetaSoundEditorSubsystem::SetMetaSoundDescription(MetaSound.Get(), INVTEXT("Impact layer"));
				UMetaSoundEditorSubsystem::SetMetaSoundAuthor(MetaSound.Get(), TEXT("Audio"));
				UMetaSoundEditorSubsystem::SetMetaSoundKeywords(MetaSound.Get(), { INVTEXT("laser"), INVTEXT("impact") });
				UMetaSoundEditorSubsystem::SetMetaSoundCategoryHierarchy(MetaSound.Get(), { INVTEXT("Weapons"), INVTEXT("Energy") });
			});
			const FMetaSoundAssetMetadata Metadata = UMetaSoundEditorSubsystem::GetMetaSoundMetadata(MetaSound.Get());
			TestEqual(TEXT("Display name"), Metadata.DisplayName.ToString(), FString(TEXT("Laser Hit")));
			TestEqual(TEXT("Description"), Metadata.Description.ToString(), FString(TEXT("Impact layer")));
			TestEqual(TEXT("Author"), Metadata.Author, FString(TEXT("Audio")));
			if (TestEqual(TEXT("Keyword count"), Metadata.Keywords.Num(), 2))
			{
				TestEqual(TEXT("Second keyword"), Metadata.Keywords[1].ToString(), FString(TEXT("impact")));
			}
			if (TestEqual(TEXT("Category depth"), Metadata.CategoryHierarchy.Num(), 2))
			{
				TestEqual(TEXT("Outermost category"), Metadata.CategoryHierarchy[0].ToString(), FString(TEXT("Weapons")));
			}
			const FMetasoundFrontendVersionNumber& StoredVersion = AssetBuilder().GetConstBuilder().GetConstDocumentChecked().RootGraph.Metadata.GetVersion();
			TestEqual(TEXT("Version major"), Metadata.Version.Major, StoredVersion.Major);
			TestEqual(TEXT("Version minor"), Metadata.Version.Minor, StoredVersion.Minor);
		});

		It(TEXT("SetMetaSoundAccessFlags replaces the flags and reads back in enum order"), [this]()
		{
			using EFlags = EMetasoundFrontendClassAccessFlags;
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EFlags::Referenceable }); });
			TestAccessFlags(TEXT("Referenceable"), MetaSound.Get(), { EFlags::Referenceable });
			TestStoredAccessFlags(TEXT("Stored Referenceable"), EFlags::Referenceable);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EFlags::Referenceable, EFlags::Deprecated, EFlags::Referenceable }); });
			TestAccessFlags(TEXT("Both, in enum order"), MetaSound.Get(), { EFlags::Deprecated, EFlags::Referenceable });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EFlags::Deprecated }); });
			TestAccessFlags(TEXT("Referenceable cleared"), MetaSound.Get(), { EFlags::Deprecated });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), {}); });
			TestAccessFlags(TEXT("All cleared"), MetaSound.Get(), {});
			TestStoredAccessFlags(TEXT("Stored none"), EFlags::None);
		});

		It(TEXT("SetMetaSoundAccessFlags tells metadata listeners, as the details panel does"), [this]()
		{
			int32 Broadcasts = 0;
			Metasound::Frontend::FDocumentModifyDelegates& Delegates = AssetBuilder().GetBuilder().GetDocumentDelegates();
			const FDelegateHandle Handle = Delegates.OnDocumentMetadataChanged.AddLambda([&Broadcasts]() { ++Broadcasts; });
			ON_SCOPE_EXIT { Delegates.OnDocumentMetadataChanged.Remove(Handle); };
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EMetasoundFrontendClassAccessFlags::Deprecated }); });
			TestEqual(TEXT("Broadcast on change"), Broadcasts, 1);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EMetasoundFrontendClassAccessFlags::Deprecated }); });
			TestEqual(TEXT("No broadcast for the current flags"), Broadcasts, 1);
		});

		It(TEXT("SetMetaSoundAccessFlags keeps native-only flags, which reads leave out"), [this]()
		{
			using EFlags = EMetasoundFrontendClassAccessFlags;
			AssetBuilder().GetBuilder().SetAccessFlags(EFlags::Hidden | EFlags::Deprecated);
			TestAccessFlags(TEXT("Hidden left out"), MetaSound.Get(), { EFlags::Deprecated });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EFlags::Referenceable }); });
			TestStoredAccessFlags(TEXT("Hidden kept"), EFlags::Hidden | EFlags::Referenceable);
		});

		It(TEXT("SetMetaSoundAccessFlags raises on a flag a script can't set and changes nothing"), [this]()
		{
			using EFlags = EMetasoundFrontendClassAccessFlags;
			AssetBuilder().GetBuilder().SetAccessFlags(EFlags::Referenceable);
			ExpectRaise(TEXT("SetMetaSoundAccessFlags: Experimental (4) is not an access flag a script can set. Flags: Deprecated, Referenceable"),
				[this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EFlags::Deprecated, EFlags::Experimental }); });
			ExpectRaise(TEXT("Hidden (8) is not an access flag a script can set"),
				[this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EFlags::Hidden }); });
			ExpectRaise(TEXT("Unset (0) is not an access flag a script can set"),
				[this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EFlags::None }); });
			TestStoredAccessFlags(TEXT("Flags unchanged"), EFlags::Referenceable);
		});

		It(TEXT("each setter undoes in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundDisplayName(MetaSound.Get(), INVTEXT("Laser Hit")); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundCategoryHierarchy(MetaSound.Get(), { INVTEXT("Weapons") }); });
			AssetBuilder().GetBuilder().SetAccessFlags(EMetasoundFrontendClassAccessFlags::Referenceable);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EMetasoundFrontendClassAccessFlags::Deprecated }); });
			TestStoredAccessFlags(TEXT("Access flags set"), EMetasoundFrontendClassAccessFlags::Deprecated);
			Undo();
			TestStoredAccessFlags(TEXT("Access flags undone"), EMetasoundFrontendClassAccessFlags::Referenceable);
			Undo();
			const FMetaSoundAssetMetadata Metadata = UMetaSoundEditorSubsystem::GetMetaSoundMetadata(MetaSound.Get());
			TestTrue(TEXT("Category undone"), Metadata.CategoryHierarchy.IsEmpty());
			TestEqual(TEXT("Display name kept"), Metadata.DisplayName.ToString(), FString(TEXT("Laser Hit")));
		});

		It(TEXT("setting the current value leaves no undo entry"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundKeywords(MetaSound.Get(), { INVTEXT("laser") }); });
			const FMetaSoundAssetMetadata Current = UMetaSoundEditorSubsystem::GetMetaSoundMetadata(MetaSound.Get());
			const int32 QueueLength = GetUndoQueueLength();
			ExpectNoRaise([this, &Current]()
			{
				UMetaSoundEditorSubsystem::SetMetaSoundKeywords(MetaSound.Get(), { INVTEXT("laser") });
				UMetaSoundEditorSubsystem::SetMetaSoundAuthor(MetaSound.Get(), Current.Author);
				UMetaSoundEditorSubsystem::SetMetaSoundDisplayName(MetaSound.Get(), Current.DisplayName);
				UMetaSoundEditorSubsystem::SetMetaSoundCategoryHierarchy(MetaSound.Get(), Current.CategoryHierarchy);
				UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), Current.AccessFlags);
			});
			TestEqual(TEXT("Undo queue length"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("setters work on a preset"), [this]()
		{
			CreateSavedPreset();
			ExpectNoRaise([this]()
			{
				UMetaSoundEditorSubsystem::SetMetaSoundDisplayName(Preset.Get(), INVTEXT("Laser Hit Preset"));
				UMetaSoundEditorSubsystem::SetMetaSoundKeywords(Preset.Get(), { INVTEXT("variant") });
				UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(Preset.Get(), { EMetasoundFrontendClassAccessFlags::Referenceable });
			});
			const FMetaSoundAssetMetadata Metadata = UMetaSoundEditorSubsystem::GetMetaSoundMetadata(Preset.Get());
			TestEqual(TEXT("Preset display name"), Metadata.DisplayName.ToString(), FString(TEXT("Laser Hit Preset")));
			TestEqual(TEXT("Preset keyword count"), Metadata.Keywords.Num(), 1);
			TestEqual(TEXT("Preset access flags"), JoinAccessFlags(Metadata.AccessFlags), LexToString(EMetasoundFrontendClassAccessFlags::Referenceable));
		});

		It(TEXT("setters raise on a MetaSound locked as externally referenceable, reads don't"), [this]()
		{
			WithPublicLock([this]()
			{
				const FString Expected = LockedError(TEXT("metadata"));
				ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetMetaSoundDisplayName(MetaSound.Get(), INVTEXT("X")); });
				ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetMetaSoundDescription(MetaSound.Get(), INVTEXT("X")); });
				ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetMetaSoundAuthor(MetaSound.Get(), TEXT("X")); });
				ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetMetaSoundKeywords(MetaSound.Get(), { INVTEXT("X") }); });
				ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetMetaSoundCategoryHierarchy(MetaSound.Get(), { INVTEXT("X") }); });
				ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EMetasoundFrontendClassAccessFlags::Referenceable }); });
				ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::GetMetaSoundMetadata(MetaSound.Get()); });
			});
			TestTrue(TEXT("Display name unchanged"), UMetaSoundEditorSubsystem::GetMetaSoundMetadata(MetaSound.Get()).DisplayName.IsEmpty());
		});

		It(TEXT("setters raise on a read-only MetaSound, and on None"), [this]()
		{
			const FName PermissionOwner("MetaSoundEditorSubsystemAssetMetadataTest");
			const TSharedRef<FPathPermissionList> WritableFolders = IAssetTools::Get().GetWritableFolderPermissionList();
			WritableFolders->AddDenyListItem(PermissionOwner, TEXT("/Temp/MetaSoundEditorSubsystemAssetTest"));
			ON_SCOPE_EXIT { WritableFolders->UnregisterOwner(PermissionOwner); };

			ExpectRaise(TEXT("is read-only"), [this]() { UMetaSoundEditorSubsystem::SetMetaSoundAuthor(MetaSound.Get(), TEXT("X")); });
			ExpectRaise(TEXT("is read-only"), [this]() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(MetaSound.Get(), { EMetasoundFrontendClassAccessFlags::Deprecated }); });
			ExpectRaise(TEXT("SetMetaSoundDisplayName: MetaSound must not be None"), []() { UMetaSoundEditorSubsystem::SetMetaSoundDisplayName(nullptr, INVTEXT("X")); });
			ExpectRaise(TEXT("SetMetaSoundAccessFlags: MetaSound must not be None"), []() { UMetaSoundEditorSubsystem::SetMetaSoundAccessFlags(nullptr, {}); });
			ExpectRaise(TEXT("GetMetaSoundMetadata: MetaSound must not be None"), []() { UMetaSoundEditorSubsystem::GetMetaSoundMetadata(nullptr); });
		});
	});

	Describe(TEXT("Hidden pins"), [this]()
	{
		It(TEXT("SetNodeUnconnectedPinsHidden hides and shows a class node's unconnected pins"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			TestFalse(TEXT("Shown by default"), Sine.bUnconnectedPinsHidden);
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeUnconnectedPinsHidden(MetaSound.Get(), DefaultPage, Sine.Ref, true); });
			TestTrue(TEXT("Hidden"), IsUnconnectedPinsHidden(Sine.NodeID));
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeUnconnectedPinsHidden(MetaSound.Get(), DefaultPage, Sine.Ref, false); });
			TestFalse(TEXT("Shown again"), IsUnconnectedPinsHidden(Sine.NodeID));
		});

		It(TEXT("SetNodeUnconnectedPinsHidden marks the node modified and undoes in one step"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			FMetasoundAssetBase* AssetBase = Metasound::IMetasoundUObjectRegistry::Get().GetObjectAsAssetBase(MetaSound.Get());
			if (!TestNotNull(TEXT("Asset base"), AssetBase))
			{
				return;
			}
			AssetBase->GetModifyContext().Reset();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeUnconnectedPinsHidden(MetaSound.Get(), DefaultPage, Sine.Ref, true); });
			TestTrue(TEXT("Node modified"), AssetBase->GetConstModifyContext().GetNodeIDsModified().Contains(Sine.NodeID));
			Undo();
			TestFalse(TEXT("Hidden undone"), IsUnconnectedPinsHidden(Sine.NodeID));
		});

		It(TEXT("SetNodeUnconnectedPinsHidden with the current state leaves no undo entry"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const int32 QueueLength = GetUndoQueueLength();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeUnconnectedPinsHidden(MetaSound.Get(), DefaultPage, Sine.Ref, false); });
			TestEqual(TEXT("Undo queue length"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("SetNodeUnconnectedPinsHidden raises on a node that isn't a class node"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			FMetaSoundNodeInstance GetNode;
			ExpectNoRaise([this, &GetNode]() { GetNode = UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, "Count"); });
			for (const FString& Node : { FString(TEXT("Level")), InputNode.Ref, GetNode.Ref })
			{
				ExpectRaise(FString::Printf(TEXT("'%s' isn't a class node, so it has no Hide Unconnected Pins"), *Node),
					[this, &Node]() { UMetaSoundEditorSubsystem::SetNodeUnconnectedPinsHidden(MetaSound.Get(), DefaultPage, Node, true); });
			}
		});

		It(TEXT("SetNodeUnconnectedPinsHidden raises on an unknown node, a page with no graph, or a preset"), [this]()
		{
			ExpectRaise(TEXT("No node 'Missing' on this page"), [this]() { UMetaSoundEditorSubsystem::SetNodeUnconnectedPinsHidden(MetaSound.Get(), DefaultPage, TEXT("Missing"), true); });
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::SetNodeUnconnectedPinsHidden(MetaSound.Get(), LowPage, TEXT("Level"), true); });
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset"), [this]() { UMetaSoundEditorSubsystem::SetNodeUnconnectedPinsHidden(Preset.Get(), DefaultPage, TEXT("Level"), true); });
		});
	});

	Describe(TEXT("Comment boxes"), [this]()
	{
		It(TEXT("AddGraphComment adds a box with the editor's defaults and GetGraphComments lists it"), [this]()
		{
			UGraphEditorSettings* GraphEditorSettings = GetMutableDefault<UGraphEditorSettings>();
			const FLinearColor SavedColor = GraphEditorSettings->DefaultCommentNodeTitleColor;
			const TEnumAsByte<ECommentBoxMode::Type> SavedMoveMode = GraphEditorSettings->DefaultCommentNodeMoveMode;
			ON_SCOPE_EXIT
			{
				GraphEditorSettings->DefaultCommentNodeTitleColor = SavedColor;
				GraphEditorSettings->DefaultCommentNodeMoveMode = SavedMoveMode;
			};
			GraphEditorSettings->DefaultCommentNodeTitleColor = FLinearColor::Green;
			GraphEditorSettings->DefaultCommentNodeMoveMode = ECommentBoxMode::NoGroupMovement;

			const FMetaSoundGraphComment Added = AddComment();
			TestTrue(TEXT("Has an ID"), Added.CommentID.IsValid());
			const TOptional<FMetaSoundGraphComment> Listed = ReadComment(Added.CommentID);
			if (!TestTrue(TEXT("Listed"), Listed.IsSet()))
			{
				return;
			}
			TestEqual(TEXT("Text"), Listed->Text, FString(TEXT("Oscillators")));
			TestEqual(TEXT("Position rounded"), Listed->Position, FVector2D(100.0, -21.0));
			TestEqual(TEXT("Size"), Listed->Size, FVector2D(300.0, 150.0));
			TestEqual(TEXT("Color from the editor settings"), Listed->Color, FLinearColor::Green);
			TestEqual(TEXT("Default font size"), Listed->FontSize, GetDefault<UMetasoundEditorGraphCommentNode>()->FontSize);
			TestFalse(TEXT("Group movement from the editor settings"), Listed->bGroupMovement);
			TestFalse(TEXT("Default color bubble"), Listed->bColorBubble);
			TestEqual(TEXT("Returned value matches the listing"), Added.Position, Listed->Position);
		});

		It(TEXT("GetGraphComments lists boxes sorted by CommentID"), [this]()
		{
			AddComment();
			AddComment();
			AddComment();
			TArray<FMetaSoundGraphComment> Comments;
			ExpectNoRaise([this, &Comments]() { Comments = UMetaSoundEditorSubsystem::GetGraphComments(MetaSound.Get(), DefaultPage); });
			TestEqual(TEXT("Count"), Comments.Num(), 3);
			TestTrue(TEXT("Sorted"), Algo::IsSortedBy(Comments, &FMetaSoundGraphComment::CommentID));
		});

		It(TEXT("Comment boxes belong to one page"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			const FMetaSoundGraphComment OnLow = AddComment(LowPage);
			TestTrue(TEXT("Listed on its page"), ReadComment(OnLow.CommentID, LowPage).IsSet());
			TestFalse(TEXT("Not listed on another page"), ReadComment(OnLow.CommentID).IsSet());
			ExpectRaise(FString::Printf(TEXT("Page '%s' has no comment box '%s'"), *DefaultPage.ToString(), *OnLow.CommentID.ToString()),
				[this, &OnLow]() { UMetaSoundEditorSubsystem::SetGraphCommentText(MetaSound.Get(), DefaultPage, OnLow.CommentID, TEXT("Wrong page")); });
		});

		It(TEXT("AddGraphComment flags the document so an open editor draws the box, and undoes in one step"), [this]()
		{
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			if (!Graph)
			{
				return;
			}
			AssetBaseChecked().GetModifyContext().Reset();
			const FMetaSoundGraphComment Added = AddComment();
			TestTrue(TEXT("Document modified"), AssetBaseChecked().GetConstModifyContext().GetDocumentModified());
			Metasound::Editor::FGraphBuilder::SynchronizeGraph(AssetBuilder().GetBuilder(), *Graph);
			const UMetasoundEditorGraphCommentNode* EditorComment = FindEditorComment(*Graph, Added.CommentID);
			if (TestNotNull(TEXT("Editor draws the box"), EditorComment))
			{
				TestEqual(TEXT("Editor text"), EditorComment->NodeComment, FString(TEXT("Oscillators")));
				TestEqual(TEXT("Editor width"), EditorComment->NodeWidth, 300);
			}
			Undo();
			TestFalse(TEXT("Add undone"), ReadComment(Added.CommentID).IsSet());
		});

		It(TEXT("Each setter changes its field, flags the document, redraws an open editor and undoes in one step"), [this]()
		{
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			if (!Graph)
			{
				return;
			}
			const FMetaSoundGraphComment Added = AddComment();
			for (const FCommentEdit& Edit : MakeCommentEdits())
			{
				Metasound::Editor::FGraphBuilder::SynchronizeGraph(AssetBuilder().GetBuilder(), *Graph);
				AssetBaseChecked().GetModifyContext().Reset();
				ExpectNoRaise([this, &Edit, &Added]() { Edit.Call(MetaSound.Get(), DefaultPage, Added.CommentID); });
				const TOptional<FMetaSoundGraphComment> Edited = ReadComment(Added.CommentID);
				TestTrue(FString::Printf(TEXT("%s changed the field"), Edit.Name), Edited.IsSet() && Edit.HasNewValue(*Edited));
				TestTrue(FString::Printf(TEXT("%s flagged the document"), Edit.Name), AssetBaseChecked().GetConstModifyContext().GetDocumentModified());

				Metasound::Editor::FGraphBuilder::SynchronizeGraph(AssetBuilder().GetBuilder(), *Graph);
				const UMetasoundEditorGraphCommentNode* EditorComment = FindEditorComment(*Graph, Added.CommentID);
				FMetaSoundFrontendGraphComment Drawn;
				if (TestNotNull(FString::Printf(TEXT("%s editor box"), Edit.Name), EditorComment))
				{
					UMetasoundEditorGraphCommentNode::ConvertToFrontendComment(*EditorComment, Drawn);
					TestTrue(FString::Printf(TEXT("%s redrew the editor box"), Edit.Name), Edit.HasNewValue(ToScriptComment(Added.CommentID, Drawn)));
				}

				Undo();
				const TOptional<FMetaSoundGraphComment> Undone = ReadComment(Added.CommentID);
				TestTrue(FString::Printf(TEXT("%s undone"), Edit.Name), Undone.IsSet() && !Edit.HasNewValue(*Undone));
			}
		});

		It(TEXT("Comment box setters with the current value leave no undo entry"), [this]()
		{
			const FMetaSoundGraphComment Added = AddComment();
			const int32 QueueLength = GetUndoQueueLength();
			ExpectNoRaise([this, &Added]()
			{
				UMetaSoundEditorSubsystem::SetGraphCommentText(MetaSound.Get(), DefaultPage, Added.CommentID, Added.Text);
				UMetaSoundEditorSubsystem::SetGraphCommentPosition(MetaSound.Get(), DefaultPage, Added.CommentID, Added.Position + FVector2D(0.2, -0.3));
				UMetaSoundEditorSubsystem::SetGraphCommentSize(MetaSound.Get(), DefaultPage, Added.CommentID, Added.Size);
				UMetaSoundEditorSubsystem::SetGraphCommentColor(MetaSound.Get(), DefaultPage, Added.CommentID, Added.Color);
				UMetaSoundEditorSubsystem::SetGraphCommentFontSize(MetaSound.Get(), DefaultPage, Added.CommentID, Added.FontSize);
				UMetaSoundEditorSubsystem::SetGraphCommentGroupMovement(MetaSound.Get(), DefaultPage, Added.CommentID, Added.bGroupMovement);
				UMetaSoundEditorSubsystem::SetGraphCommentColorBubble(MetaSound.Get(), DefaultPage, Added.CommentID, Added.bColorBubble);
			});
			TestEqual(TEXT("Undo queue length"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("SetGraphCommentText compares case"), [this]()
		{
			const FMetaSoundGraphComment Added = AddComment();
			ExpectNoRaise([this, &Added]() { UMetaSoundEditorSubsystem::SetGraphCommentText(MetaSound.Get(), DefaultPage, Added.CommentID, TEXT("OSCILLATORS")); });
			const TOptional<FMetaSoundGraphComment> Edited = ReadComment(Added.CommentID);
			if (TestTrue(TEXT("Listed"), Edited.IsSet()))
			{
				TestEqualSensitive(TEXT("Case changed"), Edited->Text, FString(TEXT("OSCILLATORS")));
			}
		});

		It(TEXT("RemoveGraphComment removes the box from the document and an open editor, and undoes in one step"), [this]()
		{
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			if (!Graph)
			{
				return;
			}
			const FMetaSoundGraphComment Added = AddComment();
			Metasound::Editor::FGraphBuilder::SynchronizeGraph(AssetBuilder().GetBuilder(), *Graph);
			TestNotNull(TEXT("Drawn before remove"), FindEditorComment(*Graph, Added.CommentID));
			ExpectNoRaise([this, &Added]() { UMetaSoundEditorSubsystem::RemoveGraphComment(MetaSound.Get(), DefaultPage, Added.CommentID); });
			TestFalse(TEXT("Removed"), ReadComment(Added.CommentID).IsSet());
			Metasound::Editor::FGraphBuilder::SynchronizeGraph(AssetBuilder().GetBuilder(), *Graph);
			TestNull(TEXT("Editor box removed"), FindEditorComment(*Graph, Added.CommentID));
			Undo();
			TestTrue(TEXT("Remove undone"), ReadComment(Added.CommentID).IsSet());
		});

		It(TEXT("Comment box functions raise on an unknown CommentID"), [this]()
		{
			AddComment();
			const FGuid Missing = FGuid::NewGuid();
			const FString Expected = FString::Printf(TEXT("Page '%s' has no comment box '%s'. GetGraphComments lists them"), *DefaultPage.ToString(), *Missing.ToString());
			ExpectRaise(TEXT("RemoveGraphComment: ") + Expected, [this, &Missing]() { UMetaSoundEditorSubsystem::RemoveGraphComment(MetaSound.Get(), DefaultPage, Missing); });
			for (const FCommentEdit& Edit : MakeCommentEdits())
			{
				ExpectRaise(FString::Printf(TEXT("%s: %s"), Edit.Name, *Expected), [this, &Edit, &Missing]() { Edit.Call(MetaSound.Get(), DefaultPage, Missing); });
			}
		});

		It(TEXT("AddGraphComment and SetGraphCommentSize raise on a size under the canvas minimum of 30"), [this]()
		{
			const FMetaSoundGraphComment Added = AddComment();
			for (const FVector2D& Size : { FVector2D(29.4, 100.0), FVector2D(100.0, -5.0), FVector2D(0.0, 0.0) })
			{
				ExpectRaise(TEXT("AddGraphComment: Size"), [this, &Size]() { UMetaSoundEditorSubsystem::AddGraphComment(MetaSound.Get(), DefaultPage, TEXT("Bad"), FVector2D::ZeroVector, Size); });
				ExpectRaise(TEXT("must be at least 30 in both axes"), [this, &Size, &Added]() { UMetaSoundEditorSubsystem::SetGraphCommentSize(MetaSound.Get(), DefaultPage, Added.CommentID, Size); });
			}
			TArray<FMetaSoundGraphComment> Comments;
			ExpectNoRaise([this, &Comments]() { Comments = UMetaSoundEditorSubsystem::GetGraphComments(MetaSound.Get(), DefaultPage); });
			TestEqual(TEXT("No box added"), Comments.Num(), 1);

			ExpectNoRaise([this, &Added]() { UMetaSoundEditorSubsystem::SetGraphCommentSize(MetaSound.Get(), DefaultPage, Added.CommentID, FVector2D(29.5, 30.0)); });
			const TOptional<FMetaSoundGraphComment> Smallest = ReadComment(Added.CommentID);
			if (TestTrue(TEXT("Listed"), Smallest.IsSet()))
			{
				TestEqual(TEXT("Smallest size"), Smallest->Size, FVector2D(30.0, 30.0));
			}
		});

		It(TEXT("Comment box functions report a missing page before a bad argument"), [this]()
		{
			const FMetaSoundGraphComment Added = AddComment();
			const FString NoGraph = FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString());
			ExpectRaise(NoGraph, [this]() { UMetaSoundEditorSubsystem::AddGraphComment(MetaSound.Get(), LowPage, TEXT("Low"), FVector2D::ZeroVector, FVector2D::ZeroVector); });
			ExpectRaise(NoGraph, [this, &Added]() { UMetaSoundEditorSubsystem::SetGraphCommentSize(MetaSound.Get(), LowPage, Added.CommentID, FVector2D::ZeroVector); });
			ExpectRaise(NoGraph, [this, &Added]() { UMetaSoundEditorSubsystem::SetGraphCommentFontSize(MetaSound.Get(), LowPage, Added.CommentID, 0); });
		});

		It(TEXT("SetGraphCommentFontSize raises outside 1 to 1000"), [this]()
		{
			const FMetaSoundGraphComment Added = AddComment();
			for (const int32 FontSize : { 0, -3, 1001 })
			{
				ExpectRaise(FString::Printf(TEXT("SetGraphCommentFontSize: FontSize %d is outside 1 to 1000"), FontSize),
					[this, &Added, FontSize]() { UMetaSoundEditorSubsystem::SetGraphCommentFontSize(MetaSound.Get(), DefaultPage, Added.CommentID, FontSize); });
			}
			for (const int32 FontSize : { 1, 1000 })
			{
				ExpectNoRaise([this, &Added, FontSize]() { UMetaSoundEditorSubsystem::SetGraphCommentFontSize(MetaSound.Get(), DefaultPage, Added.CommentID, FontSize); });
			}
		});

		It(TEXT("Comment box functions raise on a page with no graph or a preset"), [this]()
		{
			const FMetaSoundGraphComment Added = AddComment();
			const FString NoGraph = FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString());
			ExpectRaise(NoGraph, [this]() { UMetaSoundEditorSubsystem::GetGraphComments(MetaSound.Get(), LowPage); });
			ExpectRaise(NoGraph, [this]() { UMetaSoundEditorSubsystem::AddGraphComment(MetaSound.Get(), LowPage, TEXT("Low"), FVector2D::ZeroVector, FVector2D(100.0, 100.0)); });
			ExpectRaise(NoGraph, [this, &Added]() { UMetaSoundEditorSubsystem::RemoveGraphComment(MetaSound.Get(), LowPage, Added.CommentID); });
			for (const FCommentEdit& Edit : MakeCommentEdits())
			{
				ExpectRaise(NoGraph, [this, &Edit, &Added]() { Edit.Call(MetaSound.Get(), LowPage, Added.CommentID); });
			}

			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset"), [this]() { UMetaSoundEditorSubsystem::AddGraphComment(Preset.Get(), DefaultPage, TEXT("Preset"), FVector2D::ZeroVector, FVector2D(100.0, 100.0)); });
			ExpectRaise(TEXT("is a preset"), [this, &Added]() { UMetaSoundEditorSubsystem::RemoveGraphComment(Preset.Get(), DefaultPage, Added.CommentID); });
			for (const FCommentEdit& Edit : MakeCommentEdits())
			{
				ExpectRaise(TEXT("is a preset"), [this, &Edit, &Added]() { Edit.Call(Preset.Get(), DefaultPage, Added.CommentID); });
			}
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::GetGraphComments(Preset.Get(), DefaultPage); });
		});
	});

	Describe(TEXT("Node comments"), [this]()
	{
		It(TEXT("SetNodeComment sets the text and shows the bubble; empty text hides it"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			TestTrue(TEXT("No comment by default"), Sine.Comment.IsEmpty());
			TestFalse(TEXT("Hidden by default"), Sine.bCommentVisible);
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, Sine.Ref, TEXT("Carrier")); });
			FMetaSoundNodeInstance Read = ReadNode(Sine.NodeID);
			TestEqual(TEXT("Comment"), Read.Comment, FString(TEXT("Carrier")));
			TestTrue(TEXT("Shown"), Read.bCommentVisible);
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, Sine.Ref, FString()); });
			Read = ReadNode(Sine.NodeID);
			TestTrue(TEXT("Comment cleared"), Read.Comment.IsEmpty());
			TestFalse(TEXT("Hidden"), Read.bCommentVisible);
		});

		It(TEXT("SetNodeCommentVisible hides and shows the bubble and keeps the text"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, Sine.Ref, TEXT("Carrier")); });
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeCommentVisible(MetaSound.Get(), DefaultPage, Sine.Ref, false); });
			FMetaSoundNodeInstance Read = ReadNode(Sine.NodeID);
			TestFalse(TEXT("Hidden"), Read.bCommentVisible);
			TestEqual(TEXT("Text kept"), Read.Comment, FString(TEXT("Carrier")));
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeCommentVisible(MetaSound.Get(), DefaultPage, Sine.Ref, true); });
			TestTrue(TEXT("Shown again"), ReadNode(Sine.NodeID).bCommentVisible);
		});

		It(TEXT("Node comment setters mark the node modified and undo in one step"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			AssetBaseChecked().GetModifyContext().Reset();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, Sine.Ref, TEXT("Carrier")); });
			TestTrue(TEXT("SetNodeComment marked the node"), AssetBaseChecked().GetConstModifyContext().GetNodeIDsModified().Contains(Sine.NodeID));
			AssetBaseChecked().GetModifyContext().Reset();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeCommentVisible(MetaSound.Get(), DefaultPage, Sine.Ref, false); });
			TestTrue(TEXT("SetNodeCommentVisible marked the node"), AssetBaseChecked().GetConstModifyContext().GetNodeIDsModified().Contains(Sine.NodeID));
			Undo();
			FMetaSoundNodeInstance Read = ReadNode(Sine.NodeID);
			TestTrue(TEXT("Hide undone"), Read.bCommentVisible && Read.Comment == TEXT("Carrier"));
			Undo();
			Read = ReadNode(Sine.NodeID);
			TestTrue(TEXT("Comment undone"), !Read.bCommentVisible && Read.Comment.IsEmpty());
		});

		It(TEXT("Node comment setters with the current value leave no undo entry"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, Sine.Ref, TEXT("Carrier")); });
			const int32 QueueLength = GetUndoQueueLength();
			ExpectNoRaise([this, &Sine]()
			{
				UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, Sine.Ref, TEXT("Carrier"));
				UMetaSoundEditorSubsystem::SetNodeCommentVisible(MetaSound.Get(), DefaultPage, Sine.Ref, true);
			});
			TestEqual(TEXT("Undo queue length"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("Node comments work on graph output, input template and variable nodes"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			FMetaSoundNodeInstance GetNode;
			ExpectNoRaise([this, &GetNode]() { GetNode = UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, "Count"); });
			for (const FString& Node : { FString(TEXT("Level")), InputNode.Ref, GetNode.Ref })
			{
				ExpectNoRaise([this, &Node]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, Node, TEXT("Note")); });
			}
		});

		It(TEXT("Node comment setters raise on a graph input's own node, an unknown node, a page with no graph, or a preset"), [this]()
		{
			const FString OwnNode = FString::Printf(TEXT("'%s' is the node of graph input '%s', which the editor doesn't draw"), *InputName.ToString(), *InputName.ToString());
			ExpectRaise(FString(TEXT("SetNodeComment: ")) + OwnNode, [this]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, InputName.ToString(), TEXT("Note")); });
			ExpectRaise(FString(TEXT("SetNodeCommentVisible: ")) + OwnNode, [this]() { UMetaSoundEditorSubsystem::SetNodeCommentVisible(MetaSound.Get(), DefaultPage, InputName.ToString(), true); });
			ExpectRaise(TEXT("SetNodeComment: No node 'Missing' on this page"), [this]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, TEXT("Missing"), TEXT("Note")); });
			ExpectRaise(TEXT("SetNodeCommentVisible: No node 'Missing' on this page"), [this]() { UMetaSoundEditorSubsystem::SetNodeCommentVisible(MetaSound.Get(), DefaultPage, TEXT("Missing"), true); });
			const FString NoGraph = FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString());
			ExpectRaise(NoGraph, [this]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), LowPage, TEXT("Level"), TEXT("Note")); });
			ExpectRaise(NoGraph, [this]() { UMetaSoundEditorSubsystem::SetNodeCommentVisible(MetaSound.Get(), LowPage, TEXT("Level"), true); });
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset"), [this]() { UMetaSoundEditorSubsystem::SetNodeComment(Preset.Get(), DefaultPage, TEXT("Level"), TEXT("Note")); });
			ExpectRaise(TEXT("is a preset"), [this]() { UMetaSoundEditorSubsystem::SetNodeCommentVisible(Preset.Get(), DefaultPage, TEXT("Level"), true); });
		});

		It(TEXT("An open editor hides a bubble the document hides"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeComment(MetaSound.Get(), DefaultPage, Sine.Ref, TEXT("Carrier")); });
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			UMetasoundEditorGraphNode* EditorNode = Graph ? FindEditorNode(*Graph, Sine.NodeID) : nullptr;
			if (!TestNotNull(TEXT("Editor node"), EditorNode))
			{
				return;
			}
			TestTrue(TEXT("Editor shows the bubble"), EditorNode->bCommentBubbleVisible);
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeCommentVisible(MetaSound.Get(), DefaultPage, Sine.Ref, false); });
			Metasound::Editor::FGraphBuilder::SynchronizeGraph(AssetBuilder().GetBuilder(), *Graph);
			TestFalse(TEXT("Editor hides the bubble"), EditorNode->bCommentBubbleVisible);
			TestEqual(TEXT("Editor keeps the text"), EditorNode->NodeComment, FString(TEXT("Carrier")));
		});
	});
	Describe(TEXT("MoveNode"), [this]()
	{
		It(TEXT("MoveNode moves a node by Ref or NodeID and GetNodes reads it back"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const TMap<FGuid, FVector2D> LocationsBefore = ReadLocations().FindRef(Sine.NodeID);
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Sine.Ref, FVector2D(800.0, -300.0)); });
			FMetaSoundNodeInstance Read = ReadNode(Sine.NodeID);
			TestEqual(TEXT("Location by Ref"), Read.Location, FVector2D(800.0, -300.0));
			TestTrue(TEXT("Has a location"), Read.bHasLocation);

			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Sine.NodeID.ToString(), FVector2D(-200.0, 150.0)); });
			Read = ReadNode(Sine.NodeID);
			TestEqual(TEXT("Location by NodeID"), Read.Location, FVector2D(-200.0, 150.0));
			TestTrue(TEXT("Still has a location"), Read.bHasLocation);
			const TMap<FGuid, FVector2D> LocationsAfter = ReadLocations().FindRef(Sine.NodeID);
			if (TestEqual(TEXT("One location entry"), LocationsAfter.Num(), 1) && TestEqual(TEXT("One location entry before"), LocationsBefore.Num(), 1))
			{
				TestEqual(TEXT("Same location key"), LocationsAfter.CreateConstIterator()->Key, LocationsBefore.CreateConstIterator()->Key);
			}
		});

		It(TEXT("MoveNode moves a canvas input node and a placed output node"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			PlaceUnplacedNodes();
			const FGuid LevelID = AssetBuilder().GetConstBuilder().FindGraphOutputNode("Level")->GetID();
			ExpectNoRaise([this, &InputNode]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, InputNode.Ref, FVector2D(400.0, 400.0)); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, TEXT("Level"), FVector2D(1000.0, 50.0)); });
			TestEqual(TEXT("Canvas input node location"), ReadNode(InputNode.NodeID).Location, FVector2D(400.0, 400.0));
			TestEqual(TEXT("Output node location"), ReadNode(LevelID).Location, FVector2D(1000.0, 50.0));
		});

		It(TEXT("MoveNode on a second page leaves the Default page's location alone"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), LowPage, Sine.NodeID.ToString(), FVector2D(800.0, -300.0)); });
			const TArray<FMetaSoundNodeInstance> LowNodes = GetNodes(LowPage);
			const FMetaSoundNodeInstance* LowSine = FindListed(LowNodes, Sine.NodeID);
			if (TestNotNull(TEXT("Node on the second page"), LowSine))
			{
				TestEqual(TEXT("Second page location"), LowSine->Location, FVector2D(800.0, -300.0));
			}
			TestEqual(TEXT("Default page location"), ReadNode(Sine.NodeID).Location, Sine.Location);
		});

		It(TEXT("MoveNode marks the node modified and undoes in one step"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			AssetBaseChecked().GetModifyContext().Reset();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Sine.Ref, FVector2D(800.0, -300.0)); });
			TestTrue(TEXT("Marked the node"), AssetBaseChecked().GetConstModifyContext().GetNodeIDsModified().Contains(Sine.NodeID));
			Undo();
			const FMetaSoundNodeInstance Read = ReadNode(Sine.NodeID);
			TestEqual(TEXT("Location after undo"), Read.Location, Sine.Location);
			TestTrue(TEXT("Location kept after undo"), Read.bHasLocation);
		});

		It(TEXT("MoveNode to the current location leaves no undo entry"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			const int32 QueueLength = GetUndoQueueLength();
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Sine.Ref, Sine.Location); });
			TestEqual(TEXT("Undo queue length"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("MoveNode moves the node in an open editor graph"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			UMetasoundEditorGraphNode* EditorNode = Graph ? FindEditorNode(*Graph, Sine.NodeID) : nullptr;
			if (!TestNotNull(TEXT("Editor node"), EditorNode))
			{
				return;
			}
			ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Sine.Ref, FVector2D(800.0, -300.0)); });
			Metasound::Editor::FGraphBuilder::SynchronizeGraph(AssetBuilder().GetBuilder(), *Graph);
			TestEqual(TEXT("Editor node X"), EditorNode->NodePosX, 800);
			TestEqual(TEXT("Editor node Y"), EditorNode->NodePosY, -300);
		});

		It(TEXT("MoveNode raises on a page with no graph"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString()),
				[this]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), LowPage, TEXT("Level"), FVector2D(0.0, 0.0)); });
		});

		It(TEXT("MoveNode raises on an unknown node, listing the page's refs"), [this]()
		{
			AddNode();
			const FString Refs = FString::JoinBy(GetNodes(), TEXT(", "), [](const FMetaSoundNodeInstance& Node) { return Node.Ref; });
			ExpectRaise(FString::Printf(TEXT("MoveNode: No node 'Missing' on this page. Nodes: %s"), *Refs),
				[this]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, TEXT("Missing"), FVector2D(0.0, 0.0)); });
		});

		It(TEXT("MoveNode raises on a non-finite X"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectRaise(TEXT("must be finite"), [this, &Sine]()
			{
				UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Sine.Ref, FVector2D(std::numeric_limits<double>::quiet_NaN(), 0.0));
			});
			TestEqual(TEXT("Location unchanged"), ReadNode(Sine.NodeID).Location, Sine.Location);
		});

		It(TEXT("MoveNode raises on a non-finite Y"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectRaise(TEXT("must be finite"), [this, &Sine]()
			{
				UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Sine.Ref, FVector2D(0.0, std::numeric_limits<double>::infinity()));
			});
			TestEqual(TEXT("Location unchanged"), ReadNode(Sine.NodeID).Location, Sine.Location);
		});

		It(TEXT("MoveNode raises on a finite X or Y outside int32"), [this]()
		{
			const FMetaSoundNodeInstance Sine = AddNode();
			ExpectRaise(TEXT("MoveNode: Location (X=3000000000.000 Y=0.000) is off the canvas. X and Y must be within int32"), [this, &Sine]()
			{
				UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Sine.Ref, FVector2D(3.0e9, 0.0));
			});
			ExpectRaise(TEXT("MoveNode: Location (X=0.000 Y=-3000000000.000) is off the canvas"), [this, &Sine]()
			{
				UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Sine.Ref, FVector2D(0.0, -3.0e9));
			});
			TestEqual(TEXT("Location unchanged"), ReadNode(Sine.NodeID).Location, Sine.Location);
		});

		It(TEXT("MoveNode raises on a graph input's own node"), [this]()
		{
			ExpectRaise(FString::Printf(TEXT("MoveNode: '%s' is the node of graph input '%s', which the editor doesn't draw. Move its canvas input node instead"), *InputName.ToString(), *InputName.ToString()),
				[this]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, InputName.ToString(), FVector2D(0.0, 0.0)); });
		});

		It(TEXT("MoveNode raises on a graph output with no location on the page"), [this]()
		{
			PlaceUnplacedNodes();
			RemoveGraphOutputNode("Level");
			ExpectRaise(TEXT("MoveNode: Graph output 'Level' has no location on page 'Default'. Call AddGraphOutputNode first"),
				[this]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, TEXT("Level"), FVector2D(0.0, 0.0)); });
		});

		It(TEXT("MoveNode raises on another node with no location, naming PlaceUnplacedNodes"), [this]()
		{
			const FGuid UnplacedID = AddSineNode();
			const FMetaSoundNodeInstance Unplaced = ReadNode(UnplacedID);
			TestFalse(TEXT("Unplaced"), Unplaced.bHasLocation);
			ExpectRaise(FString::Printf(TEXT("MoveNode: '%s' has no location on page 'Default', so the editor doesn't draw it. Call PlaceUnplacedNodes first"), *Unplaced.Ref),
				[this, &Unplaced]() { UMetaSoundEditorSubsystem::MoveNode(MetaSound.Get(), DefaultPage, Unplaced.Ref, FVector2D(0.0, 0.0)); });
			TestFalse(TEXT("Still unplaced"), ReadNode(UnplacedID).bHasLocation);
		});
	});
	Describe(TEXT("Interfaces"), [this]()
	{
		const FName Attenuation = Audio::AttenuationInterface::Name;
		const FName SourceInterface = Metasound::Frontend::SourceInterface::GetVersion().Name;
		const FName Mono = Metasound::Engine::OutputFormatMonoInterface::GetVersion().Name;
		const FName Stereo = Metasound::Engine::OutputFormatStereoInterface::GetVersion().Name;
		const FName ChannelAgnostic = Metasound::Engine::OutputFormatChannelAgnosticInterface::GetVersion().Name;

		AfterEach([this]()
		{
			DestroyCreatedAssets();
		});

		It(TEXT("GetMetaSoundInterfaces lists every declared interface, sorted by name"), [this, SourceInterface, Mono]()
		{
			TArray<FMetasoundFrontendVersion> Interfaces;
			ExpectNoRaise([this, &Interfaces]() { Interfaces = UMetaSoundEditorSubsystem::GetMetaSoundInterfaces(MetaSound.Get()); });
			TestTrue(TEXT("Lists the source interface"), Interfaces.ContainsByPredicate([SourceInterface](const FMetasoundFrontendVersion& Version) { return Version.Name == SourceInterface; }));
			TestTrue(TEXT("Lists the output format"), Interfaces.ContainsByPredicate([Mono](const FMetasoundFrontendVersion& Version) { return Version.Name == Mono; }));
			TestTrue(TEXT("Sorted"), Algo::IsSorted(Interfaces, [](const FMetasoundFrontendVersion& A, const FMetasoundFrontendVersion& B) { return A.Name.LexicalLess(B.Name); }));
			TestEqual(TEXT("Every declared interface"), Interfaces.Num(), CastChecked<IMetaSoundDocumentInterface>(MetaSound.Get())->GetConstDocument().Interfaces.Num());
		});

		It(TEXT("GetMetaSoundInterfaces works on a preset"), [this, SourceInterface]()
		{
			CreateSavedPreset();
			ExpectNoRaise([this, SourceInterface]() { TestTrue(TEXT("Preset lists the source interface"), HasInterface(Preset.Get(), SourceInterface)); });
		});

		It(TEXT("AddMetaSoundInterface declares the interface and creates its members"), [this, Attenuation]()
		{
			const FName MemberName = FirstInterfaceInput(Attenuation);
			if (!TestFalse(TEXT("Interface has an input"), MemberName.IsNone()))
			{
				return;
			}
			ExpectNoRaise([this, Attenuation]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), Attenuation); });
			TestTrue(TEXT("Declared"), HasInterface(MetaSound.Get(), Attenuation));
			const FMetaSoundGraphMember Member = ReadInput(MemberName);
			TestEqual(TEXT("Member belongs to the interface"), Member.InterfaceName, Attenuation);
		});

		It(TEXT("RemoveMetaSoundInterface removes the interface and its members"), [this, Attenuation]()
		{
			const FName MemberName = FirstInterfaceInput(Attenuation);
			ExpectNoRaise([this, Attenuation]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), Attenuation); });
			ExpectNoRaise([this, Attenuation]() { UMetaSoundEditorSubsystem::RemoveMetaSoundInterface(MetaSound.Get(), Attenuation); });
			TestFalse(TEXT("Not declared"), HasInterface(MetaSound.Get(), Attenuation));
			TestFalse(TEXT("Member removed"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), MemberName));
		});

		It(TEXT("AddMetaSoundInterface undoes in one step"), [this, Attenuation]()
		{
			const FName MemberName = FirstInterfaceInput(Attenuation);
			ExpectNoRaise([this, Attenuation]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), Attenuation); });
			Undo();
			TestFalse(TEXT("Not declared after undo"), HasInterface(MetaSound.Get(), Attenuation));
			TestFalse(TEXT("Member gone after undo"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), MemberName));
		});

		It(TEXT("AddMetaSoundInterface raises on an unknown or declared interface"), [this, SourceInterface]()
		{
			ExpectRaise(TEXT("AddMetaSoundInterface: No registered MetaSound interface 'Nope'. Call GetAllInterfaces to list the names"),
				[this]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), "Nope"); });
			ExpectRaise(FString::Printf(TEXT("declares interface '%s"), *SourceInterface.ToString()),
				[this, SourceInterface]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), SourceInterface); });
		});

		It(TEXT("AddMetaSoundInterface raises and changes nothing when a member has an interface member's name"), [this, Attenuation]()
		{
			const FName MemberName = FirstInterfaceInput(Attenuation);
			ExpectNoRaise([this, MemberName]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), MemberName, "Int32"); });
			const FString Expected = FString::Printf(TEXT("has graph input '%s' already, and interface '%s' declares the same names. Remove or rename them first"),
				*MemberName.ToString(), *Attenuation.ToString());
			ExpectRaise(Expected, [this, Attenuation]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), Attenuation); });
			TestFalse(TEXT("Not declared"), HasInterface(MetaSound.Get(), Attenuation));
			TestEqual(TEXT("Member kept its type"), ReadInput(MemberName).DataType, FName("Int32"));
		});

		It(TEXT("RemoveMetaSoundInterface undoes in one step"), [this, Attenuation]()
		{
			const FName MemberName = FirstInterfaceInput(Attenuation);
			ExpectNoRaise([this, Attenuation]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), Attenuation); });
			ExpectNoRaise([this, Attenuation]() { UMetaSoundEditorSubsystem::RemoveMetaSoundInterface(MetaSound.Get(), Attenuation); });
			Undo();
			TestTrue(TEXT("Declared after undo"), HasInterface(MetaSound.Get(), Attenuation));
			TestEqual(TEXT("Member back after undo"), ReadInput(MemberName).InterfaceName, Attenuation);
		});

		It(TEXT("RemoveMetaSoundInterface raises on an interface the MetaSound doesn't declare"), [this, Attenuation]()
		{
			ExpectRaise(FString::Printf(TEXT("doesn't declare interface '%s'. Call GetMetaSoundInterfaces to list them"), *Attenuation.ToString()),
				[this, Attenuation]() { UMetaSoundEditorSubsystem::RemoveMetaSoundInterface(MetaSound.Get(), Attenuation); });
		});

		It(TEXT("add and remove raise on an interface the class can't modify"), [this, SourceInterface, Mono, Stereo]()
		{
			ExpectRaise(FString::Printf(TEXT("RemoveMetaSoundInterface: Interface '%s' can't be added to or removed from a MetaSoundSource"), *SourceInterface.ToString()),
				[this, SourceInterface]() { UMetaSoundEditorSubsystem::RemoveMetaSoundInterface(MetaSound.Get(), SourceInterface); });
			ExpectRaise(TEXT("AddMetaSoundInterface: Interface 'MonoSource' can't be added to or removed from a MetaSoundSource"),
				[this]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), "MonoSource"); });
			const FString FormatError = TEXT("A Source's output format interface can't be added or removed. Call SetMetaSoundOutputFormat");
			ExpectRaise(FormatError, [this, Mono]() { UMetaSoundEditorSubsystem::RemoveMetaSoundInterface(MetaSound.Get(), Mono); });
			ExpectRaise(FormatError, [this, Stereo]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), Stereo); });
			TestTrue(TEXT("Source interface kept"), HasInterface(MetaSound.Get(), SourceInterface));
			TestTrue(TEXT("Format kept"), HasInterface(MetaSound.Get(), Mono));
		});

		It(TEXT("add and remove raise on a preset or a locked MetaSound"), [this, Attenuation]()
		{
			WithPublicLock([this, Attenuation]()
			{
				const FString Expected = LockedError(TEXT("graph"));
				ExpectRaise(Expected, [this, Attenuation]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(MetaSound.Get(), Attenuation); });
				ExpectRaise(Expected, [this, Attenuation]() { UMetaSoundEditorSubsystem::RemoveMetaSoundInterface(MetaSound.Get(), Attenuation); });
			});
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset"), [this, Attenuation]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(Preset.Get(), Attenuation); });
			ExpectRaise(TEXT("is a preset"), [this, Attenuation]() { UMetaSoundEditorSubsystem::RemoveMetaSoundInterface(Preset.Get(), Attenuation); });
		});

		It(TEXT("a Patch can add and remove an output format interface"), [this, Stereo]()
		{
			UMetaSoundPatch* Patch = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName()));
			if (!TestNotNull(TEXT("Patch"), Patch))
			{
				return;
			}
			ExpectNoRaise([Patch, Stereo]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(Patch, Stereo); });
			TestTrue(TEXT("Declared"), HasInterface(Patch, Stereo));
			ExpectNoRaise([Patch, Stereo]() { UMetaSoundEditorSubsystem::RemoveMetaSoundInterface(Patch, Stereo); });
			TestFalse(TEXT("Removed"), HasInterface(Patch, Stereo));
		});

		It(TEXT("AddMetaSoundInterface raises on an experimental interface while experimental classes are hidden"), [this, ChannelAgnostic]()
		{
			UMetaSoundPatch* Patch = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName()));
			if (!TestNotNull(TEXT("Patch"), Patch))
			{
				return;
			}
			WithExperimentalClassesHidden([this, Patch, ChannelAgnostic]()
			{
				ExpectRaise(FString::Printf(TEXT("Interface '%s' is experimental, and experimental MetaSound classes are hidden in this editor"), *ChannelAgnostic.ToString()),
					[Patch, ChannelAgnostic]() { UMetaSoundEditorSubsystem::AddMetaSoundInterface(Patch, ChannelAgnostic); });
			});
			TestFalse(TEXT("Not declared"), HasInterface(Patch, ChannelAgnostic));
		});
	});

	Describe(TEXT("Output format"), [this]()
	{
		const FName Mono = Metasound::Engine::OutputFormatMonoInterface::GetVersion().Name;
		const FName Stereo = Metasound::Engine::OutputFormatStereoInterface::GetVersion().Name;

		AfterEach([this]()
		{
			DestroyCreatedAssets();
		});

		It(TEXT("GetMetaSoundOutputFormat reads a Source's format, and a preset's"), [this]()
		{
			ExpectNoRaise([this]() { TestEqual(TEXT("Source is mono"), UMetaSoundEditorSubsystem::GetMetaSoundOutputFormat(MetaSound.Get()), EMetaSoundOutputAudioFormat::Mono); });
			CreateSavedPreset();
			ExpectNoRaise([this]() { TestEqual(TEXT("Preset is mono"), UMetaSoundEditorSubsystem::GetMetaSoundOutputFormat(Preset.Get()), EMetaSoundOutputAudioFormat::Mono); });
		});

		It(TEXT("SetMetaSoundOutputFormat swaps the format interface and conforms the Source"), [this, Mono, Stereo]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundOutputFormat(MetaSound.Get(), EMetaSoundOutputAudioFormat::Stereo); });
			TestEqual(TEXT("Reads stereo"), UMetaSoundEditorSubsystem::GetMetaSoundOutputFormat(MetaSound.Get()), EMetaSoundOutputAudioFormat::Stereo);
			TestTrue(TEXT("Declares stereo"), HasInterface(MetaSound.Get(), Stereo));
			TestFalse(TEXT("Drops mono"), HasInterface(MetaSound.Get(), Mono));
			TestEqual(TEXT("Two channels"), CastChecked<UMetaSoundSource>(MetaSound.Get())->NumChannels, 2);
			const TArray<FMetaSoundGraphMember> Outputs = UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get());
			TestEqual(TEXT("Two stereo outputs"), Outputs.FilterByPredicate([Stereo](const FMetaSoundGraphMember& Output) { return Output.InterfaceName == Stereo; }).Num(), 2);
		});

		It(TEXT("SetMetaSoundOutputFormat undoes in one step"), [this, Mono]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundOutputFormat(MetaSound.Get(), EMetaSoundOutputAudioFormat::Quad); });
			Undo();
			TestEqual(TEXT("Mono after undo"), UMetaSoundEditorSubsystem::GetMetaSoundOutputFormat(MetaSound.Get()), EMetaSoundOutputAudioFormat::Mono);
			TestTrue(TEXT("Declares mono after undo"), HasInterface(MetaSound.Get(), Mono));
		});

		It(TEXT("SetMetaSoundOutputFormat to the current format changes nothing"), [this]()
		{
			const int32 QueueLength = GetUndoQueueLength();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetMetaSoundOutputFormat(MetaSound.Get(), EMetaSoundOutputAudioFormat::Mono); });
			TestEqual(TEXT("No transaction"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("SetMetaSoundOutputFormat raises and changes nothing when an output has a new format member's name"), [this, Mono, Stereo]()
		{
			const FName RightOut = Metasound::Engine::OutputFormatStereoInterface::Outputs::RightOut;
			ExpectNoRaise([this, RightOut]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), RightOut, "Audio"); });
			const FString Expected = FString::Printf(TEXT("has graph output '%s' already, and interface '%s' declares the same names"), *RightOut.ToString(), *Stereo.ToString());
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetMetaSoundOutputFormat(MetaSound.Get(), EMetaSoundOutputAudioFormat::Stereo); });
			TestTrue(TEXT("Still mono"), HasInterface(MetaSound.Get(), Mono));
			TestTrue(TEXT("Output kept"), ReadOutput(RightOut).InterfaceName.IsNone());
		});

		It(TEXT("SetMetaSoundOutputFormat raises on Channel Agnostic while experimental classes are hidden"), [this]()
		{
			WithExperimentalClassesHidden([this]()
			{
				ExpectRaise(TEXT("is experimental, and experimental MetaSound classes are hidden in this editor"),
					[this]() { UMetaSoundEditorSubsystem::SetMetaSoundOutputFormat(MetaSound.Get(), EMetaSoundOutputAudioFormat::ChannelAgnostic); });
			});
			TestEqual(TEXT("Still mono"), UMetaSoundEditorSubsystem::GetMetaSoundOutputFormat(MetaSound.Get()), EMetaSoundOutputAudioFormat::Mono);
		});

		It(TEXT("output format functions raise on a Patch, a preset or a locked Source"), [this]()
		{
			UMetaSoundPatch* Patch = TrackCreated(UMetaSoundEditorSubsystem::CreateMetaSoundPatch(CreateFolder, MakeCreateAssetName()));
			if (TestNotNull(TEXT("Patch"), Patch))
			{
				const FString NotSource = TEXT("is a MetaSoundPatch. Only a MetaSound Source has an output format");
				ExpectRaise(NotSource, [Patch]() { UMetaSoundEditorSubsystem::GetMetaSoundOutputFormat(Patch); });
				ExpectRaise(NotSource, [Patch]() { UMetaSoundEditorSubsystem::SetMetaSoundOutputFormat(Patch, EMetaSoundOutputAudioFormat::Stereo); });
			}
			WithPublicLock([this]()
			{
				ExpectRaise(LockedError(TEXT("graph")), [this]() { UMetaSoundEditorSubsystem::SetMetaSoundOutputFormat(MetaSound.Get(), EMetaSoundOutputAudioFormat::Stereo); });
			});
			CreateSavedPreset();
			ExpectRaise(TEXT("is a preset"), [this]() { UMetaSoundEditorSubsystem::SetMetaSoundOutputFormat(Preset.Get(), EMetaSoundOutputAudioFormat::Stereo); });
		});
	});

	Describe(TEXT("Member names"), [this]()
	{
		It(TEXT("SetGraphInputName renames the input and keeps its nodes, edges and page defaults"), [this]()
		{
			SetDefault(LowPage, 2.0f);
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			const FMetaSoundNodeInstance Sine = AddNode();
			Connect(InputNode.Ref, "Value", Sine.Ref, "Frequency");
			const FGuid MemberNodeID = AssetBuilder().GetConstBuilder().FindGraphInput(InputName)->NodeID;

			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "Volume"); });
			TestFalse(TEXT("Old name gone"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), InputName));
			const FMetasoundFrontendClassInput* Renamed = AssetBuilder().GetConstBuilder().FindGraphInput("Volume");
			if (TestNotNull(TEXT("Renamed input"), Renamed))
			{
				TestEqual(TEXT("Same member"), Renamed->NodeID, MemberNodeID);
			}
			const TArray<FMetaSoundGraphInputPageDefault> Defaults = UMetaSoundEditorSubsystem::GetGraphInputPageDefaults(MetaSound.Get(), "Volume");
			TestEqual(TEXT("Page defaults kept"), Defaults.Num(), 2);
			const FMetaSoundGraphInputPageDefault* LowDefault = Defaults.FindByPredicate([this](const FMetaSoundGraphInputPageDefault& Default) { return Default.PageName == LowPage; });
			if (TestNotNull(TEXT("Low page default kept"), LowDefault))
			{
				TestEqual(TEXT("Low page value kept"), FloatOf(LowDefault->Value), 2.0f);
			}
			const FMetaSoundNodeInstance CanvasNode = ReadNode(InputNode.NodeID);
			TestTrue(TEXT("Canvas node still placed"), CanvasNode.bHasLocation);
			const TArray<FMetaSoundGraphEdge> Edges = GetEdges();
			TestTrue(TEXT("Input still feeds its canvas node"), Edges.ContainsByPredicate([&CanvasNode](const FMetaSoundGraphEdge& Edge) { return Edge.FromNode == TEXT("Volume") && Edge.ToNode == CanvasNode.Ref && Edge.Problem.IsEmpty(); }));
			TestTrue(TEXT("Edge kept"), Edges.ContainsByPredicate([&Sine](const FMetaSoundGraphEdge& Edge) { return Edge.ToNode == Sine.Ref && Edge.ToPin == "Frequency" && Edge.Problem.IsEmpty(); }));
			ResetModifyContext();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), "Volume", "Gain2"); });
			TestTrue(TEXT("Member marked modified"), IsMemberModified(MemberNodeID));
		});

		It(TEXT("SetGraphOutputName renames the output and keeps its edge"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			Connect(InputNode.Ref, "Value", TEXT("Level"), "Level");
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), "Level", "Loudness"); });
			TestFalse(TEXT("Old name gone"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Level"));
			TestTrue(TEXT("New name listed"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Loudness"));
			TestTrue(TEXT("Edge kept"), HasEdge(InputNode.Ref, TEXT("Loudness")));
		});

		It(TEXT("an input and an output may take each other's names"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), "Seed", "Level"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), "Level", InputName); });
			TestTrue(TEXT("Input took the output's name"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "Level"));
			TestTrue(TEXT("Output took the input's name"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), InputName));
		});

		It(TEXT("renaming to the current name does nothing"), [this]()
		{
			const int32 QueueLength = GetUndoQueueLength();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, InputName); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), "Level", "Level"); });
			TestEqual(TEXT("No transaction"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("renames undo in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "Volume"); });
			Undo();
			TestTrue(TEXT("Input name after undo"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), InputName));
			TestFalse(TEXT("New input name gone"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "Volume"));
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), "Level", "Loudness"); });
			Undo();
			TestTrue(TEXT("Output name after undo"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Level"));
		});

		It(TEXT("renames update the editor members"), [this]()
		{
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			if (!Graph)
			{
				return;
			}
			const FGuid InputNodeID = AssetBuilder().GetConstBuilder().FindGraphInput(InputName)->NodeID;
			const FGuid OutputNodeID = AssetBuilder().GetConstBuilder().FindGraphOutput("Level")->NodeID;
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "Volume"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), "Level", "Loudness"); });
			SyncEditorGraph();
			const UMetasoundEditorGraphInput* EditorInput = Graph->FindInput(InputNodeID);
			const UMetasoundEditorGraphOutput* EditorOutput = Graph->FindOutput(OutputNodeID);
			if (TestNotNull(TEXT("Editor input"), EditorInput))
			{
				TestEqual(TEXT("Editor input name"), EditorInput->GetMemberName(), FName("Volume"));
			}
			if (TestNotNull(TEXT("Editor output"), EditorOutput))
			{
				TestEqual(TEXT("Editor output name"), EditorOutput->GetMemberName(), FName("Loudness"));
			}
		});

		It(TEXT("SetGraphInputName re-registers the MetaSound"), [this]()
		{
			TestReregisters(TEXT("SetGraphInputName"), [this]()
			{
				ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "Volume"); });
			});
			FMetasoundFrontendClass RegisteredClass;
			TestNotNull(TEXT("Registered under the new name"), FindRegisteredInput(RegisteredClass, "Volume"));
		});

		It(TEXT("raise on an unknown or interface member"), [this]()
		{
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), "Missing", "Volume"); });
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), "Missing", "Volume"); });
			ExpectRaise(TEXT("'UE.Source.OnPlay' belongs to interface 'UE.Source', which sets its name"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), "UE.Source.OnPlay", "Play"); });
			const FName InterfaceOutput = FindInterfaceOutput();
			if (TestFalse(TEXT("An interface output"), InterfaceOutput.IsNone()))
			{
				ExpectRaise(FString::Printf(TEXT("'%s' belongs to interface"), *InterfaceOutput.ToString()),
					[this, InterfaceOutput]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), InterfaceOutput, "Out"); });
			}
		});

		It(TEXT("raise on a bad new name"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Group.Freq", "Float"); });
			ExpectRaise(TEXT("SetGraphInputName: NewName must not be empty"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, NAME_None); });
			ExpectRaise(TEXT("SetGraphInputName: NewName must not be empty"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "  "); });
			ExpectRaise(TEXT("'Bad,Name' can't be a graph input name"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "Bad,Name"); });
			ExpectRaise(TEXT("has a graph input named 'Seed' already"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "Seed"); });
			ExpectRaise(TEXT("'Seed.Fine' can't use namespace 'Seed': a graph input has that name"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "Seed.Fine"); });
			ExpectRaise(TEXT("'Group' is the namespace of graph input 'Group.Freq'"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "Group"); });
			ExpectRaise(TEXT("'gain' differs from 'Gain' only in case, which a rename can't change"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "gain"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Peak", "Float"); });
			ExpectRaise(TEXT("SetGraphOutputName: NewName must not be empty"), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), "Level", NAME_None); });
			ExpectRaise(TEXT("has a graph output named 'Peak' already"), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), "Level", "Peak"); });
			TestTrue(TEXT("Input kept its name"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), InputName));
			TestTrue(TEXT("Output kept its name"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Level"));
		});

		It(TEXT("raise on a preset or a locked MetaSound"), [this]()
		{
			WithPublicLock([this]()
			{
				ExpectRaise(LockedError(TEXT("graph")), [this]() { UMetaSoundEditorSubsystem::SetGraphInputName(MetaSound.Get(), InputName, "Volume"); });
				ExpectRaise(LockedError(TEXT("graph")), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(MetaSound.Get(), "Level", "Loudness"); });
			});
			CreateSavedPreset();
			const FString Expected = TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited");
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputName(Preset.Get(), InputName, "Volume"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphOutputName(Preset.Get(), "Level", "Loudness"); });
		});
	});

	Describe(TEXT("Constructor flags"), [this]()
	{
		It(TEXT("SetGraphInputIsConstructor sets the flag both ways"), [this]()
		{
			TArray<FMetaSoundPageEdges> Dropped;
			ExpectNoRaise([this, &Dropped]() { Dropped = UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), InputName, true); });
			TestTrue(TEXT("Input is a constructor"), ReadInput(InputName).bIsConstructor);
			TestTrue(TEXT("True drops nothing"), Dropped.IsEmpty());
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), InputName, false); });
			TestFalse(TEXT("Input is not a constructor"), ReadInput(InputName).bIsConstructor);
		});

		It(TEXT("SetGraphOutputIsConstructor sets the flag both ways"), [this]()
		{
			TArray<FMetaSoundPageEdges> Dropped;
			ExpectNoRaise([this, &Dropped]() { Dropped = UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(MetaSound.Get(), "Level", true); });
			TestTrue(TEXT("Output is a constructor"), ReadOutput("Level").bIsConstructor);
			TestTrue(TEXT("Nothing to drop"), Dropped.IsEmpty());
			ExpectNoRaise([this, &Dropped]() { Dropped = UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(MetaSound.Get(), "Level", false); });
			TestFalse(TEXT("Output is not a constructor"), ReadOutput("Level").bIsConstructor);
			TestTrue(TEXT("False drops nothing"), Dropped.IsEmpty());
		});

		It(TEXT("SetGraphInputIsConstructor False drops edges into constructor inputs on every page"), [this]()
		{
			constexpr bool bIsConstructorOutput = true;
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Steps", "Int32", bIsConstructorOutput); });
			const FMetaSoundNodeInstance SeedNode = AddGraphInputNode("Seed");
			Connect(SeedNode.Ref, "Value", TEXT("Steps"), "Steps");
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });

			TArray<FMetaSoundPageEdges> Dropped;
			ExpectNoRaise([this, &Dropped]() { Dropped = UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), "Seed", false); });
			if (TestEqual(TEXT("Pages with dropped edges"), Dropped.Num(), 2))
			{
				TestDroppedEdge(Dropped[0], DefaultPage, SeedNode.Ref, TEXT("Steps"));
				TestDroppedEdge(Dropped[1], LowPage, SeedNode.Ref, TEXT("Steps"));
			}
			TestFalse(TEXT("Edge gone"), HasEdge(SeedNode.Ref, TEXT("Steps")));
			TestNotNull(TEXT("Canvas node kept"), FindListed(GetNodes(), SeedNode.NodeID));
		});

		It(TEXT("SetGraphOutputIsConstructor True drops an edge from a non-constructor"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			Connect(InputNode.Ref, "Value", TEXT("Level"), "Level");
			TArray<FMetaSoundPageEdges> Dropped;
			ExpectNoRaise([this, &Dropped]() { Dropped = UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(MetaSound.Get(), "Level", true); });
			if (TestEqual(TEXT("Pages with dropped edges"), Dropped.Num(), 1))
			{
				TestDroppedEdge(Dropped[0], DefaultPage, InputNode.Ref, TEXT("Level"));
			}
			TestFalse(TEXT("Edge gone"), HasEdge(InputNode.Ref, TEXT("Level")));
		});

		It(TEXT("setting the current state does nothing"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Go", "Trigger"); });
			const int32 QueueLength = GetUndoQueueLength();
			TArray<FMetaSoundPageEdges> Dropped;
			ExpectNoRaise([this, &Dropped]() { Dropped = UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), "Seed", true); });
			TestTrue(TEXT("Nothing dropped"), Dropped.IsEmpty());
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(MetaSound.Get(), "Level", false); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), "Go", false); });
			TestEqual(TEXT("Undo queue length"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("SetGraphInputIsConstructor undoes in one step, edges included"), [this]()
		{
			constexpr bool bIsConstructorOutput = true;
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Steps", "Int32", bIsConstructorOutput); });
			const FMetaSoundNodeInstance SeedNode = AddGraphInputNode("Seed");
			Connect(SeedNode.Ref, "Value", TEXT("Steps"), "Steps");
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), "Seed", false); });
			Undo();
			TestTrue(TEXT("Constructor after undo"), ReadInput("Seed").bIsConstructor);
			TestTrue(TEXT("Edge after undo"), HasEdge(SeedNode.Ref, TEXT("Steps")));
		});

		It(TEXT("SetGraphOutputIsConstructor undoes in one step"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(MetaSound.Get(), "Level", true); });
			Undo();
			TestFalse(TEXT("Reference after undo"), ReadOutput("Level").bIsConstructor);
		});

		It(TEXT("constructor changes update the editor members and re-register"), [this]()
		{
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			if (!Graph)
			{
				return;
			}
			const FGuid InputNodeID = AssetBuilder().GetConstBuilder().FindGraphInput(InputName)->NodeID;
			TestReregisters(TEXT("SetGraphInputIsConstructor"), [this]()
			{
				ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), InputName, true); });
			});
			SyncEditorGraph();
			const UMetasoundEditorGraphInput* EditorInput = Graph->FindInput(InputNodeID);
			if (TestNotNull(TEXT("Editor input"), EditorInput))
			{
				TestEqual(TEXT("Editor access type"), EditorInput->GetVertexAccessType(), EMetasoundFrontendVertexAccessType::Value);
			}
			FMetasoundFrontendClass RegisteredClass;
			const FMetasoundFrontendClassInput* Registered = FindRegisteredInput(RegisteredClass, InputName);
			if (TestNotNull(TEXT("Registered input"), Registered))
			{
				TestEqual(TEXT("Registered access type"), Registered->AccessType, EMetasoundFrontendVertexAccessType::Value);
			}
		});

		It(TEXT("raise before any edit when the member's data type isn't registered"), [this]()
		{
			TScriptInterface<IMetaSoundDocumentInterface> DocInterface(MetaSound.Get());
			FMetasoundFrontendDocument& Document = const_cast<FMetasoundFrontendDocument&>(DocInterface->GetConstDocument());
			FMetasoundFrontendClassInput* Seed = Document.RootGraph.GetDefaultInterface().Inputs.FindByPredicate(
				[](const FMetasoundFrontendClassInput& Input) { return Input.Name == "Seed"; });
			if (!TestNotNull(TEXT("Seed"), Seed))
			{
				return;
			}
			const FName RegisteredType = Seed->TypeName;
			Seed->TypeName = "NoSuchType";
			ON_SCOPE_EXIT { Seed->TypeName = RegisteredType; };

			const int32 QueueLength = GetUndoQueueLength();
			ExpectRaise(TEXT("SetGraphInputIsConstructor: 'Seed' has data type 'NoSuchType', which isn't registered, so its node can't change"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), "Seed", false); });
			TestEqual(TEXT("Access unchanged"), Seed->AccessType, EMetasoundFrontendVertexAccessType::Value);
			TestEqual(TEXT("Undo queue length"), GetUndoQueueLength(), QueueLength);
		});

		It(TEXT("raise on True for a type with no constructor form"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Go", "Trigger"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Out", "Audio"); });
			ExpectRaise(TEXT("SetGraphInputIsConstructor: 'Trigger' can't be the data type of a constructor input. Call GetGraphMemberDataTypes"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), "Go", true); });
			ExpectRaise(TEXT("SetGraphOutputIsConstructor: 'Audio' can't be the data type of a constructor output"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(MetaSound.Get(), "Out", true); });
			TestFalse(TEXT("Input unchanged"), ReadInput("Go").bIsConstructor);
			TestFalse(TEXT("Output unchanged"), ReadOutput("Out").bIsConstructor);
		});

		It(TEXT("raise on an unknown or interface member"), [this]()
		{
			ExpectRaise(TEXT("has no graph input 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), "Missing", true); });
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(MetaSound.Get(), "Missing", true); });
			ExpectRaise(TEXT("'UE.Source.OnPlay' belongs to interface 'UE.Source', which sets its constructor flag"),
				[this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), "UE.Source.OnPlay", true); });
			const FName InterfaceOutput = FindInterfaceOutput();
			if (TestFalse(TEXT("An interface output"), InterfaceOutput.IsNone()))
			{
				ExpectRaise(TEXT("which sets its constructor flag"),
					[this, InterfaceOutput]() { UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(MetaSound.Get(), InterfaceOutput, true); });
			}
		});

		It(TEXT("raise on a preset or a locked MetaSound"), [this]()
		{
			WithPublicLock([this]()
			{
				ExpectRaise(LockedError(TEXT("graph")), [this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(MetaSound.Get(), InputName, true); });
				ExpectRaise(LockedError(TEXT("graph")), [this]() { UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(MetaSound.Get(), "Level", true); });
			});
			CreateSavedPreset();
			const FString Expected = TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited");
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphInputIsConstructor(Preset.Get(), InputName, true); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::SetGraphOutputIsConstructor(Preset.Get(), "Level", true); });
		});
	});

	Describe(TEXT("Graph output nodes"), [this]()
	{
		BeforeEach([this]()
		{
			PlaceUnplacedNodes();
		});

		It(TEXT("RemoveGraphOutputNode takes an output's node off the canvas and drops its edges"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			Connect(InputNode.Ref, "Value", TEXT("Level"), "Level");
			const FMetaSoundNodeInstance Level = ReadNode(AssetBuilder().GetConstBuilder().FindGraphOutputNode("Level")->GetID());
			TestTrue(TEXT("Placed before"), Level.bHasLocation);

			RemoveGraphOutputNode("Level");
			const FMetaSoundNodeInstance Removed = ReadNode(Level.NodeID);
			TestFalse(TEXT("No location"), Removed.bHasLocation);
			TestFalse(TEXT("Edge gone"), HasEdge(InputNode.Ref, TEXT("Level")));
			TestTrue(TEXT("Output kept"), HasMember(UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get()), "Level"));
		});

		It(TEXT("AddGraphOutputNode puts the node back on the canvas"), [this]()
		{
			RemoveGraphOutputNode("Level");
			FMetaSoundNodeInstance Added;
			ExpectNoRaise([this, &Added]() { Added = UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Level"); });
			TestEqual(TEXT("The output's node"), Added.NodeID, AssetBuilder().GetConstBuilder().FindGraphOutputNode("Level")->GetID());
			TestTrue(TEXT("Has a location"), Added.bHasLocation);
			TestEqual(TEXT("Ref"), Added.Ref, FString(TEXT("Level")));
			TestTrue(TEXT("Listed with a location"), ReadNode(Added.NodeID).bHasLocation);
		});

		It(TEXT("output node edits undo in one step"), [this]()
		{
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			Connect(InputNode.Ref, "Value", TEXT("Level"), "Level");
			const FGuid LevelID = AssetBuilder().GetConstBuilder().FindGraphOutputNode("Level")->GetID();
			RemoveGraphOutputNode("Level");
			Undo();
			TestTrue(TEXT("Location after undo"), ReadNode(LevelID).bHasLocation);
			TestTrue(TEXT("Edge after undo"), HasEdge(InputNode.Ref, TEXT("Level")));

			RemoveGraphOutputNode("Level");
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Level"); });
			Undo();
			TestFalse(TEXT("No location after undoing the add"), ReadNode(LevelID).bHasLocation);
		});

		It(TEXT("output node edits update the editor graph and re-register"), [this]()
		{
			UMetasoundEditorGraph* Graph = SyncEditorGraph();
			if (!Graph)
			{
				return;
			}
			const FGuid LevelID = AssetBuilder().GetConstBuilder().FindGraphOutputNode("Level")->GetID();
			TestNotNull(TEXT("Editor node before"), FindEditorNode(*Graph, LevelID));
			TestReregisters(TEXT("RemoveGraphOutputNode"), [this]()
			{
				RemoveGraphOutputNode("Level");
			});
			SyncEditorGraph();
			TestNull(TEXT("Editor node after remove"), FindEditorNode(*Graph, LevelID));
			TestReregisters(TEXT("AddGraphOutputNode"), [this]()
			{
				ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Level"); });
			});
			SyncEditorGraph();
			TestNotNull(TEXT("Editor node after add"), FindEditorNode(*Graph, LevelID));
		});

		It(TEXT("Add*Node places only the node it adds, so an output taken off the canvas stays off"), [this]()
		{
			RemoveGraphOutputNode("Level");
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Peak", "Float"); });
			const FGuid LevelID = AssetBuilder().GetConstBuilder().FindGraphOutputNode("Level")->GetID();
			const FGuid PeakID = AssetBuilder().GetConstBuilder().FindGraphOutputNode("Peak")->GetID();

			const FMetaSoundNodeInstance Sine = AddNode();
			TestTrue(TEXT("Added node placed"), Sine.bHasLocation);
			const FMetaSoundNodeInstance InputNode = AddGraphInputNode(InputName);
			TestTrue(TEXT("Added input node placed"), InputNode.bHasLocation);
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddVariableSetNode(MetaSound.Get(), DefaultPage, "Count"); });
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Peak"); });
			TestFalse(TEXT("Removed output still off the canvas"), ReadNode(LevelID).bHasLocation);
			TestTrue(TEXT("Added output placed"), ReadNode(PeakID).bHasLocation);

			PlaceUnplacedNodes();
			TestTrue(TEXT("PlaceUnplacedNodes draws the removed output again"), ReadNode(LevelID).bHasLocation);
		});

		It(TEXT("AddGraphOutputNode on a page with nothing placed ignores the other unplaced outputs"), [this]()
		{
			for (FMetasoundFrontendNode& Node : MutableDefaultGraph().Nodes)
			{
				Node.Style.Display.Locations.Reset();
			}
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Zed", "Float"); });
			const TArray<FName> Others = { "Aa", "Ab", "Ac", "Ad" };
			for (const FName Other : Others)
			{
				ExpectNoRaise([this, Other]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), Other, "Float"); });
			}

			FMetaSoundNodeInstance WithOthers;
			ExpectNoRaise([this, &WithOthers]() { WithOthers = UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Zed"); });
			TestTrue(TEXT("Placed"), WithOthers.bHasLocation);
			for (const FName Other : Others)
			{
				TestFalse(FString::Printf(TEXT("%s still unplaced"), *Other.ToString()), ReadNode(AssetBuilder().GetConstBuilder().FindGraphOutputNode(Other)->GetID()).bHasLocation);
			}

			Undo();
			for (const FName Other : Others)
			{
				ExpectNoRaise([this, Other]() { UMetaSoundEditorSubsystem::RemoveGraphOutput(MetaSound.Get(), Other); });
			}
			FMetaSoundNodeInstance Alone;
			ExpectNoRaise([this, &Alone]() { Alone = UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Zed"); });
			TestEqual(TEXT("Same position as when it is the only output"), WithOthers.Location, Alone.Location);
		});

		It(TEXT("output node edits on another page leave the Default page alone"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddGraphPage(MetaSound.Get(), LowPage); });
			const FGuid LevelID = AssetBuilder().GetConstBuilder().FindGraphOutputNode("Level")->GetID();
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphOutputNode(MetaSound.Get(), LowPage, "Level"); });
			const TArray<FMetaSoundNodeInstance> LowNodes = GetNodes(LowPage);
			const FMetaSoundNodeInstance* LowLevel = FindListed(LowNodes, LevelID);
			if (TestNotNull(TEXT("Low page lists Level"), LowLevel))
			{
				TestFalse(TEXT("Off the Low page's canvas"), LowLevel->bHasLocation);
			}
			TestTrue(TEXT("Still on the Default page's canvas"), ReadNode(LevelID).bHasLocation);

			FMetaSoundNodeInstance Added;
			ExpectNoRaise([this, &Added]() { Added = UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), LowPage, "Level"); });
			TestTrue(TEXT("Back on the Low page's canvas"), Added.bHasLocation);
		});

		It(TEXT("AddGraphOutputNode places the node of an output CreateGraphOutput just made"), [this]()
		{
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphOutput(MetaSound.Get(), "Peak", "Float"); });
			const FGuid PeakID = AssetBuilder().GetConstBuilder().FindGraphOutputNode("Peak")->GetID();
			TestFalse(TEXT("Unplaced after create"), ReadNode(PeakID).bHasLocation);
			FMetaSoundNodeInstance Added;
			ExpectNoRaise([this, &Added]() { Added = UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Peak"); });
			TestEqual(TEXT("The output's node"), Added.NodeID, PeakID);
			TestTrue(TEXT("Placed"), Added.bHasLocation);
		});

		It(TEXT("RemoveGraphOutputNode takes an interface output's node off the canvas unless the interface requires it"), [this]()
		{
			const TArray<FMetaSoundGraphMember> Outputs = UMetaSoundEditorSubsystem::GetGraphOutputs(MetaSound.Get());
			const FName OnFinished = "UE.Source.OneShot.OnFinished";
			if (TestTrue(TEXT("Has On Finished"), HasMember(Outputs, OnFinished)))
			{
				ExpectRaise(TEXT("RemoveGraphOutputNode: Interface 'UE.Source.OneShot' requires graph output 'UE.Source.OneShot.OnFinished' on the canvas"),
					[this, OnFinished]() { UMetaSoundEditorSubsystem::RemoveGraphOutputNode(MetaSound.Get(), DefaultPage, OnFinished); });
			}
			const FMetaSoundGraphMember* Optional = Outputs.FindByPredicate([OnFinished](const FMetaSoundGraphMember& Output) { return !Output.InterfaceName.IsNone() && Output.Name != OnFinished; });
			if (TestNotNull(TEXT("An optional interface output"), Optional))
			{
				RemoveGraphOutputNode(Optional->Name);
			}
		});

		It(TEXT("RemoveGraphOutputNode and AddGraphOutputNode raise on a node already unplaced or placed"), [this]()
		{
			ExpectRaise(TEXT("AddGraphOutputNode: Graph output 'Level' has a node on page 'Default' already. An output has one node per page"),
				[this]() { UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Level"); });
			RemoveGraphOutputNode("Level");
			ExpectRaise(TEXT("RemoveGraphOutputNode: Graph output 'Level' has no node on page 'Default'. Call AddGraphOutputNode to add it"),
				[this]() { UMetaSoundEditorSubsystem::RemoveGraphOutputNode(MetaSound.Get(), DefaultPage, "Level"); });
		});

		It(TEXT("raise on an unknown output or page"), [this]()
		{
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Missing"); });
			ExpectRaise(TEXT("has no graph output 'Missing'"), [this]() { UMetaSoundEditorSubsystem::RemoveGraphOutputNode(MetaSound.Get(), DefaultPage, "Missing"); });
			const FString NoPage = FString::Printf(TEXT("has no graph for page '%s'"), *LowPage.ToString());
			ExpectRaise(NoPage, [this]() { UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), LowPage, "Level"); });
			ExpectRaise(NoPage, [this]() { UMetaSoundEditorSubsystem::RemoveGraphOutputNode(MetaSound.Get(), LowPage, "Level"); });
		});

		It(TEXT("RemoveNode raises on a member's own node and points an output's at RemoveGraphOutputNode"), [this]()
		{
			ExpectRaise(TEXT("'Gain' is the node of graph member 'Gain'. Remove the member instead"),
				[this]() { UMetaSoundEditorSubsystem::RemoveNode(MetaSound.Get(), DefaultPage, TEXT("Gain")); });
			ExpectRaise(TEXT("RemoveNode: 'Level' is the node of graph output 'Level'. Call RemoveGraphOutputNode to take it off the canvas, or RemoveGraphOutput to remove the output"),
				[this]() { UMetaSoundEditorSubsystem::RemoveNode(MetaSound.Get(), DefaultPage, TEXT("Level")); });
			TestTrue(TEXT("Level still placed"), ReadNode(AssetBuilder().GetConstBuilder().FindGraphOutputNode("Level")->GetID()).bHasLocation);
		});

		It(TEXT("raise on a preset or a locked MetaSound"), [this]()
		{
			WithPublicLock([this]()
			{
				ExpectRaise(LockedError(TEXT("graph")), [this]() { UMetaSoundEditorSubsystem::AddGraphOutputNode(MetaSound.Get(), DefaultPage, "Level"); });
				ExpectRaise(LockedError(TEXT("graph")), [this]() { UMetaSoundEditorSubsystem::RemoveGraphOutputNode(MetaSound.Get(), DefaultPage, "Level"); });
			});
			CreateSavedPreset();
			const FString Expected = TEXT("is a preset; its graph is rebuilt from its parent, so it can't be edited");
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::AddGraphOutputNode(Preset.Get(), DefaultPage, "Level"); });
			ExpectRaise(Expected, [this]() { UMetaSoundEditorSubsystem::RemoveGraphOutputNode(Preset.Get(), DefaultPage, "Level"); });
		});
	});

	Describe(TEXT("Registration"), [this]()
	{
		It(TEXT("node and edge edits re-register the MetaSound, as canvas edits do"), [this]()
		{
			FMetaSoundNodeInstance Sine;
			FMetaSoundNodeInstance Gain;
			TestReregisters(TEXT("AddNode"), [this, &Sine]() { Sine = AddNode(); });
			TestReregisters(TEXT("AddGraphInputNode"), [this, &Gain]() { Gain = AddGraphInputNode(InputName); });
			TestReregisters(TEXT("ConnectNodes"), [this, &Gain, &Sine]() { Connect(Gain.Ref, "Value", Sine.Ref, "Frequency"); });
			TestReregisters(TEXT("DisconnectNodes"), [this, &Sine]()
			{
				ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::DisconnectNodes(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency"); });
			});
			TestReregisters(TEXT("SetNodeInputDefault"), [this, &Sine]()
			{
				ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::SetNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency", TEXT("220")); });
			});
			TestReregisters(TEXT("RemoveNodeInputDefault"), [this, &Sine]()
			{
				ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::RemoveNodeInputDefault(MetaSound.Get(), DefaultPage, Sine.Ref, "Frequency"); });
			});
			TestReregisters(TEXT("AddVariableGetNode"), [this]()
			{
				ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::AddVariableGetNode(MetaSound.Get(), DefaultPage, "Count"); });
			});
			TestReregisters(TEXT("RemoveNode"), [this, &Sine]()
			{
				ExpectNoRaise([this, &Sine]() { UMetaSoundEditorSubsystem::RemoveNode(MetaSound.Get(), DefaultPage, Sine.Ref); });
			});
		});

		It(TEXT("input page default edits re-register, so the registered class has the new default"), [this]()
		{
			TestReregisters(TEXT("SetGraphInputPageDefault"), [this]() { SetDefault(DefaultPage, 0.5f); });
			FMetasoundFrontendClass RegisteredClass;
			const FMetasoundFrontendClassInput* Registered = FindRegisteredInput(RegisteredClass, InputName);
			const FMetasoundFrontendLiteral* RegisteredDefault = Registered ? Registered->FindConstDefault(Metasound::Frontend::DefaultPageID) : nullptr;
			float RegisteredValue = 0.0f;
			if (TestTrue(TEXT("Registered default is a float"), RegisteredDefault && RegisteredDefault->TryGet(RegisteredValue)))
			{
				TestEqual(TEXT("Registered default"), RegisteredValue, 0.5f);
			}

			SetDefault(LowPage, 0.25f);
			TestReregisters(TEXT("RemoveGraphInputPageDefault"), [this]()
			{
				ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::RemoveGraphInputPageDefault(MetaSound.Get(), LowPage, InputName); });
			});
		});

		It(TEXT("undo re-registers a MetaSound that has no editor graph"), [this]()
		{
			TestNull(TEXT("No editor graph"), AssetBaseChecked().GetGraph());
			ExpectNoRaise([this]() { UMetaSoundEditorSubsystem::CreateGraphInput(MetaSound.Get(), "Freq", "Float"); });
			FMetasoundFrontendClass RegisteredClass;
			TestNotNull(TEXT("Registered before undo"), FindRegisteredInput(RegisteredClass, "Freq"));
			Undo();
			TestFalse(TEXT("Gone from the document"), HasMember(UMetaSoundEditorSubsystem::GetGraphInputs(MetaSound.Get()), "Freq"));
			TestNull(TEXT("Gone from the registered class"), FindRegisteredInput(RegisteredClass, "Freq"));
		});

		It(TEXT("undo re-registers a MetaSound that has an editor graph"), [this]()
		{
			if (!SyncEditorGraph())
			{
				return;
			}
			AddNode();
			TestReregisters(TEXT("Undo"), [this]() { Undo(); });
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
