// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h" // To define DLLIMPORT/DLLEXPORT before uLang Common is included
#include "SolBuildDiagnostic.h" // for FSolDiagnosticLocus
#include "uLang/Common/Text/TextRange.h"
#include "uLang/Common/Text/UTF8String.h"
#include "ULangUEUtils.h" // so STextPosition and CUTF8String can be used in a TMap
#include "UObject/GCObject.h" // For FGCObject
#include "UObject/ObjectKey.h" // For FObjectKey
#include "UObject/Script.h" // For CodeSkipSizeType
#include "UObject/WeakObjectPtr.h" // For FWeakObjectPtr
#include "Templates/Function.h" // For TFunctionRef
#include "VerseInteropTypes.h"
#include "VerseVM/VVMDiagnostic.h"

class FArchive;
class FSolarisClientDebugData;
class UVerseDebugData;

/**
 * Keeps track of the debug data of a single package
 */
class FSolarisPackageDebugData
{
public:
	FSolarisPackageDebugData() {}
	~FSolarisPackageDebugData() = default;

	friend FArchive& operator<<(FArchive& Ar, FSolarisPackageDebugData& DebugData);

private:

	friend class FSolarisDebugDatabase;
	friend class FSolarisClientDebugData;

	// A trace point within a given function
	struct FFunctionTracepoint
	{
		CodeSkipSizeType ByteCodeOffset;
		int32 SnippetIndex; // Index into snippet array
		uLang::STextPosition Locus;
	};

	friend FArchive& operator<<(FArchive& Ar, FFunctionTracepoint& Tracepoint);

	// All the tracepoints of a given function of this package
	struct FFunctionDebugInfo
	{
		FString FunctionPathName; // Fully qualified function asset path
		TWeakObjectPtr<UFunction> Function; // Cached pointer to the actual function, not serialized
		TArray<FFunctionTracepoint> Tracepoints;

		FFunctionDebugInfo(UFunction* InFunction = nullptr);
	};

	friend FArchive& operator<<(FArchive& Ar, FFunctionDebugInfo& FunctionDebugInfo);

	// A snippet
	struct FSnippet
	{
		uLang::CUTF8String Path;
	};

	friend FArchive& operator<<(FArchive& Ar, FSnippet& Snippet);

	// Gets the snippet index for a snippet path, or adds it if it's not there
	int32 FindOrAddSnippet(const uLang::CUTF8StringView& SnippetPath);

	// Adds a function and returns its index
	int32 AddFunction(UFunction* Function);

	// Adds a tracepoint and returns its index within in the function
	int32 AddTracepoint(int32 SnippetIndex, const uLang::STextPosition& Locus, int32 FunctionIndex, CodeSkipSizeType ByteCodeOffset);

	// All snippets used by this debug data
	TArray<FSnippet> Snippets;

	// All functions of this package and their debug info
	// FunctionIds are indices into this array
	TArray<FFunctionDebugInfo> Functions;

	// Indices for fast lookup
	TMap<uLang::CUTF8String, int32> SnippetLookup; // SnippetPath => SnippetIndex
	TMap<FString, int32> FunctionLookup; // FunctionPathName => FunctionIndex
};

class FSolarisClientDebugData
{
public:
	using FTracepoint = FSolarisPackageDebugData::FFunctionTracepoint;

	void SerializeFromPackageDebugDataArchive(FArchive& Ar, const TCHAR* OwnerPath);

	// Same result as `SerializeFromPackageDebugDataArchive`, for when the package debug data is already in memory
	// (i.e. when writing the compact payload at cook time) rather than being streamed in from an archive.
	// Functions rejected by ShouldKeepFunction are left out, with the snippet paths only they use.
	void SerializeFromPackageDebugData(const FSolarisPackageDebugData& PackageDebugData, const TCHAR* OwnerPath, TFunctionRef<bool(const FString& FunctionPathName)> ShouldKeepFunction);

	friend FArchive& operator<<(FArchive& Ar, FSolarisClientDebugData& DebugData);

