#!/usr/bin/env python3
"""Single source of truth for ff13-recomp repository paths and binary identity.

Every script under tools/ MUST import repository paths and target binary
constants from this module rather than hardcoding relative paths.
"""

from __future__ import annotations

import os
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Tracked project directories
CONFIG_DIR = ROOT / "config"
CONFIG_FF13_DIR = CONFIG_DIR / "ff13"
REPORTS_DIR = CONFIG_DIR / "reports"
TOOLS_DIR = ROOT / "tools"
RUNTIME_DIR = ROOT / "runtime"
RUNTIME_CPU_DIR = RUNTIME_DIR / "cpu"
LICENSES_DIR = ROOT / "LICENSES"

# Local-only (git-ignored) directories
DOCS_DIR = ROOT / "docs"
GENERATED_DIR = ROOT / "generated"
ANALYSIS_DIR = GENERATED_DIR / "analysis"
LIFTED_DIR = GENERATED_DIR / "lifted"
CACHE_DIR = GENERATED_DIR / "cache"
DATA_DIR = GENERATED_DIR / "data"
LOGS_DIR = GENERATED_DIR / "logs"
RUNS_DIR = GENERATED_DIR / "runs"
TASKS_DIR = GENERATED_DIR / "tasks"

BUILD_DIR = ROOT / "build"
BUILD_WIN_DIR = BUILD_DIR / "win"
BUILD_ANDROID_DIR = BUILD_DIR / "android"
BUILD_ANDROID_NATIVE_DIR = BUILD_DIR / "android-native"
BUILD_TESTS_DIR = BUILD_DIR / "tests"
BUILD_DIFFTEST_DIR = BUILD_TESTS_DIR / "difftest"

REFS_DIR = ROOT / "refs"
SKYRIM_TOOLS_DIR = REFS_DIR / "Skyrim_Android" / "tools"

# Canonical files
FF13_CONFIG_FILE = CONFIG_FF13_DIR / "ff13_config.json"
FF13_OVERRIDES_FILE = CONFIG_FF13_DIR / "overrides.json"
DISCOVERY_SUMMARY_FILE = REPORTS_DIR / "discovery_summary.json"
OPCODE_AUDIT_FILE = REPORTS_DIR / "opcode_audit.json"
LIFT_SUMMARY_FILE = REPORTS_DIR / "lift_summary.json"
FUNCTIONS_JSON_FILE = ANALYSIS_DIR / "functions.json"

# Target binary provenance (M0 census verified, overrideable via FF13_EXE env var)
DEFAULT_EXE = os.environ.get(
    "FF13_EXE",
    r"D:\[[ Game Instal ]]\Final Fantasy XIII\white_data\prog\win\bin\ffxiiiimg.exe",
)
EXPECTED_SHA256 = "0E48F3F374A28958493BE97A77A76764E33854F92714FE7CFBB01E12D606EB75"
SYSWOW64_DIR = Path(r"C:\Windows\SysWOW64")
