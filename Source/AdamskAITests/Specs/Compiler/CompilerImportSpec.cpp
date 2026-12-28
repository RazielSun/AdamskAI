// Copyright (c) 2026 Aleksandr Kardakov. Licensed under the MIT License. See LICENSE.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Support/ExecutionTestSupport.h"
#include "Support/CompilerSpecSupport.h"
#include "CQTest.h"

using Code = EADSKDiagnosticCode;

namespace FCompilerImportSpecPrivate
{
	/** The importer: Import on line 2, Inputs on 3, the state on 5. */
	FString Agent(const FString& Imports, const FString& InputType = TEXT("Vector"), const FString& StateTree = TEXT("own"))
	{
		return TEXT("<Agent version=\"1\" id=\"imp\">\n") + Imports + TEXT("\n")
			TEXT("<Inputs><Input name=\"Goal\" type=\"") + InputType + TEXT("\" required=\"true\"/></Inputs>\n")
			TEXT("<StateMachine id=\"m\" initial=\"s\">\n")
			TEXT("<State id=\"s\" tree=\"") + StateTree + TEXT("\"/>\n")
			TEXT("</StateMachine>\n")
			TEXT("<Tree id=\"own\"><Run id=\"own_run\" tree=\"shared_go\"/></Tree>\n</Agent>");
	}

	/** Requires on line 2; the tree on line 3; a second tree on line 4. */
	const TCHAR* Library =
		TEXT("<Library version=\"1\">\n")
		TEXT("<Requires><Input name=\"Goal\" type=\"Vector\"/></Requires>\n")
		TEXT("<Tree id=\"shared_go\"><Wait id=\"shared_go_wait\" duration=\"0\"/></Tree>\n")
		TEXT("<Tree id=\"shared_spare\"><Wait id=\"shared_spare_wait\" duration=\"0\"/></Tree>\n")
		TEXT("</Library>");

	FADSKCompileResult Compile(const FString& Xml, TMap<FString, FString> Files)
	{
		const TSharedRef<FADSKTestLeafLog> Log = MakeShared<FADSKTestLeafLog>();
		return FADSKCompiler::Compile(TEXT("imp.xml"), Xml, FADSKTestNodes::MakeFrozenRegistry(Log),
			[Files = MoveTemp(Files)](const FString& Src, FString& OutText)
			{
				const FString* Found = Files.Find(Src);
				if (Found) OutText = *Found;
				return Found != nullptr;
			});
	}

	const FADSKDiagnostic* Find(const FADSKCompileResult& Result, Code Expected)
	{
		return Result.Diagnostics.FindByPredicate([Expected](const FADSKDiagnostic& D) { return D.Code == Expected; });
	}

	FString Import(const TCHAR* Src) { return FString::Printf(TEXT("<Import src=\"%s\"/>"), Src); }
}

using namespace FCompilerImportSpecPrivate;

