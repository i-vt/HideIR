package main

import (
	"context"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"log"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"

	"gopkg.in/yaml.v3"
)

// ─── Config types (mirrors interceptor.Config) ───────────────────────────────

type PassConfig struct {
	Global struct {
		Enabled      bool   `yaml:"enabled"       json:"enabled"`
		PluginDir    string `yaml:"plugin_dir"    json:"plugin_dir,omitempty"`
		StripSymbols bool   `yaml:"strip_symbols" json:"strip_symbols"`
	} `yaml:"global" json:"global"`
	Passes struct {
		SplitBasicBlock struct {
			Enabled   bool `yaml:"enabled"    json:"enabled"`
			Threshold int  `yaml:"threshold"  json:"threshold,omitempty"`
		} `yaml:"split_basic_block" json:"split_basic_block"`
		Flattening struct {
			Enabled     bool    `yaml:"enabled"     json:"enabled"`
			Probability float64 `yaml:"probability" json:"probability,omitempty"`
		} `yaml:"flattening" json:"flattening"`
		OpaquePredicate struct {
			Enabled     bool    `yaml:"enabled"     json:"enabled"`
			Probability float64 `yaml:"probability" json:"probability,omitempty"`
		} `yaml:"opaque_predicate" json:"opaque_predicate"`
		StringEncryption struct {
			Enabled bool `yaml:"enabled" json:"enabled"`
		} `yaml:"string_encryption" json:"string_encryption"`
		FunctionOutlining struct {
			Enabled bool `yaml:"enabled" json:"enabled"`
		} `yaml:"function_outlining" json:"function_outlining"`
		AntiDebugging struct {
			Enabled     bool `yaml:"enabled"       json:"enabled"`
			VMDetection bool `yaml:"vm_detection"  json:"vm_detection,omitempty"`
		} `yaml:"anti_debugging" json:"anti_debugging"`
		APIHiding struct {
			Enabled bool `yaml:"enabled" json:"enabled"`
		} `yaml:"api_hiding" json:"api_hiding"`
		AntiTampering struct {
			Enabled bool `yaml:"enabled" json:"enabled"`
		} `yaml:"anti_tampering" json:"anti_tampering"`
		InstructionSubstitution struct {
			Enabled     bool    `yaml:"enabled"     json:"enabled"`
			Probability float64 `yaml:"probability" json:"probability,omitempty"`
		} `yaml:"instruction_substitution" json:"instruction_substitution"`
		BogusControlFlow struct {
			Enabled     bool    `yaml:"enabled"     json:"enabled"`
			Probability float64 `yaml:"probability" json:"probability,omitempty"`
		} `yaml:"bogus_control_flow" json:"bogus_control_flow"`
		MBA struct {
			Enabled     bool    `yaml:"enabled"     json:"enabled"`
			Probability float64 `yaml:"probability" json:"probability,omitempty"`
		} `yaml:"mba" json:"mba"`
		ConstantEncryption struct {
			Enabled bool `yaml:"enabled" json:"enabled"`
		} `yaml:"constant_encryption" json:"constant_encryption"`
		Virtualization struct {
			Enabled         bool `yaml:"enabled"          json:"enabled"`
			MinInstructions int  `yaml:"min_instructions" json:"min_instructions,omitempty"`
			MaxInstructions int  `yaml:"max_instructions" json:"max_instructions,omitempty"`
		} `yaml:"virtualization" json:"virtualization"`
	} `yaml:"passes" json:"passes"`
}

// ─── Request / Response types ─────────────────────────────────────────────────

type ObfuscateRequest struct {
	Source       string            `json:"source,omitempty"`
	SourceBase64 string            `json:"source_base64,omitempty"`
	Lang         string            `json:"lang,omitempty"`
	Config       *PassConfig       `json:"config,omitempty"`
	Files        map[string]string `json:"files,omitempty"`     // multi-file: path -> content
	Entry        string            `json:"entry,omitempty"`     // multi-file entry point (rust crate root)
	CrateType    string            `json:"crate_type,omitempty"` // rust: bin|cdylib|staticlib
}

