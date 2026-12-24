import os
import lit.formats
from lit.llvm import llvm_config

config.name = 'EnterpriseObfuscator'
config.test_format = lit.formats.ShTest(False)
config.suffixes = ['.ll']
config.test_source_root = os.path.dirname(__file__)

# Map the paths from the site config to lit substitutions
# Braced syntax %{name} is required to prevent %s from mangling the paths
config.substitutions.append(('%{split_plugin}', config.split_plugin_path))
config.substitutions.append(('%{opaque_plugin}', config.opaque_plugin_path))
config.substitutions.append(('%{flattening_plugin}', config.flattening_plugin_path))
config.substitutions.append(('%{string_plugin}', config.string_plugin_path))
config.substitutions.append(('%{outlining_plugin}', config.outlining_plugin_path))
config.substitutions.append(('%{anti_debug_plugin}', config.anti_debug_plugin_path))
config.substitutions.append(('%{anti_tamper_plugin}', config.anti_tamper_plugin_path))
config.substitutions.append(('%{api_hiding_plugin}', config.api_hiding_plugin_path))
config.substitutions.append(('%{subst_plugin}', config.subst_plugin_path))
config.substitutions.append(('%{mba_plugin}', config.mba_plugin_path))
config.substitutions.append(('%{constant_encryption_plugin}', config.constant_encryption_plugin_path))
config.substitutions.append(('%{bogus_control_flow_plugin}', config.bogus_control_flow_plugin_path))
config.substitutions.append(('%{virtualization_plugin}', config.virtualization_plugin_path))

# Add LLVM tools (opt, FileCheck) to the PATH for the tests
llvm_config.add_tool_substitutions(['opt', 'FileCheck'], config.llvm_tools_dir)
