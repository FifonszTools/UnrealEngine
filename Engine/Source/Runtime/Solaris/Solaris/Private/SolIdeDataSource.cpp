// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#if WITH_VERSE_COMPILER

#include "SolIdeDataSource.h"
#include "SolPImplUtils.h"
#include "SolarisIde.h"

#include "ULangUEUtils.h"
#include "uLang/Syntax/VstPrint.h" // for PrettyPrintVst()
#include "uLang/Common/Text/UTF8String.h"

/* FSolarisTextSnippet
 *****************************************************************************/

void FSolarisTextSnippet::UpdateText(const uLang::CUTF8String& InSrcText)
{
	SrcText = InSrcText;
}

uLang::CUTF8String FSolarisTextSnippet::GetPath() const
{
	return SnippetName;
}

void FSolarisTextSnippet::SetPath(const uLang::CUTF8String& Path)
{
	SnippetName = Path;
}

uLang::TOptional<uLang::CUTF8String> FSolarisTextSnippet::GetText() const
{
	return SrcText;
}

uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> FSolarisTextSnippet::GetVst() const
{
	if (Vst.IsValid())
	{
		return Vst.AsRef();
	}
	else
	{
		return uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
	}
}

void FSolarisTextSnippet::SetVst(Verse::Vst::TNodeRef<Verse::Vst::Snippet> InVst)
{
	Vst = InVst;
}

/* FSolIdeDataSource
 *****************************************************************************/

FSolIdeDataSource::FSolIdeDataSource(const TSharedRef<FSolarisIde>& InOwningEnv, const uLang::CUTF8String& Path)
	: BuildState(EBuildStatus::OutOfDate), OwningEnv(InOwningEnv), Vst(Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New(Path)), Path(Path), bIsInMemoryOnly(false)
{
	const uLang::TSRef<FSolFileSystemBroker> FileSystem = uLang::TSRef<FSolFileSystemBroker>::New();
	uLang::CUTF8StringBuilder SourceFileContents;
	const bool bReadSuccess =
		FileSystem->FileRead(Path.AsCString(), [&SourceFileContents](size_t ByteSize) { return (void*) SourceFileContents.AppendBuffer(ByteSize); });
	ProgramText = SourceFileContents.MoveToString();
}

FSolIdeDataSource::FSolIdeDataSource(const TSharedRef<FSolarisIde>& InOwningEnv, uLang::TSRef<uLang::ISourceSnippet> InSnippet)
	: BuildState(EBuildStatus::OutOfDate)
	, OwningEnv(InOwningEnv)
	, Vst(InSnippet->GetVst() ? InSnippet->GetVst().GetValue() : Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New(InSnippet->GetPath()))
	, Path(InSnippet->GetPath())
	, bIsInMemoryOnly(InSnippet->IsInMemoryOnly())
{
	if (!bIsInMemoryOnly)
	{
		const uLang::TSRef<FSolFileSystemBroker> FileSystem = uLang::TSRef<FSolFileSystemBroker>::New();
		uLang::CUTF8StringBuilder SourceFileContents;
		const bool bReadSuccess = FileSystem->FileRead(
			InSnippet->GetPath().AsCString(), [&SourceFileContents](size_t ByteSize) { return (void*) SourceFileContents.AppendBuffer(ByteSize); });
		ProgramText = InSnippet->GetText() ? *InSnippet->GetText() : SourceFileContents.MoveToString();
	}
	else if (InSnippet->GetText())
	{
		ProgramText = *InSnippet->GetText();
	}
}

FSolIdeDataSource::~FSolIdeDataSource()
{
	if (Snippet)
	{
		OwningEnv->GetBuildManagerRef()->RemoveSourceSnippet(Snippet.AsRef());
	}
}

