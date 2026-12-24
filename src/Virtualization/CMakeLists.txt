add_library(VirtualizationPass MODULE
    Virtualization.cpp
)
target_link_libraries(VirtualizationPass PRIVATE
    ObfuscatorUtils
)
