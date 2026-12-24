# Guard headless-safe targets (pp-node) against UI / SDL / RmlUi link edges.
#
# Walks LINK_LIBRARIES + INTERFACE_LINK_LIBRARIES at configure time so a bad
# PUBLIC_LIBS edge fails the generate step instead of silently bloating the
# binary. Pair with pp_node_add_no_ui_link_check for a post-link nm scan.

# The symbol check scripts beside this file, wherever it was found (this repo, or an app that pins it).
get_filename_component(PP_NODE_CMAKE_DIR "${CMAKE_CURRENT_LIST_DIR}" ABSOLUTE)

function(_pp_node_normalize_link_item item out_var)
  set(_item "${item}")
  # Drop common generator-expression wrappers we can evaluate statically.
  string(REGEX REPLACE "^\\$<LINK_ONLY:(.+)>$" "\\1" _item "${_item}")
  string(REGEX REPLACE "^\\$<BUILD_INTERFACE:(.+)>$" "\\1" _item "${_item}")
  string(REGEX REPLACE "^\\$<INSTALL_INTERFACE:.*>$" "" _item "${_item}")
  # Skip remaining unevaluated genex / flags / bare system libs.
  if(_item MATCHES "^\\$<" OR _item MATCHES "^-" OR _item STREQUAL "")
    set(${out_var} "" PARENT_SCOPE)
    return()
  endif()
  set(${out_var} "${_item}" PARENT_SCOPE)
endfunction()

function(_pp_node_is_forbidden_ui_dep dep out_var)
  set(_forbidden_targets
    pp_foundation_platform
    pp_core_runtime_app
    pp_gui
    pp_lib_ui
    pp_lib_media
    pp_ui
    pp_ui_core
    pp_ui_backend
    ui
    ui_debugger
    rmlui
    rmlui_debugger
    SDL3
    SDL3-static
    SDL3-shared
    SDL3_image
    SDL3_image-static
    SDL3_image-shared
    SDL_uclibc
  )
  set(_forbidden_aliases
    ui::core
    ui::debugger
    SDL3::SDL3
    SDL3::SDL3-static
    SDL3::SDL3-shared
    SDL3_image::SDL3_image
    SDL::SDL
    SDL_image::SDL_image
  )
  if(dep IN_LIST _forbidden_targets OR dep IN_LIST _forbidden_aliases)
    set(${out_var} TRUE PARENT_SCOPE)
    return()
  endif()
  # Catch FetchContent / alias spellings (e.g. SDL3::SDL3-static).
  if(dep MATCHES "(^|::)(ui|SDL3|SDL3_image|rmlui)(::|$)" OR dep MATCHES "pp_foundation_platform$" OR dep MATCHES "pp_gui$" OR dep MATCHES "pp_lib_ui$" OR dep MATCHES "pp_lib_media$")
    set(${out_var} TRUE PARENT_SCOPE)
    return()
  endif()
  set(${out_var} FALSE PARENT_SCOPE)
endfunction()

