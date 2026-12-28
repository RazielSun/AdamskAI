// Copyright (c) 2026 Aleksandr Kardakov. Licensed under the MIT License. See LICENSE.

#include "Compiler/ADSKCompilerInternal.h"

namespace ADSKImportsPrivate
{
	struct FImportState
	{
		FADSKXmlDocument& Document;
		const FString& Source;
		TArray<FADSKDiagnostic>& Diagnostics;
		bool bOk = true;

		void Error(const FString& InSource, EADSKDiagnosticCode Code, int32 Line, const TCHAR* Message)
		{
			FADSKDiagnostic& Diagnostic = Diagnostics.AddDefaulted_GetRef();
			Diagnostic.Code = Code;
			Diagnostic.Source = InSource;
			Diagnostic.Line = Line;
			Diagnostic.Message = Message;
			bOk = false;
		}
	};

	bool IsNamed(const FADSKXmlElement& Element, const TCHAR* Name) { return Element.Name.Equals(Name, ESearchCase::CaseSensitive); }

	/** The importer's `Input` or `Local` named Name, or null. */
	const FADSKXmlElement* FindDeclared(const FADSKXmlDocument& Document, const TCHAR* Section, const TCHAR* Kind, const FString& Name)
	{
		for (const int32 SectionIndex : Document.Elements[0].Children)
		{
			if (!IsNamed(Document.Elements[SectionIndex], Section)) continue;
			for (const int32 Child : Document.Elements[SectionIndex].Children)
			{
				const FADSKXmlElement& Slot = Document.Elements[Child];
				const FString* SlotName = Slot.FindAttribute(TEXT("name"));
				if (IsNamed(Slot, Kind) && SlotName && SlotName->Equals(Name, ESearchCase::CaseSensitive)) return &Slot;
			}
		}
		return nullptr;
	}

	/** Every `Input` / `Local` a library's `Requires` lists is declared by the importer with the same type. */
	void CheckRequires(FImportState& State, const FADSKXmlDocument& Library, const FADSKXmlElement& Requires, const FString& Src)
	{
		for (const int32 Child : Requires.Children)
		{
			const FADSKXmlElement& Need = Library.Elements[Child];
			const bool bInput = IsNamed(Need, TEXT("Input"));
			const FString* Name = Need.FindAttribute(TEXT("name"));
			const FString* Type = Need.FindAttribute(TEXT("type"));
			if ((!bInput && !IsNamed(Need, TEXT("Local"))) || !Name || !Type || Need.Attributes.Num() != 2 || !Need.Children.IsEmpty())
			{
				State.Error(Src, EADSKDiagnosticCode::UnknownElement, Need.Line, TEXT("Requires holds only <Input name type/> and <Local name type/>"));
				continue;
			}
			const FADSKXmlElement* Declared = FindDeclared(State.Document, bInput ? TEXT("Inputs") : TEXT("Locals"), *Need.Name, *Name);
			const FString* DeclaredType = Declared ? Declared->FindAttribute(TEXT("type")) : nullptr;
			if (!Declared)
			{
				State.Error(Src, EADSKDiagnosticCode::MissingRequired, Need.Line, TEXT("the importer does not declare this slot"));
			}
			else if (!DeclaredType || !DeclaredType->Equals(*Type, ESearchCase::CaseSensitive))
			{
				State.Error(Src, EADSKDiagnosticCode::TypeMismatch, Need.Line, TEXT("the importer declares this slot with another type"));
			}
		}
	}

	/** Copies Library's element Index and its subtree under Parent, lines moved into import ImportIndex's range. */
	int32 CopySubtree(FADSKXmlDocument& Document, const FADSKXmlDocument& Library, int32 Index, int32 Parent, int32 ImportIndex)
	{
		const int32 Copy = Document.Elements.Num();
		FADSKXmlElement& Out = Document.Elements.AddDefaulted_GetRef();
		const FADSKXmlElement& In = Library.Elements[Index];
		Out.Name = In.Name;
		Out.Line = In.Line + (ImportIndex + 1) * ADSKXml::ImportLineStride;
		Out.Parent = Parent;
		Out.Attributes = In.Attributes;
		for (const int32 Child : In.Children)
		{
			const int32 ChildCopy = CopySubtree(Document, Library, Child, Copy, ImportIndex);
			Document.Elements[Copy].Children.Add(ChildCopy);
		}
		return Copy;
	}

