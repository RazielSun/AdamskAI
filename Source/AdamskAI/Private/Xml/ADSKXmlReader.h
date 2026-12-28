// Copyright (c) 2026 Aleksandr Kardakov. Licensed under the MIT License. See LICENSE.

#pragma once

#include "Program/ADSKDiagnostic.h"
#include "CoreMinimal.h"
#include "Misc/SecureHash.h"

struct FADSKXmlAttribute
{
	FString Name;
	FString Value;
};

struct FADSKXmlElement
{
	FString Name;
	int32 Line = 0;
	int32 Parent = INDEX_NONE;
	TArray<int32> Children;
	/** Authored order. Expat has already rejected duplicates. */
	TArray<FADSKXmlAttribute> Attributes;

	/** Exact-case attribute lookup; null when absent. */
	const FString* FindAttribute(FStringView AttributeName) const;
};

/** Element zero is the single root after a successful read. */
struct FADSKXmlDocument
{
	TArray<FADSKXmlElement> Elements;
	/** SHA-1 of the exact UTF-8 bytes handed to the parser; with imports, of this hash and each library's. */
	FSHAHash SourceHash;
	/** Imported library names in `Import` order; an element from library I carries Line + (I + 1) * ImportLineStride. */
	TArray<FString> ImportSources;
};

namespace ADSKXml
{
	/** Larger than any line of a source within the size limit. */
	inline constexpr int32 ImportLineStride = 1 << 20;
	inline int32 LocalLine(int32 Line) { return Line % ImportLineStride; }
	/** INDEX_NONE for a line of the behavior file itself. */
	inline int32 ImportIndex(int32 Line) { return Line / ImportLineStride - 1; }
}

namespace ADSKXml
{
	/** Rejects PI, DOCTYPE, CDATA and text content. True only when no diagnostic was added. */
	bool Read(const FString& SourceName, const FString& Text, FADSKXmlDocument& OutDocument,
		TArray<FADSKDiagnostic>& OutDiagnostics);
}
