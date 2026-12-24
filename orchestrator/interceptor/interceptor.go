package interceptor

import (
	"enterprise-obfuscator/logger"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"

	"gopkg.in/yaml.v3"
)

type Config struct {
	Global struct {
		Enabled      bool   `yaml:"enabled"`
		PluginDir    string `yaml:"plugin_dir"`
		StripSymbols bool   `yaml:"strip_symbols"`
	} `yaml:"global"`
	Passes struct {
		SplitBasicBlock struct {
			Enabled   bool `yaml:"enabled"`
			Threshold int  `yaml:"threshold"`
		} `yaml:"split_basic_block"`
		Flattening struct {
			Enabled     bool    `yaml:"enabled"`
			Probability float64 `yaml:"probability"`
		} `yaml:"flattening"`
		OpaquePredicate struct {
			Enabled     bool    `yaml:"enabled"`
			Probability float64 `yaml:"probability"`
		} `yaml:"opaque_predicate"`
		StringEncryption struct {
			Enabled bool `yaml:"enabled"`
		} `yaml:"string_encryption"`
		FunctionOutlining struct {
			Enabled bool `yaml:"enabled"`
		} `yaml:"function_outlining"`
		AntiDebugging struct {
			Enabled     bool `yaml:"enabled"`
			VMDetection bool `yaml:"vm_detection"`
		} `yaml:"anti_debugging"`
		APIHiding struct {
			Enabled bool `yaml:"enabled"`
		} `yaml:"api_hiding"`
		AntiTampering struct {
			Enabled bool `yaml:"enabled"`
		} `yaml:"anti_tampering"`
		InstructionSubstitution struct {
			Enabled     bool    `yaml:"enabled"`
			Probability float64 `yaml:"probability"`
		} `yaml:"instruction_substitution"`
		BogusControlFlow struct {
			Enabled     bool    `yaml:"enabled"`
			Probability float64 `yaml:"probability"`
		} `yaml:"bogus_control_flow"`
		MBA struct {
			Enabled     bool    `yaml:"enabled"`
			Probability float64 `yaml:"probability"`
		} `yaml:"mba"`
		ConstantEncryption struct {
			Enabled bool `yaml:"enabled"`
		} `yaml:"constant_encryption"`
		Virtualization struct {
			Enabled         bool `yaml:"enabled"`
			MinInstructions int  `yaml:"min_instructions"`
			MaxInstructions int  `yaml:"max_instructions"`
		} `yaml:"virtualization"`
	} `yaml:"passes"`
}

