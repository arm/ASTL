# SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
#
# SPDX-License-Identifier: Apache-2.0

"""Collect deterministic samples through the global configuration bindings."""

import os
from pathlib import Path
import subprocess
import sys

import pytest


@pytest.mark.skipif(sys.platform != "linux", reason="Linux procfs collector")
@pytest.mark.parametrize("kind", ["counters", "metrics"])
@pytest.mark.parametrize("uncached", [False, True], ids=["cached", "uncached"])
def test_global_collection_collects_procfs_samples(tmp_path, kind, uncached):
    proc = tmp_path / "proc"
    proc.mkdir()
    (proc / "meminfo").write_text("MemTotal: 100 kB\nMemAvailable: 75 kB\n")
    (proc / "stat").write_text("cpu 1 0 1 10 2 0 0 0\ncpu0 1 0 1 10 2 0 0 0\n")
    code = """
import os
from pathlib import Path
import sys

import astl

kind, uncached = sys.argv[1], sys.argv[2] == '1'
astl.initialize()
targets = astl.get_targets()
assert len(targets) == 1 and targets[0].name == 'sysutil', targets
target = targets[0]
flags = astl.CollectionParameterFlags.NO_CACHING if uncached else astl.CollectionParameterFlags.NONE
params = astl.CollectionParameters(mode=astl.CollectionMode.IMMEDIATE, flags=flags)
if kind == 'counters':
    available = {counter.name: counter for counter in astl.get_counters(target)}
    names = ('meminfo.MemTotal', 'meminfo.MemAvailable')
    expected = ((100, 200), (75, 125))
    configure = astl.configure_counters
    get_samples = astl.get_counter_samples
else:
    available = {metric.name: metric for metric in astl.get_metrics(target)}
    names = ('memory.total', 'memory.used')
    expected = ((100 * 1024, 200 * 1024), (25 * 1024, 75 * 1024))
    configure = astl.configure_metrics
    get_samples = astl.get_metric_samples
selected = [available[name] for name in names]
configure(params, selected)
astl.start_collection()
try:
    for sample_index in range(2):
        if sample_index:
            (Path(os.environ['ASTL_PROCFS_ROOT']) / 'meminfo').write_text(
                'MemTotal: 200 kB\\nMemAvailable: 125 kB\\n')
        astl.read_immediate()
        for item, values in zip(selected, expected):
            samples = get_samples(target, item)
            wanted = [values[sample_index]] if uncached else list(values[:sample_index + 1])
            assert [value for _, value in samples] == wanted, (item.name, samples, wanted)
            assert all(timestamp > 0 for timestamp, _ in samples), samples
finally:
    astl.stop_collection()
"""
    # A fresh process keeps the fixture independent of the binding's global session.
    result = subprocess.run(
        [sys.executable, "-c", code, kind, str(int(uncached))],
        env={
            **os.environ,
            "ASTL_CONFIG_DIR": str(Path(__file__).resolve().parents[2] / "config"),
            "ASTL_PROCFS_ROOT": str(proc),
            "ASTL_COLLECTORS": "procfs",
        },
        capture_output=True,
        text=True,
        timeout=30,
    )
    assert result.returncode == 0, result.stdout + result.stderr
