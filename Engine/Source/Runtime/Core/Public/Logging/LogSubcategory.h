// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/StringView.h"
#include "HAL/PlatformMath.h"
#include "Logging/LogCategory.h"
#include "Misc/AsciiSet.h"

namespace UE::Logging::Private
{

/**
 * Shared by the parent static_assert in the subcategory macros and the runtime name check, so it is constexpr.
 * Lives here to keep Misc/AsciiSet.h out of LogCategory.h, which nearly every file includes.
 */
template <typename CharType>
constexpr bool CheckLogCategoryContainsBannedChar(TStringView<CharType> Name)
{
	// The dot is banned because only the subcategory macros insert it.
	// The plus is banned because command lines often use it as a list delimiter.
	// The others are wildcard, command syntax, or white space, which a log command cannot hold.
	constexpr FAsciiSet BannedChars(".+*?,'=;[]/: \"\t\r\n\v\f\\");
	return FAsciiSet::HasAny(Name, BannedChars);
}

} // UE::Logging::Private

#if NO_LOGGING

	#define DECLARE_LOG_SUBCATEGORY_EXTERN(ParentCategoryName, ChildName, ...) \
		extern FNoLoggingCategory ParentCategoryName##ChildName;
	#define DEFINE_LOG_SUBCATEGORY(ParentCategoryName, ChildName) \
		FNoLoggingCategory ParentCategoryName##ChildName;
	#define DEFINE_LOG_SUBCATEGORY_STATIC(...)

#else

	// The parent is named through FLogCategory##Parent, which UE_PRIVATE_DEFINE_LOG_CATEGORY declares,
	// so only a macro-declared parent compiles, and its registered name is always its variable name.
	// The In prefix keeps the verbosity parameters from replacing the parent's CompileTimeVerbosity member.
	// The underscore in the type name keeps (LogFoo, BarBaz) and (LogFooBar, Baz) apart.
	// Without it, two such statics in different files share one constructor, and one registers under the other's name.
	#define UE_PRIVATE_DEFINE_LOG_SUBCATEGORY(Parent, Child, InDefaultVerbosity, InCompileTimeVerbosity) \
		struct FLogSubcategory##Parent##_##Child : public ::FLogCategory< \
			::FPlatformMath::Min(::ELogVerbosity::InDefaultVerbosity, FLogCategory##Parent::CompileTimeVerbosity), \
			::FPlatformMath::Min(::ELogVerbosity::InCompileTimeVerbosity, FLogCategory##Parent::CompileTimeVerbosity)> \
		{ \
			static_assert(sizeof(#Child) > 1, "The subcategory name of log category " #Parent " must not be empty."); \
			static_assert(::ELogVerbosity::InDefaultVerbosity <= ::ELogVerbosity::InCompileTimeVerbosity, \
				"Default verbosity of log subcategory " #Parent "." #Child " is above its compile time verbosity."); \
			UE_FORCEINLINE_HINT FLogSubcategory##Parent##_##Child() \
				: FLogCategory(#Parent "." #Child, ::UE::Logging::Private::FUncheckedNameTag()) {} \
		} Parent##Child;

	// The macros paste the parent name into identifiers, so the parent cannot be qualified.
	// DECLARE_LOG_SUBCATEGORY_EXTERN runs this after its declaration,
	// because the export macro must stay directly in front of extern.
	#define UE_PRIVATE_CHECK_LOG_SUBCATEGORY_PARENT(ParentCategoryName) \
		static_assert(!::UE::Logging::Private::CheckLogCategoryContainsBannedChar(ANSITEXTVIEW(#ParentCategoryName)), \
			"The parent " #ParentCategoryName " of a log subcategory must be named without a qualifier.");

	/**
	 * Declares a log subcategory named <ParentName><ChildName>, registered as "<ParentName>.<ChildName>".
	 * Log commands, -LogCmds, and [Core.Log] reach it by exact name. Put the export macro in front,
	 * as with DECLARE_LOG_CATEGORY_EXTERN, and pair it with DEFINE_LOG_SUBCATEGORY.
	 * The parent must be declared with DECLARE_LOG_CATEGORY_EXTERN or DEFINE_LOG_CATEGORY_STATIC,
	 * and named without a qualifier. Other parents, such as a subcategory or a category constructed by hand,
	 * fail to compile, with an error that names FLogCategory followed by the parent name.
	 *
	 * @param ParentCategoryName     Parent category variable, for example LogMyFeature.
	 * @param ChildName              Subcategory name, without the parent prefix.
	 * @param DefaultVerbosity       Default runtime verbosity, not above CompileTimeVerbosity.
	 * @param CompileTimeVerbosity   Maximum verbosity to compile in.
	 *                               Both verbosities are capped by the parent's compile-time verbosity.
	 */
	#define DECLARE_LOG_SUBCATEGORY_EXTERN(ParentCategoryName, ChildName, DefaultVerbosity, CompileTimeVerbosity) \
		extern UE_PRIVATE_DEFINE_LOG_SUBCATEGORY(ParentCategoryName, ChildName, \
			DefaultVerbosity, CompileTimeVerbosity) \
		UE_PRIVATE_CHECK_LOG_SUBCATEGORY_PARENT(ParentCategoryName)

	/** Defines a log subcategory declared with DECLARE_LOG_SUBCATEGORY_EXTERN, with the same two names. */
	#define DEFINE_LOG_SUBCATEGORY(ParentCategoryName, ChildName) \
		FLogSubcategory##ParentCategoryName##_##ChildName ParentCategoryName##ChildName;

	/**
	 * Defines a log subcategory as a C++ "static", like DEFINE_LOG_CATEGORY_STATIC,
	 * at namespace scope or in a function body of a source file.
	 * The parent rules and parameters are those of DECLARE_LOG_SUBCATEGORY_EXTERN,
	 * and the parent may also be defined in the same function body.
	 * Static subcategories with the same full name in several files are separate objects that share their settings.
	 */
	#define DEFINE_LOG_SUBCATEGORY_STATIC(ParentCategoryName, ChildName, DefaultVerbosity, CompileTimeVerbosity) \
		UE_PRIVATE_CHECK_LOG_SUBCATEGORY_PARENT(ParentCategoryName) \
		static UE_PRIVATE_DEFINE_LOG_SUBCATEGORY(ParentCategoryName, ChildName, DefaultVerbosity, CompileTimeVerbosity)

#endif // NO_LOGGING
