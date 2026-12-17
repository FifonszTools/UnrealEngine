// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Templates/SharedPointer.h"

#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Semantics/SemanticProgram.h"

// Forward declarations
class ISolarisIde;
class IVplIde;
class ISolIdeSourceProject;
class FSolIdeSourceProject;
class ISolIdeDataSource;
class FSolIdeDataSource;

/**
 * Private methods used for resolving private implementation elements, hidden away from the user.
 * Used to bridge implementation details hidden across multiple .cpp files -- these methods are implemented 
 * in various places spanning this module (each in a place to access that file's privates).
 */
namespace Solaris_Private
{
	TSharedRef<IVplIde> GetVplIdeFromSolIde(const TSharedRef<ISolarisIde>& Environment);
	TSharedRef<FSolIdeSourceProject> ResolveIdeSourceProject(const TSharedRef<ISolIdeSourceProject>& SourcePackage);
	TSharedRef<FSolIdeDataSource> ResolveIdeDataSource(const TSharedRef<ISolIdeDataSource>& DataSource);

} // namespace Solaris_Private