func Intercept(originalArgs []string, configPath string) []string {
	if len(originalArgs) < 2 {
		return originalArgs
	}

	// Resolve the real compiler name up front: even when bypassing
	// obfuscation (missing config), returning argv[0] unchanged would make
	// the wrapper exec itself (fork bomb) when invoked as compiler_wrapper.
	compilerName := filepath.Base(originalArgs[0])
	bypassArgs := make([]string, 0, len(originalArgs))
	if strings.Contains(compilerName, "g++") {
		bypassArgs = append(bypassArgs, "clang++")
	} else if strings.Contains(compilerName, "gcc") || compilerName == "compiler_wrapper" {
		bypassArgs = append(bypassArgs, "clang")
	} else {
		bypassArgs = append(bypassArgs, originalArgs[0])
	}
	bypassArgs = append(bypassArgs, originalArgs[1:]...)

	var cfg Config
	data, err := os.ReadFile(configPath)
	if err == nil {
		yaml.Unmarshal(data, &cfg)
	} else {
		logger.ErrorLogger.Printf("Failed to load config at %s, bypassing obfuscation", configPath)
		return bypassArgs
	}

	if !cfg.Global.Enabled {
		return bypassArgs
	}

	// If plugin_dir is empty or not set, default to a "plugins" directory
	// next to the wrapper binary itself.
	if cfg.Global.PluginDir == "" {
		execDir, _ := filepath.Abs(filepath.Dir(os.Args[0]))
		cfg.Global.PluginDir = filepath.Join(execDir, "plugins")
	}

	isCxx := false
	isRust := false
	isCompiling := false
	hasInputFiles := false
	compileOnly := false

	for _, arg := range originalArgs[1:] {
		if strings.HasSuffix(arg, ".cpp") || strings.HasSuffix(arg, ".cc") {
			isCxx = true
			isCompiling = true
			hasInputFiles = true
		} else if strings.HasSuffix(arg, ".c") {
			isCompiling = true
			hasInputFiles = true
		} else if strings.HasSuffix(arg, ".rs") {
			isRust = true
			isCompiling = true
			hasInputFiles = true
		} else if strings.HasSuffix(arg, ".o") || strings.HasSuffix(arg, ".a") ||
			strings.HasSuffix(arg, ".so") || strings.HasSuffix(arg, ".dylib") {
			hasInputFiles = true
		}

		if arg == "-c" {
			isCompiling = true
			compileOnly = true
		} else if arg == "-S" || arg == "-E" {
			compileOnly = true
		}
	}

	// Linking only happens when we have input files and are not in compile-only mode.
	// This prevents injecting -s/-ldl on invocations like "gcc --version".
	isLinking := hasInputFiles && !compileOnly

	// Rust takes a completely different driver path: instead of a single clang-style
	// process, the wrapper runs a bitcode round-trip
	// (rustc --emit=llvm-bc → opt-18 with pass plugins → llc-18 → clang link).
	// We emit a sentinel driver name plus structured env vars consumed by
	// runRustBuild in the compiler wrapper.
	if isRust {
		return buildRustDirective(cfg, originalArgs, isLinking)
	}

	var newArgs []string
	// compilerName was resolved at the top of Intercept (bypassArgs).
	
	if strings.Contains(compilerName, "g++") || (compilerName == "compiler_wrapper" && isCxx) {
		newArgs = append(newArgs, "clang++")
	} else if strings.Contains(compilerName, "gcc") || compilerName == "compiler_wrapper" {
		newArgs = append(newArgs, "clang")
	} else {
		newArgs = append(newArgs, originalArgs[0])
	}

	newArgs = append(newArgs, originalArgs[1:]...)

	if isCompiling {
		ext := ".so"
		prefix := "lib"
		if runtime.GOOS == "darwin" {
			ext = ".dylib"
		} else if runtime.GOOS == "windows" {
			ext = ".dll"
			prefix = "" 
		}

		injectPlugin := func(pluginName string) {
			fileName := prefix + pluginName + ext
			path := filepath.Join(cfg.Global.PluginDir, fileName)
			
			pluginArg := "-fpass-plugin=" + path
			for _, arg := range newArgs {
				if arg == pluginArg { return }
			}
			newArgs = append(newArgs, pluginArg)
			logger.DebugLogger.Printf("Injected plugin: %s", path)
		}

		if cfg.Passes.SplitBasicBlock.Enabled { injectPlugin("SplitBasicBlockPass") }
		if cfg.Passes.InstructionSubstitution.Enabled { injectPlugin("InstructionSubstitutionPass") }
		if cfg.Passes.MBA.Enabled { injectPlugin("MBAPass") }
		if cfg.Passes.ConstantEncryption.Enabled { injectPlugin("ConstantEncryptionPass") }
		if cfg.Passes.BogusControlFlow.Enabled { injectPlugin("BogusControlFlowPass") }
		if cfg.Passes.Flattening.Enabled { injectPlugin("FlatteningPass") }
		if cfg.Passes.OpaquePredicate.Enabled { injectPlugin("OpaquePredicatePass") }
		if cfg.Passes.StringEncryption.Enabled { injectPlugin("StringEncryptionPass") }
		if cfg.Passes.FunctionOutlining.Enabled { injectPlugin("FunctionOutliningPass") }
		if cfg.Passes.AntiDebugging.Enabled { injectPlugin("AntiDebuggingPass") }
		if cfg.Passes.APIHiding.Enabled { injectPlugin("APIHidingPass") }
		if cfg.Passes.AntiTampering.Enabled { injectPlugin("AntiTamperingPass") }
		if cfg.Passes.Virtualization.Enabled { injectPlugin("VirtualizationPass") }
	}

	// Pass configurable parameters to plugins via environment variables.
	// -mllvm flags are parsed before plugins load, so cl::opt is not viable
	// for pass-plugin options. Environment variables are read at pass runtime.
	if cfg.Passes.SplitBasicBlock.Enabled && cfg.Passes.SplitBasicBlock.Threshold > 0 {
		os.Setenv("HIDEIR_SPLIT_THRESHOLD", fmt.Sprintf("%d", cfg.Passes.SplitBasicBlock.Threshold))
	}
	if cfg.Passes.Flattening.Enabled && cfg.Passes.Flattening.Probability > 0 {
		os.Setenv("HIDEIR_FLATTEN_PROB", fmt.Sprintf("%f", cfg.Passes.Flattening.Probability))
	}
	if cfg.Passes.OpaquePredicate.Enabled && cfg.Passes.OpaquePredicate.Probability > 0 {
		os.Setenv("HIDEIR_OPAQUE_PROB", fmt.Sprintf("%f", cfg.Passes.OpaquePredicate.Probability))
	}
	if cfg.Passes.InstructionSubstitution.Enabled && cfg.Passes.InstructionSubstitution.Probability > 0 {
		os.Setenv("HIDEIR_SUBST_PROB", fmt.Sprintf("%f", cfg.Passes.InstructionSubstitution.Probability))
	}
	if cfg.Passes.BogusControlFlow.Enabled && cfg.Passes.BogusControlFlow.Probability > 0 {
		os.Setenv("HIDEIR_BCF_PROB", fmt.Sprintf("%f", cfg.Passes.BogusControlFlow.Probability))
	}
	if cfg.Passes.MBA.Enabled && cfg.Passes.MBA.Probability > 0 {
		os.Setenv("HIDEIR_MBA_PROB", fmt.Sprintf("%f", cfg.Passes.MBA.Probability))
	}
	if cfg.Passes.AntiDebugging.Enabled && cfg.Passes.AntiDebugging.VMDetection {
		os.Setenv("HIDEIR_VM_DETECT", "1")
	}
	if cfg.Passes.Virtualization.Enabled {
		if cfg.Passes.Virtualization.MinInstructions > 0 {
			os.Setenv("HIDEIR_VM_MIN", fmt.Sprintf("%d", cfg.Passes.Virtualization.MinInstructions))
		}
		if cfg.Passes.Virtualization.MaxInstructions > 0 {
			os.Setenv("HIDEIR_VM_MAX", fmt.Sprintf("%d", cfg.Passes.Virtualization.MaxInstructions))
		}
	}

	if cfg.Global.StripSymbols && isLinking {
		stripArg := "-s"
		alreadyStripped := false
		for _, arg := range newArgs {
			if arg == stripArg {
				alreadyStripped = true
				break
			}
		}
		if !alreadyStripped {
			newArgs = append(newArgs, stripArg)
			logger.DebugLogger.Printf("Injected flag: %s (Strip Symbols)", stripArg)
		}
	}

	// We must pass -ldl to the linker on Unix so dlsym resolves correctly for API Hiding
	if isLinking && runtime.GOOS != "windows" && cfg.Passes.APIHiding.Enabled {
		newArgs = append(newArgs, "-ldl")
	}

	return newArgs
}

