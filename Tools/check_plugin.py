#!/usr/bin/env python3
"""Checks a plugin on its own, outside the project it is developed in (Linux, Windows, Mac).

Creates a throwaway C++ project that holds only this plugin and the ones named with --with, builds its editor target and
its game target (Development and Shipping), then runs the plugin's automation tests headlessly. Every sample plugin under
Samples/ (one .uplugin per folder) is copied next to it as a plugin of its own and built and tested with it.

    python3 Tools/check_plugin.py --engine <engine root> [--with <plugin dir>]... [--filter <test prefix>]... [--strict]

  --engine   engine root, the folder that contains Engine/ (or the UE_ROOT environment variable)
  --with     a plugin this one needs, copied next to it; repeatable
  --filter   automation test prefix, default the "filters" of Tools/check_plugin.json, else "<PluginName>."; repeatable
  --work     working folder, default <temp>/<PluginName>_check; Binaries and Intermediate there make a re-run incremental;
             must be missing, empty or left by an earlier run, because its files are replaced
  --no-game  skip the game targets
  --no-samples  leave the Samples/ plugins out
  --strict   also run RunUAT BuildPlugin -StrictIncludes (no PCH, no unity) on the plugin and on each sample, from a
             clean copy under <work>/Strict, the companions given as -Dependencies

What differs between plugins lives in an optional Tools/check_plugin.json next to this script, never in it: the
script is the same file in every plugin, and the repository it is developed in checks that. Keys:
  "filters"  the default test prefixes, e.g. ["NodeLang."] when the specs are not registered under the plugin's name

A test that passed but logged that it skipped itself (a message with the word "skipped", e.g. a spec that needs content
the throwaway project lacks) is counted and listed by reason, so a pass is never read as more coverage than it is.

Exit codes: 0 everything built (with --strict, also strictly) and every test passed; 1 a build or a test failed, or no test ran, or a folder was refused;
2 usage.
"""
import argparse
import collections
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLATFORM = {"Linux": "Linux", "Windows": "Win64", "Darwin": "Mac"}.get(platform.system())
BUILD_SCRIPT = {"Linux": "Linux/Build.sh", "Win64": "Build.bat", "Mac": "Mac/Build.sh"}
SKIPPED = re.compile(r"\bskipped\b", re.IGNORECASE)
CONFIG = Path(__file__).resolve().with_suffix(".json")
SKIP = shutil.ignore_patterns(".git", "Binaries", "Intermediate", "Saved", "node_modules", "out", ".vscode-test")

TARGET_CS = """using UnrealBuildTool;

public class {name}Target : TargetRules
{{
	public {name}Target(TargetInfo Target) : base(Target)
	{{
		Type = TargetType.{type};
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("PluginCheck");
	}}
}}
"""
BUILD_CS = """using UnrealBuildTool;

public class PluginCheck : ModuleRules
{
	public PluginCheck(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine" });
	}
}
"""
MODULE_CPP = """#include "Modules/ModuleManager.h"

IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, PluginCheck, "PluginCheck");
"""


def descriptor(folder):
    found = sorted(folder.glob("*.uplugin"))
    if len(found) != 1:
        sys.exit(f"check_plugin: expected one .uplugin in {folder}")
    return found[0]


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists() or path.read_text(encoding="utf-8") != text:
        path.write_text(text, encoding="utf-8")


def sync(source, target):
    """Mirrors the plugin's files, keeping timestamps and the build products of the last run."""
    if target.exists():
        for child in target.iterdir():
            if child.name not in ("Binaries", "Intermediate"):
                remove(child)
    shutil.copytree(source, target, ignore=ignore_in(source), dirs_exist_ok=True)


def ignore_in(source):
    def ignore(folder, names):
        skipped = set(SKIP(folder, names))
        if Path(folder) == source:
            skipped.add("Samples")  # each sample is a plugin of its own, copied next to this one
        return skipped
    return ignore


def samples(plugin):
    """The sample plugins of a plugin: Samples/<Name>/<Name>.uplugin."""
    return [found for folder in sorted((plugin.parent / "Samples").glob("*/")) for found in folder.glob("*.uplugin")]


def remove(path):
    """Deletes a file, a folder or a link (never what the link points to)."""
    if path.is_dir() and not path.is_symlink():
        shutil.rmtree(path)
    else:
        path.unlink()