type ObfuscateResponse struct {
	BinaryBase64 string `json:"binary_base64"`
	Log          string `json:"log"`
	DurationMs   int64  `json:"duration_ms"`
	Cached       bool   `json:"cached,omitempty"`
	CacheKey     string `json:"cache_key,omitempty"`
}

type ErrorResponse struct {
	Error string `json:"error"`
	Log   string `json:"log,omitempty"`
}

type HealthResponse struct {
	Status      string            `json:"status"` // ok | degraded
	Timestamp   string            `json:"timestamp"`
	Version     string            `json:"version"`
	PassesOk    bool              `json:"passes_ok"`
	Probes      map[string]bool   `json:"probes,omitempty"`
	LastOkTime  string            `json:"last_ok_time,omitempty"`
}

type ConfigResponse struct {
	DefaultConfig PassConfig `json:"default_config"`
}

// ─── Globals ──────────────────────────────────────────────────────────────────

var (
	wrapperPath    string
	defaultCfgPath string
	apiToken       string
	maxBodyBytes   int64
	compileTimeout time.Duration
	cacheDir       string
	cacheMaxBytes  int64
	sandboxBwrap   string // path to bwrap, "" = disabled
)

// cache with a mutex; entries are content-addressed files on disk.
var (
	cacheMu sync.Mutex
)

// health probe state
var (
	probeMu     sync.RWMutex
	probeStatus = map[string]bool{"c": false, "rust": false}
	lastProbeOk time.Time
)

// ─── Helpers ──────────────────────────────────────────────────────────────────

func jsonError(w http.ResponseWriter, status int, msg string, logOutput string) {
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(status)
	json.NewEncoder(w).Encode(ErrorResponse{Error: msg, Log: logOutput})
}

func loadDefaultConfig() (*PassConfig, error) {
	data, err := os.ReadFile(defaultCfgPath)
	if err != nil {
		return nil, err
	}
	var cfg PassConfig
	if err := yaml.Unmarshal(data, &cfg); err != nil {
		return nil, err
	}
	return &cfg, nil
}

// minimalCompileEnv returns the environment for compiler subprocesses. It
// deliberately excludes the service's own environment (no API tokens, no
// unrelated secrets) — compilers read /proc/self/environ, and C source can
// #include arbitrary files, so the environment and filesystem visible to the
// compiler must be minimal.
func minimalCompileEnv(cfgPath, crateType string) []string {
	env := []string{
		"PATH=/root/.cargo/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
		"HOME=/root",
		"RUSTUP_HOME=/root/.rustup",
		"CARGO_HOME=/root/.cargo",
		"OBFUSCATOR_CONFIG=" + cfgPath,
		"LANG=C.UTF-8",
	}
	if crateType != "" {
		env = append(env, "HIDEIR_RUST_CRATE_TYPE="+crateType)
	}
	// Pass through the opt-in in-process Rust plugin mode (operator-set).
	if v := os.Getenv("HIDEIR_RUST_PLUGIN_MODE"); v != "" {
		env = append(env, "HIDEIR_RUST_PLUGIN_MODE="+v)
	}
	// Forward the HIDEIR_RUST_* variables when invoking the wrapper directly
	// in tests; the real path sets them via the interceptor instead.
	return env
}

// ─── Sandbox ──────────────────────────────────────────────────────────────────