TEST_CLASS_WITH_FLAGS(FCompilerImportSpec, "AdamskAI.Compiler.Import",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
{
	TEST_METHOD(AnImportedTreeRunsThroughRunAndAnUnusedOneIsNoNoise)
	{
		const FADSKCompileResult Result = Compile(Agent(Import(TEXT("lib/go.xml"))), {{TEXT("lib/go.xml"), Library}});
		ASSERT_THAT(IsTrue(Result.IsSuccess(), ADSKTest::FormatDiagnostics(Result)));
		ASSERT_THAT(IsTrue(Result.Diagnostics.IsEmpty(), ADSKTest::FormatDiagnostics(Result)));
		ASSERT_THAT(AreEqual(1, Result.Definition->GetImports().Num()));
		ASSERT_THAT(IsTrue(Result.Definition->GetNodes().ContainsByPredicate([](const FADSKNodeDefinition& N)
			{ return N.Id == FName(TEXT("shared_go_wait")) && N.Line == 3; })));
	}

	TEST_METHOD(ALibraryChangeChangesTheSourceHash)
	{
		const FADSKCompileResult A = Compile(Agent(Import(TEXT("lib/go.xml"))), {{TEXT("lib/go.xml"), Library}});
		FString Changed = Library;
		Changed.ReplaceInline(TEXT("duration=\"0\"/></Tree>\n<Tree id=\"shared_spare\""), TEXT("duration=\"1\"/></Tree>\n<Tree id=\"shared_spare\""));
		const FADSKCompileResult B = Compile(Agent(Import(TEXT("lib/go.xml"))), {{TEXT("lib/go.xml"), Changed}});
		ASSERT_THAT(IsTrue(A.IsSuccess() && B.IsSuccess()));
		ASSERT_THAT(IsFalse(A.Definition->GetSourceHash() == B.Definition->GetSourceHash()));
	}

	TEST_METHOD(AnUnreadableImportIsUnresolvedAtItsLine)
	{
		const FADSKCompileResult Result = Compile(Agent(Import(TEXT("lib/none.xml"))), {});
		const FADSKDiagnostic* D = Find(Result, Code::UnresolvedReference);
		ASSERT_THAT(IsNotNull(D, ADSKTest::FormatDiagnostics(Result)));
		ASSERT_THAT(AreEqual(FString(TEXT("imp.xml")), D->Source));
		ASSERT_THAT(AreEqual(2, D->Line));
		ASSERT_THAT(IsFalse(Result.IsSuccess()));
	}

	TEST_METHOD(AMissingOrMistypedRequiredSlotIsReportedInTheLibrary)
	{
		const FADSKCompileResult Mistyped = Compile(Agent(Import(TEXT("lib/go.xml")), TEXT("Bool")), {{TEXT("lib/go.xml"), Library}});
		const FADSKDiagnostic* D = Find(Mistyped, Code::TypeMismatch);
		ASSERT_THAT(IsNotNull(D, ADSKTest::FormatDiagnostics(Mistyped)));
		ASSERT_THAT(AreEqual(FString(TEXT("lib/go.xml")), D->Source));
		ASSERT_THAT(AreEqual(2, D->Line));
		FString NeedsLocal = Library;
		NeedsLocal.ReplaceInline(TEXT("</Requires>"), TEXT("<Local name=\"Missing\" type=\"Int\"/></Requires>"));
		const FADSKCompileResult Missing = Compile(Agent(Import(TEXT("lib/go.xml"))), {{TEXT("lib/go.xml"), NeedsLocal}});
		ASSERT_THAT(IsNotNull(Find(Missing, Code::MissingRequired), ADSKTest::FormatDiagnostics(Missing)));
	}

	TEST_METHOD(ATreeIdClashIsADuplicateReportedInTheLibrary)
	{
		FString Clash = Library;
		Clash.ReplaceInline(TEXT("<Tree id=\"shared_spare\">"), TEXT("<Tree id=\"own\">"));
		const FADSKCompileResult Result = Compile(Agent(Import(TEXT("lib/go.xml"))), {{TEXT("lib/go.xml"), Clash}});
		const FADSKDiagnostic* D = Find(Result, Code::DuplicateId);
		ASSERT_THAT(IsNotNull(D, ADSKTest::FormatDiagnostics(Result)));
		ASSERT_THAT(AreEqual(FString(TEXT("lib/go.xml")), D->Source));
		ASSERT_THAT(AreEqual(4, D->Line));
	}

	TEST_METHOD(ImportIsFirstOnceWithOnlySrcAndALibraryHoldsOnlyRequiresAndTrees)
	{
		const TMap<FString, FString> Files = {{TEXT("lib/go.xml"), Library}};
		ASSERT_THAT(IsNotNull(Find(Compile(Agent(Import(TEXT("lib/go.xml")) + Import(TEXT("lib/go.xml"))), Files), Code::DuplicateId)));
		ASSERT_THAT(IsNotNull(Find(Compile(Agent(TEXT("<Import src=\"lib/go.xml\" as=\"x\"/>")), Files), Code::MissingRequired)));
		FString Late = Agent(FString());
		Late.ReplaceInline(TEXT("</Agent>"), *(Import(TEXT("lib/go.xml")) + TEXT("</Agent>")));
		ASSERT_THAT(IsNotNull(Find(Compile(Late, Files), Code::UnknownElement)));
		ASSERT_THAT(IsNotNull(Find(Compile(Agent(Import(TEXT("lib/go.xml"))), {{TEXT("lib/go.xml"), TEXT("<Agent version=\"1\"/>")}}), Code::UnknownElement)));
		FString Nested = Library;
		Nested.ReplaceInline(TEXT("<Requires>"), TEXT("<Import src=\"lib/other.xml\"/><Requires>"));
		ASSERT_THAT(IsNotNull(Find(Compile(Agent(Import(TEXT("lib/go.xml"))), {{TEXT("lib/go.xml"), Nested}}), Code::UnknownElement)));
	}

	TEST_METHOD(WithoutAReaderAnImportIsUnresolved)
	{
		const FADSKCompileResult Result = FCompilerSpecSupport::Load(Agent(Import(TEXT("lib/go.xml"))));
		ASSERT_THAT(IsNotNull(Find(Result, Code::UnresolvedReference), ADSKTest::FormatDiagnostics(Result)));
	}

	TEST_METHOD(IsLibraryReadsTheRoot)
	{
		ASSERT_THAT(IsTrue(FADSKCompiler::IsLibrary(Library)));
		ASSERT_THAT(IsFalse(FADSKCompiler::IsLibrary(Agent(FString()))));
		ASSERT_THAT(IsFalse(FADSKCompiler::IsLibrary(TEXT("<Library"))));
	}
};

#endif
