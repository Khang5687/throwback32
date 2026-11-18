# Throwback32 file, GPL-3; see COPYING.
#
# Writes a linker response file that gives each exported C name of an ICU
# library, which carries this build's version suffix (ucnv_open_76), the names
# of older ICU versions as well (ucnv_open_70), as aliases of the same symbol.
#
# An app that opens libicuuc.so itself has no header to name the version, so it
# looks the functions up by name and probes the suffixes it knows. MX Player's
# libmxvp.so tries ucnv_open_70 down to _44, then _4_2 and _3_8, and stops its
# native init when none exists. The C API these apps call (converters, case
# mapping, charset detection) is ICU's stable API, unchanged from 70 to 76.
#
# Run with cmake -P:
#   -DNM=<llvm-nm> -DLIBRARY=<library linked without aliases> -DSUFFIX=76
#   -DALIAS_VERSIONS=<versions, comma separated> -DOUT=<response file>

foreach(_required NM LIBRARY SUFFIX ALIAS_VERSIONS OUT)
    if(NOT DEFINED ${_required})
        message(FATAL_ERROR "icu_aliases.cmake needs -D${_required}=")
    endif()
endforeach()

execute_process(COMMAND "${NM}" -D --defined-only -j "${LIBRARY}"
    OUTPUT_VARIABLE _symbols RESULT_VARIABLE _result ERROR_VARIABLE _error)
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "${NM} failed on ${LIBRARY}: ${_error}")
endif()
string(REPLACE "\n" ";" _symbols "${_symbols}")
string(REPLACE "," ";" _versions "${ALIAS_VERSIONS}")

set(_lines "")
set(_count 0)
foreach(_symbol IN LISTS _symbols)
    # C names only. A C++ name holds the suffix inside its mangling
    # (_Z18ulocimp_getName_76PKc...), and no app looks those up by hand.
    if(_symbol MATCHES "^([A-Za-z][A-Za-z0-9_]*)_${SUFFIX}$")
        set(_base "${CMAKE_MATCH_1}")
        foreach(_version IN LISTS _versions)
            string(APPEND _lines "--defsym=${_base}_${_version}=${_symbol}\n")
        endforeach()
        math(EXPR _count "${_count} + 1")
    endif()
endforeach()
if(_count EQUAL 0)
    message(FATAL_ERROR "no exported name of ${LIBRARY} ends in _${SUFFIX}")
endif()
file(WRITE "${OUT}" "${_lines}")
