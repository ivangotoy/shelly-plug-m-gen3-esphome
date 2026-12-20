# sntrup761 key exchange of the SSH console. libssh 0.12.2's src/external/sntrup761.c sizes the arrays of its
# recursive Decode and Encode by the constant MAX_LEN (761) at every one of 11 levels: about 54 KB of stack for one
# encapsulation. The build generates a copy with the arrays sized by len (as OpenSSH's sntrup761.c, about 21 KB) and
# compiles it instead of the shipped file; managed_components stays untouched. The functions also run under cmake -P
# (tests/libssh_patch.py); the SSH console component's CMake defers plug_sntrup761_swap to the end of the top-level
# configure, so the libssh target exists whatever the component order. The hashes are literals: a deferred call runs
# in the top-level directory scope, where variables of this file are not set.

# The two replacements and the link guard (ssh_console.cpp uses plug_sntrup761_len_arrays).
function(plug_sntrup761_transform in out)
  file(READ "${in}" content)
  string(REPLACE "(MAX_LEN + 1) / 2]" "(len + 1) / 2]" content "${content}")
  string(REPLACE "[MAX_LEN / 2]" "[len / 2]" content "${content}")
  string(APPEND content "/* plug: Decode and Encode arrays sized by len as in OpenSSH sntrup761.c */\n"
         "const int plug_sntrup761_len_arrays = 1;\n")
  file(WRITE "${out}" "${content}")
endfunction()

# Only from the pinned shipped file, and only to the exact text that was checked against it.
function(plug_sntrup761_generate in out)
  file(SHA256 "${in}" sum)
  if(NOT sum STREQUAL "09afdc0d2c19356a9b1878027d9d9426b1369220eeeea39aee480ad8cab34696")
    message(FATAL_ERROR "ssh_console: the shipped sntrup761.c is not the pinned libssh 0.12.2 file (${sum})")
  endif()
  plug_sntrup761_transform("${in}" "${out}")
  file(SHA256 "${out}" sum)
  if(NOT sum STREQUAL "5ba1a25544baedadb62543dcf3c8e8bbeca50c56cc19bb36f45f260be943920e")
    message(FATAL_ERROR "ssh_console: the generated sntrup761.c is not the checked text (${sum})")
  endif()
endfunction()

# Compile the generated file instead of the shipped one: exactly one source of the libssh target is replaced
# (none when CONFIG_LIBSSH_SNTRUP761 is off, which stops the build too).
function(plug_sntrup761_swap)
  idf_component_get_property(lib david-cermak__libssh COMPONENT_LIB)
  idf_component_get_property(dir david-cermak__libssh COMPONENT_DIR)
  set(generated "${CMAKE_BINARY_DIR}/plug_sntrup761/sntrup761.c")
  plug_sntrup761_generate("${dir}/libssh-mirror/src/external/sntrup761.c" "${generated}")
  get_target_property(all ${lib} SOURCES)
  set(rest ${all})
  list(FILTER rest EXCLUDE REGEX "(^|/)libssh-mirror/src/external/sntrup761\\.c$")
  list(LENGTH all count_all)
  list(LENGTH rest count_rest)
  math(EXPR removed "${count_all} - ${count_rest}")
  if(NOT removed EQUAL 1)
    message(FATAL_ERROR "ssh_console: ${removed} shipped sntrup761.c sources in libssh, expected 1 (CONFIG_LIBSSH_SNTRUP761 off?)")
  endif()
  set_property(TARGET ${lib} PROPERTY SOURCES ${rest} "${generated}")
endfunction()
