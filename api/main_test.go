package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestCacheKeyDeterministic(t *testing.T) {
	req := &ObfuscateRequest{
		Lang:   "rust",
		Source: "fn main() {}",
		Entry:  "main.rs",
		Files:  map[string]string{"main.rs": "fn main() {}", "util.rs": "pub fn x() -> u8 { 1 }"},
	}
	k1 := cacheKey(req, []byte("cfg"))
	k2 := cacheKey(req, []byte("cfg"))
	if k1 != k2 {
		t.Fatalf("cache key not deterministic: %s vs %s", k1, k2)
	}
	// File order in the map must not matter.
	reqShuffled := &ObfuscateRequest{
		Lang:   "rust",
		Source: "fn main() {}",
		Entry:  "main.rs",
		Files:  map[string]string{"util.rs": "pub fn x() -> u8 { 1 }", "main.rs": "fn main() {}"},
	}
	if cacheKey(reqShuffled, []byte("cfg")) != k1 {
		t.Fatal("cache key depends on file map iteration order")
	}
	// Different config -> different key.
	if cacheKey(req, []byte("other")) == k1 {
		t.Fatal("cache key ignores config")
	}
}

func TestCachePutGet(t *testing.T) {
	dir := t.TempDir()
	oldDir := cacheDir
	cacheDir = dir
	cacheMaxBytes = 1024 * 1024
	defer func() { cacheDir = oldDir }()

	data := []byte("fake-binary")
	cachePut("abc123", data, []byte("{}"))
	got, ok := cacheGet("abc123")
	if !ok || string(got) != string(data) {
		t.Fatalf("cache round-trip failed: ok=%v len=%d", ok, len(got))
	}
	if _, ok := cacheGet("missing"); ok {
		t.Fatal("cache returned a hit for a missing key")
	}
}

func TestCacheEviction(t *testing.T) {
	dir := t.TempDir()
	oldDir, oldMax := cacheDir, cacheMaxBytes
	cacheDir = dir
	cacheMaxBytes = 100
	defer func() { cacheDir, cacheMaxBytes = oldDir, oldMax }()

	cachePut("old", make([]byte, 80), nil)
	cachePut("new", make([]byte, 80), nil) // exceeds cap; must evict "old"
	if _, ok := cacheGet("old"); ok {
		t.Fatal("oldest entry was not evicted")
	}
	if _, ok := cacheGet("new"); !ok {
		t.Fatal("newest entry was wrongly evicted")
	}
}

func TestSandboxCmdDisabled(t *testing.T) {
	old := sandboxBwrap
	sandboxBwrap = ""
	defer func() { sandboxBwrap = old }()

	argv := []string{"echo", "hi"}
	got, sandboxed := buildSandboxCmd("/tmp/w", argv)
	if sandboxed {
		t.Fatal("sandboxed=true with no bwrap")
	}
	if strings.Join(got, " ") != "echo hi" {
		t.Fatalf("argv mangled: %v", got)
	}
}

func TestSandboxCmdEnabled(t *testing.T) {
	old := sandboxBwrap
	sandboxBwrap = "/usr/bin/bwrap"
	defer func() { sandboxBwrap = old }()

	got, sandboxed := buildSandboxCmd("/tmp/w", []string{"true"})
	if !sandboxed {
		t.Fatal("sandboxed=false with bwrap set")
	}
	joined := strings.Join(got, " ")
	for _, want := range []string{
		"--ro-bind", "/usr", "/root/HideIR",
		"--tmpfs", "/tmp",
		"--bind", "/tmp/w", "/tmp/w",
		"--setenv", "TMPDIR", "/tmp/w",
		"--unshare-net", "--", "true",
	} {
		if !strings.Contains(joined, want) {
			t.Fatalf("sandbox argv missing %q: %s", want, joined)
		}
	}
	// The /tmp tmpfs must come BEFORE the workdir bind (order matters).
	tmpfsIdx := strings.Index(joined, "--tmpfs /tmp")
	bindIdx := strings.Index(joined, "--bind /tmp/w /tmp/w")
	if tmpfsIdx == -1 || bindIdx == -1 || tmpfsIdx > bindIdx {
		t.Fatalf("sandbox mount order wrong: tmpfs@ %d bind@ %d", tmpfsIdx, bindIdx)
	}
}

func TestMinimalCompileEnvHidesSecrets(t *testing.T) {
	t.Setenv("HIDEIR_API_TOKEN", "super-secret-token")
	env := minimalCompileEnv("/tmp/cfg.yaml", "cdylib")
	joined := strings.Join(env, "\n")
	if strings.Contains(joined, "super-secret-token") {
		t.Fatal("service secret leaked into compile environment")
	}
	if !strings.Contains(joined, "OBFUSCATOR_CONFIG=/tmp/cfg.yaml") {
		t.Fatal("config path missing from compile environment")
	}
	if !strings.Contains(joined, "HIDEIR_RUST_CRATE_TYPE=cdylib") {
		t.Fatal("crate type missing from compile environment")
	}
	// Never inherit the ambient environment: PATH must be exactly ours.
	for _, e := range env {
		if strings.HasPrefix(e, "PATH=") &&
			!strings.HasPrefix(e, "PATH=/root/.cargo/bin:/usr/local/sbin") {
			t.Fatalf("unexpected PATH in compile env: %s", e)
		}
	}
}

func TestMultiFilePathSanitization(t *testing.T) {
	for _, bad := range []string{"../etc/passwd", "/etc/passwd", "..", "a/../../b", "./.."} {
		if _, ok := sanitizeFilePath(bad); ok {
			t.Fatalf("path %q should be rejected", bad)
		}
	}
	for _, good := range []string{"main.rs", "src/util.rs", "a/b/c.rs", "a/../b.rs"} {
		if _, ok := sanitizeFilePath(good); !ok {
			t.Fatalf("path %q should be accepted", good)
		}
	}
	// Ensure no write escapes the workdir.
	clean, _ := sanitizeFilePath("ok.rs")
	if filepath.IsAbs(clean) || clean == ".." || strings.HasPrefix(clean, "..") {
		t.Fatalf("sanitized path escaped: %q", clean)
	}
}

func TestAtoi(t *testing.T) {
	if atoi("42", 7) != 42 {
		t.Fatal("atoi failed on valid input")
	}
	if atoi("junk", 7) != 7 {
		t.Fatal("atoi failed to fall back")
	}
}

var _ = os.Getenv // keep os import if unused elsewhere
