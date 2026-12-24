package interceptor

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestInterceptStripSymbols(t *testing.T) {
	// Setup a temporary directory for mock config files
	tempDir := t.TempDir()

	// Mock Config 1: Strip Symbols Enabled
	configTruePath := filepath.Join(tempDir, "config_true.yaml")
	os.WriteFile(configTruePath, []byte(`
global:
  enabled: true
  plugin_dir: "/tmp/plugins"
  strip_symbols: true
`), 0644)

	// Mock Config 2: Strip Symbols Disabled
	configFalsePath := filepath.Join(tempDir, "config_false.yaml")
	os.WriteFile(configFalsePath, []byte(`
global:
  enabled: true
  plugin_dir: "/tmp/plugins"
  strip_symbols: false
`), 0644)

	tests := []struct {
		name       string
		args       []string
		configPath string
		wantStrip  bool
	}{
		{
			name:       "Linking phase with strip enabled",
			args:       []string{"gcc", "main.c", "-o", "main"},
			configPath: configTruePath,
			wantStrip:  true,
		},
		{
			name:       "Compile-only phase (-c) with strip enabled",
			args:       []string{"gcc", "-c", "main.c", "-o", "main.o"},
			configPath: configTruePath,
			wantStrip:  false, // Should NOT strip when just compiling objects
		},
		{
			name:       "Preprocess-only phase (-E) with strip enabled",
			args:       []string{"gcc", "-E", "main.c"},
			configPath: configTruePath,
			wantStrip:  false,
		},
		{
			name:       "Linking phase with strip disabled",
			args:       []string{"gcc", "main.c", "-o", "main"},
			configPath: configFalsePath,
			wantStrip:  false,
		},
		{
			name:       "Linking phase with manual -s provided by user",
			args:       []string{"gcc", "main.c", "-s", "-o", "main"},
			configPath: configTruePath,
			wantStrip:  true, // Should have exactly one -s (no duplicates)
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			gotArgs := Intercept(tt.args, tt.configPath)

			// Count occurrences of the "-s" flag in the modified arguments
			stripCount := 0
			for _, arg := range gotArgs {
				if arg == "-s" {
					stripCount++
				}
			}

			if tt.wantStrip && stripCount != 1 {
				t.Errorf("Intercept() expected exactly 1 '-s' flag, got %d. Args: %v", stripCount, gotArgs)
			}
			if !tt.wantStrip && stripCount > 0 {
				t.Errorf("Intercept() expected 0 '-s' flags, got %d. Args: %v", stripCount, gotArgs)
			}
		})
	}
}

func TestInterceptRust(t *testing.T) {
	tempDir := t.TempDir()
	configPath := filepath.Join(tempDir, "config_rust.yaml")
	os.WriteFile(configPath, []byte(`
global:
  enabled: true
  plugin_dir: "/opt/plugins"
  strip_symbols: true
passes:
  split_basic_block:
    enabled: true
    threshold: 3
  flattening:
    enabled: true
    probability: 1.0
  opaque_predicate:
    enabled: true
    probability: 0.8
  string_encryption:
    enabled: true
  function_outlining:
    enabled: true
  anti_debugging:
    enabled: true
  api_hiding:
    enabled: true
  anti_tampering:
    enabled: true
  instruction_substitution:
    enabled: true
    probability: 0.4
  bogus_control_flow:
    enabled: true
    probability: 0.5
  mba:
    enabled: true
    probability: 0.6
  constant_encryption:
    enabled: true
  virtualization:
    enabled: true
    min_instructions: 5
    max_instructions: 40
`), 0644)

	gotArgs := Intercept([]string{"compiler_wrapper", "main.rs", "-o", "app", "-O1"}, configPath)
	joined := strings.Join(gotArgs, " ")

	if gotArgs[0] != RustDriverName {
		t.Errorf("expected driver '%s', got '%s' (args: %s)", RustDriverName, gotArgs[0], joined)
	}
	if !strings.Contains(joined, "main.rs") {
		t.Errorf("source file missing from args: %s", joined)
	}
	if !strings.Contains(joined, "-o app") {
		t.Errorf("output flag missing/mangled: %s", joined)
	}

	// No clang-style flags may leak into the rust directive.
	if strings.Contains(joined, "-fpass-plugin") || strings.Contains(joined, "-O1") || strings.Contains(joined, " -s ") {
		t.Errorf("clang-style flag leaked into rust directive: %s", joined)
	}

	// All 8 passes must be exported via HIDEIR_RUST_PLUGINS.
	plugins := filepath.SplitList(os.Getenv("HIDEIR_RUST_PLUGINS"))
	if len(plugins) != 13 {
		t.Errorf("expected 13 pass plugins, got %d (%v)", len(plugins), plugins)
	}
	if os.Getenv("HIDEIR_RUST_OPTLEVEL") != "1" {
		t.Errorf("expected opt-level 1, got %q", os.Getenv("HIDEIR_RUST_OPTLEVEL"))
	}
	if os.Getenv("HIDEIR_RUST_STRIP") != "1" {
		t.Errorf("expected HIDEIR_RUST_STRIP=1, got %q", os.Getenv("HIDEIR_RUST_STRIP"))
	}
}

func TestInterceptRustDisabledPasses(t *testing.T) {
	// Intercept mutates process env; start clean.
	os.Unsetenv("HIDEIR_RUST_PLUGINS")
	os.Unsetenv("HIDEIR_RUST_OPTLEVEL")
	os.Unsetenv("HIDEIR_RUST_STRIP")

	tempDir := t.TempDir()
	configPath := filepath.Join(tempDir, "config_rust_min.yaml")
	os.WriteFile(configPath, []byte(`
global:
  enabled: true
  plugin_dir: "/opt/plugins"
  strip_symbols: false
passes:
  string_encryption:
    enabled: true
`), 0644)

	gotArgs := Intercept([]string{"compiler_wrapper", "main.rs", "-o", "app"}, configPath)
	joined := strings.Join(gotArgs, " ")

	plugins := filepath.SplitList(os.Getenv("HIDEIR_RUST_PLUGINS"))
	if len(plugins) != 1 {
		t.Errorf("expected exactly 1 pass plugin, got %d (%v)", len(plugins), plugins)
	}
	if len(plugins) == 1 && !strings.Contains(plugins[0], "StringEncryptionPass") {
		t.Errorf("wrong plugin injected: %v", plugins)
	}
	if os.Getenv("HIDEIR_RUST_STRIP") != "" {
		t.Errorf("strip injected despite strip_symbols=false: %q", os.Getenv("HIDEIR_RUST_STRIP"))
	}
	if gotArgs[0] != RustDriverName || !strings.Contains(joined, "main.rs") {
		t.Errorf("unexpected directive args: %s", joined)
	}
}
