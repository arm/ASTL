// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

package astl

import (
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"runtime"
	"testing"
)

func TestGlobalCollectionCollectsProcfsSamples(t *testing.T) {
	if runtime.GOOS != "linux" {
		t.Skip("requires the Linux procfs collector")
	}
	if os.Getenv("ASTL_GO_GLOBAL_COLLECTION_TEST_CHILD") != "1" {
		root := t.TempDir()
		if err := os.WriteFile(filepath.Join(root, "stat"), []byte("cpu 1 0 1 10 2 0 0 0\ncpu0 1 0 1 10 2 0 0 0\n"), 0600); err != nil {
			t.Fatal(err)
		}
		writeGlobalCollectionMeminfo(t, root, false)
		config, err := filepath.Abs("../../config")
		if err != nil {
			t.Fatal(err)
		}
		// Select the fixture before ASTL initializes its process-wide session.
		cmd := exec.Command(os.Args[0], "-test.run=^TestGlobalCollectionCollectsProcfsSamples$")
		cmd.Env = append(os.Environ(), "ASTL_GO_GLOBAL_COLLECTION_TEST_CHILD=1", "ASTL_COLLECTORS=procfs",
			"ASTL_PROCFS_ROOT="+root, "ASTL_CONFIG_DIR="+config)
		if output, err := cmd.CombinedOutput(); err != nil {
			t.Fatalf("global collection child: %v\n%s", err, output)
		}
		return
	}

	targets, err := GetTargets()
	if err != nil {
		t.Fatal(err)
	}
	if len(targets) != 1 || targets[0].Name != "sysutil" {
		t.Fatalf("unexpected targets: %#v", targets)
	}
	for _, kind := range []string{"counters", "metrics"} {
		for _, caching := range []string{"cached", "uncached"} {
			t.Run(kind+"/"+caching, func(t *testing.T) {
				testGlobalProcfsCollection(t, targets[0], kind, caching == "uncached")
			})
		}
	}
}

func writeGlobalCollectionMeminfo(t *testing.T, root string, secondSample bool) {
	t.Helper()
	contents := "MemTotal: 100 kB\nMemAvailable: 75 kB\n"
	if secondSample {
		contents = "MemTotal: 200 kB\nMemAvailable: 125 kB\n"
	}
	if err := os.WriteFile(filepath.Join(root, "meminfo"), []byte(contents), 0600); err != nil {
		t.Fatal(err)
	}
}

func testGlobalProcfsCollection(t *testing.T, target Target, kind string, uncached bool) {
	t.Helper()
	writeGlobalCollectionMeminfo(t, os.Getenv("ASTL_PROCFS_ROOT"), false)
	params := CollectionParameters{Mode: CollectionModeImmediate}
	if uncached {
		params.Flags = CollectionParameterFlagNoCaching
	}
	var readers []func() ([]Sample, error)
	var expected [][2]uint64
	if kind == "counters" {
		counters, err := GetCountersOnTarget(target)
		if err != nil {
			t.Fatal(err)
		}
		var selected []Counter
		for _, name := range []string{"meminfo.MemTotal", "meminfo.MemAvailable"} {
			for _, counter := range counters {
				if counter.Name == name {
					counter := counter
					selected = append(selected, counter)
					readers = append(readers, func() ([]Sample, error) {
						return GetCounterSamples(target, counter, SampleFilter{})
					})
					break
				}
			}
		}
		if len(selected) != 2 {
			t.Fatalf("missing fixture counters: %#v", counters)
		}
		if err := ConfigureCounters(params, selected); err != nil {
			t.Fatal(err)
		}
		expected = [][2]uint64{{100, 200}, {75, 125}}
	} else {
		metrics, err := GetMetricsOnTarget(target)
		if err != nil {
			t.Fatal(err)
		}
		var selected []Metric
		for _, name := range []string{"memory.total", "memory.used"} {
			for _, metric := range metrics {
				if metric.Name == name {
					metric := metric
					selected = append(selected, metric)
					readers = append(readers, func() ([]Sample, error) {
						return GetMetricSamples(target, metric, SampleFilter{})
					})
					break
				}
			}
		}
		if len(selected) != 2 {
			t.Fatalf("missing fixture metrics: %#v", metrics)
		}
		if err := ConfigureMetrics(params, selected); err != nil {
			t.Fatal(err)
		}
		expected = [][2]uint64{{100 * 1024, 200 * 1024}, {25 * 1024, 75 * 1024}}
	}
	if err := StartCollection(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		if err := StopCollection(); err != nil {
			t.Error(err)
		}
	})
	for sampleIndex := 0; sampleIndex < 2; sampleIndex++ {
		if sampleIndex != 0 {
			writeGlobalCollectionMeminfo(t, os.Getenv("ASTL_PROCFS_ROOT"), true)
		}
		if err := ReadImmediate(); err != nil {
			t.Fatal(err)
		}
		for index, read := range readers {
			samples, err := read()
			if err != nil {
				t.Fatal(err)
			}
			var values []uint64
			for _, sample := range samples {
				value, ok := sample.Value.(uint64)
				if !ok || sample.Timestamp == 0 {
					t.Fatalf("unexpected sample: %#v", sample)
				}
				values = append(values, value)
			}
			want := expected[index][:sampleIndex+1]
			if uncached {
				want = expected[index][sampleIndex : sampleIndex+1]
			}
			if !reflect.DeepEqual(values, want) {
				t.Fatalf("selection %d: samples = %v, want %v", index, values, want)
			}
		}
	}
}
