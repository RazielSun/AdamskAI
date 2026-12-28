# 0.6.0 builds and passes every test on its own, on UE 5.9.0 and 5.8.4

Date: 2026-12-28
Machine: AMD Ryzen 7 8845HS, Linux 7.0, UE 5.9.0 and 5.8.4 (each with its bundled clang toolchain), python3
Commit: the 0.6.0 export in this repository's working tree, before it was committed (host project commit 05168040)

## Command

From the root of this repository, once per engine, each with a work folder of its own:

```bash
python3 Tools/check_plugin.py --engine <engine root> --work <work> --filter AdamskAI. --filter AdamskAIWorld.
```

Then, in the 5.9.0 work project, the quick start's steps 4 and 5 (a copy of `Examples/guard_post.xml` as
`Content/AI/guard.xml`, then the whole loop), and a package build without unity and PCH:

```bash
UE_ROOT=<5.9.0 root> Plugins/AdamskAI/Tools/adsk_all.sh
<5.9.0 root>/Engine/Build/BatchFiles/RunUAT.sh BuildPlugin -Plugin=$PWD/AdamskAI.uplugin -Package=<dir> -StrictIncludes -TargetPlatforms=Linux
```

## Result

Summary lines in [output.txt](output.txt).

- On both engines: the editor, Development game and Shipping game targets of a project holding only this plugin
  built; 682 of 682 `AdamskAI.*` and 66 of 66 `AdamskAIWorld.*` tests passed, exit 0.
- The game targets built only the runtime modules (`AdamskAI`, `AdamskAIHost`, and outside Shipping `AdamskAIDebug`,
  `AdamskAIDemo`): no `AdamskAITests` since it is an `Editor` module.
- `adsk_all.sh` in that project: check, validate (18 files, the project's `guard.xml` among them), schema, simulate
  and 682 tests, PASS.
- `BuildPlugin -StrictIncludes` on 5.9.0: editor, game Development and Shipping, `BUILD SUCCESSFUL`, no warnings.
- `Content/` was regenerated with 5.8.4 in a project made the same way (`ADSK_GENERATE_WORLD_MAP=1`,
  `ADSK_GENERATE_DEMO_MAP=1`, the two `.Content` filters; [decision 0005](../../decisions/0005-content-saved-with-5-8.md)).

## Seen to fail

- **`content-imports`.** On the assets saved inside the host project, `adsk_check` reported both maps
  (`imports /Script/<host module>`) and exited 1; on the regenerated assets, and on the 0.5.0 assets, 0 findings.

## Not shown

- Win64 and Mac: neither was built for 0.6.0. The world tests log engine warnings (crowd manager without a navmesh,
  net GUID cache) that do not fail them.
- The quick start's steps 1 to 3 as written (a controller with a brain in a game module): the project above enables
  the plugin but has no game code.
- `BuildPlugin` on 5.8.4, and for any platform but Linux.
