// Copyright (c) 2026 Aleksandr Kardakov. Licensed under the MIT License. See LICENSE.

#include "Brain/ADSKWorldSubsystem.h"
#include "Brain/ADSKBrainComponent.h"
#include "Brain/ADSKHostServices.h"
#include "Catalogue/ADSKRegistryAssembly.h"
#include "Settings/ADSKSettings.h"
#include "Sources/ADSKSourcePath.h"
#include "Trace/ADSKTrace.h"
#include "Sources/ADSKValidation.h"
#include "Engine/World.h"
#include "Runtime/ADSKParallelTick.h"
#include "Misc/Paths.h"
#include "ADSKHostModule.h"
#include "Program/ADSKDefinition.h"
#include "UObject/SoftObjectPath.h"
#include "GameplayTagsManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Engine/AssetManager.h"
#include "Engine/StreamableManager.h"
#include "Tasks/Task.h"
#include "UObject/UObjectHash.h"
#include "Trace/ADSKStats.h"

DECLARE_CYCLE_STAT(TEXT("Acquire"), STAT_ADSKAcquire, STATGROUP_AdamskAI);
DECLARE_DWORD_ACCUMULATOR_STAT(TEXT("Synchronous compiles"), STAT_ADSKSynchronousCompiles, STATGROUP_AdamskAI);

struct UADSKWorldSubsystem::FPrewarm
{
	UE::Tasks::TTask<FADSKSourceReadResult> Compile;
	/** Published by this prewarm; a reload that replaced it meanwhile makes the streamed assets moot. */
	TSharedPtr<const FADSKDefinition> Definition;
	TSharedPtr<FStreamableHandle> Streaming;
};

const TCHAR* LexToString(EADSKReloadResult Result)
{
	switch (Result)
	{
	case EADSKReloadResult::Queued: return TEXT("queued");
	case EADSKReloadResult::Unchanged: return TEXT("unchanged");
	case EADSKReloadResult::Rejected: return TEXT("rejected");
	case EADSKReloadResult::NotLoaded: return TEXT("not-loaded");
	}
	return TEXT("unknown");
}

namespace ADSKWorldSubsystemPrivate
{
	/** `compile`, then the first errors as `file:line: code message`, so a caller needs no log to see why. */
	FString DescribeFailedCompile(const FString& Path, const FADSKSourceReadResult& Read)
	{
		FString Out = TEXT("compile");
		int32 Shown = 0;
		for (const FADSKDiagnostic& Diagnostic : Read.Result.Diagnostics)
		{
			if (Diagnostic.Severity != EADSKSeverity::Error) continue;
			if (++Shown > 5) { Out += TEXT("\n  ..."); break; }
			Out += FString::Printf(TEXT("\n  %s:%d: %s %s"), *Path, Diagnostic.Line, LexToString(Diagnostic.Code), *Diagnostic.Message);
		}
		return Out;
	}
}

