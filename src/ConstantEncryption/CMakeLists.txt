add_library(ConstantEncryptionPass MODULE
    ConstantEncryption.cpp
)
target_link_libraries(ConstantEncryptionPass PRIVATE
    ObfuscatorUtils
)
