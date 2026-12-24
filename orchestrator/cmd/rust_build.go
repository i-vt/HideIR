package main

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"

	"enterprise-obfuscator/logger"
)

// runRustBuild executes the Rust obfuscation pipeline:
//
//	rustc  --emit=llvm-bc        unoptimized IR, one codegen unit, panic=abort
//	opt    -passes=default<O#>   with all enabled HideIR pass plugins loaded
//	llc    -filetype=obj         PIC object file
//	clang  <obj> <rust rlibs>    final link against the Rust standard library
//
// Directly loading the HideIR pass plugins inside rustc is unsafe: rustc links
// its own private LLVM copy, which clashes with the system LLVM the plugins
// were built against. Running them through the matching system opt/llc keeps
// exactly one LLVM in the process.
//
// Configuration arrives via environment variables set by the interceptor:
//
//	HIDEIR_RUST_PLUGINS   colon-separated pass plugin shared objects
//	HIDEIR_RUST_OPTLEVEL  optimization level for the opt pipeline stage
//	HIDEIR_RUST_STRIP     "1" to strip symbols from the final binary
//	HIDEIR_*              pass parameters (threshold/probability) read by plugins
func runRustBuild(args []string) error {
	var srcs []string
	var linkFlags []string
	out := "a.out"
	compileOnly := false

	for i := 0; i < len(args); i++ {
		arg := args[i]
		switch {
		case arg == "-o" && i+1 < len(args):
			out = args[i+1]
			i++
		case arg == "-c":
			compileOnly = true
		case arg == "-s":
			// strip is governed by HIDEIR_RUST_STRIP
		case strings.HasSuffix(arg, ".rs"):
			srcs = append(srcs, arg)
		case strings.HasPrefix(arg, "-l") || strings.HasPrefix(arg, "-L"):
			// forwarded to the final link step (rustc-style -l/-L)
			linkFlags = append(linkFlags, arg)
		default:
			logger.DebugLogger.Printf("rust: ignoring driver arg: %s", arg)
		}
	}

	if len(srcs) == 0 {
		return fmt.Errorf("no .rs source files given")
	}

	// Crate type for library builds (cdylib/staticlib); default bin.
	crateType := os.Getenv("HIDEIR_RUST_CRATE_TYPE")
	if crateType == "" {
		crateType = "bin"
	}

	// Opt-in fast path: load the pass plugins directly into rustc via
	// -Z llvm-plugins (single process, no opt/llc round-trip). Only safe
	// when the plugins' LLVM build matches rustc's own LLVM (same major
	// version and close patch); otherwise symbol clashes corrupt the
	// process. The default bitcode round-trip exists precisely because this
	// cannot be relied on across toolchains.
	if os.Getenv("HIDEIR_RUST_PLUGIN_MODE") == "plugins" {
		return runRustInProcess(srcs, out, linkFlags, crateType)
	}
	// cdylib links the staticlib with clang below.
	clangTool := findTool("clang")
	if crateType == "cdylib" && clangTool == "" {
		return fmt.Errorf("clang tool not found in PATH (tried clang-18, clang)")
	}

	tmpDir, err := os.MkdirTemp("", "hideir-rust-*")
	if err != nil {
		return fmt.Errorf("temp dir: %w", err)
	}
	defer os.RemoveAll(tmpDir)

	bcPath := filepath.Join(tmpDir, "input.bc")
	optPath := filepath.Join(tmpDir, "opt.bc")
	objPath := filepath.Join(tmpDir, "input.o")

	optLevel := os.Getenv("HIDEIR_RUST_OPTLEVEL")
	if optLevel == "" {
		optLevel = "1"
	}

	optTool := findTool("opt")
	if optTool == "" {
		return fmt.Errorf("opt tool not found in PATH (tried opt-18, opt)")
	}
	llcTool := findTool("llc")
	if llcTool == "" {
		return fmt.Errorf("llc tool not found in PATH (tried llc-18, llc)")
	}

	// ── 1. rustc → LLVM bitcode ─────────────────────────────────────────
	// opt-level=0 keeps the IR close to what the passes expect (they normally
	// run at pipeline start). panic=abort removes EH pads from the CFG so the
	// control-flow rewriting passes never see unwinding edges.
	rustcArgs := []string{
		"--emit=llvm-bc",
		"--crate-type", crateType,
		"-C", "opt-level=0",
		"-C", "codegen-units=1",
		"-C", "panic=abort",
	}
	rustcArgs = append(rustcArgs, srcs...)
	rustcArgs = append(rustcArgs, "-o", bcPath)
	if err := runStep("rustc", rustcArgs); err != nil {
		return fmt.Errorf("rustc bitcode emission failed: %w", err)
	}

	// ── 2. opt + HideIR pass plugins ────────────────────────────────────
	optArgs := []string{}
	for _, p := range filepath.SplitList(os.Getenv("HIDEIR_RUST_PLUGINS")) {
		if p == "" {
			continue
		}
		optArgs = append(optArgs, "-load-pass-plugin="+p)
	}
	optArgs = append(optArgs,
		"-passes=default<O"+optLevel+">",
		bcPath, "-o", optPath,
	)
	if err := runStep(optTool, optArgs); err != nil {
		return fmt.Errorf("opt pass pipeline failed: %w", err)
	}

	// ── 3. bitcode → PIC object ─────────────────────────────────────────
	llcArgs := []string{"-filetype=obj", "-relocation-model=pic", optPath, "-o", objPath}
	if err := runStep(llcTool, llcArgs); err != nil {
		return fmt.Errorf("llc object emission failed: %w", err)
	}

	if compileOnly {
		if err := copyFile(objPath, out); err != nil {
			return fmt.Errorf("copying object: %w", err)
		}
		return nil
	}

	// ── 4. link through a stub crate ────────────────────────────────────
	// Hand-linking against the raw rlibs misses rustc's allocator shim
	// (__rust_alloc/__rust_dealloc/...), which rustc generates itself during
	// a normal link and is present in no rlib. Compiling an empty stub crate
	// that references std makes rustc pull in the full standard library, the
	// allocator shim and the CRT startup files, while our obfuscated object
	// supplies the entry point (main for bins, exported fns for libs).
	stubPath := filepath.Join(tmpDir, "stub.rs")
	stubSrc := "#![allow(dead_code)]\n"
	if crateType == "bin" {
		// NB: rustc auto-injects `extern crate std`; an explicit one is a
		// duplicate-definition error (E0259).
		stubSrc = "#![no_main]\n" +
			"#[used]\n" +
			"static KEEP_STD: fn(i32) -> ! = std::process::exit;\n"
	}
	if err := os.WriteFile(stubPath, []byte(stubSrc), 0644); err != nil {
		return fmt.Errorf("writing stub crate: %w", err)
	}

	// Library crate types need a stub that references std (for the allocator
	// and panic runtime); staticlib/cdylib link flows below handle that.
	_ = stubSrc

	// rustc does not archive -C link-arg objects into staticlibs (1.80), so
	// inject our object into the archive explicitly.
	injectObj := func(archive string) error {
		if err := runStep("ar", []string{"r", archive, objPath}); err != nil {
			return fmt.Errorf("injecting object into %s: %w", archive, err)
		}
		return nil
	}

	switch crateType {
	case "cdylib":
		// rustc's cdylib version script ({ local: *; }) binds every symbol
		// from the foreign object file local — no linker flag can override
		// it. Instead: build a staticlib (which embeds the object), then link
		// the shared object with clang, which exports all globals.
		tmpA := filepath.Join(tmpDir, "libhideir_stub.a")
		if err := runStep("rustc", []string{
			stubPath,
			"--crate-type", "staticlib",
			"--emit=link",
			"-C", "panic=abort",
			"-C", "linker=" + clangLinker(),
			"-o", tmpA,
		}); err != nil {
			return fmt.Errorf("staticlib link failed: %w", err)
		}
		if err := injectObj(tmpA); err != nil {
			return err
		}
		linkArgs := []string{
			"-shared",
			"-Wl,--whole-archive", tmpA, "-Wl,--no-whole-archive",
			"-lgcc_s", "-lutil", "-lrt", "-lpthread", "-lm", "-ldl", "-lc",
			"-o", out,
		}
		linkArgs = append(linkArgs, linkFlags...) // user -l/-L forwarded
		if err := runStep(clangTool, linkArgs); err != nil {
			return fmt.Errorf("cdylib link failed: %w", err)
		}
		logger.InfoLogger.Printf("rust build complete: %s", out)
		return nil

	case "staticlib", "bin":
		linkArgs := []string{
			stubPath,
			"--emit=link",
			"-C", "panic=abort",
			"-C", "linker=" + clangLinker(),
			"-C", "link-arg=" + objPath,
			"-o", out,
		}
		if crateType == "staticlib" {
			linkArgs = append([]string{stubPath, "--crate-type", "staticlib",
				"--emit=link", "-C", "panic=abort",
				"-C", "linker=" + clangLinker(), "-o", out}, linkFlags...)
		} else {
			linkArgs = append(linkArgs, linkFlags...) // user -l/-L
		}
		if os.Getenv("HIDEIR_RUST_STRIP") == "1" {
			// strip=symbols would also remove the exports users expect from
			// a static archive — keep global symbols, drop debug info.
			stripMode := "symbols"
			if crateType == "staticlib" {
				stripMode = "debuginfo"
			}
			linkArgs = append(linkArgs, "-C", "strip="+stripMode)
		}
		if err := runStep("rustc", linkArgs); err != nil {
			return fmt.Errorf("link failed: %w", err)
		}
		if crateType == "staticlib" {
			if err := injectObj(out); err != nil {
				return err
			}
		}
		logger.InfoLogger.Printf("rust build complete: %s", out)
		return nil

	default:
		return fmt.Errorf("unsupported crate_type %q (want bin, cdylib or staticlib)", crateType)
	}
}