// buildSandboxCmd wraps the compile command in bubblewrap with a minimal
// filesystem: the host /usr, /lib, /lib64 read-only, the per-request workdir
// read-write, fresh /tmp and /dev, host /proc, no network, and no access to
// /etc, /root (except the Rust toolchain), /var, /flag, the docker socket, ...
// This closes the compiler-as-oracle hole (#include "/flag" et al.).
func buildSandboxCmd(workDir string, argv []string) ([]string, bool) {
	if sandboxBwrap == "" {
		return argv, false
	}
	// Mount order matters: the tmpfs on /tmp must come BEFORE the workdir
	// bind, otherwise the fresh /tmp hides the workdir inside the sandbox.
	args := []string{
		// /bin, /sbin, /lib* are host symlinks into /usr; recreate the links
		// inside the sandbox so shebangs (#!/bin/bash) and loaders resolve.
		"--symlink", "usr/bin", "/bin",
		"--symlink", "usr/sbin", "/sbin",
		"--symlink", "usr/lib", "/lib",
		"--symlink", "usr/lib64", "/lib64",
		"--ro-bind", "/usr", "/usr",
		"--ro-bind", "/root/HideIR", "/root/HideIR",
		"--ro-bind", "/root/.rustup", "/root/.rustup",
		"--ro-bind", "/root/.cargo", "/root/.cargo",
		"--tmpfs", "/tmp",
		"--bind", workDir, workDir,
		"--chdir", workDir,
		"--dev", "/dev",
		"--proc", "/proc",
		"--unshare-net",
		"--unshare-pid",
		"--die-with-parent",
		"--setenv", "TMPDIR", workDir,
	}
	args = append(args, "--")
	args = append(args, argv...)
	return append([]string{sandboxBwrap}, args...), true
}

// ─── Cache ────────────────────────────────────────────────────────────────────

func cacheKey(req *ObfuscateRequest, cfgBytes []byte) string {
	h := sha256.New()
	h.Write([]byte(req.Lang))
	h.Write([]byte{0})
	h.Write([]byte(req.Entry))
	h.Write([]byte{0})
	h.Write([]byte(req.CrateType))
	h.Write([]byte{0})
	h.Write(cfgBytes)
	h.Write([]byte{0})
	if len(req.Files) > 0 {
		keys := make([]string, 0, len(req.Files))
		for k := range req.Files {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		for _, k := range keys {
			h.Write([]byte(k))
			h.Write([]byte{1})
			h.Write([]byte(req.Files[k]))
			h.Write([]byte{2})
		}
	} else {
		h.Write([]byte(req.Source))
		h.Write([]byte(req.SourceBase64))
	}
	return hex.EncodeToString(h.Sum(nil))
}

func cachePaths(key string) (binPath, metaPath string) {
	return filepath.Join(cacheDir, key+".bin"), filepath.Join(cacheDir, key+".meta")
}

func cacheGet(key string) ([]byte, bool) {
	if cacheDir == "" {
		return nil, false
	}
	cacheMu.Lock()
	defer cacheMu.Unlock()
	binPath, _ := cachePaths(key)
	data, err := os.ReadFile(binPath)
	if err != nil {
		return nil, false
	}
	// bump mtime for LRU eviction
	now := time.Now()
	_ = os.Chtimes(binPath, now, now)
	return data, true
}

func cachePut(key string, bin []byte, meta []byte) {
	if cacheDir == "" {
		return
	}
	cacheMu.Lock()
	defer cacheMu.Unlock()
	binPath, metaPath := cachePaths(key)
	tmp := binPath + ".tmp"
	if err := os.WriteFile(tmp, bin, 0644); err != nil {
		return
	}
	if err := os.Rename(tmp, binPath); err != nil {
		return
	}
	_ = os.WriteFile(metaPath, meta, 0644)
	_ = os.Chtimes(binPath, time.Now(), time.Now())
	evictCacheIfNeeded()
}

// evictCacheIfNeeded removes oldest entries when the cache exceeds its cap.
func evictCacheIfNeeded() {
	entries, _ := filepath.Glob(filepath.Join(cacheDir, "*.bin"))
	if len(entries) == 0 {
		return
	}
	type item struct {
		path string
		mtime time.Time
		size  int64
	}
	items := make([]item, 0, len(entries))
	var total int64
	for _, e := range entries {
		fi, err := os.Stat(e)
		if err != nil {
			continue
		}
		items = append(items, item{e, fi.ModTime(), fi.Size()})
		total += fi.Size()
	}
	if total <= cacheMaxBytes {
		return
	}
	// oldest first
	for i := 0; i < len(items); i++ {
		for j := i + 1; j < len(items); j++ {
			if items[j].mtime.Before(items[i].mtime) {
				items[i], items[j] = items[j], items[i]
			}
		}
	}
	for _, it := range items {
		if total <= cacheMaxBytes {
			break
		}
		_ = os.Remove(it.path)
		_ = os.Remove(strings.TrimSuffix(it.path, ".bin") + ".meta")
		total -= it.size
	}
}

// ─── Handlers ─────────────────────────────────────────────────────────────────

func handleHealth(w http.ResponseWriter, r *http.Request) {
	probeMu.RLock()
	probes := map[string]bool{}
	for k, v := range probeStatus {
		probes[k] = v
	}
	lastOk := lastProbeOk
	probeMu.RUnlock()

	allOk := probes["c"] && probes["rust"]
	status := "ok"
	if !allOk {
		status = "degraded"
	}
	resp := HealthResponse{
		Status:    status,
		Timestamp: time.Now().UTC().Format(time.RFC3339),
		Version:   "1.1.0",
		PassesOk:  allOk,
		Probes:    probes,
	}
	if !lastOk.IsZero() {
		resp.LastOkTime = lastOk.UTC().Format(time.RFC3339)
	}
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(resp)
}

func handleGetConfig(w http.ResponseWriter, r *http.Request) {
	cfg, err := loadDefaultConfig()
	if err != nil {
		jsonError(w, 500, "failed to load default config: "+err.Error(), "")
		return
	}
	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(ConfigResponse{DefaultConfig: *cfg})
}

// authMiddleware enforces the bearer token when HIDEIR_API_TOKEN is set.
func authMiddleware(next http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if apiToken != "" {
			got := strings.TrimPrefix(r.Header.Get("Authorization"), "Bearer ")
			if subtle.ConstantTimeCompare([]byte(got), []byte(apiToken)) != 1 {
				jsonError(w, 401, "missing or invalid bearer token", "")
				return
			}
		}
		next(w, r)
	}
}