	int32 FindFunction(const FString& FunctionPathName) const;
	int32 GetNumTracepoints(int32 FunctionIndex) const;
	bool GetTracepoint(int32 FunctionIndex, int32 TracepointIndex, FTracepoint& OutTracepoint) const;
	const uLang::CUTF8String& GetSnippetPath(int32 SnippetIndex) const;

private:
	struct FSmallTracepoint
	{
		FSmallTracepoint() = default;
		explicit FSmallTracepoint(const FTracepoint& Tracepoint);

		static bool CanRepresent(const FTracepoint& Tracepoint);

		uint16 ByteCodeOffset;
		uint16 SnippetIndex;
		uint16 Row;
		uint16 Column;
	};

	struct FFunction
	{
		int32 FirstTracepointRef;
		int32 NumTracepoints;
	};

	static uint64 GetFunctionPathNameHash(FStringView FunctionPathName);
	static int32 EncodeTracepointRef(int32 TracepointIndex, bool bLargeTracepoint);
	static int32 DecodeTracepointIndex(int32 TracepointRef);
	static bool IsLargeTracepointRef(int32 TracepointRef);

	void LogMemoryStats(const TCHAR* OwnerPath) const;

	TArray<uLang::CUTF8String> SnippetPaths;
	TArray<FFunction> Functions;
	TArray<FSmallTracepoint> SmallTracepoints;
	TArray<FTracepoint> LargeTracepoints;
	TMap<uint64, int32> FunctionLookup;
	TMap<FString, int32> CollisionLookup;
};

using FSolarisDebugDataFactory = TFunction<UVerseDebugData*(FName /*VersePackageName*/)>;
using FSolarisMapPathToClient = TFunction<uLang::CUTF8String(FName /*VersePackageName*/, const uLang::CUTF8String& /*PackageRelativePath*/)>;

/**
 * Globally remember text locations for byte code offsets of Verse expressions
 */
class FSolarisDebugDatabase : public FGCObject
{
public:
	FSolarisDebugDatabase(FSolarisDebugDataFactory&& InDebugDataFactory);
	virtual ~FSolarisDebugDatabase();

	enum class ESnippetId : int64 { Unspecified = -1 };
	enum class EPackageId : int64 { Unspecified = -1 };
	enum class EFunctionId : int64 { Unspecified = -1 };
	enum class ETracepointId : int64 { Unspecified = -1 };

	struct FTracepoint
	{
		ESnippetId SnippetId = ESnippetId::Unspecified;
		uLang::STextPosition Locus;
	};

	// Given a tracepoint id, get information about it
	// Returns nothing if tracepoint is no longer valid
	TOptional<FTracepoint> GetTracepoint(ETracepointId Id) const;

	// Given a snippet id, get path for it
	const uLang::CUTF8String& GetSnippetPath(ESnippetId Id) const;

	// Retrieve closest tracepoint at or _preceding_ the given byte code location
	ETracepointId FindLastTracepointBeforeByteCodeOffset(EFunctionId FunctionId, CodeSkipSizeType ByteCodeOffset) const;

	// Find or add a snippet path
	ESnippetId FindOrAddSnippet(EPackageId PackageId, const uLang::CUTF8StringView& SnippetPath);

    struct FFoundFunction 
    {
        EFunctionId Id { EFunctionId::Unspecified };
        uLang::CUTF8String Name;

        explicit operator bool() const
        {
            return Id != EFunctionId::Unspecified;
        }

        bool operator==(const FFoundFunction& Other) const
        {
            return Id == Other.Id && Name == Other.Name;
        }
    };
	// Find a function
	FFoundFunction FindFunction(UFunction* Function) const;

	// Find or add a function
	EFunctionId FindOrAddFunction(EPackageId PackageId, UFunction* Function);

	// Find or add a package
	EPackageId FindOrAddPackage(FName VersePackageName);

	// Add an already existing package
	EPackageId SetOrAddPackage(FName VersePackageName, UVerseDebugData* DebugData);

	// Find debug data for existing package
	UObject* GetDebugDataForPackage(FName VersePackageName) const;

	// Remove an existing package
	void ReleasePackage(FName VersePackageName);

	// Get Verse package name given a specific EPackageId, ESnippetId, EFunctionId or ETracepointId
	template<typename T> FName GetVersePackageName(T Id) const { return GetVersePackageNameByPackageIndex(GetPackageIndexFromId(Id)); }