def refuse_unsafe_work(work, plugins):
    """The working folder is rewritten on every run, so it must be this script's own: never a source or a project."""
    for item in plugins:
        source = item.parent
        if work == source or source in work.parents or work in source.parents:
            sys.exit(f"check_plugin: --work {work} overlaps the plugin folder {source}; choose a folder of its own")
    if not work.exists():
        return
    if not work.is_dir():
        sys.exit(f"check_plugin: --work {work} is not a folder")
    if any(work.iterdir()) and not (work / "PluginCheck.uproject").is_file():
        sys.exit(f"check_plugin: --work {work} is not empty and was not made by this script; choose another folder")
    if any(path.name != "PluginCheck.uproject" for path in work.glob("*.uproject")):
        sys.exit(f"check_plugin: --work {work} holds another project; choose another folder")
    if (work / "Plugins").is_symlink() or any(path.is_symlink() for path in (work / "Plugins").glob("*")):
        sys.exit(f"check_plugin: {work / 'Plugins'} contains links; choose another folder")


def config():
    """The plugin's own settings, Tools/check_plugin.json; none is fine."""
    if not CONFIG.is_file():
        return {}
    values = json.loads(CONFIG.read_text(encoding="utf-8"))
    unknown = set(values) - {"filters"}
    if unknown:
        sys.exit(f"check_plugin: unknown keys in {CONFIG.name}: {', '.join(sorted(unknown))}")
    return values


def strict_build(engine, work, item, dependencies, game):
    """RunUAT BuildPlugin -StrictIncludes on a clean copy: it writes Config/FilterPlugin.ini into the plugin it is
    given when there is none, and copies Binaries, so it never gets a source folder or the incremental one."""
    staged = work / "Strict/Source"
    for plugin in [item] + dependencies:
        target = staged / plugin.stem
        if target.exists():
            remove(target)
        shutil.copytree(plugin.parent, target, ignore=ignore_in(plugin.parent))
    package = work / "Strict/Package" / item.stem
    uat = engine / "Engine/Build/BatchFiles" / ("RunUAT.bat" if PLATFORM == "Win64" else "RunUAT.sh")
    command = [str(uat), "BuildPlugin", f"-Plugin={staged / item.stem / item.name}", f"-Package={package}",
               "-StrictIncludes", f"-TargetPlatforms={PLATFORM}" if game else "-NoTargetPlatforms"]
    command += [f"-Dependencies={staged / plugin.stem / plugin.name}" for plugin in dependencies]
    log = work / f"strict_{item.stem}.log"
    with open(log, "wb") as out:
        code = subprocess.run(command, stdout=out, stderr=subprocess.STDOUT).returncode
    text = log.read_text(encoding="utf-8", errors="replace")
    # An ignored -StrictIncludes would look exactly like a pass: require BuildPlugin's own line for it.
    honoured = "precompiled headers and unity disabled" in text
    if code != 0 or not honoured:
        print("\n".join([l for l in text.splitlines() if "error" in l.lower()][:20]))
        print(f"FAIL strict {item.stem}: exit {code}{'' if honoured else ', -StrictIncludes not acknowledged'}. Log: {log}")
        return False
    print(f"ok strict {item.stem}: BuildPlugin -StrictIncludes{' ' + PLATFORM if game else ', editor only'}. Log: {log}")
    return True


