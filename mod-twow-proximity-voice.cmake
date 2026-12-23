# mod-twow-proximity-voice CMake integration for Ildourol/core (static-first).
#
# core/modules/CMakeLists.txt discovers this file in DISCOVERY and POST_TARGETS
# phases (TORTOISE_MODULE_CMAKE_PHASE). Source collection is automatic for
# modules/<name>/src; this file only adds the shared TwowVoice include path and
# Windows Winsock link dependency to the target that receives the module archive.
#
# Static linkage is mandatory on Windows in core. Keep this module static.
if(TORTOISE_MODULE_CMAKE_PHASE STREQUAL "POST_TARGETS")
  if(TORTOISE_CURRENT_MODULE_LINKAGE STREQUAL "dynamic")
    GetModuleProjectName("${TORTOISE_CURRENT_MODULE}" TWV_PROX_TARGET)
  else()
    set(TWV_PROX_TARGET modules)
  endif()

  if(TARGET ${TWV_PROX_TARGET})
    set(TWV_SHARED_INCLUDE_DIR "")
    if(DEFINED TWOW_VOICE_SHARED_INC_DIR AND NOT "${TWOW_VOICE_SHARED_INC_DIR}" STREQUAL "")
      if(EXISTS "${TWOW_VOICE_SHARED_INC_DIR}/TwowVoice/VoiceProtocol.hpp")
        set(TWV_SHARED_INCLUDE_DIR "${TWOW_VOICE_SHARED_INC_DIR}")
      else()
        message(FATAL_ERROR
          "mod-twow-proximity-voice: TWOW_VOICE_SHARED_INC_DIR='${TWOW_VOICE_SHARED_INC_DIR}' "
          "does not contain TwowVoice/VoiceProtocol.hpp.")
      endif()
    endif()

    if("${TWV_SHARED_INCLUDE_DIR}" STREQUAL "")
      foreach(_twv_inc
        "${CMAKE_CURRENT_LIST_DIR}/../shared/include"
        "${CMAKE_CURRENT_LIST_DIR}/../../../modules/shared/include"
        "${CMAKE_CURRENT_LIST_DIR}/include"
      )
        if(EXISTS "${_twv_inc}/TwowVoice/VoiceProtocol.hpp")
          set(TWV_SHARED_INCLUDE_DIR "${_twv_inc}")
          break()
        endif()
      endforeach()
    endif()

    if("${TWV_SHARED_INCLUDE_DIR}" STREQUAL "" OR NOT EXISTS "${TWV_SHARED_INCLUDE_DIR}/TwowVoice/VoiceProtocol.hpp")
      message(FATAL_ERROR
        "mod-twow-proximity-voice: could not locate TwowVoice/VoiceProtocol.hpp. "
        "Set -DTWOW_VOICE_SHARED_INC_DIR=<path> or keep the vendored include/TwowVoice/ directory.")
    endif()

    target_include_directories(${TWV_PROX_TARGET} PUBLIC
      "${TWV_SHARED_INCLUDE_DIR}")

    if(WIN32)
      # Winsock for relay control/media TCP+UDP + CNG bcrypt for OS CSPRNG/AES-GCM.
      target_link_libraries(${TWV_PROX_TARGET} PUBLIC ws2_32 bcrypt)
    else()
      # RelayControlClient uses std::thread; EmbeddedRelayServer uses OpenSSL EVP
      # AES-256-GCM on POSIX for Option 2 server-offloaded TTS/STT framing.
      find_package(Threads REQUIRED)
      target_link_libraries(${TWV_PROX_TARGET} PUBLIC Threads::Threads)
      find_package(OpenSSL REQUIRED)
      if(TARGET OpenSSL::Crypto)
        target_link_libraries(${TWV_PROX_TARGET} PUBLIC OpenSSL::Crypto)
      else()
        # Ildourol/core cmake/find/FindOpenSSL.cmake does not define imported targets.
        target_include_directories(${TWV_PROX_TARGET} PRIVATE ${OPENSSL_INCLUDE_DIR})
        target_link_libraries(${TWV_PROX_TARGET} PUBLIC ${OPENSSL_LIBRARIES} ${OPENSSL_EXTRA_LIBRARIES})
      endif()
    endif()
  endif()

  # Ship SQL migrations and docs alongside the module for operator review.
  install(FILES "${CMAKE_CURRENT_LIST_DIR}/README.md"
    DESTINATION "modules/mod-twow-proximity-voice")
  install(DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/sql/"
    DESTINATION "modules/mod-twow-proximity-voice/sql")
  if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/docs")
    install(DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/docs/"
      DESTINATION "modules/mod-twow-proximity-voice/docs")
  endif()
endif()
