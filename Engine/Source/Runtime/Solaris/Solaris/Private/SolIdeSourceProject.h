// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_COMPILER

#include "ISolarisIde.h" // for ISolIdeSourceProject
#include "CoreMinimal.h"
#include "Templates/SharedPointer.h"

#include "uLang/SourceProject/SourceProject.h"
#include "uLang/SourceProject/SourceProjectWriter.h"

class FSolIdeSourceProject : public ISolIdeSourceProject, public TSharedFromThis<FSolIdeSourceProject>
{

public:
	FSolIdeSourceProject(const uLang::TSRef<uLang::CSourceProject>& InProject) : Project(InProject) {}
	virtual ~FSolIdeSourceProject() = default;

	virtual const uLang::TSRef<uLang::CSourceProject>& GetProject() const override { return Project; }

protected:
	//~ Begin ISolIdeSourceProject interface
	SOLARIS_API virtual FString GetProjectName() const override;
	AUTORTFM_ENABLE SOLARIS_API virtual TArray<FString> HackGetAllVModuleFiles() const override;
	AUTORTFM_DISABLE SOLARIS_API virtual void Filter(uint32 PackageTypeFlags) override;
	SOLARIS_API virtual bool RequiresInternalAPI() const override;
	AUTORTFM_DISABLE SOLARIS_API virtual TSharedRef<ISolIdeSourceProject> MakeShallowCopy() const override;
	//~ End ISolIdeSourceProject interface

	uLang::TSRef<uLang::CSourceProject> Project;
};

#endif // WITH_VERSE_COMPILER
