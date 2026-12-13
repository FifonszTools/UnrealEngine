// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundConfigurableMathNodeDetailsCustomization.h"

#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "MetasoundBuilderBase.h"
#include "MetasoundDynamicInterfaceNodeConfiguration.h"
#include "MetasoundEditorGraphNode.h"
#include "MetasoundFrontendDocumentBuilder.h"
#include "MetasoundFrontendNodeClassRegistry.h"
#include "MetasoundFrontendRegistryKey.h"
#include "MetasoundNodeConfigurationInline.h"
#include "MetasoundVertex.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "MetasoundExperimentalEditor"

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS

FConfigurableMathNodeConfigurationCustomization::FConfigurableMathNodeConfigurationCustomization(TSharedPtr<IPropertyHandle> InStructProperty, TWeakObjectPtr<UMetasoundEditorGraphNode> InNode)
	: Metasound::Editor::FMetaSoundNodeConfigurationCustomization(InStructProperty, InNode)
{
	using namespace Metasound;
	using namespace Metasound::Experimental;

	if (!GraphNode.IsValid())
	{
		return;
	}

	const FMetaSoundFrontendDocumentBuilder& Builder = GraphNode->GetBuilderChecked().GetConstBuilder();
	const FMetasoundFrontendNode* Node = Builder.FindNode(GraphNode->GetNodeID());
	const FMetasoundFrontendClass* Class = Node ? Builder.FindDependency(Node->ClassID) : nullptr;
	const UScriptStruct* Struct = Node ? Node->Configuration.GetScriptStruct() : nullptr;
	if (!Class || !Struct)
	{
		return;
	}

	for (const FPairing& Pairing : ConfigurableMathNodeOptions::GetPairings(*Struct))
	{
		PairingOptions.Add(MakeShared<FPairing>(Pairing));
	}

	// The operand count's limits come from the registered class interface, so they follow the node definition.
	FClassInterface ClassInterface;
	if (Frontend::INodeClassRegistry::GetChecked().FindClassInterface(Frontend::FNodeClassRegistryKey(Class->Metadata), ClassInterface))
	{
		const FName OperandsName = ConfigurableMathNodeOptions::GetOperandsSubInterfaceName();
		const FSubInterfaceDescription* Description = ClassInterface.GetSubInterfaceDescriptions().FindByPredicate([OperandsName](const FSubInterfaceDescription& InDescription)
		{
			return InDescription.SubInterfaceName == OperandsName;
		});

		if (Description)
		{
			OperandsDescription = *Description;
		}
	}
}

const FMetaSoundDynamicInterfaceNodeConfiguration* FConfigurableMathNodeConfigurationCustomization::FindConfiguration(const FMetasoundFrontendClass*& OutClass) const
{
	OutClass = nullptr;
	if (!GraphNode.IsValid())
	{
		return nullptr;
	}

	const FMetaSoundFrontendDocumentBuilder& Builder = GraphNode->GetBuilderChecked().GetConstBuilder();
	const FMetasoundFrontendNode* Node = Builder.FindNode(GraphNode->GetNodeID());
	OutClass = Node ? Builder.FindDependency(Node->ClassID) : nullptr;
	return OutClass ? Node->Configuration.GetPtr<FMetaSoundDynamicInterfaceNodeConfiguration>() : nullptr;
}

TSharedPtr<FConfigurableMathNodeConfigurationCustomization::FPairing> FConfigurableMathNodeConfigurationCustomization::FindSelectedPairing() const
{
	using namespace Metasound::Experimental;

	const FMetasoundFrontendClass* Class = nullptr;
	const FMetaSoundDynamicInterfaceNodeConfiguration* Configuration = FindConfiguration(Class);
	if (!Configuration)
	{
		return nullptr;
	}

	const FName* Primary = Configuration->VariantSelections.Find(ConfigurableMathNodeOptions::GetPrimaryVariantName());
	const FName* Operand = Configuration->VariantSelections.Find(ConfigurableMathNodeOptions::GetOperandVariantName());
	if (!Primary || !Operand)
	{
		return nullptr;
	}

	const TSharedPtr<FPairing>* Found = PairingOptions.FindByPredicate([Primary, Operand](const TSharedPtr<FPairing>& InOption)
	{
		return InOption->Primary == *Primary && InOption->Operand == *Operand;
	});

	return Found ? *Found : nullptr;
}

uint32 FConfigurableMathNodeConfigurationCustomization::GetNumAdditionalOperands() const
{
	using namespace Metasound::Experimental;

	const FMetasoundFrontendClass* Class = nullptr;
	const FMetaSoundDynamicInterfaceNodeConfiguration* Configuration = FindConfiguration(Class);
	if (Configuration)
	{
		return Configuration->GetSubInterfaceCount(*Class, ConfigurableMathNodeOptions::GetOperandsSubInterfaceName());
	}

	// Only reached if the node goes away while the panel is open. The row exists only when OperandsDescription is set.
	return OperandsDescription.IsSet() ? OperandsDescription->NumDefault : 0;
}