# Every link edge reachable from root_target, as "from -> to" (targets walked, genex dropped).
function(_pp_node_collect_link_edges root_target out_var)
  set(_queue "${root_target}")
  set(_seen "")
  set(_edges "")

  while(_queue)
    list(POP_FRONT _queue _current)
    if(_current IN_LIST _seen)
      continue()
    endif()
    list(APPEND _seen "${_current}")

    if(NOT TARGET "${_current}")
      continue()
    endif()

    set(_props LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
    get_target_property(_type "${_current}" TYPE)
    if(_type STREQUAL "INTERFACE_LIBRARY")
      set(_props INTERFACE_LINK_LIBRARIES)
    endif()

    foreach(_prop IN LISTS _props)
      get_target_property(_libs "${_current}" ${_prop})
      if(NOT _libs OR _libs STREQUAL "NOTFOUND")
        continue()
      endif()
      foreach(_raw IN LISTS _libs)
        _pp_node_normalize_link_item("${_raw}" _dep)
        if(_dep STREQUAL "")
          continue()
        endif()
        list(APPEND _edges "${_current} -> ${_dep}")
        if(TARGET "${_dep}" AND NOT _dep IN_LIST _seen)
          list(APPEND _queue "${_dep}")
        endif()
      endforeach()
    endforeach()
  endwhile()
  list(REMOVE_DUPLICATES _edges)
  set(${out_var} "${_edges}" PARENT_SCOPE)
endfunction()

function(pp_node_assert_no_ui_dependencies root_target)
  if(NOT TARGET ${root_target})
    message(FATAL_ERROR "pp_node_assert_no_ui_dependencies: not a target: ${root_target}")
  endif()

  _pp_node_collect_link_edges(${root_target} _edges)
  set(_hits "")
  foreach(_edge IN LISTS _edges)
    string(REGEX REPLACE "^.* -> " "" _dep "${_edge}")
    _pp_node_is_forbidden_ui_dep("${_dep}" _bad)
    if(_bad)
      list(APPEND _hits "${_edge}")
    endif()
  endforeach()

  if(_hits)
    string(JOIN "\n  " _hit_text ${_hits})
    message(FATAL_ERROR
      "${root_target} must stay UI-free (no SDL / RmlUi / pp_gui / pp_foundation_platform).\n"
      "Forbidden link edges:\n  ${_hit_text}\n"
      "Use pp_foundation_platform_core (and other *_core targets) instead. "
      "See pp-node's docs/BUILD.md.")
  endif()
endfunction()

# pp-node's first-party closure: foundation (headless *_core), common, the node's lib peers
# (people / payment codec / net; identity and the people directory's contract, which people links since pp-cpp-core
# v7.25.0, pp-specs DG008), pp-cpp-mesh (not its test harness), headless domain modules, the node app's own
# sources and what a node hosts (pp_node_hosting), the Amp / common / crypto siblings and pp-ledger (the ledger
# role), and core's status server (pp_core_product_status; pp-specs BA014). Any other pp_* target
# reachable from root_target fails configure — widening the node is a deliberate edit here.
# Each node binary passes its services' libraries as EXTRA (cmake/PpNodeServices.cmake): a binary cannot link a
# service outside its set.
set(PP_NODE_LINK_ALLOWLIST
  "^pp_app_node$"
  "^pp_node_hosting$"
  "^pp_core_(types|base|error|error_curl|runtime|diagnostics|sockets|tls|crypto|product|product_status|platform|product_data|people|people_types|people_card|identity|directory|net|net_cert|net_registration|http|payment_codec|blob_id)$"
  "^pp_mesh(_(types|shared|reachability|dht|discovery|circuit|media_relay|host|reach|connectivity))?$"
  "^pp_(common|crypto)$"
  "^pp_amp_"
  # pp-ledger, behind pp_node_ledger (capabilities/ledger, PP_WITH_LEDGER)
  "^pp_(server|client|network|ledger|ledger_common|ledger_amp|ledger_build_info|consensus|chain|chain_types|operation|program|program_formats)$")

# pp_node_assert_link_allowlist(<target> [EXTRA <regex>...]): EXTRA widens the allowlist for this target only.
function(pp_node_assert_link_allowlist root_target)
  if(NOT TARGET ${root_target})
    message(FATAL_ERROR "pp_node_assert_link_allowlist: not a target: ${root_target}")
  endif()
  cmake_parse_arguments(ARG "" "" "EXTRA" ${ARGN})
  set(_allow ${PP_NODE_LINK_ALLOWLIST} ${ARG_EXTRA})

  _pp_node_collect_link_edges(${root_target} _edges)
  set(_hits "")
  foreach(_edge IN LISTS _edges)
    string(REGEX REPLACE "^.* -> " "" _dep "${_edge}")
    string(REGEX REPLACE "^.*::" "" _name "${_dep}")
    if(NOT _name MATCHES "^pp_")
      continue()
    endif()
    set(_ok FALSE)
    foreach(_re IN LISTS _allow)
      if(_name MATCHES "${_re}")
        set(_ok TRUE)
        break()
      endif()
    endforeach()
    if(NOT _ok)
      list(APPEND _hits "${_edge}")
    endif()
  endforeach()

  if(_hits)
    string(JOIN "\n  " _hit_text ${_hits})
    message(FATAL_ERROR
      "${root_target} links first-party targets outside the node allowlist.\n"
      "Link edges:\n  ${_hit_text}\n"
      "The node may link foundation *_core, common, pp_lib_{people,net}, "
      "pp_domain_{registration,node}, Amp, pp-cpp-mesh and pp-ledger, and its services' libraries "
      "(PP_NODE_SERVICES). See PP_NODE_LINK_ALLOWLIST in "
      "cmake/PpNodeNoUiDeps.cmake and pp-node's docs/BUILD.md.")
  endif()
endfunction()

# Post-link scan for an edition's code (projects/node-relay NR001): FORBID fails the build when any pattern is in the
# binary's symbols, REQUIRE when one is missing — so pp-node-plus's own REQUIRE proves the scan sees what pp-node's
# FORBID looks for. Runs before the package script strips the binary. nm only: an MSVC binary keeps its symbols in
# the PDB, so dumpbin would see none and every REQUIRE would fail (the link allowlist still holds there).
#   pp_node_add_symbol_check(<target> [FORBID <pattern>...] [REQUIRE <pattern>...] [WHY <text>])
function(pp_node_add_symbol_check target)
  cmake_parse_arguments(ARG "" "WHY" "FORBID;REQUIRE" ${ARGN})
  if(NOT TARGET ${target})
    message(FATAL_ERROR "pp_node_add_symbol_check: not a target: ${target}")
  endif()
  if(CMAKE_CROSSCOMPILING)
    return()
  endif()
  if(MSVC)
    return()
  endif()
  find_program(_pp_nm NAMES llvm-nm nm)
  if(NOT _pp_nm)
    message(STATUS "pp-node: nm not found; skipping the post-link symbol check for ${target}")
    return()
  endif()
  string(JOIN "," _forbid ${ARG_FORBID})
  string(JOIN "," _require ${ARG_REQUIRE})
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND}
      -DPP_SYMBOLS_BINARY=$<TARGET_FILE:${target}>
      -DPP_SYMBOLS_NM=${_pp_nm}
      -DPP_SYMBOLS_LABEL=${target}
      "-DPP_SYMBOLS_FORBID=${_forbid}"
      "-DPP_SYMBOLS_REQUIRE=${_require}"
      "-DPP_SYMBOLS_WHY=${ARG_WHY}"
      -P ${PP_NODE_CMAKE_DIR}/CheckSymbols.cmake
    COMMENT "Checking ${target}'s symbols"
    VERBATIM)