	/** Reads, checks and splices one library; false when it cannot be used at all. */
	bool ImportOne(FImportState& State, const FString& Src, int32 Line, const FADSKImportReader& ReadImport, TArray<int32>& OutTrees,
		TArray<FSHAHash>& OutHashes)
	{
		FString Text;
		if (!ReadImport || !ReadImport(Src, Text))
		{
			State.Error(State.Source, EADSKDiagnosticCode::UnresolvedReference, Line, TEXT("cannot read the imported library"));
			return false;
		}
		FADSKXmlDocument Library;
		if (!ADSKXml::Read(Src, Text, Library, State.Diagnostics)) { State.bOk = false; return false; }
		const FADSKXmlElement& Root = Library.Elements[0];
		const FString* Version = Root.FindAttribute(TEXT("version"));
		if (!IsNamed(Root, TEXT("Library")) || !Version || !Version->Equals(TEXT("1"), ESearchCase::CaseSensitive) || Root.Attributes.Num() != 1)
		{
			State.Error(Src, EADSKDiagnosticCode::UnknownElement, Root.Line, TEXT("an imported file's root must be <Library version=\"1\">"));
			return false;
		}
		OutHashes.Add(Library.SourceHash);
		const int32 ImportIndex = State.Document.ImportSources.Add(Src);
		for (const int32 Child : Root.Children)
		{
			const FADSKXmlElement& Element = Library.Elements[Child];
			if (IsNamed(Element, TEXT("Requires"))) { CheckRequires(State, Library, Element, Src); continue; }
			if (!IsNamed(Element, TEXT("Tree")))
			{
				State.Error(Src, EADSKDiagnosticCode::UnknownElement, Element.Line, TEXT("a library holds only Requires and Tree"));
				continue;
			}
			OutTrees.Add(CopySubtree(State.Document, Library, Child, 0, ImportIndex));
		}
		return true;
	}
}

bool ADSKImports::Merge(FADSKXmlDocument& Document, const FString& Source, const FADSKImportReader& ReadImport,
	TArray<FADSKDiagnostic>& Diagnostics)
{
	using namespace ADSKImportsPrivate;
	FImportState State{Document, Source, Diagnostics};
	TArray<int32> Kept, Imported;
	TArray<FSHAHash> Hashes;
	TSet<FString> Seen;
	const TArray<int32> RootChildren = Document.Elements[0].Children;
	for (const int32 Child : RootChildren)
	{
		const FADSKXmlElement& Element = Document.Elements[Child];
		if (!IsNamed(Element, TEXT("Import"))) { Kept.Add(Child); continue; }
		const int32 Line = Element.Line;
		const FString* Src = Element.FindAttribute(TEXT("src"));
		if (!Kept.IsEmpty())
		{
			State.Error(Source, EADSKDiagnosticCode::UnknownElement, Line, TEXT("Import comes before every other section"));
		}
		else if (!Src || Element.Attributes.Num() != 1 || !Element.Children.IsEmpty())
		{
			State.Error(Source, EADSKDiagnosticCode::MissingRequired, Line, TEXT("Import takes exactly src"));
		}
		else if (Seen.Contains(*Src))
		{
			State.Error(Source, EADSKDiagnosticCode::DuplicateId, Line, TEXT("library imported twice"));
		}
		else
		{
			Seen.Add(*Src);
			ImportOne(State, *Src, Line, ReadImport, Imported, Hashes);
		}
	}
	if (Hashes.IsEmpty() || !State.bOk)
	{
		return State.bOk;
	}
	Kept.Append(Imported);
	Document.Elements[0].Children = MoveTemp(Kept);
	TArray<uint8> Bytes(Document.SourceHash.Hash, sizeof(Document.SourceHash.Hash));
	for (const FSHAHash& Hash : Hashes) Bytes.Append(Hash.Hash, sizeof(Hash.Hash));
	FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num(), Document.SourceHash.Hash);
	return true;
}
