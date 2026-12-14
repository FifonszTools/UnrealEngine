// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "VerseVM/VVMLocation.h"
#include "VerseVM/VVMUniqueString.h"

#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Semantics/Definition.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Syntax/VstNode.h"

namespace Verse
{
inline FLocation GetLocation(const Vst::Node& Node)
{
	return FLocation{Node.Whence().BeginRow() + 1};
}

AUTORTFM_DISABLE inline FLocation GetLocation(const uLang::CAstNode& Node)
{
	const Vst::Node* VstNode = Node.GetMappedVstNode();
	checkSlow(VstNode);
	return GetLocation(*VstNode);
}

AUTORTFM_DISABLE inline FLocation GetLocation(const uLang::CDefinition& Definition)
{
	const uLang::CAstNode* Node = Definition.GetIrNode();
	checkSlow(Node);
	return GetLocation(*Node);
}

inline uLang::CUTF8String GetPath(const Vst::Node& Node)
{
	const uLang::CUTF8StringView SnippetPath = Node.GetSnippetPath();
	const Verse::Vst::Package* Package = Node.GetParentOfType<Verse::Vst::Package>();
	if (!Package)
	{
		return SnippetPath;
	}
	uLang::CUTF8String RelativeSnippetPath = uLang::FilePathUtils::ConvertFullPathToRelative(SnippetPath, Package->GetDirPath());
	if (RelativeSnippetPath.IsEmpty())
	{
		return SnippetPath;
	}
	return RelativeSnippetPath;
}

AUTORTFM_DISABLE inline uLang::CUTF8String GetPath(const uLang::CAstNode& Node)
{
	const Vst::Node* VstNode = Node.GetMappedVstNode();
	checkSlow(VstNode);
	return GetPath(*VstNode);
}

AUTORTFM_DISABLE inline uLang::CUTF8String GetPath(const uLang::CDefinition& Definition)
{
	const uLang::CAstNode* Node = Definition.GetIrNode();
	checkSlow(Node);
	return GetPath(*Node);
}

template <typename TContext, typename TArg>
VUniqueString& GetPath(TContext&& Context, TArg&& Arg)
{
	return VUniqueString::New(::Forward<TContext>(Context), GetPath(::Forward<TArg>(Arg)).AsCString());
}
} // namespace Verse

#endif
