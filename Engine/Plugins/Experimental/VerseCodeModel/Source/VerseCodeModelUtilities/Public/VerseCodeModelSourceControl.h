// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/VersePath.h"

#define UE_API VERSECODEMODELUTILITIES_API

class FVerseCodeModel;

namespace UE::VerseCodeModel
{
	/**
	 * Saves the class or the module at VersePath as FVerseCodeModel::Save does, with source control following every file the save writes:
	 * a read-only file is checked out before the save, which refuses one, and a file the save creates is marked for add.
	 * Does only the save while source control is disabled. Returns what the save returned; a file that could not be checked
	 * out makes the save fail, with the reason in LogVerseCodeModel.
	 */
	UE_API bool SaveThroughSourceControl(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath);
}

#undef UE_API