void FConfigurableMathNodeConfigurationCustomization::SetPairing(const FPairing& InPairing)
{
	using namespace Metasound::Editor;
	using namespace Metasound::Experimental;

	if (!GraphNode.IsValid())
	{
		return;
	}

	// Both variants change in one transaction. Setting them one at a time through the data type API could pass through
	// a pairing the node does not support. EditConfiguration ends in SetNodeConfiguration, so the pins follow.
	NodeConfigurationInline::EditConfiguration(*GraphNode,
		FText::Format(LOCTEXT("SetConfigurableMathDataType", "Set Data Type to {0}"), FText::FromName(InPairing.DisplayName)),
		[&InPairing](TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& InOutConfiguration)
		{
			FMetaSoundDynamicInterfaceNodeConfiguration* Configuration = InOutConfiguration.GetMutablePtr<FMetaSoundDynamicInterfaceNodeConfiguration>();
			if (!Configuration)
			{
				return false;
			}

			const FName PrimaryVariantName = ConfigurableMathNodeOptions::GetPrimaryVariantName();
			const FName OperandVariantName = ConfigurableMathNodeOptions::GetOperandVariantName();
			const FName* Primary = Configuration->VariantSelections.Find(PrimaryVariantName);
			const FName* Operand = Configuration->VariantSelections.Find(OperandVariantName);
			if (Primary && Operand && *Primary == InPairing.Primary && *Operand == InPairing.Operand)
			{
				// Unchanged. Returning false cancels the transaction.
				return false;
			}

			Configuration->VariantSelections.Add(PrimaryVariantName, InPairing.Primary);
			Configuration->VariantSelections.Add(OperandVariantName, InPairing.Operand);
			return true;
		});
}

void FConfigurableMathNodeConfigurationCustomization::SetNumAdditionalOperands(uint32 InCount)
{
	using namespace Metasound::Editor;
	using namespace Metasound::Experimental;

	if (GraphNode.IsValid())
	{
		// The same edit as the node's +/- buttons. Clamps to the sub-interface's range and does nothing if the count is unchanged.
		NodeConfigurationInline::SetSubInterfaceCount(*GraphNode, ConfigurableMathNodeOptions::GetOperandsSubInterfaceName(), InCount);
	}
}

void FConfigurableMathNodeConfigurationCustomization::GenerateChildContent(IDetailChildrenBuilder& ChildBuilder)
{
	// Not the base rows: the struct's own properties are the legacy fields, which no longer drive the node.
	if (!PairingOptions.IsEmpty())
	{
		const FText DataTypeLabel = LOCTEXT("ConfigurableMathDataType", "Data Type");

		ChildBuilder.AddCustomRow(DataTypeLabel)
			.NameContent()
			[
				SNew(STextBlock)
				.Text(DataTypeLabel)
				.ToolTipText(LOCTEXT("ConfigurableMathDataTypeTooltip", "Data types of the operands. The output takes the primary operand's type."))
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent()
			[
				SNew(SComboBox<TSharedPtr<FPairing>>)
				.OptionsSource(&PairingOptions)
				.InitiallySelectedItem(FindSelectedPairing())
				// The types can change outside this panel, leaving the combo box's selection stale, so picking that item
				// again must still apply it. SetPairing ignores a pick that matches the node.
				.ReselectionTriggersOnSelectionChanged(true)
				.OnGenerateWidget_Lambda([](TSharedPtr<FPairing> InOption)
				{
					return SNew(STextBlock)
						.Text(FText::FromName(InOption->DisplayName))
						.Font(IDetailLayoutBuilder::GetDetailFont());
				})
				.OnSelectionChanged_Lambda([this](TSharedPtr<FPairing> InOption, ESelectInfo::Type /*InSelectInfo*/)
				{
					if (InOption.IsValid())
					{
						SetPairing(*InOption);
					}
				})
				.Content()
				[
					SNew(STextBlock)
					.Text_Lambda([this]()
					{
						const TSharedPtr<FPairing> Selected = FindSelectedPairing();
						return Selected.IsValid() ? FText::FromName(Selected->DisplayName) : LOCTEXT("ConfigurableMathNoDataType", "None");
					})
					.Font(IDetailLayoutBuilder::GetDetailFont())
				]
			];
	}

	if (OperandsDescription.IsSet())
	{
		const FText OperandsLabel = LOCTEXT("ConfigurableMathNumAdditionalOperands", "Num Additional Operands");

		ChildBuilder.AddCustomRow(OperandsLabel)
			.NameContent()
			[
				SNew(STextBlock)
				.Text(OperandsLabel)
				.ToolTipText(LOCTEXT("ConfigurableMathNumAdditionalOperandsTooltip", "Number of operands after the primary operand, applied in order."))
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			.ValueContent()
			[
				SNew(SSpinBox<uint32>)
				.MinValue(OperandsDescription->Min)
				.MaxValue(OperandsDescription->Max)
				.Delta(1)
				.Value_Lambda([this]()
				{
					// While dragging, the node still holds the old count, since the count is only applied on release.
					return SpinBoxNumAdditionalOperands.Get(GetNumAdditionalOperands());
				})
				.OnBeginSliderMovement_Lambda([this]()
				{
					SpinBoxNumAdditionalOperands = GetNumAdditionalOperands();
				})
				.OnValueChanged_Lambda([this](uint32 InValue)
				{
					// Only during a drag. A typed-in value goes straight to OnValueCommitted.
					if (SpinBoxNumAdditionalOperands.IsSet())
					{
						SpinBoxNumAdditionalOperands = InValue;
					}
				})
				.OnEndSliderMovement_Lambda([this](uint32 /*InValue*/)
				{
					SpinBoxNumAdditionalOperands.Reset();
				})
				.OnValueCommitted_Lambda([this](uint32 InValue, ETextCommit::Type /*InCommitType*/)
				{
					// Cleared here as well as in OnEndSliderMovement, whichever runs first on release.
					SpinBoxNumAdditionalOperands.Reset();
					SetNumAdditionalOperands(InValue);
				})
				.Font(IDetailLayoutBuilder::GetDetailFont())
			];
	}
}

PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#undef LOCTEXT_NAMESPACE
