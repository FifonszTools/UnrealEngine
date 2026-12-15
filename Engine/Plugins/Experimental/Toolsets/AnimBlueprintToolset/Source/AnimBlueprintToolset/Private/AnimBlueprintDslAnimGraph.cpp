// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnimBlueprintDslAnimGraph.h"

#include "AnimGraphEditorUtils.h"
#include "AnimBlueprintDslComments.h"
#include "AnimBlueprintDslErrorCodes.h"
#include "AnimBlueprintDslGraphUtil.h"
#include "AnimBlueprintDslProps.h"
#include "AnimBlueprintDslShared.h"
#include "BlueprintDslGraphExpression.h"
#include "Animation/AnimBlueprint.h"
#include "AnimGraphNode_Base.h"
#include "AnimGraphNode_BlendStackInput.h"
#include "AnimGraphNode_CustomProperty.h"
#include "AnimGraphNode_LinkedAnimGraphBase.h"
#include "AnimGraphNode_LinkedAnimLayer.h"
#include "AnimGraphNode_LinkedInputPose.h"
#include "BlueprintEditorLibrary/BlueprintReferences.h"
#include "AnimGraphNode_Root.h"
#include "AnimGraphNode_StateMachineBase.h"
#include "AnimGraphNode_SaveCachedPose.h"
#include "AnimGraphNode_StateResult.h"
#include "AnimGraphNode_UseCachedPose.h"
#include "AnimationGraphSchema.h"
#include "AnimationStateGraph.h"
#include "AnimationStateMachineGraph.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_Knot.h"
#include "GraphDsl/DslFormArgs.h"
#include "GraphDsl/DslFormatter.h"
#include "GraphDsl/DslNames.h"
#include "GraphDsl/DslValueForms.h"
#include "GraphDsl/GraphDslDomain.h"
#include "GraphDsl/GraphDslLowerKit.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "UObject/StructOnScope.h"
#include "Animation/AnimNodeBase.h"
#include "UObject/UnrealType.h"

namespace UE::GraphDsl::AnimBlueprintDsl
{
	namespace
	{
		const TCHAR* const MachineKeyword = TEXT("Machine");
		// A node that uses a cached pose names the cache, which is unique in the Animation Blueprint, not the node that saves it.
		const TCHAR* const CacheKeyword = TEXT("Cache");
		// A node that saves a pose is named by its cache name, a property of the editor node and not of the anim node.
		const TCHAR* const CacheNameKeyword = TEXT("CacheName");
		// A Call Function node names the function it calls.
		const TCHAR* const FunctionKeyword = TEXT("Function");
		// The editor node, not its anim node struct, keeps the tag that anim node references name.
		const TCHAR* const TagKeyword = TEXT("Tag");

		// The functions the editor node calls as the anim node updates, such as UpdateFunction, which its details panel sets.
		// An input pin of the same name reads under the keyword instead.
		TArray<const FStructProperty*> NodeFunctionProperties(const UAnimGraphNode_Base& Node)
		{
			TArray<const FStructProperty*> Result;
			for (TFieldIterator<FStructProperty> It(Node.GetClass()); It; ++It)
			{
				if (It->Struct == FMemberReference::StaticStruct() && It->HasAnyPropertyFlags(CPF_Edit) && It->HasMetaData(TEXT("FunctionReference"))
					&& Node.FindPin(It->GetFName(), EGPD_Input) == nullptr)
				{
					Result.Add(*It);
				}
			}
			return Result;
		}

		// A function of the Animation Blueprint is spelled by its name, and a library function as Class.Name.
		FString FunctionReferenceText(const FMemberReference& Reference)
		{
			const UClass* Parent = Reference.IsSelfContext() ? nullptr : Reference.GetMemberParentClass();
			return Parent != nullptr ? FString::Printf(TEXT("%s.%s"), *Parent->GetName(), *Reference.GetMemberName().ToString()) : Reference.GetMemberName().ToString();
		}

		// A node's pose output is its output pin of a pose type; most are named Pose, local-to-component is not.
		UEdGraphPin* FindOutputPosePin(const UEdGraphNode& Node)
		{
			for (UEdGraphPin* Pin : Node.Pins)
			{
				if (Pin->Direction == EGPD_Output && IsPosePin(Pin))
				{
					return Pin;
				}
			}
			return nullptr;
		}

		// A Call Function node keeps its function in a private prototype call node. Null on any other node.
		const FObjectProperty* CallPrototypeProperty(const UAnimGraphNode_Base& Node)
		{
			return FindFProperty<FObjectProperty>(Node.GetClass(), TEXT("CallFunctionPrototype"));
		}

		// The function a Call Function node calls, spelled as the Blueprint dialect spells a call to it. Empty when the node calls none.
		FString CalledFunctionOf(const UAnimGraphNode_Base& Node)
		{
			const FObjectProperty* Property = CallPrototypeProperty(Node);
			const UEdGraphNode* Prototype = Property != nullptr ? Cast<UEdGraphNode>(Property->GetObjectPropertyValue_InContainer(&Node)) : nullptr;
			return Prototype != nullptr ? UE::BlueprintReferences::GetNodeReference(*Prototype) : FString();
		}

		// Follows reroute knots back to the pin that really feeds; null when a knot has no single source.
		const UEdGraphPin* ResolveSource(const UEdGraphPin* Pin)
		{
			while (Pin != nullptr)
			{
				const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Pin->GetOwningNode());
				if (Knot == nullptr)
				{
					return Pin;
				}
				const UEdGraphPin* Input = Knot->GetInputPin();
				Pin = (Input != nullptr && Input->LinkedTo.Num() == 1) ? Input->LinkedTo[0] : nullptr;
			}
			return nullptr;
		}

		// A data input a pure expression can feed. The node says which, so a node that shows its pins another way (the properties of a rig or a
		// linked graph) is covered too.
		bool IsDataInput(const UAnimGraphNode_Base& Node, const UEdGraphPin& Pin)
		{
			return Pin.Direction == EGPD_Input && FAnimGraphEditorUtils::CanFeedWithExpression(Node, Pin.PinName);
		}

		// Whether the form reads one of the sub-expression binds by name.
		bool ReadsBindName(const FDslForm& Form, const TSet<FDslName>& BindNames)
		{
			if (Form.Kind == EDslFormKind::List || Form.Kind == EDslFormKind::Array)
			{
				// The first item of a list names the call, which is not a read.
				const bool bHasCallName = Form.Kind == EDslFormKind::List && !Form.Items.IsEmpty() && Form.Items[0].Kind == EDslFormKind::Symbol;
				for (int32 Index = bHasCallName ? 1 : 0; Index < Form.Items.Num(); ++Index)
				{
					if (ReadsBindName(Form.Items[Index], BindNames))
					{
						return true;
					}
				}
				return false;
			}
			return Form.Kind == EDslFormKind::Symbol && !Form.IsKeyword() && BindNames.Contains(FDslName(Form.StringValue));
		}

		FString PinKey(const UEdGraphNode* Node, const FName& PinName)
		{
			return FString::Printf(TEXT("%s|%s"), *Node->GetName(), *PinName.ToString());
		}

