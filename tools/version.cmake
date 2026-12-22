# Writes version.h (PICO5644_BUILD: git version and build date) on every build; the file is only
# replaced when its text changes, so drive.c recompiles only then. Run by CMakeLists.txt as
#   cmake -DSRC=<source dir> -DOUT=<build dir>/version.h -P version.cmake
#
# In a git checkout (a clone of the repository): git describe, e.g. "v0.99", "v0.99-3-g1a2b3c4" or
# "1a2b3c4", plus "-dirty" for uncommitted changes.
# In the working folder that make_dist.sh copies into dist/ (no git of its own): dist's version,
# plus "-local" when the firmware sources here differ from dist's.
set(git_dir "")
execute_process(COMMAND git -C ${SRC} rev-parse --show-toplevel
                OUTPUT_VARIABLE top RESULT_VARIABLE r OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(r EQUAL 0)
    set(git_dir ${SRC})
    set(local FALSE)
elseif(EXISTS ${SRC}/dist/.git)
    set(git_dir ${SRC}/dist)
    set(local TRUE)
endif()

set(ver "nogit")
if(git_dir)
    execute_process(COMMAND git -C ${git_dir} describe --tags --always --dirty --abbrev=7
                    OUTPUT_VARIABLE ver RESULT_VARIABLE r OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(NOT r EQUAL 0)
        set(ver "nogit")
    elseif(local)
        # The files that make up the firmware: differ from dist's copy (or are missing there) = local.
        file(GLOB_RECURSE here RELATIVE ${SRC} ${SRC}/src/*)
        file(GLOB_RECURSE there RELATIVE ${git_dir} ${git_dir}/src/*)
        list(APPEND here CMakeLists.txt tools/check_size.cmake tools/version.cmake)
        list(APPEND there CMakeLists.txt tools/check_size.cmake tools/version.cmake)
        list(SORT here)
        list(SORT there)
        set(same TRUE)
        if(NOT here STREQUAL there)
            set(same FALSE)
        else()
            foreach(f IN LISTS here)
                if(NOT EXISTS ${git_dir}/${f})
                    set(same FALSE)
                    break()
                endif()
                file(SHA256 ${SRC}/${f} a)
                file(SHA256 ${git_dir}/${f} b)
                if(NOT a STREQUAL b)
                    set(same FALSE)
                    break()
                endif()
            endforeach()
        endif()
        if(NOT same)
            set(ver "${ver}-local")
        endif()
    endif()
endif()

string(TIMESTAMP date "%Y-%m-%d" UTC)
file(WRITE ${OUT}.tmp "#define PICO5644_BUILD \"${ver}\"\n#define PICO5644_DATE \"${date}\"\n")
file(COPY_FILE ${OUT}.tmp ${OUT} ONLY_IF_DIFFERENT)
file(REMOVE ${OUT}.tmp)
