// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/CoreMiscDefines.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelEffect.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;

enum class EVerseCodeModelNodeKind : uint8;

/**
 * Whether an edit is allowed: the compiler's access rules between definitions, and what a class may construct or hold.
 *
 * Reached through FVerseCodeModel::Validation().
 */
class FVerseCodeModelValidation
{
public:
	UE_NONCOPYABLE(FVerseCodeModelValidation);

	/**
	 * Whether code at ContextVersePath may read the definition at TargetVersePath, by the compiler's own rules.
	 *
	 * The context is the module, class or function at that path; any other definition, such as a data member, is
	 * checked from the scope that declares it. A context the compiled program does not have yet, such as a class
	 * AddClass made, is checked from its nearest enclosing definition that it does: exact for every access level but
	 * protected, which depends on being a subtype. A target the program does not have yet is allowed and reported
	 * bUnverified: the next build decides. Refused when nothing enclosing the context is in the program, or while the
	 * model is not Available: a failed build's program may be wrong exactly where it failed.
	 */
	UE_API FVerseCodeModelAccessCheck CanRead(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	/** Whether code at ContextVersePath may assign the var at TargetVersePath: readable, and its var access allows it. Context as for CanRead. */
	UE_API FVerseCodeModelAccessCheck CanWrite(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	/**
	 * Whether code at ContextVersePath may construct the class or struct at TargetVersePath: readable, its constructor
	 * access (`class<internal>`) allows it, and it is neither an interface nor abstract. Context as for CanRead.
	 */
	UE_API FVerseCodeModelAccessCheck CanConstruct(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	/**
	 * Whether the class at ContextVersePath may name the class or interface at TargetVersePath as a supertype: readable,
	 * and its constructor access allows it, as the compiler requires of every supertype. Abstract supertypes are allowed.
	 */
	UE_API FVerseCodeModelAccessCheck CanInherit(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	/**
	 * Whether the class at ContextVersePath may override the member at TargetVersePath, which it inherits. As CanRead,
	 * except that a protected member is allowed: the compiler grants it to subtypes, which an overriding class is,
	 * even where the compiled program cannot tell yet, for a class not built or a supertype added since.
	 */
	UE_API FVerseCodeModelAccessCheck CanOverride(const UE::Core::FVersePath& ContextVersePath, const UE::Core::FVersePath& TargetVersePath) const;

	/**
	 * Whether the class, struct or interface at TargetVersePath may be written with a bare `@attribute` of the attribute
	 * class at AttributeClassVersePath: the attribute class carries the scope class for the target's kind
	 * (@attribscope_class for a class, @attribscope_struct for a struct, ...), as the compiler requires, and the target
	 * may read it. The target as the model has it, an added class included; the attribute class as the last build
	 * compiled it, which is where its scopes are read: one the program does not have is refused.
	 */
	UE_API FVerseCodeModelAccessCheck CanApplyAttribute(const UE::Core::FVersePath& TargetVersePath, const UE::Core::FVersePath& AttributeClassVersePath) const;

	/**
	 * The same for a member of the class at ClassVersePath: the attribute class carries @attribscope_data for a field,
	 * @attribscope_function for a function, and the class may read it.
	 *
	 * @param MemberKind	Field or Function; any other kind is refused.
	 */
	UE_API FVerseCodeModelAccessCheck CanApplyMemberAttribute(const UE::Core::FVersePath& ClassVersePath, EVerseCodeModelNodeKind MemberKind, const UE::Core::FVersePath& AttributeClassVersePath) const;

	/**
	 * Whether a block clause may be added to the class at ClassVersePath, as the model has it; an added class comes back
	 * bUnverified. Refused, with the reason, for an interface or a struct, a <predicts> class, a path that is no class, a
	 * class being removed, and a class not held while the model is not Available. The body is left to the next build.
	 */
	UE_API FVerseCodeModelAccessCheck CanAddBlockClause(const UE::Core::FVersePath& ClassVersePath) const;

	/**
	 * Whether a class macro may state Effects, by the last build's program: refused, with the reason, for an effect
	 * beyond <transacts> and for effects that cannot be stated together. The same for every class, so it takes no path.
	 */
	UE_API FVerseCodeModelAccessCheck CanStateClassEffects(const FVerseCodeModelEffectSet& Effects) const;

	UE_API bool CanInstantiateClass(const UE::Core::FVersePath& VersePath) const;

private:
	friend class FVerseCodeModel;

	explicit FVerseCodeModelValidation(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
	}

	FVerseCodeModel& CodeModel;
};

#undef UE_API
