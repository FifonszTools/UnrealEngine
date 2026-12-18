// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Text/VerseSyntaxHighlighterMarshaller.h"

class FJsonObject;

namespace UE::A2UI
{

/**
 * The engine's Verse highlighting styles with a layout's syntaxColors applied. Each key names a token class by its
 * SyntaxHighlight.Verse.* style - Type, String, Definition... - and its value is a colour as the Text component spells
 * one. A null Colors keeps every default.
 */
A2UISLATE_API FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle MakeVerseSyntaxTextStyle(const FJsonObject* Colors);

} // namespace UE::A2UI
