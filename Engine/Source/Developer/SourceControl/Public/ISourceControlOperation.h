// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "SourceControlResultInfo.h"

class ISourceControlOperation : public TSharedFromThis<ISourceControlOperation>
{
public:
	/**
	 * Virtual destructor
	 */
	virtual ~ISourceControlOperation() = default;

	/** Get the name of this operation, used as a unique identifier */
	virtual FName GetName() const = 0;

	/** Get the string to display when this operation is in progress */
	virtual FText GetInProgressString() const
	{
		return FText();
	}

	/** Retrieve any info, warning or error messages that may have accumulated during the operation. */
	virtual const FSourceControlResultInfo& GetResultInfo() const
	{
		// Implemented in subclasses
		static const FSourceControlResultInfo ResultInfo = FSourceControlResultInfo();
		return ResultInfo;
	}

	/** Add info message. */
	virtual void AddInfoMessage(const FText& InInfo)
	{
		// Implemented in subclasses
	}

	/** Add warning message. */
	virtual void AddWarningMessage(const FText& InWarning)
	{
		// Implemented in subclasses
	}

	/** Add error message. */
	virtual void AddErrorMessage(const FText& InError)
	{
		// Implemented in subclasses
	}

	UE_DEPRECATED(6.0, "Use AddInfoMessage instead.")
	virtual void AddInfoMessge(const FText& InInfo)
	{
		AddInfoMessage(InInfo);
	}

	UE_DEPRECATED(6.0, "Use AddErrorMessage instead.")
	virtual void AddErrorMessge(const FText& InError)
	{
		AddErrorMessage(InError);
	}

	/** Add tag. */
	virtual void AddTag(const FString& InTag)
	{
		// Implemented in subclasses
	}

	/**
	 * Append any info, warning or error messages that may have accumulated during the operation prior
	 * to returning a result, ensuring to keep any already accumulated info.
	 */
	virtual void AppendResultInfo(const FSourceControlResultInfo& InResultInfo)
	{
		// Implemented in subclasses
	}

	/**
	 * This will return true if the operation can be safely called from a background thread.
	 * Currently it is assumed to only the operation 'FDownloadFile' will return true at least
	 * until the API is made thread safe.
	 */
	virtual bool CanBeCalledFromBackgroundThreads() const
	{
		return false;
	}

	/**
	 * Returns true when the operation is allowed to log errors immediately when they are encountered.
	 */
	virtual bool ShouldLogErrors() const
	{
		return true;
	}

	/**
	 * Returns true when the operation is allowed to log info messages immediately when they are encountered.
	 */
	virtual bool ShouldLogInfos() const
	{
		return true;
	}

	/** Factory method for easier operation creation */
	template<typename Type, typename... TArgs>
	static TSharedRef<Type> Create(TArgs&&... Args)
	{
		return MakeShareable( new Type(Forward<TArgs>(Args)...));
	}
};

typedef TSharedRef<class ISourceControlOperation> FSourceControlOperationRef;
