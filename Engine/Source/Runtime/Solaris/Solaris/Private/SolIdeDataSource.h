// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_COMPILER

#include "AutoRTFM/Defines.h"
#include "ISolarisIde.h"
#include "CoreMinimal.h"
#include "Misc/AssertionMacros.h"
#include "Templates/SharedPointer.h"

#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "IVplIde.h" // for ISolIdeDataSource
#include "ULangUEUtils.h"
#include "Misc/FileHelper.h"
#include "uLang/SourceProject/SourceFileProject.h"
#include "uLangVplModule.h"
#include "Misc/Paths.h"
#include "VplUtil.h"
#include "SolarisModule.h"

// Forward declarations
class FSolarisIde;

class AUTORTFM_DISABLE FSolarisTextSnippet : public uLang::ISourceSnippet
{
public:
	Verse::Vst::TNodePtr<Verse::Vst::Snippet> Vst;
	uLang::CUTF8String SnippetName;
	uLang::CUTF8String SrcText;

	FSolarisTextSnippet(const uLang::CUTF8String& InSrcText, const uLang::CUTF8String& InSnippetName)
		: SnippetName(InSnippetName)
		, SrcText(InSrcText)
	{}

	void UpdateText(const uLang::CUTF8String& InSrcText);

protected:
	//~ Begin uLang::ISourceSnippet interface
	virtual uLang::CUTF8String GetPath() const override;
	virtual void SetPath(const uLang::CUTF8String& Path) override;
	virtual uLang::TOptional<uLang::CUTF8String> GetText() const override;
	virtual uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> GetVst() const override;
	virtual void SetVst(Verse::Vst::TNodeRef<Verse::Vst::Snippet> Snippet) override;
	virtual bool IsInMemoryOnly() const override { return true; }
	//~ End uLang::ISourceSnippet interface
};

class AUTORTFM_DISABLE FSolIdeDataSource : public ISolIdeDataSource, public TSharedFromThis<FSolIdeDataSource>
{
public:
	enum class EBuildStatus
	{
		OutOfDate,
		FrontedCompiled,
		BackendCompiled,
	};

	FSolIdeDataSource(const TSharedRef<FSolarisIde>& InOwningEnv, const uLang::CUTF8String& Path);
	FSolIdeDataSource(const TSharedRef<FSolarisIde>& InOwningEnv, uLang::TSRef<uLang::ISourceSnippet> InSnippet);
	virtual ~FSolIdeDataSource();

	virtual uLang::CUTF8String GetPath() const override { return Path; }

	bool IsDirty();

	EBuildStatus GetCurrentBuildStatus() const;
	void ForceSetBuildStatus(EBuildStatus NewBuildStatus);

	virtual uLang::CUTF8String GenSourceText() const override;
	virtual void ResetFromSourceTextNoBroadcasts(const uLang::CUTF8String& NewSourceText) override;
	virtual void ResetFromSourceText(const uLang::CUTF8String& NewSourceText) override;

	virtual TSharedRef<IVplIde> GetOwningEnvironment() const override;
	virtual const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& GenVst() override;
	void SetVst(Verse::Vst::TNodeRef<Verse::Vst::Snippet> InVst) override;
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& GetVst() const override;
	virtual void OnVstMutated(const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& NewVst) override;

	virtual bool ReloadFromDisk() override
	{
		if (!bIsInMemoryOnly)
		{
			if (LoadFromDisk())
			{
				ResetFromSourceText(ProgramText);
				return true;
			}
		}
		return false;
	}

	virtual bool SaveToDisk() override
	{
		if (bIsInMemoryOnly)
		{
			return false;
		}
		
		uLang::CUTF8StringBuilder SourceTextReader;
		const uLang::TSRef<FSolFileSystemBroker> FileSystem = uLang::TSRef<FSolFileSystemBroker>::New();
		const bool bReadSuccess =
			FileSystem->FileRead(Path.AsCString(), [&SourceTextReader](size_t ByteSize) { return (void*) SourceTextReader.AppendBuffer(ByteSize); });
		uLang::CUTF8String SourceText = SourceTextReader.MoveToString();
		const uLang::CUTF8String NormalizedPath = uLang::FilePathUtils::NormalizePath(Path);
		// TODO: (YiLiangSiew) We only do this because `PrettyPrintVst` forces Unix-style line endings, and we want
		// to preserve the original content of the file as much as possible.
		uLang::CUTF8String SnippetSourceText = this->GenSourceText();
		if (VPLUtils::DetermineLineEndingsFromText(SourceText) == VPLUtils::ELineEndings::ELineEndings_CRLF)
		{
			VPLUtils::ReplaceWithCRLFLineEndingsForText(SnippetSourceText);
		}
		else
		{
			VPLUtils::ReplaceWithLFLineEndingsForText(SnippetSourceText);
		}
		uLang::CUTF8String TempFilename;
		const bool bTempFileMade = FileSystem->MakeTempFile(TempFilename);
		if (!bTempFileMade)
		{
			return false;
		}
		const bool bWriteSuccess = FileSystem->FileWrite(TempFilename.AsCString(), *SnippetSourceText, SnippetSourceText.ByteLen());
		if (!bWriteSuccess)
		{
			return false;
		}
		
		// TODO: (YiLiangSiew) Ideally `SolFileSystemBroker` should not force copy-ing over read-only files,
		// and allow for opt-in. But for now changing `IFileSystem::CopyFile` is a bigger task.
		if (IFileManager::Get().IsReadOnly(*FULangConversionUtils::ULangStrToFString(this->Path)))
		{
			return false;
		}
		const bool bCopySuccess = FileSystem->CopyFile(TempFilename.AsCString(), this->Path.AsCString());
		const bool bDeleteTempFileSuccess = FileSystem->DeleteFile(TempFilename.AsCString());
		ensureMsgf(bDeleteTempFileSuccess == true, TEXT("Failed to remove temporary savefile."));
		return bCopySuccess;
	}

	bool LoadFromDisk()
	{
		if (bIsInMemoryOnly)
		{
			return false;
		}
		
		uLang::CUTF8StringBuilder FileContents;
		const uLang::TSRef<FSolFileSystemBroker> FileSystem = uLang::TSRef<FSolFileSystemBroker>::New();
		const bool bReadSuccess =
			FileSystem->FileRead(Path.AsCString(), [&FileContents](size_t ByteSize) { return (void*) FileContents.AppendBuffer(ByteSize); });
		if (bReadSuccess == false)
		{
			ProgramText = uLang::CUTF8String("ErrorReadingFile");
		}
		else
		{
			ProgramText = FileContents.MoveToString();
		}
		return bReadSuccess;
	}

	virtual bool Build(const TSharedRef<ISolarisIdeDiagnostics>& IdeDiagnostics) override
	{
		TSharedPtr<ISolarisIde> DevEnv = IULangVplModule::Get().GetDevEnv();

		return DevEnv->BuildAll({}, IdeDiagnostics);
	}

	uLang::CUTF8String& AccessProgramText() { return ProgramText;	}
	uLang::TSPtr<uLang::ISourceSnippet> AccessSnippet() { return Snippet; }

private:
	EBuildStatus BuildState;
	TSharedRef<FSolarisIde> OwningEnv;
	uLang::TSPtr<FSolarisTextSnippet> Snippet;
	Verse::Vst::TNodeRef<Verse::Vst::Snippet> Vst;
	uLang::CUTF8String Path;
	uLang::CUTF8String ProgramText;
	const bool bIsInMemoryOnly;
};

#endif // WITH_VERSE_COMPILER