		void BreakPoseLinks(UAnimGraphNode_Base* Node)
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (IsPosePin(Pin))
				{
					Pin->BreakAllPinLinks();
				}
			}
		}

		// A property shown as a pin keeps its value in the pin's default, not in the node's struct, so that is where it is read and written.
		// Returns the property and where an instance of the node's struct holds the value: a scalar property, or one element of an array
		// property, whose elements show as pins named <Property>_<Index>. Null when the pin shows no such value, or when the property is
		// outside the dialect (a transient one), whose pin the text spells as a pin literal. With bShownOnly false, also for a pin that is not a data input.
		const FProperty* ShownPinValue(const UAnimGraphNode_Base* Node, const UEdGraphPin* Pin, void* Instance, uint8*& OutValue, bool bShownOnly = true)
		{
			const FStructProperty* NodeProperty = Node->GetFNodeProperty();
			if (NodeProperty == nullptr || (bShownOnly && !IsDataInput(*Node, *Pin)))
			{
				return nullptr;
			}
			if (const FProperty* Property = NodeProperty->Struct->FindPropertyByName(Pin->PinName))
			{
				if (!Props::IsDialectProperty(Property) || CastField<FArrayProperty>(Property) != nullptr || CastField<FSetProperty>(Property) != nullptr
					|| CastField<FMapProperty>(Property) != nullptr)
				{
					return nullptr;
				}
				OutValue = Property->ContainerPtrToValuePtr<uint8>(Instance);
				return Property;
			}
			const FArrayProperty* Array = Pin->PinName.GetNumber() == NAME_NO_NUMBER_INTERNAL ? nullptr
				: CastField<FArrayProperty>(NodeProperty->Struct->FindPropertyByName(FName(Pin->PinName, NAME_NO_NUMBER_INTERNAL)));
			if (Array == nullptr || !Props::IsDialectProperty(Array))
			{
				return nullptr;
			}
			FScriptArrayHelper Elements(Array, Array->ContainerPtrToValuePtr<void>(Instance));
			const int32 Index = NAME_INTERNAL_TO_EXTERNAL(Pin->PinName.GetNumber());
			if (!Elements.IsValidIndex(Index))
			{
				return nullptr;
			}
			OutValue = Elements.GetRawPtr(Index);
			return Array->Inner;
		}

		// The element property when the pin is an element of an array property and is split, else null.
		const FProperty* SplitArrayElement(const UAnimGraphNode_Base* Node, const UEdGraphPin* Pin, void* Instance, uint8*& OutValue)
		{
			const FProperty* Element = Pin->SubPins.IsEmpty() ? nullptr : ShownPinValue(Node, Pin, Instance, OutValue, /*bShownOnly*/ false);
			return Element != nullptr && Element->GetOwner<FArrayProperty>() != nullptr ? Element : nullptr;
		}

		// Whether a property of the dialect holds the value of the pin, alone or as the element <Property>_<Index>.
		// A Blueprint visible property that the details panel cannot edit also shows as a pin, and only that pin holds its value.
		// So does an editable property that the dialect leaves out, such as a transient one.
		bool NodePropertyHoldsPin(const UAnimGraphNode_Base& Node, FName PinName)
		{
			const FStructProperty* NodeProperty = Node.GetFNodeProperty();
			if (NodeProperty == nullptr)
			{
				return false;
			}
			const FProperty* Property = NodeProperty->Struct->FindPropertyByName(PinName);
			Property = Property != nullptr ? Property : CastField<FArrayProperty>(NodeProperty->Struct->FindPropertyByName(FName(PinName, NAME_NO_NUMBER_INTERNAL)));
			return Property != nullptr && Props::IsDialectProperty(Property);
		}

		// Pushes the struct's values into the defaults of the pins that show them, except for the pins in Skip and the pins that are wired.
		// When Only is given, only the pins it names are pushed.
		void PushShownPinDefaults(UAnimGraphNode_Base* Node, const Props::FPropertyTarget& Target, const TSet<FString>& Skip, const TSet<FString>* Only = nullptr)
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				uint8* Value = nullptr;
				const FProperty* Property = ShownPinValue(Node, Pin, Target.Instance, Value);
				// A pin whose property is outside the dialect is a pin literal in the text, so the struct does not set it.
				if (Property == nullptr || !Pin->LinkedTo.IsEmpty() || Skip.Contains(Pin->PinName.ToString())
					|| (Only != nullptr && !Only->Contains(Pin->PinName.ToString())))
				{
					continue;
				}
				const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
				if (ObjectProperty != nullptr && (Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Object || Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Class
					|| Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Interface))
				{
					// Object pins keep their value in DefaultObject, not in the default string.
					GetDefault<UEdGraphSchema_K2>()->SetPinDefaultValueAtConstruction(Pin, FString());
					Pin->DefaultObject = ObjectProperty->GetObjectPropertyValue(Value);
					continue;
				}
				FString Literal;
				FBlueprintEditorUtils::PropertyValueToString_Direct(Property, Value, Literal);
				GetDefault<UEdGraphSchema_K2>()->SetPinDefaultValueAtConstruction(Pin, Literal);
			}
		}

		// Whether an expression can feed Key on this node, including a property the node can show as a pin.
		bool CanTakeExpression(const UAnimGraphNode_Base* Node, const FString& Key)
		{
			return FAnimGraphEditorUtils::CanFeedWithExpression(*Node, FName(*Key, FNAME_Find));
		}

		// Whether Key names a data pin the node has but hides for now. A property of the node can show it, such as the alpha input type
		// for the alpha pins, so the text may turn it on in the same write.
		bool HasHiddenDataPin(const UAnimGraphNode_Base* Node, const FString& Key)
		{
			const UEdGraphPin* Pin = Node->FindPin(FName(*Key, FNAME_Find), EGPD_Input);
			return Pin != nullptr && Pin->bHidden && !UAnimationGraphSchema::IsPosePin(Pin->PinType) && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec;
		}

		// Shows a property's pin on an anim node, so an expression can feed it.
		bool ExposePin(UAnimGraphNode_Base* Node, const FString& PinName)
		{
			return FAnimGraphEditorUtils::ShowExpressionInputPin(*Node, FName(*PinName, FNAME_Find)) != nullptr;
		}

		// A linked anim layer node takes its pins from the layer it names. The layer comes from an interface the Blueprint implements, or is one of its own;
		// the node records which, and the guid of the layer's graph, as the editor does when the layer is chosen. Then its pins are made from it.
		void SetUpLinkedLayer(UAnimBlueprint* Blueprint, UAnimGraphNode_LinkedAnimLayer* LayerNode)
		{
			const FName LayerName = LayerNode->Node.Layer;
			if (LayerName.IsNone())
			{
				return;
			}
			TSubclassOf<UAnimLayerInterface> Interface;
			FGuid LayerGuid;
			for (const FBPInterfaceDescription& Description : Blueprint->ImplementedInterfaces)
			{
				for (const UEdGraph* InterfaceGraph : Description.Graphs)
				{
					if (InterfaceGraph != nullptr && InterfaceGraph->GetFName() == LayerName && Description.Interface != nullptr && Description.Interface->IsChildOf<UAnimLayerInterface>())
					{
						Interface = *Description.Interface;
						LayerGuid = InterfaceGraph->InterfaceGuid;
					}
				}
			}
			LayerNode->Node.Interface = Interface;
			LayerNode->InterfaceGuid = LayerGuid;
			if (Interface == nullptr)
			{
				// A layer of the Blueprint's own has no instance class to override it with.
				LayerNode->Node.InstanceClass = nullptr;
			}
			// The node keeps a reference to the layer's stub function beside its name, which a name alone leaves out of step. It is protected, so it is
			// reached by its property.
			if (const FStructProperty* ReferenceProperty = FindFProperty<FStructProperty>(LayerNode->GetClass(), TEXT("FunctionReference")))
			{
				FMemberReference* Reference = ReferenceProperty->ContainerPtrToValuePtr<FMemberReference>(LayerNode);
				if (UClass* TargetClass = *Interface)
				{
					FGuid FunctionGuid;
					FBlueprintEditorUtils::GetFunctionGuidFromClassByFieldName(FBlueprintEditorUtils::GetMostUpToDateClass(TargetClass), LayerName, FunctionGuid);
					Reference->SetExternalMember(LayerName, TargetClass, FunctionGuid);
				}
				else
				{
					Reference->SetSelfMember(LayerName);
				}
			}
			LayerNode->ReconstructNode();
		}

		// Nodes the graph cannot do without; a write never removes them.
		bool IsSingletonNodeClass(const UClass* Class)
		{
			// A layer's input pose belongs to the interface that declares the layer.
			return Class->IsChildOf(UAnimGraphNode_Root::StaticClass()) || Class->IsChildOf(UAnimGraphNode_StateResult::StaticClass()) || Class->IsChildOf(UAnimGraphNode_LinkedInputPose::StaticClass())
				|| Class->IsChildOf(UAnimGraphNode_BlendStackInput::StaticClass());
		}

		// Root and StateResult accept any animation graph schema, so IsCompatibleWithGraph cannot place them. A state graph's only pose output
		// is its StateResult, and the other singletons, which cast the graph's outer to the Animation Blueprint, cannot be placed in a state graph.
		bool CanAddSingletonNodeTo(const UClass* NodeClass, const UEdGraph* Graph)
		{
			const bool bIsStateResult = NodeClass->IsChildOf(UAnimGraphNode_StateResult::StaticClass());
			return Graph->IsA<UAnimationStateGraph>() == bIsStateResult;
		}

		bool MakeNodeStructTarget(UAnimGraphNode_Base* Node, Props::FPropertyTarget& OutTarget)
		{
			const FStructProperty* NodeProperty = Node->GetFNodeProperty();
			if (NodeProperty == nullptr)
			{
				return false;
			}
			const UObject* ClassDefaults = Node->GetClass()->GetDefaultObject();
			OutTarget.Struct = NodeProperty->Struct;
			OutTarget.Instance = NodeProperty->ContainerPtrToValuePtr<void>(Node);
			OutTarget.Defaults = NodeProperty->ContainerPtrToValuePtr<void>(ClassDefaults);
			OutTarget.Owner = Node;
			return true;
		}

		FDslForm RaiseAnimNode(UAnimGraphNode_Base* Node, const TMap<FString, FDslForm>& PinExpressions, FDiagnostics& Diagnostics, const FString& Context)
		{
			TSet<FName> ConnectedDataPins;
			TArray<FDslForm> Items;
			Items.Add(Values::GraphName(NodeTypeNameFor(Node->GetClass())));

			if (const UAnimGraphNode_StateMachineBase* MachineNode = Cast<UAnimGraphNode_StateMachineBase>(Node))
			{
				if (MachineNode->EditorStateMachineGraph != nullptr)
				{
					Items.Add(Values::KeywordName(MachineKeyword));
					Items.Add(Values::GraphName(MachineNode->EditorStateMachineGraph->GetName()));
				}
			}

			if (const UAnimGraphNode_SaveCachedPose* SaveNode = Cast<UAnimGraphNode_SaveCachedPose>(Node))
			{
				Items.Add(Values::KeywordName(CacheNameKeyword));
				Items.Add(FDslForm::MakeString(SaveNode->CacheName));
			}
			// An argument pin of the same name reads under the keyword instead.
			if (const FString Function = CalledFunctionOf(*Node); !Function.IsEmpty() && Node->FindPin(FunctionKeyword, EGPD_Input) == nullptr)
			{
				Items.Add(Values::KeywordName(FunctionKeyword));
				Items.Add(Values::GraphName(Function));
			}
			if (!Node->GetTag().IsNone() && Node->FindPin(TagKeyword, EGPD_Input) == nullptr)
			{
				Items.Add(Values::KeywordName(TagKeyword));
				Items.Add(FDslForm::MakeString(Node->GetTag().ToString()));
			}
			for (const FStructProperty* Property : NodeFunctionProperties(*Node))
			{
				const FMemberReference* Reference = Property->ContainerPtrToValuePtr<FMemberReference>(Node);
				if (!Reference->GetMemberName().IsNone())
				{
					Items.Add(Values::KeywordName(Property->GetName()));
					Items.Add(Values::GraphName(FunctionReferenceText(*Reference)));
				}
			}
			if (const UAnimGraphNode_UseCachedPose* UseNode = Cast<UAnimGraphNode_UseCachedPose>(Node))
			{
				if (UseNode->SaveCachedPoseNode.IsValid())
				{
					Items.Add(Values::KeywordName(CacheKeyword));
					Items.Add(FDslForm::MakeString(UseNode->SaveCachedPoseNode->CacheName));
				}
			}

			for (const UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin->Direction != EGPD_Input)
				{
					continue;
				}
				// A split pin runs as its sub-pins, which read on their own; its own default is the value from before the split.
				if (!Pin->SubPins.IsEmpty())
				{
					ConnectedDataPins.Add(Pin->PinName);
					continue;
				}
				// A data pin with nothing wired to it can be bound to a property or function, which reads as its own expression.
				if (Pin->LinkedTo.IsEmpty() && (IsPosePin(Pin) || Pin->bHidden || PinExpressions.Find(PinKey(Node, Pin->PinName)) == nullptr))
				{
					continue;
				}
				if (!IsPosePin(Pin))
				{
					if (Pin->bHidden)
					{
						continue;
					}
					// A data pin reads as the expression that feeds it, or as a marker when the dialect cannot spell it.
					const FDslForm* Expression = PinExpressions.Find(PinKey(Node, Pin->PinName));
					Items.Add(Values::KeywordName(Pin->PinName.ToString()));
					Items.Add(Expression != nullptr ? *Expression : MakeOpaque(TEXT("unspellable"), TEXT("the expression could not be read")));
					ConnectedDataPins.Add(Pin->PinName);
					continue;
				}
				const UEdGraphPin* Source = Pin->LinkedTo.Num() == 1 ? ResolveSource(Pin->LinkedTo[0]) : nullptr;
				// A reroute chain that nothing feeds leaves the pose input unconnected, as the compiler sees it.
				if (Source == nullptr && Pin->LinkedTo.Num() == 1)
				{
					continue;
				}
				const UAnimGraphNode_Base* SourceNode = Source != nullptr ? Cast<UAnimGraphNode_Base>(Source->GetOwningNode()) : nullptr;
				if (SourceNode == nullptr || Source != FindOutputPosePin(*SourceNode))
				{
					Diagnostics.Add(ErrorCodes::UnsupportedConnection, EGraphDslErrorKind::Internal,
						FString::Printf(TEXT("pose input '%s' of node '%s' is not fed by exactly one anim node's pose output."),
							*Pin->GetName(), *Node->GetName()), Context);
					continue;
				}
				Items.Add(Values::KeywordName(Pin->GetName()));
				Items.Add(Values::LocalName(BindNameFor(SourceNode)));
			}

			Props::FPropertyTarget Target;
			if (MakeNodeStructTarget(Node, Target))
			{
				// A shown pin's value is its default; read it from a copy of the struct that holds it.
				FStructOnScope Scratch(Target.Struct);
				CastChecked<UScriptStruct>(Target.Struct)->CopyScriptStruct(Scratch.GetStructMemory(), Target.Instance);
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					uint8* Value = nullptr;
					const FProperty* Property = ShownPinValue(Node, Pin, Scratch.GetStructMemory(), Value);
					if (Property != nullptr && Pin->LinkedTo.IsEmpty())
					{
						FBlueprintEditorUtils::PropertyValueFromString_Direct(Property, Pin->GetDefaultAsString(), Value, Node);
					}
					// A split element of an array runs as its sub-pins; the compile copies the default from before the split into the struct.
					else if (const FProperty* Element = SplitArrayElement(Node, Pin, Scratch.GetStructMemory(), Value))
					{
						Element->ClearValue(Value);
					}
				}
				Target.Instance = Scratch.GetStructMemory();
				Props::Read(Target, ConnectedDataPins, Items, Diagnostics,
					FString::Printf(TEXT("%s/%s"), *Context, *BindNameFor(Node)));
			}
			AppendNodeMeta(Node, Items);

			FDslForm Bind = FDslForm::MakeList({
				FDslForm::MakeSymbol(Heads::Bind),
				Values::LocalName(BindNameFor(Node)),
				FDslForm::MakeList(MoveTemp(Items)),
			});
			StampNodeId(Bind, *Node);
			ApplyNodeNote(Node, Bind);
			return Bind;
		}

		// One bind as written: the node call, its keyword pairs and metadata.
		struct FBindSpec
		{
			FString Name;
			const FDslForm* BindForm = nullptr;
			const FDslForm* CallForm = nullptr;
			UClass* NodeClass = nullptr;
			TArray<Props::FKeywordPair> Pairs;
			// Keywords whose value is an expression or a marker: they feed a data pin through the Blueprint dialect.
			TArray<Props::FKeywordPair> PinPairs;
			// The keywords in Pairs whose value is an expression for a pin the node hides until a property written with them shows it.
			TSet<FString> HiddenPinKeys;
			FNodeMeta Meta;
			UAnimGraphNode_Base* Node = nullptr;
			bool bCreated = false;
			// The data pins that were wired when the struct's values were pushed into the pin defaults. They got no value then.
			TSet<FString> WiredPins;
		};

		TArray<FString> NodeTypeSuggestions(const FString& Wanted)
		{
			TArray<FString> Matches;
			const FString Lower = Wanted.ToLower();
			for (const FString& Name : ListAnimNodeTypeNames())
			{
				if (Name.ToLower().Contains(Lower) || Lower.Contains(Name.ToLower()))
				{
					Matches.Add(Name);
				}
			}
			return Matches;
		}

		// A blend list keeps one blend time for each pose, and the runtime indexes the times by the active pose.
		void MatchBlendTimesToPoses(const Props::FPropertyTarget& Target)
		{
			const FArrayProperty* Poses = CastField<FArrayProperty>(Target.Struct->FindPropertyByName(TEXT("BlendPose")));
			const FArrayProperty* Times = CastField<FArrayProperty>(Target.Struct->FindPropertyByName(TEXT("BlendTime")));
			if (Poses == nullptr || Times == nullptr || !Times->Inner->IsA<FFloatProperty>())
			{
				return;
			}
			const int32 PoseCount = FScriptArrayHelper(Poses, Poses->ContainerPtrToValuePtr<void>(Target.Instance)).Num();
			FScriptArrayHelper TimeHelper(Times, Times->ContainerPtrToValuePtr<void>(Target.Instance));
			const int32 OldCount = TimeHelper.Num();
			if (OldCount == PoseCount)
			{
				return;
			}
			// A pose added without a time gets the time the editor gives a pin it adds.
			constexpr float AddedPoseBlendTime = 0.1f;
			TimeHelper.Resize(PoseCount);
			for (int32 Index = OldCount; Index < PoseCount; ++Index)
			{
				*reinterpret_cast<float*>(TimeHelper.GetElementPtr(Index)) = AddedPoseBlendTime;
			}
		}

		UAnimGraphNode_Base* CreatePoseNode(UEdGraph* Graph, UClass* NodeClass, const FString& BindName)
		{
			FName ObjectName(*ObjectNameForBind(BindName, NodeClass));
			if (StaticFindObjectFast(UObject::StaticClass(), Graph, ObjectName) != nullptr)
			{
				ObjectName = NAME_None;
			}
			UAnimGraphNode_Base* Node = NewObject<UAnimGraphNode_Base>(Graph, NodeClass, ObjectName, RF_Transactional);
			Graph->AddNode(Node, /*bFromUI*/ false, /*bSelectNewNode*/ false);
			Node->CreateNewGuid();
			Node->PostPlacedNewNode();
			Node->AllocateDefaultPins();
			return Node;
		}

		// The parameters of a layer: the outputs its nodes name as parameters (its input pose nodes). Expressions read them by their names, as they
		// read a function's parameters.
		TArray<BlueprintDsl::FBlueprintDslExpressionParameter> LayerInputsOf(const UEdGraph* Graph)
		{
			TArray<BlueprintDsl::FBlueprintDslExpressionParameter> Parameters;
			for (UEdGraphNode* GraphNode : Graph->Nodes)
			{
				const UAnimGraphNode_Base* AnimNode = Cast<UAnimGraphNode_Base>(GraphNode);
				if (AnimNode == nullptr)
				{
					continue;
				}
				TArray<UEdGraphPin*> Pins;
				FAnimGraphEditorUtils::GetExpressionParameterPins(*AnimNode, Pins);
				for (const UEdGraphPin* Pin : Pins)
				{
					Parameters.Add(BlueprintDsl::FBlueprintDslExpressionParameter{ GraphNode, Pin->PinName.ToString(), Pin->PinName.ToString() });
				}
			}
			return Parameters;
		}

		// Spells what feeds every data pin of Nodes that is wired or bound. A pin whose wiring the dialect cannot spell reads as a marker, so one
		// such pin does not stop the rest of the graph from reading.
		void RaisePinExpressions(UEdGraph* Graph, const TArray<UAnimGraphNode_Base*>& Nodes, TMap<FString, FDslForm>& OutExpressions, TArray<FDslForm>& OutBinds)
		{
			TArray<BlueprintDsl::FBlueprintDslExpressionInput> ExpressionInputs;
			for (UAnimGraphNode_Base* Node : Nodes)
			{
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					if (!IsDataInput(*Node, *Pin))
					{
						continue;
					}
					if (!Pin->LinkedTo.IsEmpty())
					{
						ExpressionInputs.Add(BlueprintDsl::FBlueprintDslExpressionInput{ Node, Pin->PinName.ToString() });
						continue;
					}
					// A pin with nothing wired to it can be bound to a property or function instead.
					FDslForm BoundForm;
					if (TryMakeBoundForm(*Node, Pin->PinName, BoundForm))
					{
						OutExpressions.Add(PinKey(Node, Pin->PinName), MoveTemp(BoundForm));
					}
					// No property of the dialect holds the literal of a pin such as an argument of a called function, so the pin's default is its value.
					else if (!Pin->bHidden && !Pin->bOrphanedPin && !Pin->DoesDefaultValueMatchAutogenerated() && !NodePropertyHoldsPin(*Node, Pin->PinName))
					{
						ExpressionInputs.Add(BlueprintDsl::FBlueprintDslExpressionInput{ Node, Pin->PinName.ToString() });
					}
				}
			}
			if (ExpressionInputs.IsEmpty())
			{
				return;
			}
			// One call spells the pins together, and each pin carries its own result.
			FGraphDslError Error;
			BlueprintDsl::RaiseExpressionInputs(*Graph, ExpressionInputs, OutBinds, Error, LayerInputsOf(Graph));
			for (const BlueprintDsl::FBlueprintDslExpressionInput& Input : ExpressionInputs)
			{
				const FString Key = PinKey(Input.Node, FName(*Input.PinName));
				if (Input.bSpelled)
				{
					OutExpressions.Add(Key, Input.Expression);
				}
				else
				{
					OutExpressions.Add(Key, MakeOpaque(TEXT("unspellable"), OneLineOf(Input.Error.Items.IsEmpty() ? Error : Input.Error)));
				}
			}
		}
	}

	void RaiseAnimGraph(UEdGraph* Graph, TArray<FDslForm>& OutBinds, FDiagnostics& Diagnostics)
	{
		const FString Context = Graph->GetName();

		TArray<UAnimGraphNode_Base*> Nodes;
		for (UEdGraphNode* GraphNode : Graph->Nodes)
		{
			if (GraphNode->IsA<UEdGraphNode_Comment>())
			{
				continue;
			}
			if (UAnimGraphNode_Base* AnimNode = Cast<UAnimGraphNode_Base>(GraphNode))
			{
				Nodes.Add(AnimNode);
			}
			// Any other node is a pure node that feeds a pin, which is read as that pin's expression, or a node nothing reads.
		}

		Nodes.Sort([](const UAnimGraphNode_Base& A, const UAnimGraphNode_Base& B)
		{
			return BindNameFor(&A) < BindNameFor(&B);
		});
		// What feeds the data pins is spelled by the Blueprint dialect, and the sub-expressions it shares are bound ahead of the nodes.
		TMap<FString, FDslForm> PinExpressions;
		RaisePinExpressions(Graph, Nodes, PinExpressions, OutBinds);

		// Producers first so a bind never names something defined after it.
		TSet<const UAnimGraphNode_Base*> Emitted;
		TSet<const UAnimGraphNode_Base*> Visiting;
		TFunction<void(UAnimGraphNode_Base*)> Emit;
		Emit = [&Emit, &Emitted, &Visiting, &OutBinds, &Diagnostics, &Context, &PinExpressions](UAnimGraphNode_Base* Node)
		{
			if (Emitted.Contains(Node) || Visiting.Contains(Node))
			{
				return;
			}
			Visiting.Add(Node);
			for (const UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin->Direction == EGPD_Input && IsPosePin(Pin))
				{
					for (const UEdGraphPin* Linked : Pin->LinkedTo)
					{
						const UEdGraphPin* Source = ResolveSource(Linked);
						if (UAnimGraphNode_Base* SourceNode = Source != nullptr ? Cast<UAnimGraphNode_Base>(Source->GetOwningNode()) : nullptr)
						{
							Emit(SourceNode);
						}
					}
				}
			}
			Visiting.Remove(Node);
			Emitted.Add(Node);
			OutBinds.Add(RaiseAnimNode(Node, PinExpressions, Diagnostics, Context));
		};
		for (UAnimGraphNode_Base* Node : Nodes)
		{
			Emit(Node);
		}

		RaiseComments(Graph, [](const UEdGraphNode* Node) { return Node->IsA<UAnimGraphNode_Base>() ? BindNameFor(Node) : FString(); }, OutBinds, Diagnostics);

		// A layer declares the parameters its expressions may read, as a function does.
		const TArray<BlueprintDsl::FBlueprintDslExpressionParameter> LayerInputs = LayerInputsOf(Graph);
		if (!LayerInputs.IsEmpty())
		{
			TArray<FDslForm> Params;
			Params.Add(FDslForm::MakeSymbol(TEXT("params")));
			for (const BlueprintDsl::FBlueprintDslExpressionParameter& Input : LayerInputs)
			{
				const UEdGraphPin* Pin = Input.Node->FindPin(FName(*Input.PinName), EGPD_Output);
				Params.Add(FDslForm::MakeList({ Values::LocalName(Input.Name), FDslForm::MakeSymbol(TEXT(":type")),
					Values::BareOrString(UE::BlueprintReferences::PinTypeToText(Pin->PinType)) }));
			}
			OutBinds.Insert(FDslForm::MakeList(MoveTemp(Params)), 0);
		}
	}

	bool LowerAnimGraph(UEdGraph* Graph, const TArray<const FDslForm*>& BindForms, FDiagnostics& Diagnostics)
	{
		UAnimBlueprint* Blueprint = OwningAnimBlueprint(Graph);
		const FString Context = Graph->GetName();
		if (Blueprint == nullptr)
		{
			Diagnostics.Add(ErrorCodes::MalformedGraph, EGraphDslErrorKind::Internal,
				TEXT("the AnimGraph is not owned by an Animation Blueprint."), Context);
			return false;
		}

		// Parse every bind first so one pass reports all of the text's problems.
		TArray<FBindSpec> Specs;
		TSet<FDslName> BindNames;
		// The names of the node binds, which compare without case because object names do.
		TSet<FString> NodeBindNames;
		TArray<FDslForm> ExpressionBinds;
		TArray<const FDslForm*> CommentForms;
		const FDslForm* ParamsForm = nullptr;
		TSet<FDslName> ExpressionBindNames;
		for (const FDslForm* Form : BindForms)
		{
			if (IsCommentForm(*Form))
			{
				CommentForms.Add(Form);
				continue;
			}
			if (Form->Kind == EDslFormKind::List && Form->Head() == TEXT("params"))
			{
				ParamsForm = Form;
				continue;
			}
			FBindSpec Spec;
			Spec.BindForm = Form;
			if (Form->Head() == Heads::Bind && Form->Items.Num() == 3 && Form->Items[1].Kind == EDslFormKind::List && Form->Items[2].Kind == EDslFormKind::List)
			{
				// (bind (a b) expression): several outputs of one call, bound together.
				ExpressionBinds.Add(*Form);
				for (const FDslForm& Target : Form->Items[1].Items)
				{
					FString TargetName;
					// A (Member name) pair binds the name that follows the member.
					const bool bMemberPair = Target.Kind == EDslFormKind::List && Target.Items.Num() == 2;
					if (Forms::TryNameText(bMemberPair ? Target.Items[1] : Target, TargetName))
					{
						ExpressionBindNames.Add(FDslName(TargetName));
					}
				}
				continue;
			}
			if (Form->Head() != Heads::Bind || Form->Items.Num() != 3 || !Forms::TryNameText(Form->Items[1], Spec.Name)
				|| Form->Items[2].Kind != EDslFormKind::List || Form->Items[2].Items.IsEmpty())
			{
				Diagnostics.Add(ErrorCodes::MalformedBind, EGraphDslErrorKind::BadArgs,
					FString::Printf(TEXT("expected (bind Name (`NodeType` ...)), found %s."), *DescribeForm(*Form)), Context, Form->Line);
				continue;
			}
			if (BindNames.Contains(FDslName(Spec.Name)))
			{
				Diagnostics.Add(ErrorCodes::DuplicateBindName, EGraphDslErrorKind::BadArgs,
					FString::Printf(TEXT("a bind named '%s' appears more than once."), *Spec.Name), Context, Form->Line);
				continue;
			}
			BindNames.Add(FDslName(Spec.Name));
			Spec.CallForm = &Form->Items[2];

			const FString TypeName = Spec.CallForm->Head();
			Spec.NodeClass = FindAnimNodeClass(TypeName);
			if (Spec.NodeClass == nullptr)
			{
				// A CamelCase head with no member separator names an anim node type that does not exist. Anything else is a sub-expression bound
				// ahead of the nodes that read it, written in the Blueprint dialect's grammar.
				if (!TypeName.IsEmpty() && FChar::IsUpper(TypeName[0]) && !TypeName.Contains(TEXT(".")) && !TypeName.Contains(TEXT("|")))
				{
					TArray<FString> Suggestions = NodeTypeSuggestions(TypeName);
					Diagnostics.Add(ErrorCodes::UnknownNodeType, EGraphDslErrorKind::UnresolvedTypes,
						FString::Printf(TEXT("'%s' is not an animation graph node type.%s"), *TypeName,
							Suggestions.IsEmpty() ? TEXT(" Docs lists how to find node types.") : *FString::Printf(TEXT(" Similar: %s"), *NameListText(Suggestions))),
						Context, Form->Line);
					continue;
				}
				ExpressionBinds.Add(*Form);
				ExpressionBindNames.Add(FDslName(Spec.Name));
				continue;
			}
			// The node is named after the bind, with the class prefix in front.
			if (!CheckNameLength(Spec.Name, FCString::Strlen(AnimNodeObjectPrefix), TEXT("a bind name"), Diagnostics, Context, Form->Line))
			{
				continue;
			}
			bool bSameNodeName = false;
			NodeBindNames.Add(Spec.Name, &bSameNodeName);
			if (bSameNodeName)
			{
				Diagnostics.Add(ErrorCodes::DuplicateBindName, EGraphDslErrorKind::BadArgs,
					FString::Printf(TEXT("a bind named '%s' differs only in case from another node bind, and node names ignore case."), *Spec.Name), Context, Form->Line);
				continue;
			}
			if (Props::ParseKeywordPairs(*Spec.CallForm, 1, Spec.Pairs, Diagnostics, FString::Printf(TEXT("%s/%s"), *Context, *Spec.Name))
				&& ExtractNodeMeta(*Spec.CallForm, Form, Spec.Meta, Diagnostics, FString::Printf(TEXT("%s/%s"), *Context, *Spec.Name)))
			{
				Specs.Add(MoveTemp(Spec));
			}
		}
		if (Diagnostics.HasErrors())
		{
			return false;
		}

		// The parameters of a layer cannot be created or changed from text: the section has to name ones the layer has.
		const TArray<BlueprintDsl::FBlueprintDslExpressionParameter> LayerInputs = LayerInputsOf(Graph);
		if (ParamsForm != nullptr)
		{
			for (int32 ParamIndex = 1; ParamIndex < ParamsForm->Items.Num(); ++ParamIndex)
			{
				const FDslForm& Decl = ParamsForm->Items[ParamIndex];
				FString ParamName;
				if (Decl.Kind != EDslFormKind::List || Decl.Items.IsEmpty() || !Forms::TryNameText(Decl.Items[0], ParamName)
					|| !LayerInputs.ContainsByPredicate([&ParamName](const BlueprintDsl::FBlueprintDslExpressionParameter& Input) { return Input.Name == ParamName; }))
				{
					TArray<FString> Known;
					for (const BlueprintDsl::FBlueprintDslExpressionParameter& Input : LayerInputs)
					{
						Known.Add(Input.Name);
					}
					Diagnostics.Add(ErrorCodes::UnknownReference, EGraphDslErrorKind::BadArgs,
						FString::Printf(TEXT("(params ...) names '%s', which is not a parameter of this graph. Parameters: %s"), *ParamName, *NameListText(Known)), Context, Decl.Line);
				}
			}
		}
		for (const FBindSpec& Spec : Specs)
		{
			if (LayerInputs.ContainsByPredicate([&Spec](const BlueprintDsl::FBlueprintDslExpressionParameter& Input) { return Input.Name.Equals(Spec.Name, ESearchCase::IgnoreCase); }))
			{
				Diagnostics.Add(ErrorCodes::DuplicateBindName, EGraphDslErrorKind::BadArgs,
					FString::Printf(TEXT("a bind named '%s' would hide a parameter of this graph."), *Spec.Name), Context, Spec.BindForm->Line);
			}
		}
		if (Diagnostics.HasErrors())
		{
			return false;
		}

		// A graph holds one Root and one input pose, so those are claimed by class alone.
		TArray<UAnimGraphNode_Base*> ExistingNodes;
		for (UEdGraphNode* GraphNode : Graph->Nodes)
		{
			if (UAnimGraphNode_Base* AnimNode = Cast<UAnimGraphNode_Base>(GraphNode))
			{
				ExistingNodes.Add(AnimNode);
			}
		}
		TSet<UAnimGraphNode_Base*> Claimed;
		for (FBindSpec& Spec : Specs)
		{
			for (UAnimGraphNode_Base* Existing : ExistingNodes)
			{
				if (!Claimed.Contains(Existing) && Existing->GetClass() == Spec.NodeClass && BindNameFor(Existing) == Spec.Name)
				{
					Spec.Node = Existing;
					Claimed.Add(Existing);
					break;
				}
			}
		}
		for (FBindSpec& Spec : Specs)
		{
			if (Spec.Node != nullptr || !IsSingletonNodeClass(Spec.NodeClass))
			{
				continue;
			}
			for (UAnimGraphNode_Base* Existing : ExistingNodes)
			{
				if (!Claimed.Contains(Existing) && Existing->GetClass() == Spec.NodeClass)
				{
					Spec.Node = Existing;
					Claimed.Add(Existing);
					const FName Wanted(*ObjectNameForBind(Spec.Name, Spec.NodeClass));
					if (StaticFindObjectFast(UObject::StaticClass(), Graph, Wanted) == nullptr)
					{
						Existing->Rename(*Wanted.ToString(), Graph, REN_DontCreateRedirectors);
					}
					break;
				}
			}
		}

		// A node the text adds has to be one this graph accepts, as when it is placed in the editor. A node that is already there is kept as it is.
		for (const FBindSpec& Spec : Specs)
		{
			if (Spec.Node != nullptr)
			{
				continue;
			}
			const UEdGraphNode* Defaults = Spec.NodeClass->GetDefaultObject<UEdGraphNode>();
			const bool bCanPlace = IsSingletonNodeClass(Spec.NodeClass)
				? CanAddSingletonNodeTo(Spec.NodeClass, Graph)
				: Defaults->IsCompatibleWithGraph(Graph) && Defaults->CanCreateUnderSpecifiedSchema(Graph->GetSchema());
			if (!bCanPlace)
			{
				Diagnostics.Add(ErrorCodes::UnsupportedNode, EGraphDslErrorKind::BadArgs,
					FString::Printf(TEXT("`%s` cannot be placed in graph '%s': this kind of node is not allowed there."), *NodeTypeNameFor(Spec.NodeClass), *Context),
					Context, Spec.BindForm->Line);
			}
		}
		if (Diagnostics.HasErrors())
		{
			return false;
		}

		{
			TArray<BlueprintDsl::FBlueprintDslExpressionInput> Clears;
			for (UAnimGraphNode_Base* Existing : ExistingNodes)
			{
				if (Claimed.Contains(Existing) || IsSingletonNodeClass(Existing->GetClass()))
				{
					continue;
				}
				for (const UEdGraphPin* Pin : Existing->Pins)
				{
					if (IsDataInput(*Existing, *Pin) && !Pin->LinkedTo.IsEmpty())
					{
						Clears.Add(BlueprintDsl::FBlueprintDslExpressionInput{ Existing, Pin->PinName.ToString(), FDslForm(), false });
					}
				}
			}
			if (!Clears.IsEmpty())
			{
				TArray<FString> Warnings;
				FGraphDslError Error;
				if (!BlueprintDsl::LowerExpressionInputs(*Graph, Clears, TArray<FDslForm>(), Warnings, Error))
				{
					Diagnostics.AddError(Error, Context);
					return false;
				}
			}
		}
		Graph->Modify();
		for (UAnimGraphNode_Base* Existing : ExistingNodes)
		{
			if (Claimed.Contains(Existing))
			{
				continue;
			}
			if (IsSingletonNodeClass(Existing->GetClass()))
			{
				Diagnostics.Warnings.Add(FString::Printf(TEXT("%s: the %s node is required and was kept although the text does not mention it."),
					*Context, *NodeTypeNameFor(Existing->GetClass())));
				continue;
			}
			DestroyGraphNode(Existing);
		}

		TArray<UEdGraphNode*> NewNodes;
		for (FBindSpec& Spec : Specs)
		{
			if (Spec.Node == nullptr)
			{
				Spec.Node = CreatePoseNode(Graph, Spec.NodeClass, Spec.Name);
				Spec.bCreated = true;
				NewNodes.Add(Spec.Node);
			}
		}
		for (FBindSpec& Spec : Specs)
		{
			Spec.Node->Modify();
			BreakPoseLinks(Spec.Node);
		}

		struct FPoseLinkRequest
		{
			UEdGraphPin* InputPin = nullptr;
			const FBindSpec* Spec = nullptr;
			Props::FKeywordPair Pair;
		};
		TArray<FPoseLinkRequest> LinkRequests;
		// A keyword whose value is an expression, a marker, or the name of a sub-expression bind, and that names a data pin or a property that
		// can show one, feeds that pin through the Blueprint dialect. The other keywords are properties and pose links.
		for (FBindSpec& Spec : Specs)
		{
			TArray<Props::FKeywordPair> Rest;
			for (const Props::FKeywordPair& Pair : Spec.Pairs)
			{
				const FDslForm& Value = *Pair.Value;
				FString ValueName;
				const bool bNamesExpression = !Value.bExternalName && Forms::TryNameText(Value, ValueName)
						&& (ExpressionBindNames.Contains(FDslName(ValueName))
							|| LayerInputs.ContainsByPredicate([&ValueName](const BlueprintDsl::FBlueprintDslExpressionParameter& Input) { return Input.Name == ValueName; }));
				const bool bMarker = Value.Kind == EDslFormKind::List && Value.Head() == Heads::Opaque;
				// A (map ...) is how a map property is written, even when the node shows that property as a pin.
				const bool bMapValue = Value.Kind == EDslFormKind::List && Value.Head().Equals(TEXT("map"), ESearchCase::CaseSensitive);
				const bool bExpression = bNamesExpression || bMarker || (BlueprintDsl::IsExpressionForm(Value) && !bMapValue);
				// A literal for a pin that no property of the dialect holds, such as an argument of a called function, goes to the pin as well.
				const bool bPinLiteral = !NodePropertyHoldsPin(*Spec.Node, FName(*Pair.Key, FNAME_Find));
				if ((bExpression || bPinLiteral) && CanTakeExpression(Spec.Node, Pair.Key))
				{
					Spec.PinPairs.Add(Pair);
				}
				else
				{
					if ((bExpression || bPinLiteral) && HasHiddenDataPin(Spec.Node, Pair.Key))
					{
						Spec.HiddenPinKeys.Add(Pair.Key);
					}
					Rest.Add(Pair);
				}
			}
			Spec.Pairs = MoveTemp(Rest);
		}
		// A pin or property named twice would silently keep the last, and a value for a split pin would not run (the compile takes its sub-pins).
		for (const FBindSpec& Spec : Specs)
		{
			TSet<FString> Keys;
			for (const TArray<Props::FKeywordPair>* Group : { &Spec.Pairs, &Spec.PinPairs })
			{
				for (const Props::FKeywordPair& Pair : *Group)
				{
					const UEdGraphPin* Pin = Spec.Node->FindPin(FName(*Pair.Key, FNAME_Find), EGPD_Input);
					if (Pin != nullptr && !Pin->SubPins.IsEmpty())
					{
						Diagnostics.Add(ErrorCodes::PinValueRejected, EGraphDslErrorKind::BadArgs,
							FString::Printf(TEXT(":`%s` of '%s' is a split pin; write its sub-pins."), *Pair.Key, *Spec.Name), Context, Pair.Line);
					}
					bool bAlready = false;
					Keys.Add(Pair.Key, &bAlready);
					if (bAlready)
					{
						Diagnostics.Add(ErrorCodes::DuplicateKeyword, EGraphDslErrorKind::BadArgs,
							FString::Printf(TEXT(":`%s` appears more than once on '%s'."), *Pair.Key, *Spec.Name), Context, Pair.Line);
					}
				}
			}
		}
		// An input named <Array>_<Index> of an array of poses grows the array to hold it, and the node makes its pins again.
		for (FBindSpec& Spec : Specs)
		{
			const FStructProperty* NodeProperty = Spec.Node->GetFNodeProperty();
			if (NodeProperty == nullptr)
			{
				continue;
			}
			bool bGrew = false;
			for (const Props::FKeywordPair& Pair : Spec.Pairs)
			{
				int32 Underscore = INDEX_NONE;
				if (!Pair.Key.FindLastChar(TEXT('_'), Underscore) || Underscore <= 0 || Spec.Node->FindPin(FName(*Pair.Key, FNAME_Find), EGPD_Input) != nullptr)
				{
					continue;
				}
				const FString IndexText = Pair.Key.Mid(Underscore + 1);
				constexpr int32 MaxPoseIndex = 63;
				if (IndexText.IsEmpty() || !IndexText.IsNumeric() || IndexText.Len() > 2)
				{
					continue;
				}
				const int32 Index = FCString::Atoi(*IndexText);
				const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(NodeProperty->Struct->FindPropertyByName(FName(*Pair.Key.Left(Underscore), FNAME_Find)));
				const FStructProperty* Element = ArrayProperty != nullptr ? CastField<FStructProperty>(ArrayProperty->Inner) : nullptr;
				if (Element == nullptr || !Element->Struct->IsChildOf(FPoseLinkBase::StaticStruct()) || Index > MaxPoseIndex)
				{
					continue;
				}
				FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(NodeProperty->ContainerPtrToValuePtr<void>(Spec.Node)));
				if (Helper.Num() <= Index)
				{
					Spec.Node->Modify();
					Helper.Resize(Index + 1);
					bGrew = true;
				}
			}
			if (bGrew)
			{
				Spec.Node->ReconstructNode();
			}
		}
		TMap<FDslName, UAnimGraphNode_Base*> NodesByBind;
		for (const FBindSpec& Spec : Specs)
		{
			NodesByBind.Add(FDslName(Spec.Name), Spec.Node);
		}

		// The cache names come first, so a node that uses a cached pose finds the one a later bind saves.
		for (FBindSpec& Spec : Specs)
		{
			UAnimGraphNode_SaveCachedPose* SaveNode = Cast<UAnimGraphNode_SaveCachedPose>(Spec.Node);
			if (SaveNode == nullptr)
			{
				continue;
			}
			const FString SpecContext = FString::Printf(TEXT("%s/%s"), *Context, *Spec.Name);
			for (const Props::FKeywordPair& Pair : Spec.Pairs)
			{
				if (Pair.Key != CacheNameKeyword)
				{
					continue;
				}
				FString CacheName;
				if (!Forms::TryNameText(*Pair.Value, CacheName) || CacheName.IsEmpty())
				{
					Diagnostics.Add(ErrorCodes::MalformedArguments, EGraphDslErrorKind::BadArgs,
						TEXT(":`CacheName` takes the name of the cached pose, for example :`CacheName` \"Locomotion\"."), SpecContext, Pair.Line);
					continue;
				}
				TArray<UEdGraph*> AllGraphs;
				Blueprint->GetAllGraphs(AllGraphs);
				bool bTaken = false;
				for (const UEdGraph* Candidate : AllGraphs)
				{
					for (UEdGraphNode* CandidateNode : Candidate->Nodes)
					{
						const UAnimGraphNode_SaveCachedPose* Other = Cast<UAnimGraphNode_SaveCachedPose>(CandidateNode);
						bTaken |= Other != nullptr && Other != SaveNode && Other->CacheName == CacheName;
					}
				}
				if (bTaken)
				{
					Diagnostics.Add(ErrorCodes::DuplicateBindName, EGraphDslErrorKind::BadArgs,
						FString::Printf(TEXT("a cached pose named '%s' already exists; cache names are unique in an Animation Blueprint."), *CacheName), SpecContext, Pair.Line);
					continue;
				}
				SaveNode->CacheName = CacheName;
			}
		}

		for (FBindSpec& Spec : Specs)
		{
			const FString SpecContext = FString::Printf(TEXT("%s/%s"), *Context, *Spec.Name);
			TArray<Props::FKeywordPair> Unmatched;
			Props::FPropertyTarget Target;
			if (MakeNodeStructTarget(Spec.Node, Target))
			{
				UAnimGraphNode_LinkedAnimLayer* LinkedLayer = Cast<UAnimGraphNode_LinkedAnimLayer>(Spec.Node);
				const FName LayerBefore = LinkedLayer != nullptr ? LinkedLayer->Node.Layer : NAME_None;
				// The properties that can show a hidden pin are written first, and the node is rebuilt so its pins follow them.
				TArray<Props::FKeywordPair> PlainPairs;
				TArray<Props::FKeywordPair> HiddenPairs;
				for (const Props::FKeywordPair& Pair : Spec.Pairs)
				{
					(Spec.HiddenPinKeys.Contains(Pair.Key) ? HiddenPairs : PlainPairs).Add(Pair);
				}
				Props::Write(Target, TSet<FName>(), PlainPairs, Unmatched, Diagnostics, SpecContext);
				// The Read spells a split element of an array at its cleared value, so the text cannot give it another one.
				for (const UEdGraphPin* Pin : Spec.Node->Pins)
				{
					uint8* Value = nullptr;
					const FProperty* Element = SplitArrayElement(Spec.Node, Pin, Target.Instance, Value);
					if (Element == nullptr)
					{
						continue;
					}
					FString Written;
					FString Cleared;
					Element->ExportTextItem_Direct(Written, Value, nullptr, nullptr, PPF_None);
					Element->ClearValue(Value);
					Element->ExportTextItem_Direct(Cleared, Value, nullptr, nullptr, PPF_None);
					const FString ArrayKey = Element->GetOwner<FArrayProperty>()->GetName();
					const Props::FKeywordPair* Pair = PlainPairs.FindByPredicate([&ArrayKey](const Props::FKeywordPair& Candidate) { return Candidate.Key == ArrayKey; });
					if (Pair != nullptr && Written != Cleared)
					{
						Diagnostics.Add(ErrorCodes::PinValueRejected, EGraphDslErrorKind::BadArgs,
							FString::Printf(TEXT(":`%s` of '%s' gives a value to the split pin '%s'; write its sub-pins."), *ArrayKey, *Spec.Name, *Pin->PinName.ToString()),
							SpecContext, Pair->Line);
					}
				}
				MatchBlendTimesToPoses(Target);
				if (!HiddenPairs.IsEmpty())
				{
					// The rebuild can hide a pin that the text does not feed, and the expression behind a hidden pin cannot be cleared.
					// What feeds a pin the text leaves out goes now, while the pin is shown, as it would later.
					TArray<BlueprintDsl::FBlueprintDslExpressionInput> PreClears;
					for (const UEdGraphPin* Pin : Spec.Node->Pins)
					{
						const bool bFed = Spec.PinPairs.ContainsByPredicate([Pin](const Props::FKeywordPair& Fed) { return Fed.Key == Pin->PinName.ToString(); });
						if (IsDataInput(*Spec.Node, *Pin) && !bFed)
						{
							FAnimGraphEditorUtils::ClearPropertyBinding(*Spec.Node, Pin->PinName);
							if (!Pin->LinkedTo.IsEmpty())
							{
								PreClears.Add(BlueprintDsl::FBlueprintDslExpressionInput{ Spec.Node, Pin->PinName.ToString(), FDslForm(), false });
							}
						}
					}
					if (!PreClears.IsEmpty())
					{
						TArray<FString> PreWarnings;
						FGraphDslError PreError;
						if (!BlueprintDsl::LowerExpressionInputs(*Graph, PreClears, TArray<FDslForm>(), PreWarnings, PreError))
						{
							Diagnostics.AddError(PreError, SpecContext);
						}
					}
					Spec.Node->ReconstructNode();
					for (const Props::FKeywordPair& Pair : HiddenPairs)
					{
						if (CanTakeExpression(Spec.Node, Pair.Key))
						{
							Spec.PinPairs.Add(Pair);
						}
						else
						{
							Diagnostics.Add(ErrorCodes::PinValueRejected, EGraphDslErrorKind::ApplyFailed,
								FString::Printf(TEXT("pin '%s' is hidden on this node, so it cannot take an expression. If a property of the node shows it, write that property too."), *Pair.Key),
								SpecContext, Pair.Line);
						}
					}
				}
				TSet<FString> ExpressionKeys;
				for (const Props::FKeywordPair& PinPair : Spec.PinPairs)
				{
					ExpressionKeys.Add(PinPair.Key);
				}
				PushShownPinDefaults(Spec.Node, Target, ExpressionKeys);
				// A wired pin took no value above. The text does not feed it, so its wire is cut below and it needs its value then.
				for (const UEdGraphPin* Pin : Spec.Node->Pins)
				{
					uint8* Value = nullptr;
					if (!Pin->LinkedTo.IsEmpty() && ShownPinValue(Spec.Node, Pin, Target.Instance, Value) != nullptr && !ExpressionKeys.Contains(Pin->PinName.ToString()))
					{
						Spec.WiredPins.Add(Pin->PinName.ToString());
					}
				}
				if (LinkedLayer != nullptr && (Spec.bCreated || LinkedLayer->Node.Layer != LayerBefore))
				{
					SetUpLinkedLayer(Blueprint, LinkedLayer);
				}
			}
			else
			{
				Unmatched = Spec.Pairs;
			}

			const TArray<const FStructProperty*> FunctionProperties = NodeFunctionProperties(*Spec.Node);
			for (const Props::FKeywordPair& Pair : Unmatched)
			{
				// A property written above can make the pin, such as an input of the layer that a new linked layer node names.
				const FName PinName(*Pair.Key, FNAME_Find);
				if (!NodePropertyHoldsPin(*Spec.Node, PinName) && CanTakeExpression(Spec.Node, Pair.Key))
				{
					Spec.PinPairs.Add(Pair);
					continue;
				}
				const FStructProperty* const* FunctionProperty = FunctionProperties.FindByPredicate([&Pair](const FStructProperty* Candidate) { return Candidate->GetName() == Pair.Key; });
				if (Pair.Key == TagKeyword || FunctionProperty != nullptr)
				{
					FMemberReference* Reference = FunctionProperty != nullptr ? (*FunctionProperty)->ContainerPtrToValuePtr<FMemberReference>(Spec.Node) : nullptr;
					FString Text;
					FString ClassName;
					FString FunctionName;
					// A tag can be any name; a function name cannot start or end with the dot that splits a library function from its class.
					const bool bNamed = Forms::TryNameText(*Pair.Value, Text) && !Text.IsEmpty() && (Reference == nullptr || (!Text.StartsWith(TEXT(".")) && !Text.EndsWith(TEXT("."))));
					// The name becomes an FName, so it has to fit in one.
					if (bNamed && !CheckNameLength(Text, 0, TEXT("a tag or function name"), Diagnostics, SpecContext, Pair.Line))
					{
						continue;
					}
					// A reference that the text spells as the node holds it is left as it is, so it keeps its guid.
					if (Reference != nullptr && bNamed && FunctionReferenceText(*Reference) == Text)
					{
						continue;
					}
					const UClass* Library = Reference != nullptr && bNamed && Text.Split(TEXT("."), &ClassName, &FunctionName)
						? FindFirstObject<UClass>(*ClassName, EFindFirstObjectOptions::NativeFirst) : nullptr;
					const UClass* Self = Blueprint->SkeletonGeneratedClass;
					const UFunction* Function = Reference == nullptr ? nullptr
						: Library != nullptr ? Library->FindFunctionByName(*FunctionName) : Self != nullptr ? Self->FindFunctionByName(*Text) : nullptr;
					if (!bNamed || (Reference != nullptr && Function == nullptr))
					{
						Diagnostics.Add(ErrorCodes::MalformedArguments, EGraphDslErrorKind::BadArgs, bNamed
							? FString::Printf(TEXT(":`%s` names `%s`, which is not a function of this Animation Blueprint or of a library class."), *Pair.Key, *Text)
							: FString::Printf(TEXT(":`%s` takes a name: a tag, a function of this Animation Blueprint, or Class.Function for a library function; found %s."), *Pair.Key, *DescribeForm(*Pair.Value)),
							SpecContext, Pair.Line);
					}
					// FName compares ignore case, so a tag that only changes case is compared as text.
					else if (Reference == nullptr && !Spec.Node->GetTag().ToString().Equals(Text, ESearchCase::CaseSensitive))
					{
						// The compiler refuses two nodes with one tag.
						// A node of the text holds the tag its own text gives, so a tag can move from one node to another in one write.
						TArray<UAnimGraphNode_Base*> Tagged;
						FBlueprintEditorUtils::GetAllNodesOfClass(Blueprint, Tagged);
						if (Tagged.ContainsByPredicate([&Specs, &Spec, &Text](const UAnimGraphNode_Base* Other)
							{
								const FBindSpec* Written = Specs.FindByPredicate([Other](const FBindSpec& Candidate) { return Candidate.Node == Other; });
								if (Written == nullptr)
								{
									return Other->GetTag() == FName(*Text);
								}
								if (Written == &Spec)
								{
									return false;
								}
								const Props::FKeywordPair* WrittenTag = Written->Pairs.FindByPredicate([](const Props::FKeywordPair& Candidate) { return Candidate.Key == TagKeyword; });
								FString WrittenText;
								return WrittenTag != nullptr && Forms::TryNameText(*WrittenTag->Value, WrittenText) && FName(*WrittenText) == FName(*Text);
							}))
						{
							Diagnostics.Add(ErrorCodes::DuplicateBindName, EGraphDslErrorKind::BadArgs,
								FString::Printf(TEXT("another node of this Animation Blueprint already has the tag '%s'; tags are unique."), *Text), SpecContext, Pair.Line);
							continue;
						}
						Spec.Node->SetTag(FName(*Text));
					}
					else if (Reference != nullptr)
					{
						// As the details panel does: the reference keeps the guid of the function, and the Blueprint refreshes the extensions that call it.
						Reference->SetFromField<UFunction>(Function, Library == nullptr);
						Blueprint->RequestRefreshExtensions();
					}
					continue;
				}
				// The editor sets the function when it places the node, and the setup is private, so a write keeps the function and changes none.
				if (Pair.Key == FunctionKeyword && CallPrototypeProperty(*Spec.Node) != nullptr)
				{
					const FString Current = CalledFunctionOf(*Spec.Node);
					FString Wanted;
					if (Current.IsEmpty() || !Forms::TryNameText(*Pair.Value, Wanted) || Wanted != Current)
					{
						Diagnostics.Add(ErrorCodes::UnsupportedNode, EGraphDslErrorKind::ApplyFailed,
							FString::Printf(TEXT(":`Function` names the function that this node calls (%s), which a write cannot set or change. Place the node in the editor."),
								Current.IsEmpty() ? TEXT("none yet") : *Current), SpecContext, Pair.Line);
					}
					continue;
				}
				// The name of a cached pose is set for every saving node before the nodes that use one look for it.
				if (Spec.Node->IsA<UAnimGraphNode_SaveCachedPose>() && Pair.Key == CacheNameKeyword)
				{
					continue;
				}
				if (UAnimGraphNode_UseCachedPose* UseNode = Cast<UAnimGraphNode_UseCachedPose>(Spec.Node); UseNode != nullptr && Pair.Key == CacheKeyword)
				{
					FString CacheName;
					if (!Forms::TryNameText(*Pair.Value, CacheName) || CacheName.IsEmpty())
					{
						Diagnostics.Add(ErrorCodes::MalformedArguments, EGraphDslErrorKind::BadArgs,
							TEXT(":`Cache` takes the name of a cached pose, for example :`Cache` \"Locomotion\"."), SpecContext, Pair.Line);
						continue;
					}
					TArray<UEdGraph*> AllGraphs;
					Blueprint->GetAllGraphs(AllGraphs);
					UAnimGraphNode_SaveCachedPose* Saver = nullptr;
					TArray<FString> CacheNames;
					for (const UEdGraph* Candidate : AllGraphs)
					{
						for (UEdGraphNode* CandidateNode : Candidate->Nodes)
						{
							if (UAnimGraphNode_SaveCachedPose* Save = Cast<UAnimGraphNode_SaveCachedPose>(CandidateNode))
							{
								CacheNames.Add(Save->CacheName);
								if (Save->CacheName == CacheName)
								{
									Saver = Save;
								}
							}
						}
					}
					if (Saver == nullptr)
					{
						Diagnostics.Add(ErrorCodes::UnknownReference, EGraphDslErrorKind::BadArgs,
							FString::Printf(TEXT("no SaveCachedPose is named '%s'. Write the graph that holds it first. Caches: %s"), *CacheName, *NameListText(CacheNames)), SpecContext, Pair.Line);
						continue;
					}
					UseNode->SaveCachedPoseNode = Saver;
					// The node keeps the name beside the link, and updates it when it makes its title.
					UseNode->GetNodeTitle(ENodeTitleType::FullTitle);
					continue;
				}
				UAnimGraphNode_StateMachineBase* MachineNode = Cast<UAnimGraphNode_StateMachineBase>(Spec.Node);
				if (MachineNode != nullptr && Pair.Key == MachineKeyword)
				{
					FString MachineName;
					if (!Forms::TryNameText(*Pair.Value, MachineName) || MachineName.IsEmpty())
					{
						Diagnostics.Add(ErrorCodes::MalformedArguments, EGraphDslErrorKind::BadArgs,
							TEXT(":`Machine` takes the name of the state machine, for example :`Machine` `Locomotion`."), SpecContext, Pair.Line);
						continue;
					}
					UEdGraph* MachineGraph = MachineNode->EditorStateMachineGraph;
					if (MachineGraph != nullptr && MachineGraph->GetName() != MachineName)
					{
						// The machine's graph takes the name, so it has to fit in one.
						if (!CheckNameLength(MachineName, 0, TEXT("a state machine name"), Diagnostics, SpecContext, Pair.Line))
						{
							continue;
						}
						const TArray<FEntry> Entries = CollectEntries(Blueprint);
						const FEntry* Clash = FindEntry(Entries, MachineName);
						if (Clash != nullptr && Clash->Graph != MachineGraph)
						{
							Diagnostics.Add(ErrorCodes::DuplicateDocument, EGraphDslErrorKind::BadArgs,
								FString::Printf(TEXT("a graph named '%s' already exists; state machine names must be unique."), *MachineName),
								SpecContext, Pair.Line);
							continue;
						}
						FBlueprintEditorUtils::RenameGraph(MachineGraph, MachineName);
					}
					continue;
				}
				UEdGraphPin* InputPin = Spec.Node->FindPin(FName(*Pair.Key, FNAME_Find), EGPD_Input);
				if (InputPin != nullptr && IsPosePin(InputPin))
				{
					LinkRequests.Add(FPoseLinkRequest{ InputPin, &Spec, Pair });
					continue;
				}
				TArray<FString> PoseInputs;
				for (const UEdGraphPin* Pin : Spec.Node->Pins)
				{
					if (Pin->Direction == EGPD_Input && IsPosePin(Pin))
					{
						PoseInputs.Add(Pin->GetName());
					}
				}
				TArray<FString> Properties;
				for (const FProperty* Property : Props::DialectProperties(Target.Struct, TSet<FName>()))
				{
					Properties.Add(Property->GetName());
				}
				Diagnostics.Add(ErrorCodes::UnknownProperty, EGraphDslErrorKind::Schema,
					FString::Printf(TEXT("`%s` has no pose input or property named '%s'. Pose inputs: %s. Properties: %s"),
						*NodeTypeNameFor(Spec.NodeClass), *Pair.Key, *NameListText(PoseInputs), *NameListText(Properties)),
					SpecContext, Pair.Line);
			}
			// A tag or a function that the text leaves out is cleared, as a property that the text leaves out goes back to its default.
			const auto Mentions = [&Spec](const FString& Key) { return Spec.Pairs.ContainsByPredicate([&Key](const Props::FKeywordPair& Pair) { return Pair.Key == Key; }); };
			if (!Mentions(TagKeyword) && !Spec.Node->GetTag().IsNone() && Spec.Node->FindPin(TagKeyword, EGPD_Input) == nullptr)
			{
				Spec.Node->SetTag(NAME_None);
			}
			for (const FStructProperty* Property : NodeFunctionProperties(*Spec.Node))
			{
				FMemberReference* Reference = Property->ContainerPtrToValuePtr<FMemberReference>(Spec.Node);
				if (!Mentions(Property->GetName()) && !Reference->GetMemberName().IsNone())
				{
					*Reference = FMemberReference();
					Blueprint->RequestRefreshExtensions();
				}
			}
			ApplyNodeMeta(Spec.Node, Spec.Meta);
		}

		const UEdGraphSchema* Schema = Graph->GetSchema();
		// The schema lets a pose output feed one input and drops its earlier link when a second is made, so a second request has to be refused here.
		TMap<const UEdGraphPin*, FString> InputOfOutput;
		for (const FPoseLinkRequest& Request : LinkRequests)
		{
			const FString SpecContext = FString::Printf(TEXT("%s/%s"), *Context, *Request.Spec->Name);
			FString SourceName;
			UAnimGraphNode_Base* const* Source = (!Request.Pair.Value->bExternalName && Forms::TryNameText(*Request.Pair.Value, SourceName))
				? NodesByBind.Find(FDslName(SourceName)) : nullptr;
			if (Source == nullptr)
			{
				Diagnostics.Add(ErrorCodes::UnknownReference, EGraphDslErrorKind::BadArgs,
					FString::Printf(TEXT(":`%s` must name another bind of this graph, found %s."), *Request.Pair.Key, *DescribeForm(*Request.Pair.Value)),
					SpecContext, Request.Pair.Line);
				continue;
			}
			UEdGraphPin* OutputPin = FindOutputPosePin(**Source);
			if (OutputPin == nullptr)
			{
				Diagnostics.Add(ErrorCodes::ConnectFailed, EGraphDslErrorKind::ApplyFailed,
					FString::Printf(TEXT("'%s' has no pose output, so it cannot feed :`%s`."), *SourceName, *Request.Pair.Key),
					SpecContext, Request.Pair.Line);
				continue;
			}
			const FString InputText = FString::Printf(TEXT("%s :`%s`"), *Request.Spec->Name, *Request.Pair.Key);
			if (const FString* FirstInput = InputOfOutput.Find(OutputPin))
			{
				Diagnostics.Add(ErrorCodes::ConnectFailed, EGraphDslErrorKind::ApplyFailed,
					FString::Printf(TEXT("'%s' already feeds %s, and a pose output feeds one pose input. Give :`%s` its own source bind."), *SourceName, **FirstInput, *Request.Pair.Key),
					SpecContext, Request.Pair.Line);
				continue;
			}
			InputOfOutput.Add(OutputPin, InputText);
			if (!Schema->TryCreateConnection(OutputPin, Request.InputPin))
			{
				Diagnostics.Add(ErrorCodes::ConnectFailed, EGraphDslErrorKind::ApplyFailed,
					FString::Printf(TEXT("could not connect '%s' to :`%s`: %s"), *SourceName, *Request.Pair.Key,
						*Schema->CanCreateConnection(OutputPin, Request.InputPin).Message.ToString()),
					SpecContext, Request.Pair.Line);
			}
		}
		if (Diagnostics.HasErrors())
		{
			return false;
		}

		// Nodes the text did not place get a column by distance from the Root node, once the links exist.
		TArray<UEdGraphNode*> Unplaced;
		for (const FBindSpec& Spec : Specs)
		{
			if (Spec.bCreated && !Spec.Meta.bHasPos)
			{
				Unplaced.Add(Spec.Node);
			}
		}
		if (!Unplaced.IsEmpty())
		{
			const UEdGraphNode* Anchor = nullptr;
			for (const FBindSpec& Spec : Specs)
			{
				if (IsSingletonNodeClass(Spec.NodeClass))
				{
					Anchor = Spec.Node;
					break;
				}
			}
			if (Anchor != nullptr)
			{
				LayoutNewNodesLeftOf(Graph, Unplaced, Anchor);
			}
		}
		// What feeds the data pins. Expressions are wired by the Blueprint dialect, a marker leaves its pin as it is, and a pin the text no
		// longer feeds is cleared. When the text spells every data pin as the graph already does, nothing is touched.
		{
			TArray<UAnimGraphNode_Base*> SpecNodes;
			for (const FBindSpec& Spec : Specs)
			{
				SpecNodes.Add(Spec.Node);
			}
			TMap<FString, FDslForm> Current;
			TArray<FDslForm> CurrentBinds;
			RaisePinExpressions(Graph, SpecNodes, Current, CurrentBinds);
			const auto Spelled = [](const FDslForm& Form) { return FDslFormatter::Format(TArray<FDslForm>{ Form }); };
			bool bBindsSame = CurrentBinds.Num() == ExpressionBinds.Num();
			for (int32 Index = 0; bBindsSame && Index < CurrentBinds.Num(); ++Index)
			{
				bBindsSame = Spelled(CurrentBinds[Index]) == Spelled(ExpressionBinds[Index]);
			}
			TArray<BlueprintDsl::FBlueprintDslExpressionInput> ExpressionInputs;
			// Pins that are left alone and read a bind. A bind is written again with the pins that change, so these are written with it.
			TArray<BlueprintDsl::FBlueprintDslExpressionInput> ReadersOfBinds;
			for (FBindSpec& Spec : Specs)
			{
				const FString SpecContext = FString::Printf(TEXT("%s/%s"), *Context, *Spec.Name);
				TSet<FString> Mentioned;
				// The pins whose binding stays: the text binds them, or leaves them as they are. A pin the text gives another value, or leaves out, is not bound any more.
				TSet<FString> KeepsBinding;
				for (const Props::FKeywordPair& Pair : Spec.PinPairs)
				{
					Mentioned.Add(Pair.Key);
					TArray<FString> WantedPath;
					FName WantedContext;
					if (TryReadBoundForm(*Pair.Value, WantedPath, WantedContext))
					{
						KeepsBinding.Add(Pair.Key);
					}
					const FDslForm* CurrentForm = Current.Find(PinKey(Spec.Node, FName(*Pair.Key, FNAME_Find)));
					const bool bCurrentMarker = CurrentForm != nullptr && CurrentForm->Kind == EDslFormKind::List && CurrentForm->Head() == Heads::Opaque;
					const bool bWantedMarker = Pair.Value->Kind == EDslFormKind::List && Pair.Value->Head() == Heads::Opaque;
					if (bWantedMarker)
					{
						KeepsBinding.Add(Pair.Key);
						// A marker leaves an expression this dialect cannot spell as it is, so one has to be wired there.
						if (!bCurrentMarker)
						{
							Diagnostics.Add(ErrorCodes::StaleRule, EGraphDslErrorKind::BadArgs,
								FString::Printf(TEXT(":`%s` is marked (opaque ...), but what feeds it can be read now or is gone. Read again."), *Pair.Key),
								SpecContext, Pair.Line);
						}
						continue;
					}
					if (bCurrentMarker)
					{
						Diagnostics.Add(ErrorCodes::UnsupportedRule, EGraphDslErrorKind::ApplyFailed,
							FString::Printf(TEXT(":`%s` is fed by an expression this dialect cannot spell, so it is not overwritten. Change it in the editor first."), *Pair.Key),
							SpecContext, Pair.Line);
						continue;
					}
					// A pin the text spells as the graph already does is left alone.
					if (bBindsSame && CurrentForm != nullptr && Spelled(*CurrentForm) == Spelled(*Pair.Value))
					{
						KeepsBinding.Add(Pair.Key);
						if (ReadsBindName(*Pair.Value, ExpressionBindNames))
						{
							ReadersOfBinds.Add(BlueprintDsl::FBlueprintDslExpressionInput{ Spec.Node, Pair.Key, *Pair.Value, true });
						}
						continue;
					}
					TArray<FString> BoundPath;
					FName BoundContext;
					if (TryReadBoundForm(*Pair.Value, BoundPath, BoundContext))
					{
						// A property access on its own is the pin's binding: nothing is wired, and what was wired no longer feeds it.
						FString BindError;
						// What was wired to the pin goes first, so the binding does not leave its nodes behind unwired.
						if (!ClearExpressionInput(*Graph, *Spec.Node, Pair.Key, Diagnostics, SpecContext))
						{
							continue;
						}
						if (!FAnimGraphEditorUtils::SetPropertyBinding(*Spec.Node, FName(*Pair.Key, FNAME_Find), BoundPath, BoundContext, BindError))
						{
							Diagnostics.Add(ErrorCodes::MalformedForm, EGraphDslErrorKind::BadArgs,
								FString::Printf(TEXT(":`%s` cannot take that binding: %s."), *Pair.Key, *BindError), SpecContext, Pair.Line);
						}
						continue;
					}
					if (!ExposePin(Spec.Node, Pair.Key))
					{
						Diagnostics.Add(ErrorCodes::UnknownProperty, EGraphDslErrorKind::Schema,
							FString::Printf(TEXT("`%s` has no input pin named '%s' that an expression can feed."), *NodeTypeNameFor(Spec.NodeClass), *Pair.Key),
							SpecContext, Pair.Line);
						continue;
					}
					ExpressionInputs.Add(BlueprintDsl::FBlueprintDslExpressionInput{ Spec.Node, Pair.Key, *Pair.Value, true });
				}
				for (const UEdGraphPin* Pin : Spec.Node->Pins)
				{
					if (IsDataInput(*Spec.Node, *Pin) && !KeepsBinding.Contains(Pin->PinName.ToString()))
					{
						FAnimGraphEditorUtils::ClearPropertyBinding(*Spec.Node, Pin->PinName);
					}
				}
				for (UEdGraphPin* Pin : Spec.Node->Pins)
				{
					if (!IsDataInput(*Spec.Node, *Pin) || Mentioned.Contains(Pin->PinName.ToString()))
					{
						continue;
					}
					if (!Pin->LinkedTo.IsEmpty())
					{
						ExpressionInputs.Add(BlueprintDsl::FBlueprintDslExpressionInput{ Spec.Node, Pin->PinName.ToString(), FDslForm(), false });
					}
					// A literal that the text leaves out goes back to its default, as a property that the text leaves out does.
					// The sub-pins of a split pin are reset too: the compile makes their values into the value of the split pin.
					// A sub-pin goes back to the default of its own type, as the editor's Reset to Default does, not to its part of the parent's default.
					// A pin of a node that links to a class, such as a Control Rig node, starts at the value of that class but goes back to the type default too.
					// Its autogenerated default is the type default, and the editor's Reset to Default and a reconstruct keep that value.
					// Retarget Pose From Mesh makes its pins with no autogenerated default, and a reset would empty them.
					// A Control Rig pin whose type default is empty looks the same, so both keep their value.
					// Linked layer and graph pins always get the type default, so they are reset.
					else if (!Pin->bHidden && !Pin->bOrphanedPin && !NodePropertyHoldsPin(*Spec.Node, Pin->PinName)
						&& !(Pin->AutogeneratedDefaultValue.IsEmpty() && Spec.Node->IsA<UAnimGraphNode_CustomProperty>() && !Spec.Node->IsA<UAnimGraphNode_LinkedAnimGraphBase>())
						&& !Pin->DoesDefaultValueMatchAutogenerated())
					{
						GetDefault<UEdGraphSchema_K2>()->ResetPinToAutogeneratedDefaultValue(Pin, /*bCallModifyCallbacks*/ false);
					}
				}
			}
			if (Diagnostics.HasErrors())
			{
				return false;
			}
			// Writing a bind makes its nodes again, and the old ones go when nothing reads them. A pin left on the old nodes would make a second copy.
			if (ExpressionInputs.ContainsByPredicate([&ExpressionBindNames](const BlueprintDsl::FBlueprintDslExpressionInput& Input) { return Input.bHasExpression && ReadsBindName(Input.Expression, ExpressionBindNames); }))
			{
				ExpressionInputs.Append(ReadersOfBinds);
			}
			if (!ExpressionInputs.IsEmpty())
			{
				TArray<FString> Warnings;
				FGraphDslError Error;
				if (!BlueprintDsl::LowerExpressionInputs(*Graph, ExpressionInputs, ExpressionBinds, Warnings, Error, LayerInputs))
				{
					Diagnostics.AddError(Error, Context);
					return false;
				}
				Diagnostics.Warnings.Append(Warnings);
			}

			// A pin that was wired and is not fed any more takes the value the text gave it, now that its wire is cut.
			for (const FBindSpec& Spec : Specs)
			{
				Props::FPropertyTarget Target;
				if (!Spec.WiredPins.IsEmpty() && MakeNodeStructTarget(Spec.Node, Target))
				{
					PushShownPinDefaults(Spec.Node, Target, TSet<FString>(), &Spec.WiredPins);
				}
			}

			// Reroute knots that no longer feed anything are dropped, pass after pass, so a knot that fed only a dropped knot goes too.
			for (bool bDropped = true; bDropped;)
			{
				bDropped = false;
				for (UEdGraphNode* GraphNode : TArray<UEdGraphNode*>(Graph->Nodes))
				{
					const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(GraphNode);
					if (Knot != nullptr && Knot->GetOutputPin()->LinkedTo.IsEmpty())
					{
						DestroyGraphNode(GraphNode);
						// A knot the destroy leaves in the graph would come back on every pass.
						bDropped |= !Graph->Nodes.Contains(GraphNode);
					}
				}
			}
		}
		return LowerComments(Graph, CommentForms,
			[&NodesByBind](const FString& Name) -> UEdGraphNode*
		{
			UAnimGraphNode_Base* const* Found = NodesByBind.Find(FDslName(Name));
			return Found != nullptr ? *Found : nullptr;
		},
		[](const UEdGraphNode* Node) { return Node->IsA<UAnimGraphNode_Base>() ? BindNameFor(Node) : FString(); }, Diagnostics, Context);
	}
}