int32 UADSKWorldSubsystem::LiveCount = 0;
bool UADSKWorldSubsystem::DoesSupportWorldType(EWorldType::Type Type) const { return Type == EWorldType::Game || Type == EWorldType::PIE; }
void UADSKWorldSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	++LiveCount;
	PreActorTickHandle = FWorldDelegates::OnWorldPreActorTick.AddUObject(this, &UADSKWorldSubsystem::OnWorldPreActorTick);
	// Compiles overlap the level load. Skipped for the placeholder world before the first LoadMap (no game instance)
	// and on clients, which run no brains.
	const UADSKSettings* Settings = GetDefault<UADSKSettings>();
	if (!GetWorld()->GetGameInstance()) return;
	if (GetWorld()->GetNetMode() == NM_Client && !Settings->bPrewarmOnClients) return;
	for (const FString& File : Settings->PrewarmFiles) Prewarm(File);
}
void UADSKWorldSubsystem::Deinitialize()
{
	if (PreActorTickHandle.IsValid()) FWorldDelegates::OnWorldPreActorTick.Remove(PreActorTickHandle);
	PreActorTickHandle.Reset();
	for (TPair<FString, FSourceRecord>& Pair : Sources)
	{
		if (Pair.Value.Prewarm && Pair.Value.Prewarm->Streaming) Pair.Value.Prewarm->Streaming->CancelHandle();
		// The compile only reads the file and the registry it holds, so it is left to finish unobserved.
	}
	Sources.Reset();
	--LiveCount;
	Super::Deinitialize();
}
FString UADSKWorldSubsystem::GetRoot() const
{
#if WITH_AUTOMATION_TESTS
	if (!TestRoot.IsEmpty()) return TestRoot;
#endif
	return UADSKSettings::GetBehaviorRootDir();
}
TSharedPtr<const FADSKDefinition> UADSKWorldSubsystem::Acquire(FStringView RelativePath, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UADSKWorldSubsystem::Acquire);
	SCOPE_CYCLE_COUNTER(STAT_ADSKAcquire);
	FString Path; if (!FADSKSourcePath::Normalize(RelativePath, Path)) { OutError = TEXT("source-read"); return nullptr; }
	if (const FSourceRecord* Existing = Sources.Find(Path); Existing && Existing->Prewarm) AdvancePrewarm(Path, true);
	// Found again: loading during the prewarm can add sources and move the map's records.
	if (const FSourceRecord* Existing = Sources.Find(Path); Existing && Existing->Active) return Existing->Active;
	TSharedPtr<const FADSKNodeRegistry> Registry = GetRegistry(OutError);
	if (!Registry) return nullptr;
	FADSKSourceReadResult Read = FADSKValidation::ReadSource(GetRoot(), Path, Registry.ToSharedRef());
	if (!Read.Result.Definition) { OutError = Read.bReadFailed ? TEXT("source-read") : ADSKWorldSubsystemPrivate::DescribeFailedCompile(Path, Read); return nullptr; }
	FSourceRecord& Record = Sources.FindOrAdd(Path);
	++SynchronousCompiles;
	INC_DWORD_STAT(STAT_ADSKSynchronousCompiles);
	if (!Record.bWarnedSynchronous)
	{
		Record.bWarnedSynchronous = true;
		UE_LOG(LogAdamskAIHost, Display, TEXT("%s was compiled on the game thread at its first use; list it in PrewarmFiles to compile it on a worker as the world loads"), *Path);
	}
	TArray<TStrongObjectPtr<UObject>> Refs;
	LoadObjectPaths(Path, *Read.Result.Definition, Refs);
	FSourceRecord& Loaded = Sources.FindOrAdd(Path);
	Loaded.ActiveRefs = MoveTemp(Refs);
	Loaded.Active = Read.Result.Definition; return Read.Result.Definition;
}

void UADSKWorldSubsystem::Prewarm(FStringView RelativePath)
{
	FString Path; if (!FADSKSourcePath::Normalize(RelativePath, Path)) { UE_LOG(LogAdamskAIHost, Warning, TEXT("prewarm: invalid behavior path '%.*s'"), RelativePath.Len(), RelativePath.GetData()); return; }
	FSourceRecord& Record = Sources.FindOrAdd(Path);
	if (Record.Active || Record.Prewarm) return;
	FString Error;
	const TSharedPtr<const FADSKNodeRegistry> Registry = GetRegistry(Error);
	if (!Registry) { UE_LOG(LogAdamskAIHost, Warning, TEXT("prewarm %s: %s"), *Path, *Error); return; }
	Record.Prewarm = MakeShared<FPrewarm>();
	Record.Prewarm->Compile = LaunchCompile(Path, Registry.ToSharedRef());
}

UE::Tasks::TTask<FADSKSourceReadResult> UADSKWorldSubsystem::LaunchCompile(const FString& Path, const TSharedRef<const FADSKNodeRegistry>& Registry) const
{
	// Mounts are game-thread state, so the file is located here and only read and compiled on the worker.
	return UE::Tasks::Launch(UE_SOURCE_LOCATION, [Location = FADSKValidation::Locate(GetRoot(), Path), Registry]()
	{
		return FADSKValidation::ReadSource(Location, Registry);
	});
}