// runCompile executes the wrapper with resource limits (prlimit), an optional
// bubblewrap sandbox, a timeout, and captured output.
func runCompile(ctx context.Context, argv []string, env []string, workDir string) (string, error) {
	argv = append([]string{
		"prlimit",
		"--cpu=110",          // ~seconds of CPU; Go ctx is the hard wall clock cap
		"--as=4294967296",    // 4 GB address space
		"--nproc=64",
		"--",
	}, argv...)

	runArgv, sandboxed := buildSandboxCmd(workDir, argv)
	cmd := exec.CommandContext(ctx, runArgv[0], runArgv[1:]...)
	cmd.Env = env
	cmd.Dir = workDir

	var logBuf strings.Builder
	cmd.Stdout = &logBuf
	cmd.Stderr = &logBuf

	err := cmd.Run()
	if sandboxed {
		logBuf.WriteString("\n[sandboxed with bubblewrap]\n")
	}
	return logBuf.String(), err
}

func handleObfuscate(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		jsonError(w, 405, "method not allowed; use POST", "")
		return
	}

	start := time.Now()

	r.Body = http.MaxBytesReader(w, r.Body, maxBodyBytes)
	var req ObfuscateRequest
	if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
		jsonError(w, 400, "invalid JSON body: "+err.Error(), "")
		return
	}

	lang := strings.ToLower(req.Lang)
	if lang == "" {
		lang = "c"
	}
	if lang != "c" && lang != "cpp" && lang != "rust" {
		jsonError(w, 400, "lang must be 'c', 'cpp' or 'rust'", "")
		return
	}
	srcExt := lang
	if lang == "rust" {
		srcExt = "rs"
	}

	// ── Resolve sources ────────────────────────────────────────────────
	workDir, err := os.MkdirTemp("", "hideir-*")
	if err != nil {
		jsonError(w, 500, "failed to create temp dir: "+err.Error(), "")
		return
	}
	defer os.RemoveAll(workDir)

	var srcPaths []string
	if len(req.Files) > 0 {
		// Multi-file request: write all files (paths sanitized) into the
		// workdir. For rust only the entry file is passed to the pipeline
		// (sibling modules resolve via `mod`); c/cpp compile all together.
		for name, content := range req.Files {
			clean, ok := sanitizeFilePath(name)
			if !ok || clean == "" {
				jsonError(w, 400, "invalid file path: "+name, "")
				return
			}
			full := filepath.Join(workDir, clean)
			if err := os.MkdirAll(filepath.Dir(full), 0755); err != nil {
				jsonError(w, 500, "mkdir failed: "+err.Error(), "")
				return
			}
			if err := os.WriteFile(full, []byte(content), 0644); err != nil {
				jsonError(w, 500, "failed to write source: "+err.Error(), "")
				return
			}
			if lang != "rust" && strings.HasSuffix(clean, "."+srcExt) {
				srcPaths = append(srcPaths, full)
			}
		}
		if lang == "rust" {
			entry := req.Entry
			if entry == "" {
				entry = "main.rs"
			}
			entryClean, ok := sanitizeFilePath(entry)
			if !ok {
				jsonError(w, 400, "invalid entry path: "+entry, "")
				return
			}
			full := filepath.Join(workDir, entryClean)
			if _, err := os.Stat(full); err != nil {
				jsonError(w, 400, "entry file not found: "+entry, "")
				return
			}
			srcPaths = []string{full}
		}
		if len(srcPaths) == 0 {
			jsonError(w, 400, "no source files of type '"+srcExt+"' in files map", "")
			return
		}
		sort.Strings(srcPaths)
	} else {
		var srcBytes []byte
		if req.Source != "" {
			srcBytes = []byte(req.Source)
		} else if req.SourceBase64 != "" {
			var err error
			srcBytes, err = base64.StdEncoding.DecodeString(req.SourceBase64)
			if err != nil {
				jsonError(w, 400, "invalid base64 in source_base64: "+err.Error(), "")
				return
			}
		} else {
			jsonError(w, 400, "provide either 'source', 'source_base64' or 'files'", "")
			return
		}
		srcPath := filepath.Join(workDir, "input."+srcExt)
		if err := os.WriteFile(srcPath, srcBytes, 0644); err != nil {
			jsonError(w, 500, "failed to write source: "+err.Error(), "")
			return
		}
		srcPaths = []string{srcPath}
	}

	// ── Config ──────────────────────────────────────────────────────────
	cfgPath := defaultCfgPath
	var cfgBytes []byte
	if req.Config != nil {
		cfgBytes, err = yaml.Marshal(req.Config)
		if err != nil {
			jsonError(w, 400, "failed to serialise config: "+err.Error(), "")
			return
		}
		cfgPath = filepath.Join(workDir, "config.yaml")
		if err := os.WriteFile(cfgPath, cfgBytes, 0644); err != nil {
			jsonError(w, 500, "failed to write config: "+err.Error(), "")
			return
		}
	} else {
		cfgBytes, _ = os.ReadFile(defaultCfgPath)
	}

	// ── Cache lookup ────────────────────────────────────────────────────
	key := cacheKey(&req, cfgBytes)
	if bin, ok := cacheGet(key); ok {
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(ObfuscateResponse{
			BinaryBase64: base64.StdEncoding.EncodeToString(bin),
			Log:          "(cached)",
			DurationMs:   time.Since(start).Milliseconds(),
			Cached:       true,
			CacheKey:     key,
		})
		return
	}

	outPath := filepath.Join(workDir, "output")

	argv := append([]string{
		wrapperPath,
		"--skip-tests",
		"-c", cfgPath,
	}, srcPaths...)
	argv = append(argv, "-o", outPath)

	ctx, cancel := context.WithTimeout(context.Background(), compileTimeout)
	defer cancel()

	logOutput, runErr := runCompile(ctx, argv, minimalCompileEnv(cfgPath, req.CrateType), workDir)
	if runErr != nil {
		if ctx.Err() == context.DeadlineExceeded {
			jsonError(w, 422, "compilation timed out after "+compileTimeout.String(), logOutput)
			return
		}
		log.Printf("compilation error: %v\nlog:\n%s", runErr, logOutput)
		jsonError(w, 422, "compilation failed: "+runErr.Error(), logOutput)
		return
	}

	binBytes, err := os.ReadFile(outPath)
	if err != nil {
		jsonError(w, 500, "binary not found after compilation: "+err.Error(), logOutput)
		return
	}

	meta, _ := json.Marshal(map[string]any{
		"lang":     lang,
		"duration": time.Since(start).Milliseconds(),
	})
	cachePut(key, binBytes, meta)

	w.Header().Set("Content-Type", "application/json")
	json.NewEncoder(w).Encode(ObfuscateResponse{
		BinaryBase64: base64.StdEncoding.EncodeToString(binBytes),
		Log:          logOutput,
		DurationMs:   time.Since(start).Milliseconds(),
		CacheKey:     key,
	})
}

