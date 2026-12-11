// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Logging/LogSubcategory.h"

#if NO_LOGGING
#include <type_traits>

// NO_LOGGING is on only in builds that do not compile the Tests folder, so these tests must be defined here.

// The static form defines nothing, like DEFINE_LOG_CATEGORY_STATIC, so its parent does not have to exist.
DEFINE_LOG_SUBCATEGORY_STATIC(LogNoLoggingStatic, Child, Log, All);
static_assert([]
	{
		DEFINE_LOG_SUBCATEGORY_STATIC(LogNoLoggingStatic, Child, Log, All);
		// decltype does not count as a use, so without the attribute MSVC warns C4101.
		[[maybe_unused]] DEFINE_LOG_SUBCATEGORY(LogNoLoggingDefine, Child);
		return std::is_same_v<decltype(LogNoLoggingDefineChild), FNoLoggingCategory>;
	}());

namespace
{

// decltype only reads the type, so this declaration needs no definition.
DECLARE_LOG_SUBCATEGORY_EXTERN(LogNoLoggingExtern, Child, Log, All);
static_assert(std::is_same_v<decltype(LogNoLoggingExternChild), FNoLoggingCategory>);

} // namespace
#endif // NO_LOGGING
