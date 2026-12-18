// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

namespace Verse::Vst
{
struct Node;
}

/**
 * Workarounds for Verse::PrettyPrintVst, which is not round-trip stable: after a declaration whose text spans
 * lines it prints a separator line of its own, on top of the line breaks the tree carries, so every
 * print-then-parse adds a blank line there. Everything here mirrors that rule on the tree before it is
 * printed. None of it is the writer's own logic, and all of it goes when the printer is fixed;
 * System.VerseCodeModel.Regenerate.Stable is the repro to hand over with it.
 */
namespace UE::VerseCodeModel::PrettyPrinterFixUp
{

/**
 * Takes back the blank line the printer adds between declarations.
 *
 * After a declaration whose text spans lines the printer prints a separator line of its own, on top of
 * the line breaks the tree carries: every node ending at the declaration's last character prints its
 * own count, and the parser hands the run back split as one break on the Definition and the rest on the
 * innermost node. Left alone, each save adds a blank line after every multi-line declaration. Taking one
 * break off that chain beforehand makes print-then-parse a fixed point: one blank line stays one blank
 * line, and a declaration written with no blank line gains one once. Run on the whole tree, last thing
 * before printing.
 */
void TrimSeparatorLineBreaks(Verse::Vst::Node& Root);


} // namespace UE::VerseCodeModel::PrettyPrinterFixUp
