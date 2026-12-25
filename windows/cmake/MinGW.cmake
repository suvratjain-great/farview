# llvm-mingw counterpart of the MSVC settings in ../CMakeLists.txt, which include()s
# this file twice: before the targets (directory-wide flags) and after them
# (tv_mingw_finish: per-target fixups).

set(TAILREMOTE_SETUP_PAYLOAD "" CACHE FILEPATH "TRL2 payload to link into TailRemote.Setup (llvm-mingw only)")

# What the MSVC build gets from the Windows SDK defaults: newest API declarations and
# Microsoft printf semantics (%s is wide in the wide functions).
add_compile_definitions(_WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A00000C __USE_MINGW_ANSI_STDIO=0)
set(_tv_is_setup_target "$<STREQUAL:$<TARGET_PROPERTY:NAME>,TailRemote.Setup>")
add_compile_options(
  # __try/__except (host/media/SehGuard.c) and __declspec(uuid)/__uuidof.
  -fms-extensions
  # /GR- /EHs-c-
  $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
  $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
  # /O1 /Ob0 /Gy /Gw /GL; the hot files get -Os, and /GS is added, in tv_mingw_finish.
  $<$<AND:$<CONFIG:Release>,$<NOT:$<COMPILE_LANGUAGE:RC>>>:-Oz>
  $<$<CONFIG:Release>:-ffunction-sections>
  $<$<CONFIG:Release>:-fdata-sections>
  $<$<AND:$<CONFIG:Release>,$<NOT:${_tv_is_setup_target}>>:-flto=full>
)
add_link_options(
  # Static libc++, libunwind and libssp; the UCRT stays the OS copy, as with MSVC.
  -static
  $<$<CONFIG:Release>:-Wl,--gc-sections>
  $<$<CONFIG:Release>:-Wl,--icf=safe>
  $<$<CONFIG:Release>:-Wl,--strip-all>
  $<$<CONFIG:Release>:-Wl,--no-insert-timestamp>
  $<$<AND:$<CONFIG:Release>,$<NOT:${_tv_is_setup_target}>>:-flto=full>
)

# Rewrite MSVC-style "/..." options that targets set unconditionally.
function(_tv_mingw_options target property)
  get_target_property(_options ${target} ${property})
  if(NOT _options)
    return()
  endif()
  set(_result "")
  foreach(_o IN LISTS _options)
    if(_o STREQUAL "/utf-8" OR _o MATCHES "^/(OPT|INCREMENTAL):")
      continue() # UTF-8 is clang's default; OPT is covered above
    elseif(_o STREQUAL "/O1")
      list(APPEND _result -Os)
    elseif(_o STREQUAL "/W4")
      list(APPEND _result -Wall -Wextra)
    elseif(_o STREQUAL "/WX")
      list(APPEND _result -Werror)
    elseif(_o STREQUAL "/GS-")
      list(APPEND _result -fno-stack-protector -fno-builtin)
    elseif(_o STREQUAL "/NODEFAULTLIB")
      list(APPEND _result -nostdlib)
    elseif(_o MATCHES "^/ENTRY:(.+)$")
      list(APPEND _result "-Wl,--entry,${CMAKE_MATCH_1}")
    elseif(_o MATCHES "^/SUBSYSTEM:(.+)$")
      string(TOLOWER "${CMAKE_MATCH_1}" _subsystem)
      list(APPEND _result "-Wl,--subsystem,${_subsystem}")
    elseif(_o MATCHES "^/")
      message(FATAL_ERROR "${target}: no llvm-mingw translation for ${_o} (windows/cmake/MinGW.cmake)")
    else()
      list(APPEND _result "${_o}")
    endif()
  endforeach()
  set_property(TARGET ${target} PROPERTY ${property} "${_result}")
endfunction()

# link.exe embeds the .manifest source plus an asInvoker trustInfo; do the same
# through a resource script.
function(_tv_mingw_manifest target sources)
  set(_xml "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">\n</assembly>\n")
  foreach(_s IN LISTS sources)
    if(_s MATCHES "\\.manifest$")
      file(READ "${CMAKE_CURRENT_SOURCE_DIR}/${_s}" _xml)
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_s}")
    endif()
  endforeach()
  if(NOT _xml MATCHES "requestedExecutionLevel")
    string(REPLACE "</assembly>"
      "  <trustInfo xmlns=\"urn:schemas-microsoft-com:asm.v3\"><security><requestedPrivileges>\n    <requestedExecutionLevel level=\"asInvoker\" uiAccess=\"false\"/>\n  </requestedPrivileges></security></trustInfo>\n</assembly>"
      _xml "${_xml}")
  endif()
  set(_manifest "${CMAKE_CURRENT_BINARY_DIR}/${target}.embed.manifest")
  set(_rc "${CMAKE_CURRENT_BINARY_DIR}/${target}_manifest.rc")
  file(CONFIGURE OUTPUT "${_manifest}" CONTENT "${_xml}" @ONLY)
  file(CONFIGURE OUTPUT "${_rc}" CONTENT "1 24 \"${_manifest}\"\n" @ONLY)
  set_source_files_properties("${_rc}" PROPERTIES OBJECT_DEPENDS "${_manifest}")
  target_sources(${target} PRIVATE "${_rc}")