void UADSKWorldSubsystem::AdvancePrewarm(const FString& Path, bool bWait)
{
	// Streaming and loading run other code that may add sources, which moves records: the record is found again after
	// each of them, and the prewarm is held by its own reference.
	FSourceRecord* Record = Sources.Find(Path);
	if (!Record || !Record->Prewarm) return;
	const TSharedRef<FPrewarm> Prewarm = Record->Prewarm.ToSharedRef();
	if (!Prewarm->Definition)
	{
		if (!bWait && !Prewarm->Compile.IsCompleted()) return;
		const TSharedPtr<const FADSKDefinition> Compiled = Prewarm->Compile.GetResult().Result.Definition;
		// A failed prewarm reports nothing itself: the Acquire that follows compiles again and says why.
		if (!Compiled || Record->Active) { Record->Prewarm.Reset(); return; }
		Prewarm->Definition = Compiled;
		Record->Active = Compiled;
		TArray<FSoftObjectPath> Paths;
		for (const FADSKObjectPathField& Field : ADSK::GetObjectPathFields(*Compiled)) if (!Field.Path.IsNull()) Paths.AddUnique(Field.Path);
		if (!Paths.IsEmpty() && UAssetManager::IsInitialized()) Prewarm->Streaming = UAssetManager::GetStreamableManager().RequestAsyncLoad(MoveTemp(Paths));
	}
	if (Prewarm->Streaming && Prewarm->Streaming->IsLoadingInProgress())
	{
		if (!bWait) return;
		Prewarm->Streaming->WaitUntilComplete();
	}
	Record = Sources.Find(Path);
	if (!Record || Record->Prewarm != Prewarm) return;
	// Streamed objects are in memory now, so this only finds and retains them (and warns once for each missing one).
	if (Record->Active == Prewarm->Definition)
	{
		TArray<TStrongObjectPtr<UObject>> Refs;
		LoadObjectPaths(Path, *Prewarm->Definition, Refs);
		Record = Sources.Find(Path);
		if (!Record) return;
		if (Record->Active == Prewarm->Definition) Record->ActiveRefs = MoveTemp(Refs);
	}
	if (Record->Prewarm == Prewarm) Record->Prewarm.Reset();
}

void UADSKWorldSubsystem::LoadObjectPaths(const FString& Source, const FADSKDefinition& Definition, TArray<TStrongObjectPtr<UObject>>& OutRefs)
{
	// Loading runs other code that may add sources: the record is looked up for each warning, never held across a load.
	const auto Warned = [this, &Source](const FString& Key) { bool bWarned = false; Sources.FindOrAdd(Source).WarnedMissing.Add(Key, &bWarned); return bWarned; };
	OutRefs.Reset();
	TSet<FSoftObjectPath> Seen;
	for (const FADSKObjectPathField& Field : ADSK::GetObjectPathFields(Definition))
	{
		if (Field.Path.IsNull()) continue;
		bool bAlready = false; Seen.Add(Field.Path, &bAlready);
		if (bAlready) continue;
		// A native class is loaded with its module or not at all; asking the loader for a missing one only adds a warning.
		UObject* Object = Field.Path.GetLongPackageName().StartsWith(TEXT("/Script/")) ? Field.Path.ResolveObject() : Field.Path.TryLoad();
		const UClass* Class = Cast<UClass>(Object);
		const bool bFits = Object && (!Field.bClass || (Class && (!Field.MetaClass || Class->IsChildOf(Field.MetaClass))));
		if (Object) { OutRefs.Emplace(Object); }
		if (bFits) continue;
		if (Warned(Field.Path.ToString())) continue;
		if (!Object) { UE_LOG(LogAdamskAIHost, Warning, TEXT("%s: could not load object '%s' (node %s)"), *Source, *Field.Path.ToString(), *Field.NodeId.ToString()); }
		else { UE_LOG(LogAdamskAIHost, Warning, TEXT("%s: '%s' is not a %s class (node %s)"), *Source, *Field.Path.ToString(),
			Field.MetaClass ? *Field.MetaClass->GetName() : TEXT("UObject"), *Field.NodeId.ToString()); }
	}
	for (const FADSKTagField& Field : ADSK::GetTagFields(Definition))
	{
		if (UGameplayTagsManager::Get().RequestGameplayTag(Field.Tag, false).IsValid()) continue;
		if (!Warned(Field.Tag.ToString())) UE_LOG(LogAdamskAIHost, Warning, TEXT("%s: gameplay tag '%s' is not registered (node %s)"), *Source, *Field.Tag.ToString(), *Field.NodeId.ToString());
	}
	// Assets are resolvable now: a node whose configuration the asset cannot serve is reported once.
	for (const FADSKNodeDefinition& Node : Definition.GetNodes())
	{
		FString Error;
		if (!Node.Descriptor || !Node.Descriptor->ValidateAssets || !Node.Config.IsValid() || Node.Descriptor->ValidateAssets(Node.Config.GetMemory(), Error)) continue;
		if (!Warned(Node.AuthoredId + TEXT(": ") + Error)) UE_LOG(LogAdamskAIHost, Warning, TEXT("%s:%d: node %s: %s"), *Source, Node.Line, *Node.AuthoredId, *Error);
	}
}