def run_tests(engine, project, work, prefix):
    report = work / "Report"
    shutil.rmtree(report, ignore_errors=True)
    editor = engine / "Engine/Binaries" / PLATFORM / ("UnrealEditor-Cmd.exe" if PLATFORM == "Win64" else "UnrealEditor-Cmd")
    log = work / "tests.log"
    with open(log, "wb") as out:
        code = subprocess.run(
            [str(editor), str(project), "-unattended", "-nullrhi", "-nosplash", "-nopause", "-nosound", "-stdout",
             f"-ReportExportPath={report}", f"-ExecCmds=Automation RunTests {prefix};Quit"],
            stdout=out, stderr=subprocess.STDOUT).returncode
    index = report / "index.json"
    if not index.is_file():
        print(f"FAIL tests [{prefix}]: no report, the editor exited with {code}. Log: {log}")
        return False
    tests = json.loads(index.read_text(encoding="utf-8-sig"))["tests"]
    failed = [t["fullTestPath"] for t in tests if t["state"] != "Success"]
    for name in failed:
        print(f"  not passed: {name}")
    reasons = collections.Counter()
    for test in tests:
        said = [e["event"]["message"] for e in test.get("entries", []) if SKIPPED.search(e.get("event", {}).get("message", ""))]
        if test["state"] == "Success" and said:
            reasons[said[0]] += 1
    ok = bool(tests) and not failed and code == 0
    skipped = sum(reasons.values())
    print(f"{'ok' if ok else 'FAIL'} tests [{prefix}]: {len(tests) - len(failed)} of {len(tests)} passed "
          f"({skipped} of them skipped themselves), exit {code}. Log: {log}")
    for reason, count in reasons.most_common():
        print(f"  skipped {count}: {reason}")
    return ok


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--engine", default=os.environ.get("UE_ROOT"))
    parser.add_argument("--with", dest="companions", action="append", default=[], type=Path)
    parser.add_argument("--filter", action="append")
    parser.add_argument("--work", type=Path)
    parser.add_argument("--no-game", action="store_true")
    parser.add_argument("--no-samples", action="store_true")
    parser.add_argument("--strict", action="store_true")
    args = parser.parse_args()
    if not args.engine or not (Path(args.engine) / "Engine/Build/Build.version").is_file():
        parser.error("--engine must name an engine root (the folder that contains Engine/)")
    if not PLATFORM:
        parser.error(f"unsupported system: {platform.system()}")
    engine = Path(args.engine).resolve()
    plugin = descriptor(Path(__file__).resolve().parent.parent)
    work = (args.work or Path(tempfile.gettempdir()) / f"{plugin.stem}_check").resolve()

    settings = config()
    companions = [descriptor(folder.resolve()) for folder in args.companions]
    plugins = [plugin] + companions
    if not args.no_samples:
        plugins += samples(plugin)
        print(f"samples: {', '.join(item.stem for item in plugins[1 + len(args.companions):]) or 'none'}")
    refuse_unsafe_work(work, plugins)
    # The project first: it marks the folder as this script's, also when the run stops half way.
    project = work / "PluginCheck.uproject"
    write(project, json.dumps({
        "FileVersion": 3,
        "Modules": [{"Name": "PluginCheck", "Type": "Runtime", "LoadingPhase": "Default"}],
        "Plugins": [{"Name": item.stem, "Enabled": True} for item in plugins],
    }, indent=1))
    names = {item.stem for item in plugins}
    if (work / "Plugins").is_dir():
        for old in (work / "Plugins").iterdir():
            if old.name not in names:
                remove(old)  # a --with plugin of an earlier run
    for item in plugins:
        sync(item.parent, work / "Plugins" / item.stem)
    write(work / "Source/PluginCheck.Target.cs", TARGET_CS.format(name="PluginCheck", type="Game"))
    write(work / "Source/PluginCheckEditor.Target.cs", TARGET_CS.format(name="PluginCheckEditor", type="Editor"))
    write(work / "Source/PluginCheck/PluginCheck.Build.cs", BUILD_CS)
    write(work / "Source/PluginCheck/PluginCheck.cpp", MODULE_CPP)

    # One UnrealBuildTool run for every target: it schedules them together.
    targets = [f"PluginCheckEditor {PLATFORM} Development"]
    if not args.no_game:
        targets += [f"PluginCheck {PLATFORM} Development", f"PluginCheck {PLATFORM} Shipping"]
    # Targets in a file: a value with spaces inside -Target= does not survive every shell (Build.bat).
    target_list = work / "targets.txt"
    write(target_list, "\n".join(targets) + "\n")
    log = work / "build.log"
    with open(log, "wb") as out:
        code = subprocess.run(
            [str(engine / "Engine/Build/BatchFiles" / BUILD_SCRIPT[PLATFORM]), f"-Project={project}",
             f"-TargetList={target_list}", "-WaitMutex"],
            stdout=out, stderr=subprocess.STDOUT).returncode
    if code != 0:
        lines = [l for l in log.read_text(encoding="utf-8", errors="replace").splitlines() if "error" in l.lower()]
        print("\n".join(lines[:20]))
        print(f"FAIL build, exit {code}. Log: {log}")
        return 1
    print(f"ok build: {', '.join(targets)}")
    prefixes = args.filter or settings.get("filters") or [plugin.stem + "."]
    results = [run_tests(engine, project, work, prefix) for prefix in prefixes]
    if args.strict:
        # The plugin first, then each sample with the plugin among its dependencies; one UAT run at a time.
        results.append(strict_build(engine, work, plugin, companions, not args.no_game))
        for sample in plugins[1 + len(companions):]:
            results.append(strict_build(engine, work, sample, [plugin] + companions, not args.no_game))
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
