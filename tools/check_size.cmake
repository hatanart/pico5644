# Fails the build if the firmware binary reaches the teletext index (0x0C0000 = 786432 bytes).
file(SIZE ${BIN} size)
math(EXPR left "${LIMIT} - ${size}")
if(size GREATER LIMIT)
    message(FATAL_ERROR "firmware is ${size} bytes, over the ${LIMIT}-byte limit (teletext index at 0x0C0000)")
endif()
message(STATUS "firmware ${size} bytes, ${left} bytes left below the teletext index")