#if WITH_AUTOMATION_TESTS
int32 UADSKWorldSubsystem::GetActiveRetainedCount(FStringView RelativePath) const
{
	FString Path; if (!FADSKSourcePath::Normalize(RelativePath, Path)) return 0;
	const FSourceRecord* Record = Sources.Find(Path); return Record ? Record->ActiveRefs.Num() : 0;
}

bool UADSKWorldSubsystem::IsReloadCompiling(FStringView RelativePath) const
{
	FString Path; if (!FADSKSourcePath::Normalize(RelativePath, Path)) return false;
	const FSourceRecord* Record = Sources.Find(Path); return Record && Record->ReloadCompile.IsSet();
}

void UADSKWorldSubsystem::FinishReloadsForTest()
{
	// A superseded compile launches its successor, which is waited for in the next round.
	for (int32 Round = 0; Round < 8; ++Round)
	{
		AdvanceReloads(true);
		bool bRunning = false;
		for (const TPair<FString, FSourceRecord>& Pair : Sources) bRunning = bRunning || Pair.Value.ReloadCompile.IsSet();
		if (!bRunning) return;
	}
}

bool UADSKWorldSubsystem::IsPrewarming(FStringView RelativePath) const
{
	FString Path; if (!FADSKSourcePath::Normalize(RelativePath, Path)) return false;
	const FSourceRecord* Record = Sources.Find(Path); return Record && Record->Prewarm.IsValid();
}

int32 UADSKWorldSubsystem::GetPendingRetainedCount(FStringView RelativePath) const
{
	FString Path; if (!FADSKSourcePath::Normalize(RelativePath, Path)) return 0;
	const FSourceRecord* Record = Sources.Find(Path); return Record ? Record->PendingRefs.Num() : 0;
}
#endif

TSharedPtr<const FADSKNodeRegistry> UADSKWorldSubsystem::GetRegistry(FString& OutError) const
{
	TSharedPtr<const FADSKNodeRegistry> Registry;
#if WITH_AUTOMATION_TESTS
	Registry = TestRegistry;
#endif
	if (!Registry)
	{
		TArray<FString> Errors;
		Registry = FADSKRegistryAssembly::TryGet(Errors);
		if (!Registry) OutError = Errors.IsEmpty() ? TEXT("catalogue-setup") : FString::Join(Errors, TEXT("; "));
	}
	return Registry;
}

EADSKReloadResult UADSKWorldSubsystem::RequestReload(FStringView RelativePath, FString& OutDiagnostics)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UADSKWorldSubsystem::RequestReload);
	FString Path;
	if (!FADSKSourcePath::Normalize(RelativePath, Path)) { OutDiagnostics = TEXT("source-read"); return EADSKReloadResult::Rejected; }
	FSourceRecord* Record = Sources.Find(Path);
	if (!Record || !Record->Active) { OutDiagnostics = TEXT("not-loaded"); return EADSKReloadResult::NotLoaded; }
	// A known source always discards the old candidate first. An invalid latest edit must cancel it.
	Record->Pending.Reset();
	Record->PendingRefs.Reset();
	// This reads the file now, so an asynchronous compile still running read an older edit; its result is dropped.
	if (Record->ReloadCompile.IsSet())
	{
		Record->bReloadCompileSuperseded = true;
		Record->bReloadAgain = false;
	}
	FString RegistryError;
	const TSharedPtr<const FADSKNodeRegistry> Registry = GetRegistry(RegistryError);
	if (!Registry) { Record->LastDiagnostics = RegistryError; OutDiagnostics = RegistryError; return EADSKReloadResult::Rejected; }
	return PrepareCandidate(Path, *Record, FADSKValidation::ReadSource(GetRoot(), Path, Registry.ToSharedRef()), OutDiagnostics);
}

