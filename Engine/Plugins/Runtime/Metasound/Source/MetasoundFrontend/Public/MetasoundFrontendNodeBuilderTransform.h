// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/Guid.h"

struct FMetaSoundFrontendDocumentBuilder;

namespace Metasound::Frontend
{
	/** Edits one node of a document, such as resolving a template node or removing a node at cook. */
	class INodeBuilderTransform
	{
	public:
		virtual ~INodeBuilderTransform() = default;

		/** Return true if the builder was modified, false otherwise. */
		virtual bool Transform(const FGuid& InPageID, const FGuid& InNodeID, FMetaSoundFrontendDocumentBuilder& OutBuilder) const = 0;
	};
} // namespace Metasound::Frontend
