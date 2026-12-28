# Changelog

What changed for someone who uses the plugin, newest first. Every C++ break and what to write instead is in
[docs/migration.md](docs/migration.md); this file only summarizes. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow the `VersionName` in
`AdamskAI.uplugin`. XML v1 stays compatible across all of them: a file that compiled still compiles.

## 0.6.0 — 2026-12-28

Unreal Engine 5.8 and 5.9 only: 5.6 and 5.7 are no longer checked, and they cannot read `Content/`, which is saved
with 5.8. Checked on its own, outside any project, with `Tools/check_plugin.py` on Linux; Win64 was last run on
0.5.0. Tree libraries (`<Import>`), async result detail in the trace, and 22 fixes.

### Breaking
- Engines: 5.8 and 5.9. The 5.6 and 5.7 support added after 0.5.0 is dropped before release; `Content/` (test map, EQS
  assets, demo arena) is regenerated with 5.8.4 ([decision 0005](docs/dev/decisions/0005-content-saved-with-5-8.md)).
- `AdamskAITests` is an `Editor` module (was `DeveloperTool`) and `CQTest` is enabled for editor targets only, so a
  Development game build no longer compiles the specs or needs `CQTest`. Run the tests in the editor.
- A failed compile's `GetLastError` text starts with `compile` and lists diagnostics (below, Changed): code that
  compared the whole string compares the first word.

### Added
- `Tools/check_plugin.py`: builds the plugin in a throwaway project of its own (editor, Development and Shipping game)
  and runs its tests headlessly; `--filter AdamskAI. --filter AdamskAIWorld.` runs both suites.
- `adsk_check` rule `content-imports`: a `Content/` asset may import engine modules only.
- `adsk_graph ... json`: the state machine, transitions and trees with their source lines, plus the trees of each
  imported library (schema `adsk.graph/1`), for an editor's graph view.
- Async result detail in the trace: `CompleteAsync`, `FADSKAsyncTicket::Complete` and `FADSKInstance::PostActionResult`
  take an optional `FADSKResultDetail` (a code and an optional count out of a total), kept on the result record
  (`FADSKRecord::Detail`), printed as `detail=<code> <count>/<total>` and exported as `detail`/`count`/`total`.
  Decisions never read it. `RunEQS` fills it with `found`, `no-items`, `aborted` or `failed` and the items returned
  out of those generated (`ADSKRunEQS::DescribeResult`), so an empty query shows its counts outside the Visual Logger.
  A bound move's completion records `move-<result>` (`move-success`, `move-blocked`, ...).