EADSKReloadResult UADSKWorldSubsystem::PrepareCandidate(const FString& Path, FSourceRecord& Record, const FADSKSourceReadResult& Read, FString& OutDiagnostics)
{
	if (!Read.Result.Definition)
	{
		Record.LastDiagnostics = Read.bReadFailed ? Read.ReportCode : ADSKWorldSubsystemPrivate::DescribeFailedCompile(Path, Read);
		OutDiagnostics = Record.LastDiagnostics;
		return EADSKReloadResult::Rejected;
	}
	if (Read.Result.Definition->GetCompositeHash() == Record.Active->GetCompositeHash())
	{
		Record.LastDiagnostics.Reset(); OutDiagnostics.Reset(); return EADSKReloadResult::Unchanged;
	}
	for (UADSKBrainComponent* Brain : BrainRegistry.GetLive(Path))
	{
		FString Error;
		if (!Brain->ValidateBindings(*Read.Result.Definition, Error))
		{
			Record.LastDiagnostics = Error; OutDiagnostics = Error; return EADSKReloadResult::Rejected;
		}
	}
	TArray<TStrongObjectPtr<UObject>> Refs;
	LoadObjectPaths(Path, *Read.Result.Definition, Refs);
	// Record may have moved while objects loaded.
	FSourceRecord& Loaded = Sources.FindOrAdd(Path);
	Loaded.PendingRefs = MoveTemp(Refs);
	Loaded.Pending = Read.Result.Definition;
	Loaded.LastDiagnostics.Reset(); OutDiagnostics.Reset();
	return EADSKReloadResult::Queued;
}

bool UADSKWorldSubsystem::RequestReloadAsync(FStringView RelativePath)
{
	FString Path;
	if (!FADSKSourcePath::Normalize(RelativePath, Path)) return false;
	FSourceRecord* Record = Sources.Find(Path);
	if (!Record || !Record->Active)
	{
		// A changed library reloads every active behavior that imports it.
		// an import names a file in its importer's own root, so it is compared mounted and normalized.
		TArray<FString> Importers;
		for (const TPair<FString, FSourceRecord>& Pair : Sources)
		{
			if (!Pair.Value.Active) continue;
			FString Mount, Relative;
			const FString Prefix = FADSKSourcePath::SplitMount(Pair.Key, Mount, Relative) ? TEXT("@") + Mount + TEXT("/") : FString();
			for (const FString& Import : Pair.Value.Active->GetImports())
			{
				FString Key;
				if (FADSKSourcePath::Normalize(Prefix + Import, Key) && Key.Equals(Path, ESearchCase::CaseSensitive)) { Importers.Add(Pair.Key); break; }
			}
		}
		bool bAny = false;
		for (const FString& Importer : Importers) bAny |= RequestReloadAsync(Importer);
		return bAny;
	}
	// A newer request supersedes a candidate queued before it, valid or not.
	Record->Pending.Reset();
	Record->PendingRefs.Reset();
	if (Record->ReloadCompile.IsSet()) { Record->bReloadAgain = true; return true; }
	LaunchReloadCompile(Path, *Record);
	return Record->ReloadCompile.IsSet();
}

void UADSKWorldSubsystem::LaunchReloadCompile(const FString& Path, FSourceRecord& Record)
{
	FString Error;
	const TSharedPtr<const FADSKNodeRegistry> Registry = GetRegistry(Error);
	if (!Registry) { Record.LastDiagnostics = Error; Record.LastAsyncResult = EADSKReloadResult::Rejected; return; }
	Record.bReloadAgain = false;
	Record.bReloadCompileSuperseded = false;
	Record.ReloadCompile = LaunchCompile(Path, Registry.ToSharedRef());
}

