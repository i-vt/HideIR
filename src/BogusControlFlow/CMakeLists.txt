add_library(BogusControlFlowPass MODULE
    BogusControlFlow.cpp
)
target_link_libraries(BogusControlFlowPass PRIVATE
    ObfuscatorUtils
)