endfunction()

# Post-link scan: fails if UI entrypoints landed in the binary despite CMake edges.
# Windows/MSVC: prefer dumpbin — Strawberry/MinGW nm often cannot read ARM64 PE
# ("file format not recognized") and would false-fail the build after a good link.
function(pp_node_add_no_ui_link_check target)
  if(NOT TARGET ${target})
    message(FATAL_ERROR "pp_node_add_no_ui_link_check: not a target: ${target}")
  endif()
  if(CMAKE_CROSSCOMPILING)
    return()
  endif()

  set(_pp_symtool "")
  set(_pp_symtool_kind "")
  if(WIN32)
    find_program(_pp_dumpbin NAMES dumpbin)
    if(_pp_dumpbin)
      set(_pp_symtool "${_pp_dumpbin}")
      set(_pp_symtool_kind "dumpbin")
    else()
      message(STATUS
        "pp-node: dumpbin not found; skipping post-link UI symbol check for ${target} "
        "(do not use Strawberry/MinGW nm on Windows PE)")
      return()
    endif()
  else()
    find_program(_pp_nm NAMES llvm-nm nm)
    if(NOT _pp_nm)
      message(STATUS "pp-node: nm not found; skipping post-link UI symbol check for ${target}")
      return()
    endif()
    set(_pp_symtool "${_pp_nm}")
    set(_pp_symtool_kind "nm")
  endif()

  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND}
      -DPP_NO_UI_BINARY=$<TARGET_FILE:${target}>
      -DPP_NO_UI_SYMTOOL=${_pp_symtool}
      -DPP_NO_UI_SYMTOOL_KIND=${_pp_symtool_kind}
      -DPP_NO_UI_LABEL=${target}
      -P ${PP_NODE_CMAKE_DIR}/CheckNoUiSymbols.cmake
    COMMENT "Checking ${target} for UI/SDL symbols"
    VERBATIM)
endfunction()