void UADSKWorldSubsystem::AdvanceReloads(bool bWait)
{
	TArray<FString> Paths;
	for (const TPair<FString, FSourceRecord>& Pair : Sources) if (Pair.Value.ReloadCompile.IsSet()) Paths.Add(Pair.Key);
	Paths.Sort();
	for (const FString& Path : Paths)
	{
		FSourceRecord* Record = Sources.Find(Path);
		if (!Record || !Record->ReloadCompile.IsSet() || (!bWait && !Record->ReloadCompile->IsCompleted())) continue;
		const FADSKSourceReadResult Read = Record->ReloadCompile->GetResult();
		Record->ReloadCompile.Reset();
		// A newer edit arrived while this compiled: it supersedes this result, like a second RequestReload would.
		if (Record->bReloadAgain) { LaunchReloadCompile(Path, *Record); continue; }
		// A synchronous RequestReload read the file after this compile did, and its candidate stands.
		if (Record->bReloadCompileSuperseded) { Record->bReloadCompileSuperseded = false; continue; }
		if (!Record->Active) continue;
		Record->Pending.Reset();
		Record->PendingRefs.Reset();
		FString Diagnostics;
		const EADSKReloadResult Result = PrepareCandidate(Path, *Record, Read, Diagnostics);
		// PrepareCandidate loads objects, which may add sources and move this record.
		if (FSourceRecord* After = Sources.Find(Path)) After->LastAsyncResult = Result;
		UE_LOG(LogAdamskAIHost, Log, TEXT("AdamskAI reload %s: %s%s%s"), *Path, LexToString(Result), Diagnostics.IsEmpty() ? TEXT("") : TEXT(" "), *Diagnostics);
	}
}

TOptional<EADSKReloadResult> UADSKWorldSubsystem::GetLastAsyncReloadResult(FStringView RelativePath) const
{
	FString Path; if (!FADSKSourcePath::Normalize(RelativePath, Path)) return {};
	const FSourceRecord* Record = Sources.Find(Path); return Record ? Record->LastAsyncResult : TOptional<EADSKReloadResult>();
}

void UADSKWorldSubsystem::OnWorldPreActorTick(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	if (World != GetWorld()) return;
	// Paths first: advancing a prewarm loads objects, which may add sources while the map is iterated.
	TArray<FString> Prewarming;
	for (const TPair<FString, FSourceRecord>& Pair : Sources) if (Pair.Value.Prewarm) Prewarming.Add(Pair.Key);
	for (const FString& Path : Prewarming) AdvancePrewarm(Path, false);
	AdvanceReloads(false);
	CommitPendingReloads();
	// A paused world ticks no actors, so it ticks no managed brains either.
	if (TickType == LEVELTICK_All) TickManagedBrains(DeltaSeconds);
}

void UADSKWorldSubsystem::AddManagedBrain(UADSKBrainComponent* Brain)
{
	ManagedTicker.Add(Brain);
}

void UADSKWorldSubsystem::RemoveManagedBrain(UADSKBrainComponent* Brain)
{
	ManagedTicker.Remove(Brain);
}

IADSKHostServices& UADSKWorldSubsystem::GetHostServices() const
{
	return HostServices ? *HostServices : IADSKHostServices::Engine();
}

void UADSKWorldSubsystem::TickManagedBrains(float Delta)
{
	if (ManagedTicker.Num() == 0) return;
	GetHostServices().GetViewers(GetWorld(), ViewerScratch);
	ManagedTicker.Tick(Delta, ViewerScratch);
}