	// Add a tracepoint to the database
	ETracepointId AddTracepoint(ESnippetId SnippetId, const uLang::STextPosition& Locus, EFunctionId Function, CodeSkipSizeType ByteCodeOffset);

	bool GetDebugCallstack(const FFrame* Frame, FSolarisMapPathToClient&& MapPathToClient, const Verse::ECallstackOptions Options, Verse::FAddDiagnosticEntry&& AddDiagnosticEntry);
	static uLang::CUTF8String DemangleTaskName(const FString& PotentiallyMangledName);
	static uLang::CUTF8String DemangleFunctionName(const FString& MangledName);

private:

	// Bit allocation within a tracepoint/function/package id in order from LSB to MSB
	static const int IdPackageBits = 15;    // Bits used to encode the index of the package in the global package table
	static const int IdFunctionBits = 24;   // Bits used to encode the index of the function in the package's debug data function table
	static const int IdTracepointBits = 24; // Bits used to encode the index of the tracepoint within the function's trace point table (_not_ the byte code offset)

	// Bit allocation within a snippet/package id in order from LSB to MSB
	//static const int IdPackageBits = 15;    // Bits used to encode the index of the package in the global package table
	static const int IdSnippetBits = 31;    // Bits used to encode the index of the snippet in the package's debug data function table

	// Make a package id from the global package index
	static constexpr EPackageId MakePackageId(int32 PackageIndex)
	{
		return EPackageId(PackageIndex);
	}

	// Make a function id by combining the package index and the function index within that package into a 31-bit integer
	static constexpr EFunctionId MakeFunctionId(EPackageId PackageId, int32 FunctionIndexInPackage)
	{
		return EFunctionId(int64(PackageId) + (int64(FunctionIndexInPackage) << IdPackageBits));
	}

	// Make a tracepoint id by combining the function index and the tracepoint index within that function into a 31-bit integer
	static constexpr ETracepointId MakeTracepointId(EFunctionId FunctionId, int32 TracepointIndexInFunction)
	{ 
		return ETracepointId(int64(FunctionId) + (int64(TracepointIndexInFunction) << (IdPackageBits + IdFunctionBits)));
	}

	// Make a function id by combining the package index and the snippet index within that package into a 31-bit integer
	static constexpr ESnippetId MakeSnippetId(EPackageId PackageId, int32 SnippetIndexInPackage)
	{
		return ESnippetId(int64(PackageId) + (int64(SnippetIndexInPackage) << IdPackageBits));
	}

	// Extract components from an id
	template<typename T> static constexpr int32 GetPackageIndexFromId(T Id) { return int32(int64(Id) & ((1 << IdPackageBits) - 1)); }
	template<typename T> static constexpr int32 GetFunctionIndexFromId(T Id) { return int32((int64(Id) >> IdPackageBits) & ((1 << IdFunctionBits) - 1)); }
	template<typename T> static constexpr int32 GetTracepointIndexFromId(T Id) { return int32(int64(Id) >> (IdPackageBits + IdFunctionBits)); }
	template<typename T> static constexpr int32 GetSnippetIndexFromId(T Id) { return int32(int64(Id) >> IdPackageBits); }

	void OnPostGarbageCollect();

	// Check if any package was recently unloaded and reuse its slot
	int32 GetNewPackageIndex() const;

	// Given a valid package index, find its Verse package name
	FName GetVersePackageNameByPackageIndex(int32 PackageIndex) const;

	//~ Begin FGCObject interface
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override
	{
		return TEXT("FSolarisDebugDatabase");
	}
	//~ End FGCObject interface

	// Global index of all known debug data packages
	TArray<TObjectPtr<UVerseDebugData>> Packages;

	// Index for fast lookup
	TMap<FName, int32> PackageLookup;

	FDelegateHandle PostGCHandle;

    using FunctionCacheType = TMap<FObjectKey, FFoundFunction>;
	mutable FunctionCacheType FunctionCache;

	// Factory method for allocating new UVerseDebugData objects
	FSolarisDebugDataFactory DebugDataFactory;
};