- Tree libraries: `<Import src="..."/>` in a behavior pulls in the `Tree`s of a `<Library version="1">` file, whose
  `<Requires>` lists the Inputs and Locals the importer must declare; a changed library reloads its importers
  ([xml-reference](docs/xml-reference.md#tree-libraries)). `FADSKCompiler::Compile` takes an optional import reader;
  `FADSKValidation::MakeImportReader` and `LocateFile` give the host's.
- `adsk.Labels.Scale`: the font scale of the `adsk.Labels` world labels, 0.5 to 4 ([debugging](docs/debugging.md)).
- `Tools/adsk_export.sh`: a clean copy of the plugin for a project's `Plugins/`, from a commit and through the same
  filter as BuildPlugin, without building ([setup](docs/setup.md#getting-the-plugin)). The package filter now also leaves
  `docs/images/` out.
- Demo screenshots: `adsk.Demo.Camera` views the arena from a preset or any camera, and `adsk.Demo.Shot` writes a
  screenshot after a delay in game seconds, optionally without the demo's text and exiting afterwards, so a headless
  game can capture a scene ([docs/demo.md](docs/demo.md#screenshots)).
- Development rules a script checks: decisions in `docs/dev/decisions/` with evidence `adsk_check` resolves
  (`decision-evidence`), `Tools/adsk_commit_check.sh` (commit bodies with `Test:` / `Not verified:`, filled pull request
  sections), the Linux `Tools/adsk_selftest.sh`, a GitHub workflow running the checks that need no engine, and
  `docs/dev/proofs/` for evidence no test carries.
- `HasGameplayTag` sensor: reads `IGameplayTagAssetInterface` on the target actor and publishes a Bool Input,
  with hierarchical matching. Missing actors or interfaces read false; Actor Tags and components are not searched.
- Perception binding filters `RequiredActorTag` (ordinary Actor Tags) and `RequiredStimulusTag` (exact stimulus tag).
  Empty filters preserve behavior; callback and resync use the same filters, loss still clears accepted sensing,
  and removing the required actor tag invalidates the candidate on the next sample.
- Perception binding `IgnoreGameplayTags`: a candidate with one of the GameplayTags (or a child) is not selected,
  counted, alerted on or raised as a stimulus, and returns when the tag goes. `SelectTarget` gets only the rest.
- EQS contexts read from the querier's brain: `ADSKEnvQueryContext_Target` gives the actor in `Target`, and a C++
  subclass of `UADSKEnvQueryContext_Slot` reads any Object or Vector slot. A query no longer needs a Blackboard copy.
- An Insights CPU scope `UADSKBrainComponent::OnPreTick` around the host's `OnPreTick`, broadcast only when bound.

### Changed
- `AdamskAI` and `AdamskAIHost` compile with precise floating point everywhere: Win64 games and editors before 5.8
  used `/fp:fast`, so a decision at a float threshold could differ from the editor.
- An instance takes 6980 bytes instead of 7492 (6660 in 0.4): a `Parallel`'s child lane list is allocated when the
  `Parallel` starts instead of inline in every active node. Against 0.4, `Start` costs about 5% more and `Stop` 11%
  more per instance: the new branches (`Concurrent`, `Set`), the per-tick input flags and the sleep bookkeeping.
- A self-ticking brain that slept once no longer goes through the engine's cooldown list on every awake tick: 4000
  such brains cost 8.3 ms per frame instead of 11.1 on Win64.
- A brain's clock follows its pawn's `CustomTimeDilation` (the owner's when there is no pawn) under both ticks: the
  managed pass ignored dilation, and a self-ticking brain read the controller's.
- A failed compile reports `compile` followed by up to five `file:line: code message` lines in `GetLastError`,
  `RequestReload` and `GetLastDiagnostics`, not the bare code; compare the first word. The async reload log prints
  the same text.
- The perception bridge ceiling at 16 candidates is 3 µs: the same build reads 1.4–2.2 µs from one process to the
  next on Win64, 0.4 alike.

### Fixed
- The test and demo map generators (`AdamskAIWorld.Content`, `AdamskAIWorld.Demo.Content`) made their maps with the
  host project's world settings class, so a map generated in a project with its own imported that project's module;
  they use the engine's `AWorldSettings` now.
- A node's out-port write keeps the brain awake also without a recorder (Shipping): a guard or change event that reads
  the slot no longer waits for the next timed wake.
- A host event posted during a tick's dispatch waits for the next tick, as the semantics say.
- A stop keeps the inputs accepted since the last tick: the next start begins with them.
- A restored snapshot whose change baseline is behind its slot makes the brain due at once, not after its next wait.
- A custom node of an intrinsic kind with its own `OnCheck` no longer marks the definition thread-safe.
- Managed ticking: sleeping time gathered before a restart is not handed to the new run; a paused brain keeps the
  active time it had gathered and its auto clock restarts at resume.
- `HoldToken` returned for a destroyed target drops that pool's dead-target entries instead of leaking them.
- Hot reload: a changed library reloads importers inside a mount (`@Pack/...`); a newer asynchronous request drops a
  candidate queued before it; a candidate queued during a commit waits for the next one; a reload rejected at commit
  reports `Rejected` from `GetLastAsyncReloadResult`.
- `LookAtActor` and `FocusActor` keep the actor they focused until a replacement is tracked, so the end still releases it.
- `FADSKBrainDriver` binds only after the file loads and detaches at `End`.
- Compiler: an empty `initial` is an error; node ids and state tags of `NAME_SIZE` characters or more are rejected;
  a priority with leading zeros parses like an Int; `Parallel` thresholds use the strict integer parser. Perception
  bindings refuse core events and compare the stimulus parameter name `location` exactly.
- `adsk_test.sh` (Linux, without a project runner) returned 3 instead of 1 for a filter that matches no test: the
  UnrealTraceServer the editor forks overwrote the tail of the redirected output, completion markers included. The
  engine now writes its log to `Saved/Logs/adsk_test.log` itself (`-abslog`); stdout goes to `adsk_test.stdout.log`.
- The trace export included the monolithic `Json.h`, which warned in `BuildPlugin` on Win64 and Android.
- `adsk_buildplugin_win64.ps1` takes `-TargetPlatforms` (default `Win64`) and echoes clang warnings and the engine's
  monolithic-header warning, which it used to drop. `adsk_build_win64.ps1` builds the one editor target in
  `Source\` when the project name's target is missing (Lyra: `LyraEditor`).
- A Float or Vector set to NaN over 0 could count as unchanged in builds with `/fp:fast` (Win64 games, editors before
  5.8): no `change` event fired. NaN is checked by bits now.
- A self-ticking brain woke from a sleep one frame late (100 ms at 10 fps): the engine's interval tick starts a frame
  after it is set and fires only past a whole interval. The interval now ends a frame early, and a brain the engine
  wakes before its time re-arms for the rest.
- A brain stopped while asleep in a hold (a possession change, a manual stop, a reload without keeping state) gave
  the whole stopped time to the first tick of its next run, so that run's first `Wait`, `TimeLimit` or `Cooldown`
  ended at once; on the managed pass and ticking itself alike. Only a running brain sleeps now, and a start resets
  the auto tick's clock.
- A standalone game prewarmed `PrewarmFiles` twice: once for the placeholder world it creates before its first
  `LoadMap`. A world without a game instance is not prewarmed now.
- The Win64 scripts' running-editor check matched only the `.uproject` name, so a checkout of the same project
  elsewhere blocked a build; a rooted path is compared in full now.
- `adsk_schema_check_win64.ps1` passed with exit 0 after printing a schema error, also inside `adsk_all_win64.ps1`;
  `adsk_selftest_win64.ps1` has a case for it.
- `adsk_build_win64.ps1` names the module and the `Build.cs` behind a `RulesError`, and prints the log's last lines
  when no pattern names the failure.

## 0.5.0 — 2026-10-31

The first release from its own repository: new nodes (`Parallel`, `Set`, `Retry`), sensors, actions, groups and
tokens, node arguments, live reload that keeps state, brains that sleep while nothing is due, a benchmark against
Behavior Trees and StateTree, and a demo map.

### Added
- Brains sleep while nothing is due (`UADSKSettings::bSleepWhenIdle`, on by default, as Behavior Trees and StateTree
  do) and get the skipped time when they wake; inputs, events and async results wake them at once. A thousand demo
  brains cost 0.10–0.13 ms per frame instead of 0.27–0.42 ms; 200 walking agents 0.04 ms instead of 0.15 ms.
  `FADSKNodeDescriptor::OnNextWake` lets a project node say when it is due; without it a running node with
  `OnUpdate` keeps its brain awake.
- `Tools/adsk_bench.sh`: the same behavior as AdamskAI, a Behavior Tree and a StateTree on 1000 agents; the numbers
  are in the README.
- Demo: module `AdamskAIDemo`, a code-generated arena (`Content/Demo/Maps/L_AdskDemo`) and seven console scenes
  (`adsk.Demo <Scene>`: Patrol, Chase, Interrupt, Squad, Tokens, Reload, Fleet), each also a headless test
  ([docs/demo.md](docs/demo.md)).
- `Parallel`: up to 8 children at once, each once, with `success` and `failure` policies (`all`, `any`, a count).
- `Set`: write a literal or another slot to a Local. `Retry`: run a child again after each failure, up to `count`.
- `FADSKNodeDescriptor::OnCheck`: a `ReactiveSelector` re-checks any option that has one; a `Cooldown` option now
  interrupts the running one the moment it is ready.
- `adsk_graph`: a behavior file's state machine as a Mermaid or Graphviz diagram.
- `adsk_check` rule `semantics-citation`; fuzzer soak (`ADSK_FUZZ_SECONDS`, `ADSK_FUZZ_SEED`).
- `docs/comparison.md`: feature matrix and pattern catalogue against UE BT, StateTree, BehaviorTree.CPP, py_trees,
  HFSM2 and SCXML.
- Node arguments: a descriptor with `bTakesArgs` takes `<Param name from/>` children naming slots, read with
  `FADSKNodeContext::ReadArgs()`, so project nodes can pass values to other agents.
- `Radio` and `UADSKGroupSubsystem::Broadcast` carry event parameters (a threat and where it was seen).
- Recipe [talk-between-agents.md](docs/recipes/talk-between-agents.md), with `SampleSendTo` compiled in the samples.
- Sensors (`Distance`, `LineOfSight`, `Grounded`, `PlayerPawn`, `GroupTarget`) declared in a file's `<Sensors>`.
- `Act` through `IADSKActionPerformer`, groups and attack tokens (`HoldToken`), `Radio`; `chance` from a Float slot;
  compound conditions (`When`/`Any`).
- `docs/linux.md`, `docs/glossary.md`, `docs/references.md`, `CONTRIBUTING.md`, this file.
- A live reload keeps each brain's state (`bKeepStateOnReload`), through `FADSKSnapshot`; `history` and scored
  `select` states; `deviation` on `TimeLimit`, `strafe` on `MoveTo`. The full list, dated: [docs/migration.md](docs/migration.md#from-04-to-05).

### Changed
- The README is a short overview with the comparison and the measured numbers; its runtime contract (ownership, XML
  bounds, tick order, recorder, modules) moved to [docs/contract.md](docs/contract.md).
- The plugin lives in its own repository. Test data moved under `Fixtures/` (`world/`, `perf/`, `scenarios/`, was
  `Tests/Behaviors`, `Tests/Perf`, `Tests/Scenarios`); developer documents moved to `docs/dev/`, which a
  `BuildPlugin` package leaves out.
- The `AdamskAIKit` module folded into `AdamskAIHost`; `Act`, `HoldToken` and `Radio` are host nodes.
- `AdamskAIDebug` no longer draws an ImGui panel and no longer depends on ImGui: the Gameplay Debugger category,
  the labels and the console commands remain, and a project draws its own panel from the public debug snapshot.

### Removed
- `IADSKNodeProvider::IsPluginKit()`, the `adsk.Debug` console variable, `ADSK_WITH_IMGUI`.

### Fixed
- A reload commit no longer crashes when a stop callback acquires files, no longer overwrites a file a stop callback
  gave the brain, and keeps a paused brain paused.
- A completion ticket from before `Cleanup` and a re-initialization is stale for the next lifetime's leaf.
- Nested `HoldToken` scopes on one target keep the token until the outer scope ends.
- Behavior file paths that differ only in case are two files (the cache, the brain registry, the watcher).
- A NUL byte in a behavior file is `xml-malformed`; before, the text after it was ignored, also by the hash.

## 0.4.0 — 2026-10-29

The architecture-review release: the C++ API was reorganized (`FADSKLoader` became `FADSKCompiler`, condition fields
became `FADSKCondition`, selector policies, context parameters), the catalogue renderer moved to the editor module,
and the runtime checks a brain's network authority.

## 0.3

The first version used in a game project.