// methodRouter dispatches to the right handler based on HTTP method,
// returning 405 JSON for wrong methods — compatible with Go 1.21 ServeMux.
// handleGetBinary returns a previously obfuscated binary from the cache.
func handleGetBinary(w http.ResponseWriter, r *http.Request) {
	key := strings.TrimPrefix(r.URL.Path, "/binary/")
	if key == "" || strings.Contains(key, "/") || strings.Contains(key, "..") {
		jsonError(w, 400, "invalid cache key", "")
		return
	}
	if bin, ok := cacheGet(key); ok {
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]any{
			"binary_base64": base64.StdEncoding.EncodeToString(bin),
			"cached":        true,
		})
		return
	}
	jsonError(w, 404, "binary not found in cache (keys expire via LRU)", "")
}

func methodRouter(handlers map[string]http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		h, ok := handlers[r.Method]
		if !ok {
			allowed := make([]string, 0, len(handlers))
			for m := range handlers {
				allowed = append(allowed, m)
			}
			w.Header().Set("Allow", strings.Join(allowed, ", "))
			jsonError(w, 405, "method not allowed", "")
			return
		}
		h(w, r)
	}
}

// ─── Health probes ────────────────────────────────────────────────────────────

// probeOnce compiles a tiny source through the real pipeline and reports
// whether the enabled passes actually fire (string encryption is the canary).
func probeOnce(lang, source string) bool {
	workDir, err := os.MkdirTemp("", "hideir-probe-*")
	if err != nil {
		return false
	}
	defer os.RemoveAll(workDir)

	ext := lang
	if lang == "rust" {
		ext = "rs"
	}
	srcPath := filepath.Join(workDir, "probe."+ext)
	if err := os.WriteFile(srcPath, []byte(source), 0644); err != nil {
		return false
	}
	cfgPath := defaultCfgPath
	outPath := filepath.Join(workDir, "probe_out")

	argv := []string{wrapperPath, "--skip-tests", "-c", cfgPath, srcPath, "-o", outPath}
	ctx, cancel := context.WithTimeout(context.Background(), 45*time.Second)
	defer cancel()

	if _, err := runCompile(ctx, argv, minimalCompileEnv(cfgPath, ""), workDir); err != nil {
		return false
	}
	bin, err := os.ReadFile(outPath)
	if err != nil {
		return false
	}
	// The probe secret must be gone from the binary (string encryption canary).
	return !strings.Contains(string(bin), "HIDEIR_PROBE_TOKEN_7f3a")
}

