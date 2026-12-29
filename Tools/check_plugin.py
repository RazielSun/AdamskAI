#!/usr/bin/env python3
"""Checks a plugin on its own, outside the project it is developed in (Linux, Windows, Mac).

Creates a throwaway C++ project that holds only this plugin and the ones named with --with, builds its editor target and
its game target (Development and Shipping), then runs the plugin's automation tests headlessly.

    python3 Tools/check_plugin.py --engine <engine root> [--with <plugin dir>]... [--filter <test prefix>]...

  --engine   engine root, the folder that contains Engine/ (or the UE_ROOT environment variable)
  --with     a plugin this one needs, copied next to it; repeatable
  --filter   automation test prefix, default "<PluginName>."; repeatable
  --work     working folder, default <temp>/<PluginName>_check; Binaries and Intermediate there make a re-run incremental;
             must be missing, empty or left by an earlier run, because its files are replaced
  --no-game  skip the game targets

A test that passed but logged that it skipped itself (a message with the word "skipped", e.g. a spec that needs content
the throwaway project lacks) is counted and listed by reason, so a pass is never read as more coverage than it is.

Exit codes: 0 everything built and every test passed; 1 a build or a test failed, or no test ran, or a folder was refused;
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
    shutil.copytree(source, target, ignore=SKIP, dirs_exist_ok=True)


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
    args = parser.parse_args()
    if not args.engine or not (Path(args.engine) / "Engine/Build/Build.version").is_file():
        parser.error("--engine must name an engine root (the folder that contains Engine/)")
    if not PLATFORM:
        parser.error(f"unsupported system: {platform.system()}")
    engine = Path(args.engine).resolve()
    plugin = descriptor(Path(__file__).resolve().parent.parent)
    work = (args.work or Path(tempfile.gettempdir()) / f"{plugin.stem}_check").resolve()

    plugins = [plugin] + [descriptor(folder.resolve()) for folder in args.companions]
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
    results = [run_tests(engine, project, work, prefix) for prefix in (args.filter or [plugin.stem + "."])]
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
