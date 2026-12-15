// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "NiagaraNodeCustomHlsl.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#include "NiagaraNodeCustomVerse.generated.h"

#define UE_API NIAGARAEDITOR_API

struct FNiagaraFunctionSignature;

// Binds a node's pins to the Verse the body is written against: the declarations it compiles in, the structs it
// takes and returns, and the identifier each pin carries. Left empty for a node whose body is a bare expression.
USTRUCT()
struct FNiagaraVerseNodeStructContext
{
	GENERATED_BODY()

	// Verse declarations emitted ahead of the body, covering the two structs below and the Niagara core types.
	UPROPERTY()
	FString Declarations;

	// Struct the body takes every parameter it reads through, and the one it returns everything it writes in.
	UPROPERTY()
	FString InputStructTypeName;

	UPROPERTY()
	FString OutputStructTypeName;

	// Verse identifier behind a pin, where that differs from the pin's own name.
	UPROPERTY()
	TMap<FName, FString> PinVerseNames;

	// Input pins the body names directly rather than reading through the inputs struct (a module's own config).
	UPROPERTY()
	TSet<FName> StandaloneInputPins;
};

/**
 * Compiles a Custom Verse node's body to HLSL. The Verse frontend lives in the NiagaraVerse plugin, which registers an
 * implementation here, so the node can own the source and the generated body without NiagaraEditor depending on that
 * frontend. Until the plugin registers one, a node keeps whatever body it was last saved with rather than losing it.
 */
class INiagaraVerseNodeCompiler
{
public:
	virtual ~INiagaraVerseNodeCompiler() = default;

	virtual bool CompileVerseToHlsl(
		const FNiagaraFunctionSignature& Signature,
		const FString& VerseText,
		const FNiagaraVerseNodeStructContext& StructContext,
		FString& OutHlsl,
		TArray<FText>& OutErrors) const = 0;

	// Kept on the interface rather than on the editor module, since the node below is its only consumer.
	static UE_API void Register(TSharedRef<INiagaraVerseNodeCompiler> InCompiler);
	static UE_API void Unregister(TSharedRef<INiagaraVerseNodeCompiler> InCompiler);
	static TSharedPtr<INiagaraVerseNodeCompiler> Get();
};

// A Niagara custom-code node whose body is authored in a restricted subset of Verse and compiled to HLSL.
// Subclasses UNiagaraNodeCustomHlsl so the compilation digest, translator and bridges treat the generated
// HLSL exactly like a Custom HLSL node; the inherited CustomHlsl string holds the generated (cached) output, so the
// category it and the include paths sit in is hidden rather than offering edits the next Verse compile would discard.
UCLASS(MinimalAPI, HideCategories = "HLSL")
class UNiagaraNodeCustomVerse : public UNiagaraNodeCustomHlsl
{
	GENERATED_UCLASS_BODY()

public:
	const FString& GetCustomVerse() const { return CustomVerse; }
	UE_API void SetCustomVerse(const FString& InCustomVerse);

	// Has to be set before the body, since setting the body is what compiles it.
	UE_API void SetStructContext(const FNiagaraVerseNodeStructContext& InStructContext);

	// Compiles CustomVerse to HLSL and stores it in the inherited CustomHlsl body. Game thread only.
	void RecompileVerse();

	// The HLSL the last compile produced, which is what the node contributes to the translated script.
	UE_API const FString& GetGeneratedHlsl() const;

	UE_API void SetFunctionName(const FString& InName);

	const TArray<FText>& GetLastCompileErrors() const { return LastCompileErrors; }

	virtual void PostLoad() override;
	virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override;
	virtual FText GetTooltipText() const override;
	virtual FLinearColor GetNodeTitleColor() const override;

	// Redirect the inherited inline code editor to the Verse source (the base widget edits via these).
	virtual FText GetInlineEditorText() const override;
	virtual void OnInlineEditorTextCommitted(const FText& InText, ETextCommit::Type InType) override;

	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;

protected:
	// The body is compiled against the pins, so any edit that rebuilds the signature invalidates it.
	virtual void OnNewTypedPinAdded(UEdGraphPin*& NewPin) override;
	virtual void OnPinRenamed(UEdGraphPin* RenamedPin, const FString& OldPinName) override;
	virtual void RemoveDynamicPin(UEdGraphPin* Pin) override;
	virtual void MoveDynamicPin(UEdGraphPin* Pin, int32 DirectionToMove) override;

private:
	// The restricted Verse the user authors. Compiled to the inherited CustomHlsl body.
	UPROPERTY(EditAnywhere, Category = "Verse", meta = (MultiLine = true))
	FString CustomVerse;

	// The source the stored body was actually built from. Held separately so a node that could not be recompiled, which
	// is how an editor without the Verse plugin leaves one, still reports itself as stale after a reload or an undo.
	UPROPERTY(meta = (SkipForCompileHash = "true"))
	FString CompiledVerse;

	// Skipped for the compile hash: it is only an input to the compile, whose result the hashed CustomHlsl already
	// covers, and Niagara's hash visitor asserts on the TSet in it.
	UPROPERTY(meta = (SkipForCompileHash = "true"))
	FNiagaraVerseNodeStructContext StructContext;

	// Errors from the last compile, surfaced in the node UI. Saved rather than transient so they keep describing the
	// body they produced, which is itself saved, across a reload or an undo.
	UPROPERTY(meta = (SkipForCompileHash = "true"))
	TArray<FText> LastCompileErrors;

	// A body compiled against declarations that have since changed is stale even though its text has not moved.
	bool bStructContextChanged = false;

	// Same, for the pins the body is compiled against. Saved because the recompile it asks for is deferred, so an
	// editor closed before that happens would otherwise lose the fact that the pins moved.
	UPROPERTY(meta = (SkipForCompileHash = "true"))
	bool bSignatureChanged = false;

	bool bRecompilePending = false;

	// True once either the source or the declarations behind it have moved on from what the body was compiled against.
	bool NeedsRecompile(const FString& InCustomVerse) const;

	void RecompileVerseAndNotifyGraph();

	/**
	 * Recompiles on the next tick rather than now, because the pin hooks that call this are partway through building a
	 * pin the caller still holds, and a recompile reallocates the node's pins out from under it.
	 */
	void RequestRecompileForSignatureChange();

	// Surfaces a stale or failed compile on the node itself, since the body it disagrees with still looks translatable.
	void UpdateVerseErrorMessage();
};

#undef UE_API