func healthProber() {
	cProbe := `#include <stdio.h>
static const char *msg = "HIDEIR_PROBE_TOKEN_7f3a";
int main() { printf("%s\n", msg); return 0; }`
	rsProbe := `fn main() { let s = "HIDEIR_PROBE_TOKEN_7f3a"; println!("{}", s); }`

	run := func() {
		if probeOnce("c", cProbe) {
			probeMu.Lock()
			probeStatus["c"] = true
			probeStatus["rust"] = probeOnce("rust", rsProbe)
			probeMu.Unlock()
			lastProbeOk = time.Now()
		} else {
			probeMu.Lock()
			probeStatus["c"] = false
			probeStatus["rust"] = false
			probeMu.Unlock()
		}
	}

	run() // initial probe at startup
	cTick := time.Tick(30 * time.Second)
	rsTick := time.Tick(5 * time.Minute)
	for {
		select {
		case <-cTick:
			// C probe every 30s; rust probe on the 5-minute tick below.
			if probeOnce("c", cProbe) {
				probeMu.Lock()
				probeStatus["c"] = true
				probeMu.Unlock()
			} else {
				probeMu.Lock()
				probeStatus["c"] = false
				probeStatus["rust"] = false
				probeMu.Unlock()
			}
		case <-rsTick:
			run()
		}
	}
}