endfunction()

function(tv_mingw_finish)
  # Faults are only guaranteed to be caught across an opaque call, so LTO must not
  # inline the guarded callback into the __try block.
  set_property(SOURCE host/media/SehGuard.c APPEND PROPERTY COMPILE_OPTIONS -fno-lto)

  # The MSVC /Ob1 files.
  foreach(_tgt media rtc tailrtc)
    get_target_property(_dir ${_tgt} SOURCE_DIR)
    get_target_property(_sources ${_tgt} SOURCES)
    foreach(_s IN LISTS _sources)
      get_filename_component(_name "${_s}" NAME)
      if(_name IN_LIST _tv_hot_tus)
        get_filename_component(_path "${_s}" ABSOLUTE BASE_DIR "${_dir}")
        set_property(SOURCE "${_path}" TARGET_DIRECTORY ${_tgt} APPEND PROPERTY
          COMPILE_OPTIONS "$<$<CONFIG:Release>:-Os>")
      endif()
    endforeach()
  endforeach()

  get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(_t IN LISTS _targets)
    get_target_property(_type ${_t} TYPE)
    if(_type STREQUAL "UTILITY")
      continue()
    endif()
    # The default CRT already is the UCRT. mingw's windowsapp umbrella would bind most of
    # kernel32/advapi32 to individual API sets, so take only its WinRT part.
    foreach(_p LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
      get_target_property(_libs ${_t} ${_p})
      if(_libs)
        list(FILTER _libs EXCLUDE REGEX "ucrt\\.lib")
        list(TRANSFORM _libs REPLACE "^windowsapp$" runtimeobject)
        set_property(TARGET ${_t} PROPERTY ${_p} "${_libs}")
      endif()
    endforeach()
    get_target_property(_compile ${_t} COMPILE_OPTIONS)
    if(NOT "/GS-" IN_LIST _compile)
      target_compile_options(${_t} PRIVATE -fstack-protector-strong)
      if(_type STREQUAL "EXECUTABLE")
        target_link_options(${_t} PRIVATE -fstack-protector-strong)
      endif()
    endif()
    foreach(_p COMPILE_OPTIONS INTERFACE_COMPILE_OPTIONS LINK_OPTIONS INTERFACE_LINK_OPTIONS)
      _tv_mingw_options(${_t} ${_p})
    endforeach()
    if(NOT _type STREQUAL "EXECUTABLE")
      continue()
    endif()
    get_target_property(_sources ${_t} SOURCES)
    get_target_property(_link ${_t} LINK_OPTIONS)
    if(NOT "-nostdlib" IN_LIST _link)
      # wmain/wWinMain need the Unicode startup object.
      foreach(_s IN LISTS _sources)
        if(_s MATCHES "\\.(c|cpp)$")
          file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/${_s}" _wide REGEX "(wmain|wWinMain) *\\(")
          if(_wide)
            target_link_options(${_t} PRIVATE -municode)
            break()
          endif()
        endif()
      endforeach()
    endif()
    _tv_mingw_manifest(${_t} "${_sources}")
  endforeach()

  if(TAILREMOTE_SETUP_PAYLOAD)
    # release.ps1 adds this with UpdateResourceW: RT_RCDATA 201, neutral language.
    set(_rc "${CMAKE_CURRENT_BINARY_DIR}/setup_payload.rc")
    file(TO_CMAKE_PATH "${TAILREMOTE_SETUP_PAYLOAD}" _payload)
    file(CONFIGURE OUTPUT "${_rc}" CONTENT "LANGUAGE 0, 0\n201 RCDATA \"${_payload}\"\n" @ONLY)
    set_source_files_properties("${_rc}" PROPERTIES OBJECT_DEPENDS "${_payload}")
    target_sources(TailRemote.Setup PRIVATE "${_rc}")
  endif()
endfunction()
