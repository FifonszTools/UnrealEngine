// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "uLang/Common/Common.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

namespace VerseLegacy::Verse
{
/**
 * Appends the text code version of this syntax snippet as compilable source.
 * @param Source string to append to
 * @see VstAsCodeSourceAppend()
 */
void VstPrintAppend(const Vst::TNodeRef<Vst::Node>& VstNode, CUTF8StringBuilder& Source);
inline CUTF8String PrintVst(const Vst::TNodeRef<Vst::Node>& VstNode)
{
    CUTF8StringBuilder Source;
    VstPrintAppend(VstNode, Source);
    return Source.MoveToString();
}

/**
 * Appends the text code version of this syntax snippet as closely as possible to how it
 * was originally authored and if it was not authored in text originally (such as added
 * via a VPL) then in as human readable canonical form as possible.
 *
 * @param Source string to append to
 */
void VstAsCodeSourceAppendWithIndent(const Vst::TNodeRef<Vst::Node>& VstNode, CUTF8StringBuilder& Source);
void VstAsCodeSourceAppend(const Vst::TNodeRef<Vst::Node>& VstNode, CUTF8StringBuilder& Source);
void VstAsCodeSourceAppend(const Vst::TNodeRef<Vst::PrePostCall>& VstNode, CUTF8StringBuilder& OutSource, int32_t FirstChildIndex, int32_t LastChildIndex);
void VstAsCodeSourceAppend(const Vst::TNodeRef<Vst::Clause>& VstClause, CUTF8StringBuilder& OutSource, int32_t InitialIndent, CUTF8String const& Separator);

inline void VstAsCodeSourceAppendWithIndent(const Vst::Node& VstNode, CUTF8StringBuilder& Source)
{
    VstAsCodeSourceAppendWithIndent(VstNode.ToRef(), Source);
}

inline void VstAsCodeSourceAppend(const Vst::Node& VstNode, CUTF8StringBuilder& Source)
{
    VstAsCodeSourceAppend(VstNode.ToRef(), Source);
}

inline CUTF8String PrettyPrintVstWithIndent(const Vst::TNodeRef<Vst::Node>& VstNode)
{
    CUTF8StringBuilder Source;
    VstAsCodeSourceAppendWithIndent(VstNode, Source);
    return Source.MoveToString();
}

inline CUTF8String PrettyPrintVstWithIndent(const Vst::Node& VstNode)
{
    return PrettyPrintVstWithIndent(VstNode.ToRef());
}

inline CUTF8String PrettyPrintVst(const Vst::TNodeRef<Vst::Node>& VstNode)
{
    CUTF8StringBuilder Source;
    VstAsCodeSourceAppend(VstNode, Source);
    return Source.MoveToString();
}

inline CUTF8String PrettyPrintVst(const Vst::Node& VstNode)
{
    return PrettyPrintVst(VstNode.ToRef());
}

inline CUTF8String PrettyPrintVst(const Vst::TNodeRef<Vst::PrePostCall>& VstNode, int32_t FirstChildIndex, int32_t LastChildIndex)
{
    CUTF8StringBuilder Source;
    VstAsCodeSourceAppend(VstNode, Source, FirstChildIndex, LastChildIndex);
    return Source.MoveToString();
}

inline CUTF8String PrettyPrintClause(const Vst::TNodeRef<Vst::Clause>& VstClause, int32_t InitialIndent, CUTF8String const& Separator)
{
    CUTF8StringBuilder OutSource;
    VstAsCodeSourceAppend(VstClause, OutSource, InitialIndent, Separator);
    return OutSource.MoveToString();
}
}    // namespace VerseLegacy::Verse
