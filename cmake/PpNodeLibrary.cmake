# A pp-node service library (pp_node_<service>, alias pp::node_<service>).
# Public headers live in include/node/<service>/ and are included as "node/<service>/…"; a service's private headers
# sit beside its sources in src/<service>/, included as "<service>/…" by the service and its tests only.
include_guard(GLOBAL)
include(PpCoreWarnings)

if(NOT DEFINED PP_NODE_ROOT)
  get_filename_component(PP_NODE_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

function(pp_node_add_library target)
  cmake_parse_arguments(ARG "" "" "SOURCES;PUBLIC_LIBS;PRIVATE_LIBS" ${ARGN})
  add_library(${target} STATIC ${ARG_SOURCES})
  if(target MATCHES "^pp_node_")
    string(REGEX REPLACE "^pp_" "pp::" _pp_node_alias "${target}")
    add_library(${_pp_node_alias} ALIAS ${target})
  endif()
  target_include_directories(${target} PUBLIC "${PP_NODE_ROOT}/include")
  target_include_directories(${target} PRIVATE "${PP_NODE_ROOT}/src")
  target_link_libraries(${target} PUBLIC pp_core_base ${ARG_PUBLIC_LIBS})
  if(ARG_PRIVATE_LIBS)
    target_link_libraries(${target} PRIVATE ${ARG_PRIVATE_LIBS})
  endif()
  pp_core_apply_warnings(${target})
endfunction()
