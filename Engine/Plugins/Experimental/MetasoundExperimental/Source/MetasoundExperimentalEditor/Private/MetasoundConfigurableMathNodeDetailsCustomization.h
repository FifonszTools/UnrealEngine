// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Misc/Optional.h"
#include "MetasoundConfigurableMathNodeOptions.h"
#include "MetasoundNodeConfigurationCustomization.h"
#include "MetasoundVertex.h"
#include "Templates/SharedPointer.h"

struct FMetaSoundDynamicInterfaceNodeConfiguration;
struct FMetasoundFrontendClass;

// Details for the configurable math nodes (Add, Subtract, Multiply, Divide). Shows the operand pairing as one Data Type
// and the number of additional operands. Both edit the dynamic interface's VariantSelections and SubInterfaceCounts,
// which the node interface is built from.
class FConfigurableMathNodeConfigurationCustomization : public Metasound::Editor::FMetaSoundNodeConfigurationCustomization
{
public:
	FConfigurableMathNodeConfigurationCustomization(TSharedPtr<IPropertyHandle> InStructProperty, TWeakObjectPtr<UMetasoundEditorGraphNode> InNode);

	virtual void GenerateChildContent(IDetailChildrenBuilder& ChildBuilder) override;

	// GenerateChildContent does not call the base, so FInstancedStructDataDetails::CachedInstanceTypes stays empty and its
	// Tick would regenerate the rows every frame, closing the combo box and dropping spin box edits before they commit. A
	// node's configuration struct never changes, so nothing needs the tick.
	virtual bool RequiresTick() const override { return false; }

private:
	using FPairing = Metasound::Experimental::ConfigurableMathNodeOptions::FPairing;

	// The node's configuration and class, read from the document so the rows follow edits made elsewhere (connections,
	// the title bar type chips, undo).
	const FMetaSoundDynamicInterfaceNodeConfiguration* FindConfiguration(const FMetasoundFrontendClass*& OutClass) const;

	// The option matching the node's variant selections. Null while either variant is unset.
	TSharedPtr<FPairing> FindSelectedPairing() const;

	uint32 GetNumAdditionalOperands() const;

	void SetPairing(const FPairing& InPairing);
	void SetNumAdditionalOperands(uint32 InCount);

	// Built once, since a node's configuration struct does not change. The combo box keeps a pointer to the array.
	TArray<TSharedPtr<FPairing>> PairingOptions;

	// The value under the mouse while the Num Additional Operands spin box is moved, so the spin box can show it before
	// the count is applied on release. Unset otherwise.
	TOptional<uint32> SpinBoxNumAdditionalOperands;

	// The Operands sub-interface from the registered class interface, which holds the operand count's range. Unset if the
	// class has none, in which case the Num Additional Operands row is not shown.
	TOptional<Metasound::FSubInterfaceDescription> OperandsDescription;
};
