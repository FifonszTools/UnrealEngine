// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SourceControlHost.h"

#include "Containers/UnrealString.h"
#include "UObject/Stack.h"

static struct FDefaultSourceControlHost final : ISourceControlHost
{
	virtual bool IsWorldPackage(UPackage*) const override { return false; }
	virtual UPackage* GetWorldPackage(const UObject*) const override { return nullptr; }
	virtual void GetWorldPackagesUsingExternalPaths(const TSet<FString>&, TSet<UPackage*>&) const override {}
	virtual void GetWorldPackagesUsingDynamicImports(const TArray<FString>&, TSet<UPackage*>&) const override {}
	virtual void PrepareLoadForDiff(FLinkerInstancingContext&) const override {}
	virtual bool RecordAnalyticsEvent(const FString&, const TArray<FAnalyticsEventAttribute>&) const override { return false; }

	virtual void RaiseScriptError(const FString& Message) const override
	{
		if (FFrame::GetThreadLocalTopStackFrame())
		{
			FFrame::KismetExecutionMessage(*Message, ELogVerbosity::Error);
		}
	}
} GDefaultSourceControlHost;

static ISourceControlHost* GSourceControlHost = &GDefaultSourceControlHost;

ISourceControlHost& ISourceControlHost::Get()
{
	return *GSourceControlHost;
}

void ISourceControlHost::Set(ISourceControlHost* Host)
{
	GSourceControlHost = Host ? Host : &GDefaultSourceControlHost;
}