// RustDriverName is the sentinel argv[0] emitted by the interceptor for Rust
// builds. compiler_wrapper recognises it and runs the multi-step bitcode
// round-trip pipeline instead of exec'ing a single compiler.
const RustDriverName = "hideir-rust-build"

// buildRustDirective translates the generic driver invocation into the sentinel
// rust build plus the structured env vars consumed by runRustBuild:
//
//	HIDEIR_RUST_PLUGINS  - colon-separated list of pass plugin shared objects
//	HIDEIR_RUST_OPTLEVEL - rustc -C opt-level for the final opt pipeline stage
//	HIDEIR_RUST_STRIP    - "1" to strip symbols from the final binary
//
// Pass parameters (thresholds/probabilities) flow through the shared HIDEIR_*
// environment variables that the plugins read at run time.
func buildRustDirective(cfg Config, originalArgs []string, isLinking bool) []string {
	ext := ".so"
	prefix := "lib"
	if runtime.GOOS == "darwin" {
		ext = ".dylib"
	} else if runtime.GOOS == "windows" {
		ext = ".dll"
		prefix = ""
	}

	pluginFile := func(pluginName string) string {
		return filepath.Join(cfg.Global.PluginDir, prefix+pluginName+ext)
	}
	enabledPlugins := []string{}
	if cfg.Passes.SplitBasicBlock.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("SplitBasicBlockPass"))
	}
	if cfg.Passes.InstructionSubstitution.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("InstructionSubstitutionPass"))
	}
	if cfg.Passes.MBA.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("MBAPass"))
	}
	if cfg.Passes.ConstantEncryption.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("ConstantEncryptionPass"))
	}
	if cfg.Passes.BogusControlFlow.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("BogusControlFlowPass"))
	}
	if cfg.Passes.Flattening.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("FlatteningPass"))
	}
	if cfg.Passes.OpaquePredicate.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("OpaquePredicatePass"))
	}
	if cfg.Passes.StringEncryption.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("StringEncryptionPass"))
	}
	if cfg.Passes.FunctionOutlining.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("FunctionOutliningPass"))
	}
	if cfg.Passes.AntiDebugging.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("AntiDebuggingPass"))
	}
	if cfg.Passes.APIHiding.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("APIHidingPass"))
	}
	if cfg.Passes.AntiTampering.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("AntiTamperingPass"))
	}
	if cfg.Passes.Virtualization.Enabled {
		enabledPlugins = append(enabledPlugins, pluginFile("VirtualizationPass"))
	}

	// ── Translate clang-style driver args ──────────────────────────────
	newArgs := []string{RustDriverName}
	var srcs []string
	optLevel := "1"

	for i := 1; i < len(originalArgs); i++ {
		arg := originalArgs[i]
		switch {
		case arg == "-o" && i+1 < len(originalArgs):
			newArgs = append(newArgs, "-o", originalArgs[i+1])
			i++
		case arg == "-s":
			// strip handled via HIDEIR_RUST_STRIP below
		case strings.HasPrefix(arg, "-O") && len(arg) >= 3 && !strings.HasPrefix(arg, "-ObjC"):
			optLevel = strings.TrimPrefix(arg, "-O")
		case strings.HasSuffix(arg, ".rs"):
			srcs = append(srcs, arg)
		case strings.HasPrefix(arg, "-l") || strings.HasPrefix(arg, "-L"):
			// preserved for the final clang link step
			newArgs = append(newArgs, arg)
		case strings.HasPrefix(arg, "-"):
			logger.DebugLogger.Printf("rust: dropping unsupported driver flag: %s", arg)
		default:
			srcs = append(srcs, arg)
		}
	}

	if len(srcs) == 0 {
		logger.ErrorLogger.Printf("rust: no .rs source files found in args: %v", originalArgs)
	}

	newArgs = append(newArgs, srcs...)

	os.Setenv("HIDEIR_RUST_PLUGINS", strings.Join(enabledPlugins, ":"))
	os.Setenv("HIDEIR_RUST_OPTLEVEL", optLevel)
	if cfg.Global.StripSymbols && isLinking {
		os.Setenv("HIDEIR_RUST_STRIP", "1")
	}

	logger.DebugLogger.Printf("rust: %d plugins, opt-level %s, strip=%v, srcs=%v",
		len(enabledPlugins), optLevel, cfg.Global.StripSymbols && isLinking, srcs)

	return newArgs
}