void UADSKWorldSubsystem::CommitPendingReloads()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(UADSKWorldSubsystem::CommitPendingReloads);
	// Paths with their candidates: a candidate queued by a callback during this commit waits for the next.
	TArray<TPair<FString, TSharedPtr<const FADSKDefinition>>> Frozen;
	for (const TPair<FString, FSourceRecord>& Pair : Sources) if (Pair.Value.Pending) Frozen.Add({Pair.Key, Pair.Value.Pending});
	Frozen.Sort([](const auto& A, const auto& B) { return A.Key < B.Key; });
	for (const TPair<FString, TSharedPtr<const FADSKDefinition>>& Queued : Frozen)
	{
		const FString& Path = Queued.Key;
		FSourceRecord* Record = Sources.Find(Path);
		if (!Record || !Record->Pending || Record->Pending != Queued.Value) continue;
		const TSharedPtr<const FADSKDefinition> Candidate = Record->Pending;
		// Clear before callbacks: a callback request is for the next frame.
		Record->Pending.Reset();
		TArray<TStrongObjectPtr<UObject>> Refs = MoveTemp(Record->PendingRefs);
		Record->PendingRefs.Reset();
		// Deepest first, then by path name; both keys are taken once, not per comparison.
		struct FOrdered { UADSKBrainComponent* Brain; int32 Depth; FString Name; };
		TArray<FOrdered> Ordered;
		for (UADSKBrainComponent* Brain : BrainRegistry.GetLive(Path))
		{
			Ordered.Add({Brain, Brain->GetInstance() ? Brain->GetInstance()->GetActiveStatePath().Num() : 0, Brain->GetPathName()});
		}
		Ordered.Sort([](const FOrdered& A, const FOrdered& B) { return A.Depth != B.Depth ? A.Depth > B.Depth : A.Name < B.Name; });
		TArray<UADSKBrainComponent*> Brains;
		Brains.Reserve(Ordered.Num());
		for (const FOrdered& Entry : Ordered) Brains.Add(Entry.Brain);
		// Every brain is prepared before any stops: one refusal rejects the reload and leaves all of them running.
		TArray<FADSKPreparedReplacement> Prepared;
		Prepared.SetNum(Brains.Num());
		bool bValid = true;
		for (int32 Index = 0; Index < Brains.Num() && bValid; ++Index)
		{
			FString Error;
			if (!Brains[Index]->PrepareReplacement(Candidate.ToSharedRef(), Prepared[Index], Error))
			{
				UE_LOG(LogAdamskAIHost, Warning, TEXT("%s: reload rejected by %s: %s"), *Path, *Brains[Index]->GetPathName(), *Error);
				Record->LastDiagnostics = MoveTemp(Error);
				Record->LastAsyncResult = EADSKReloadResult::Rejected;
				bValid = false;
			}
		}
		if (!bValid) continue;
		// Published before callbacks: one may Acquire this file, or grow Sources under Record.
		Record->Active = Candidate;
		Record->ActiveRefs = MoveTemp(Refs);
		Record = nullptr;
		// Stop callbacks may end or re-file other brains: each is re-resolved before it is applied.
		TArray<TWeakObjectPtr<UADSKBrainComponent>> WeakBrains; WeakBrains.Reserve(Brains.Num());
		TArray<bool> WasRunning; WasRunning.Reserve(Brains.Num());
		TArray<bool> WasPaused; WasPaused.Reserve(Brains.Num());
		TArray<uint32> Lifetimes; Lifetimes.Reserve(Brains.Num());
		const bool bKeepState = GetDefault<UADSKSettings>()->bKeepStateOnReload;
		for (int32 Index = 0; Index < Brains.Num(); ++Index)
		{
			UADSKBrainComponent* Brain = Brains[Index];
			WeakBrains.Add(Brain);
			WasRunning.Add(Brain->IsADSKRunning());
			WasPaused.Add(Brain->IsPaused());
			Lifetimes.Add(Brain->GetInstanceSerial());
			FADSKSnapshot Snapshot;
			if (bKeepState && WasRunning.Last() && Brain->CaptureSnapshot(Snapshot)) Prepared[Index].Snapshot = MoveTemp(Snapshot);
		}
		for (int32 Index = 0; Index < Brains.Num(); ++Index)
		{
			UADSKBrainComponent* Brain = WeakBrains[Index].Get();
			if (!Brain || Brain->IsCleanedUp() || !Brain->IsADSKRunning()) continue;
			// An earlier stop's callback may have given this brain another file or a new instance: not this reload's to stop.
			if (Brain->GetInstanceSerial() != Lifetimes[Index] || !Brain->GetSourcePath().Equals(Path, ESearchCase::CaseSensitive)) continue;
			// Taken again inside the stop, so it holds what the cancelled nodes wrote; the first one stays when this fails.
			FADSKSnapshot AfterCancel;
			if (Prepared[Index].Snapshot.IsSet())
			{
				if (Brain->StopLogicAndCaptureSnapshot(AfterCancel)) Prepared[Index].Snapshot = MoveTemp(AfterCancel);
			}
			else
			{
				Brain->StopLogic(TEXT("definition reloaded"));
			}
		}
		for (int32 Index = 0; Index < Brains.Num(); ++Index)
		{
			UADSKBrainComponent* Brain = WeakBrains[Index].Get();
			if (!Brain || Brain->IsCleanedUp()) continue;
			// A callback that gave this brain another file or a new instance chose for it; the reload leaves it alone.
			if (Brain->GetInstanceSerial() != Lifetimes[Index] || !Brain->GetSourcePath().Equals(Path, ESearchCase::CaseSensitive)) continue;
			Brain->ApplyReplacement(MoveTemp(Prepared[Index]), WasRunning[Index]);
			if (WasPaused[Index]) Brain->PauseLogic(TEXT("paused before the reload"));
		}
	}
}

