add_library(InstructionSubstitutionPass MODULE
    InstructionSubstitution.cpp
)
target_link_libraries(InstructionSubstitutionPass PRIVATE
    ObfuscatorUtils
)
