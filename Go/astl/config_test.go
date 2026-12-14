// SPDX-FileCopyrightText: Copyright 2026 Arm Limited and/or its affiliates <open-source-office@arm.com>
//
// SPDX-License-Identifier: Apache-2.0

package astl

import (
	"os"
	"path/filepath"
	"testing"
)

func TestMain(m *testing.M) {
	if err := Initialize(nil); err != nil {
		panic(err)
	}
	os.Exit(m.Run())
}

func TestConfigurationSources(t *testing.T) {
	t.Run("missing directory", func(t *testing.T) {
		t.Setenv("ASTL_CONFIG_DIR", filepath.Join(t.TempDir(), "missing"))
		err := Initialize(nil)
		if failure, ok := err.(Error); !ok || failure.Status != StatusBadConfiguration {
			t.Fatalf("invalid explicit configuration: %v", err)
		}
	})
	if err := Initialize(nil); err != nil {
		t.Fatalf("retry with default options: %v", err)
	}
}

func TestInitializeLogLevel(t *testing.T) {
	name := filepath.Join(t.TempDir(), "astl.log")
	if err := Initialize(&InitializeOptions{LogLevel: LogLevelWarn, LogName: name}); err != nil {
		t.Fatal(err)
	}
	if _, err := os.Stat(name); err != nil {
		t.Fatal(err)
	}
	err := Initialize(&InitializeOptions{LogLevel: LogLevelUnknown})
	if failure, ok := err.(Error); !ok || failure.Status != StatusBadConfiguration {
		t.Fatalf("invalid log level: %v", err)
	}
	if err := Initialize(nil); err != nil {
		t.Fatal(err)
	}
}
