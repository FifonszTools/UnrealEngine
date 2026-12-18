// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Write/VerseCodeModelWritePrettyPrinterFixUp.h"

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Math/UnrealMathUtility.h"

#include "uLang/Syntax/VstNode.h"

namespace UE::VerseCodeModel::PrettyPrinterFixUp
{

/** Mirrors the printer's test for a declaration that gets a separator line printed after it. */
static bool PrinterSeparatesAfter(const Verse::Vst::Definition& Definition)
{
	if (Definition.GetOperandLeft()->HasNewLinesAfter())
	{
		return true;
	}

	for (const Verse::Vst::Node* Current = &*Definition.GetOperandRight(); Current;
		Current = Current->GetChildCount() > 0 ? &*Current->GetChildren()[0] : nullptr)
	{
		if (Current->HasNewLinesAfter())
		{
			return true;
		}
	}
	return false;
}

/** Whether the printer prints anything after this node, which is where its pending separator lands. */
static bool IsFollowedInPrintOrder(const Verse::Vst::Node& Node)
{
	for (const Verse::Vst::Node* Current = &Node; Current->HasParent(); Current = Current->GetParent())
	{
		const Verse::Vst::NodeArray& Siblings = Current->GetParent()->GetChildren();
		for (int32 Index = 0; Index + 1 < Siblings.Num(); ++Index)
		{
			if (&*Siblings[Index] == Current)
			{
				return true;
			}
		}
	}
	return false;
}

/**
 * Gathers the nodes whose trailing line breaks the printer emits after Node's last character: Node and the
 * rightmost descendants under it, except clauses, which their owner prints without emitting them. Returns
 * the sum of their line breaks.
 */
static int32 GatherPrintedEnd(Verse::Vst::Node& Node, TArray<Verse::Vst::Node*>& OutChain)
{
	int32 Breaks = 0;
	for (Verse::Vst::TNodePtr<Verse::Vst::Node> Step(Node.GetSharedSelf()); Step; Step = Step->GetRightmostChild())
	{
		if (!Step->IsA<Verse::Vst::Clause>())
		{
			OutChain.Add(&*Step);
			Breaks += Step->NumNewLinesAfter();
		}
	}
	return Breaks;
}

void TrimSeparatorLineBreaks(Verse::Vst::Node& Root)
{
	TSet<const Verse::Vst::Node*> TrimmedEnds;
	TArray<Verse::Vst::Node*> Pending;
	Pending.Add(&Root);
	while (!Pending.IsEmpty())
	{
		Verse::Vst::Node* Current = Pending.Pop();
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Current->GetChildren())
		{
			Pending.Add(&*Child);
		}

		if (!Current->IsA<Verse::Vst::Definition>()
			|| !PrinterSeparatesAfter(Current->As<Verse::Vst::Definition>())
			|| !IsFollowedInPrintOrder(*Current))
		{
			continue;
		}

		TArray<Verse::Vst::Node*> Chain;
		const int32 PrintedBreaks = GatherPrintedEnd(*Current, Chain);

		// Nested declarations ending at the same character share the one separator the printer adds there.
		bool bAlreadyTrimmed = false;
		TrimmedEnds.Add(Chain.Last(), &bAlreadyTrimmed);
		if (bAlreadyTrimmed || PrintedBreaks < 2)
		{
			continue;
		}

		// A node carrying a run of blank lines gives one up first; otherwise the Definition's own break goes,
		// which is the one the parser splits off for the separator anyway.
		Verse::Vst::Node* Trimmed = nullptr;
		for (int32 Index = Chain.Num() - 1; Index >= 0 && !Trimmed; --Index)
		{
			if (Chain[Index]->NumNewLinesAfter() >= 2)
			{
				Trimmed = Chain[Index];
			}
		}
		for (int32 Index = 0; Index < Chain.Num() && !Trimmed; ++Index)
		{
			if (Chain[Index]->HasNewLinesAfter())
			{
				Trimmed = Chain[Index];
			}
		}
		check(Trimmed != nullptr);
		Trimmed->SetNumNewLinesAfter(Trimmed->NumNewLinesAfter() - 1);
	}
}

} // namespace UE::VerseCodeModel::PrettyPrinterFixUp