// findTool locates a versioned LLVM tool (opt-18) preferring the suffixed name.
func findTool(base string) string {
	for _, name := range []string{base + "-18", base} {
		if p, err := exec.LookPath(name); err == nil {
			return p
		}
	}
	return ""
}

// runRustInProcess is the opt-in HIDEIR_RUST_PLUGIN_MODE=plugins path: a
// single rustc invocation with -Z llvm-plugins loading the HideIR passes
// into rustc's own pipeline. Requires an LLVM-compatible plugin build.
func runRustInProcess(srcs []string, out string, linkFlags []string, crateType string) error {
	plugins := filepath.SplitList(os.Getenv("HIDEIR_RUST_PLUGINS"))
	if len(plugins) == 0 {
		return fmt.Errorf("HIDEIR_RUST_PLUGIN_MODE=plugins but HIDEIR_RUST_PLUGINS is empty")
	}

	optLevel := os.Getenv("HIDEIR_RUST_OPTLEVEL")
	if optLevel == "" {
		optLevel = "1"
	}

	// -Z requires nightly or RUSTC_BOOTSTRAP; we use the latter so the
	// pinned stable toolchain keeps working.
	os.Setenv("RUSTC_BOOTSTRAP", "1")

	args := []string{
		"-Z", "llvm-plugins=" + strings.Join(plugins, ","),
		"--crate-type", crateType,
		"-C", "opt-level=" + optLevel,
		"-C", "codegen-units=1",
		"-C", "panic=abort",
		"-C", "linker=" + clangLinker(),
	}
	args = append(args, srcs...)
	args = append(args, "-o", out)
	args = append(args, linkFlags...)
	if os.Getenv("HIDEIR_RUST_STRIP") == "1" {
		stripMode := "symbols"
		if crateType == "cdylib" || crateType == "staticlib" {
			stripMode = "debuginfo"
		}
		args = append(args, "-C", "strip="+stripMode)
	}

	logger.InfoLogger.Printf("rust in-process build: %d plugins", len(plugins))
	if err := runStep("rustc", args); err != nil {
		return fmt.Errorf("in-process rust build failed: %w", err)
	}
	logger.InfoLogger.Printf("rust build complete: %s", out)
	return nil
}

// clangLinker returns an absolute path to a clang for -C linker=... The
// default `cc` resolves through /etc/alternatives, which disappears inside
// the API sandbox, so an absolute path under /usr is required.
func clangLinker() string {
	for _, p := range []string{"/usr/bin/clang-18", "/usr/bin/clang"} {
		if _, err := os.Stat(p); err == nil {
			return p
		}
	}
	return findTool("clang")
}

// runStep executes one pipeline stage, streaming output to our own stdout/stderr
// so caller logs (and the API's compiler log) capture everything.
func runStep(name string, args []string) error {
	logger.DebugLogger.Printf("rust step: %s %v", name, args)
	cmd := exec.Command(name, args...)
	cmd.Stdout = os.Stdout
	cmd.Stderr = os.Stderr
	cmd.Stdin = os.Stdin
	return cmd.Run()
}

func copyFile(src, dst string) error {
	data, err := os.ReadFile(src)
	if err != nil {
		return err
	}
	return os.WriteFile(dst, data, 0644)
}
