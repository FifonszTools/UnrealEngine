// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/CoreMiscDefines.h"
#include "Templates/UniquePtr.h"

#define UE_API VERSECODEMODEL_API

namespace UE::VerseCodeModel
{
	struct FProjectSourceAccess;
}

/**
 * The project's Verse packages as assembled once, for the local compiles that vary one program: its package list,
 * digests and asset manifests. Assembling them reflects the project's assets, on the game thread, which is what a
 * compile that is given none pays each time.
 *
 * Obtained, not constructed: the build inputs a compiler describes carry the one of its current program
 * (FVerseCodeModelSource::DescribeInputsWithOverrides), and the compiler lets go of it when that program goes.
 *
 * The editor's compiler takes it from the project its Verse build ran over, when that build succeeded; otherwise the
 * first compile that uses it assembles it. What it holds is as of that build, or that first use: a Verse file or an
 * asset added or removed since is not in it. The text of a file it already lists is still read from disk by each compile.
 */
class FVerseCodeModelProjectSource
{
public:
	/** Limits construction to the module, while keeping the constructor reachable by MakeShared. */
	struct FPrivateToken
	{
	private:
		friend struct UE::VerseCodeModel::FProjectSourceAccess;

		explicit FPrivateToken() = default;
	};

	UE_API explicit FVerseCodeModelProjectSource(FPrivateToken);

	UE_API ~FVerseCodeModelProjectSource();

	UE_NONCOPYABLE(FVerseCodeModelProjectSource);

	/** What the module keeps for it. Defined privately. */
	struct FState;

private:
	friend struct UE::VerseCodeModel::FProjectSourceAccess;

	TUniquePtr<FState> State;
};

#undef UE_API
