// Copyright (c) 2026 Aleksandr Kardakov. Licensed under the MIT License. See LICENSE.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Nodes/ADSKBuiltinNodes.h"
#include "Program/ADSKDefinition.h"
#include "Runtime/ADSKNodeRegistry.h"
#include "Sources/ADSKValidation.h"
#include "Support/TempTree.h"
#include "Support/TestChecks.h"
#include "CQTest.h"

namespace FImportSourceSpecPrivate
{
	FString Agent(const TCHAR* Src)
	{
		return FString::Printf(TEXT("<Agent version=\"1\" id=\"a\">\n<Import src=\"%s\"/>\n")
			TEXT("<StateMachine id=\"m\" initial=\"s\"><State id=\"s\" tree=\"lib_wait\"/></StateMachine>\n</Agent>"), Src);
	}

	const TCHAR* Library = TEXT("<Library version=\"1\">\n<Tree id=\"lib_wait\"><Wait id=\"lib_wait_w\" duration=\"0\"/></Tree>\n</Library>");

	TSharedRef<const FADSKNodeRegistry> Registry()
	{
		const TSharedRef<FADSKNodeRegistry> Out = FADSKNodeRegistry::Create();
		FADSKBuiltinNodes::RegisterAll(*Out);
		Out->Freeze();
		return Out;
	}
}

using namespace FImportSourceSpecPrivate;

TEST_CLASS_WITH_FLAGS(FImportSourceSpec, "AdamskAI.Host.Import",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
{
	TEST_METHOD(AnImportResolvesInTheImportersRootFromAnySubdirectory)
	{
		const FADSKTempTree Tree;
		Tree.Write(TEXT("ai/enemies/grunt.xml"), Agent(TEXT("shared/lib.xml")));
		Tree.Write(TEXT("ai/shared/lib.xml"), Library);
		const FADSKSourceReadResult Read = FADSKValidation::ReadSource(Tree.Path(TEXT("ai")), TEXT("enemies/grunt.xml"), Registry());
		ASSERT_THAT(IsTrue(Read.Result.IsSuccess(), ADSKTest::FormatDiagnostics(Read.Result)));
		ASSERT_THAT(AreEqual(FString(TEXT("shared/lib.xml")), Read.Result.Definition->GetImports()[0]));
	}

	TEST_METHOD(AnImportNeverLeavesTheRootOrNamesAMount)
	{
		const FADSKTempTree Tree;
		Tree.Write(TEXT("lib.xml"), Library);
		Tree.Write(TEXT("ai/up.xml"), Agent(TEXT("../lib.xml")));
		Tree.Write(TEXT("ai/mount.xml"), Agent(TEXT("@Other/lib.xml")));
		for (const TCHAR* File : {TEXT("up.xml"), TEXT("mount.xml")})
		{
			const FADSKSourceReadResult Read = FADSKValidation::ReadSource(Tree.Path(TEXT("ai")), File, Registry());
			ASSERT_THAT(IsNotNull(Read.Result.FindFirst(EADSKDiagnosticCode::UnresolvedReference), ADSKTest::FormatDiagnostics(Read.Result)));
		}
	}

	TEST_METHOD(ValidateFilesChecksALibraryOnlyThroughItsImporters)
	{
		const FADSKTempTree Tree;
		Tree.Write(TEXT("ai/grunt.xml"), Agent(TEXT("shared/lib.xml")));
		Tree.Write(TEXT("ai/shared/lib.xml"), Library);
		const TArray<FADSKSourceReadResult> Results = FADSKValidation::ValidateFiles(Tree.Path(TEXT("ai")), Registry());
		ASSERT_THAT(AreEqual(1, Results.Num()));
		ASSERT_THAT(IsTrue(Results[0].Result.IsSuccess(), ADSKTest::FormatDiagnostics(Results[0].Result)));
	}
};

#endif