bool FSolIdeDataSource::IsDirty()
{
	const bool bEnvHasBackend = OwningEnv->GetBuildManagerRef()->GetToolchain()->GetAssembler().IsSet();

	return !Snippet ||
		Snippet->SrcText.IsEmpty() ||
		(BuildState == FSolIdeDataSource::EBuildStatus::OutOfDate) ||
		(bEnvHasBackend && BuildState != FSolIdeDataSource::EBuildStatus::BackendCompiled);
}

FSolIdeDataSource::EBuildStatus FSolIdeDataSource::GetCurrentBuildStatus() const
{
	return BuildState;
}

void FSolIdeDataSource::ForceSetBuildStatus(EBuildStatus NewBuildStatus)
{
	BuildState = NewBuildStatus;
}

uLang::CUTF8String FSolIdeDataSource::GenSourceText() const
{
	if (!Snippet || Snippet->SrcText.IsEmpty())
	{
		if (!ProgramText.IsEmpty())
		{
			return ProgramText;
		}
		else
		{
			return uLang::CUTF8String("");
		}
	}
	else
	{
		return Snippet->SrcText;
	}
}

void FSolIdeDataSource::ResetFromSourceTextNoBroadcasts(const uLang::CUTF8String& NewSourceText)
{
	if (this->Snippet)
	{
		this->Snippet->UpdateText(NewSourceText);
		this->GenVst();
	}
	else
	{
		this->Snippet = uLang::TSRef<FSolarisTextSnippet>::New(NewSourceText, *this->Path);
		this->OwningEnv->GetBuildManagerRef()->AddSourceSnippet(
			this->Snippet.AsRef(),
			ISolIdeDataSource::DefaultDataSourceName,
			OwningEnv->GetVersePath());
	}

}

void FSolIdeDataSource::ResetFromSourceText(const uLang::CUTF8String& NewSourceText)
{
	this->ResetFromSourceTextNoBroadcasts(NewSourceText);
	OnDataUpdate_Delegate.Broadcast();
}

TSharedRef<IVplIde> FSolIdeDataSource::GetOwningEnvironment() const
{
	return OwningEnv;
}

const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& FSolIdeDataSource::GenVst()
{
	if (Snippet)
	{
		const uLang::TSRef<uLang::CToolchain>& Toolchain = OwningEnv->GetBuildManagerRef()->GetToolchain();
		const uLang::CUTF8String& uLangText = Snippet->SrcText;

		uLang::SBuildContext BuildContext;
		Verse::Vst::TNodePtr<Verse::Vst::Snippet> ParsedVst;
		Toolchain->ParseSnippet(ParsedVst, Vst->GetPath(), uLangText, BuildContext);
		Vst = ParsedVst.AsRef();

		Snippet->Vst = Vst;
	}
	return Vst;
}

void FSolIdeDataSource::SetVst(Verse::Vst::TNodeRef<Verse::Vst::Snippet> InVst)
{
	Vst = InVst;
}

const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& FSolIdeDataSource::GetVst() const
{
	return Vst;
}

void FSolIdeDataSource::OnVstMutated(const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& NewVst)
{
	if (Snippet)
	{
		Snippet->SrcText = Verse::PrettyPrintVst(NewVst);
		Snippet->Vst = NewVst;
		ProgramText = Snippet->SrcText;
	}
	else
	{
		const uLang::CUTF8String& SnippetText = Verse::PrettyPrintVst(NewVst);
		ProgramText = SnippetText;
	}

	Vst = NewVst;
	BuildState = EBuildStatus::OutOfDate;
}

/* SolarisPImplUtils
 *****************************************************************************/

TSharedRef<FSolIdeDataSource> Solaris_Private::ResolveIdeDataSource(const TSharedRef<ISolIdeDataSource>& DataSource)
{
	FSolIdeDataSource& AsFSolIdeDataSource = static_cast<FSolIdeDataSource&>(DataSource.Get());
	return AsFSolIdeDataSource.AsShared();
}
#endif // WITH_VERSE_COMPILER
