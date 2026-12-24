add_library(MBAPass MODULE
    MBA.cpp
)
target_link_libraries(MBAPass PRIVATE
    ObfuscatorUtils
)