TSharedPtr<FADSKRecorder> UADSKWorldSubsystem::CreateBrainRecorder() const
{
	const int32 Capacity = UADSKSettings::GetRecorderCapacity();
	return Capacity > 0 ? FADSKRecorder::Create(Capacity) : nullptr;
}

void UADSKWorldSubsystem::RegisterBrain(FStringView RelativePath, UADSKBrainComponent* Brain)
{
	FString Path;
	if (!Brain || !FADSKSourcePath::Normalize(RelativePath, Path)) return;
	BrainRegistry.Register(Path, Brain);
}

const FString& UADSKWorldSubsystem::GetLastDiagnostics(FStringView RelativePath) const
{
	static const FString Empty;
	FString Path;
	if (!FADSKSourcePath::Normalize(RelativePath, Path)) return Empty;
	const FSourceRecord* Record = Sources.Find(Path);
	return Record ? Record->LastDiagnostics : Empty;
}

void UADSKWorldSubsystem::UnregisterBrain(FStringView RelativePath, UADSKBrainComponent* Brain)
{
	FString Path;
	if (!FADSKSourcePath::Normalize(RelativePath, Path)) return;
	BrainRegistry.Unregister(Path, Brain);
}

TArray<TWeakObjectPtr<UADSKBrainComponent>> UADSKWorldSubsystem::GetBrains(FStringView RelativePath) const
{
	FString Path;
	if (!FADSKSourcePath::Normalize(RelativePath, Path)) return {};
	return BrainRegistry.Get(Path);
}

TArray<UADSKBrainComponent*> UADSKWorldSubsystem::GetAllBrains() const
{
	return BrainRegistry.GetAll();
}

TArray<UADSKBrainComponent*> UADSKWorldSubsystem::GetWorldBrains() const
{
	TArray<UADSKBrainComponent*> Out;
	const UWorld* World = GetWorld();
	ForEachObjectOfClass(UADSKBrainComponent::StaticClass(), [World, &Out](UObject* Object)
	{
		UADSKBrainComponent* Brain = static_cast<UADSKBrainComponent*>(Object);
		if (IsValid(Brain) && !Brain->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject) && Brain->GetWorld() == World) Out.Add(Brain);
	});
	Out.Sort([](const UADSKBrainComponent& A, const UADSKBrainComponent& B) { return A.GetPathName() < B.GetPathName(); });
	return Out;
}

TSharedPtr<const FADSKDefinition> UADSKWorldSubsystem::GetActiveDefinition(FStringView RelativePath) const
{
	FString Path; if (!FADSKSourcePath::Normalize(RelativePath, Path)) return nullptr;
	const FSourceRecord* Record = Sources.Find(Path); return Record ? Record->Active : nullptr;
}