// ─── Main ─────────────────────────────────────────────────────────────────────

func envOr(key, def string) string {
	if v := os.Getenv(key); v != "" {
		return v
	}
	return def
}

func atoi(s string, def int64) int64 {
	v, err := strconv.Atoi(strings.TrimSpace(s))
	if err != nil {
		return def
	}
	return int64(v)
}

// sanitizeFilePath validates a user-supplied file name for the multi-file
// endpoint. Absolute paths and any path escaping the workdir (".."
// components that survive cleaning) are rejected.
func sanitizeFilePath(name string) (string, bool) {
	if filepath.IsAbs(name) {
		return "", false
	}
	clean := filepath.Clean(name)
	if clean == ".." || strings.HasPrefix(clean, ".."+string(filepath.Separator)) {
		return "", false
	}
	return clean, true
}

func main() {
	wrapperPath = envOr("HIDEIR_WRAPPER", "/hideir/hideir.sh")
	defaultCfgPath = envOr("HIDEIR_DEFAULT_CONFIG", "/hideir/orchestrator/config/default_config.yaml")
	port := envOr("PORT", "8080")
	apiToken = os.Getenv("HIDEIR_API_TOKEN")
	maxBodyBytes = atoi(envOr("HIDEIR_MAX_BODY_MB", "8"), 8) * 1024 * 1024
	compileTimeout = time.Duration(atoi(envOr("HIDEIR_COMPILE_TIMEOUT", "120"), 120)) * time.Second

	cacheDir = os.Getenv("HIDEIR_CACHE_DIR")
	cacheMaxBytes = atoi(envOr("HIDEIR_CACHE_MAX_MB", "512"), 512) * 1024 * 1024
	if cacheDir != "" {
		_ = os.MkdirAll(cacheDir, 0755)
	}

	sandboxBwrap = ""
	if envOr("HIDEIR_SANDBOX", "1") != "0" {
		if p, err := exec.LookPath("bwrap"); err == nil {
			sandboxBwrap = p
		} else {
			log.Printf("warning: bubblewrap not found; running compiles unsandboxed")
		}
	}

	// Validate body size config.
	if maxBodyBytes <= 0 {
		maxBodyBytes = 8 * 1024 * 1024
	}

	go healthProber()

	mux := http.NewServeMux()
	mux.HandleFunc("/health", methodRouter(map[string]http.HandlerFunc{"GET": handleHealth}))
	mux.HandleFunc("/config", methodRouter(map[string]http.HandlerFunc{"GET": handleGetConfig}))
	mux.HandleFunc("/obfuscate", methodRouter(map[string]http.HandlerFunc{"POST": authMiddleware(handleObfuscate)}))
	mux.HandleFunc("/binary/", methodRouter(map[string]http.HandlerFunc{"GET": authMiddleware(handleGetBinary)}))

	addr := fmt.Sprintf(":%s", port)
	log.Printf("HideIR API %s listening on %s (wrapper=%s config=%s sandbox=%v cache=%s auth=%v)",
		"1.1.0", addr, wrapperPath, defaultCfgPath, sandboxBwrap != "", cacheDir, apiToken != "")
	log.Fatal(http.ListenAndServe(addr, mux))
}
