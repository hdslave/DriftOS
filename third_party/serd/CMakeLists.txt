add_library(sp16_serd STATIC
    src/base64.c src/byte_source.c src/env.c src/n3.c src/node.c
    src/reader.c src/string.c src/system.c src/uri.c src/writer.c)
target_include_directories(sp16_serd SYSTEM PUBLIC include)
target_compile_definitions(sp16_serd PUBLIC SERD_STATIC PRIVATE SERD_INTERNAL)
