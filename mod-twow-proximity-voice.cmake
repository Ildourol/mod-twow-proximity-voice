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
    foreach(_twv_inc
      "${CMAKE_CURRENT_LIST_DIR}/../shared/include"
      "${CMAKE_CURRENT_LIST_DIR}/../../../modules/shared/include"
      "${CMAKE_CURRENT_LIST_DIR}/../../../Project Twow Integrated Voice System/modules/shared/include"
      "${CMAKE_CURRENT_LIST_DIR}/../../../../Project Twow Integrated Voice System/modules/shared/include"
    )
      if(EXISTS "${_twv_inc}/TwowVoice/VoiceProtocol.hpp")
        set(TWV_SHARED_INCLUDE_DIR "${_twv_inc}")
        break()
      endif()
    endforeach()

    target_include_directories(${TWV_PROX_TARGET} PUBLIC
      "${TWV_SHARED_INCLUDE_DIR}")

    if(WIN32)
      # Winsock for relay control/media TCP+UDP + CNG bcrypt for OS CSPRNG/AES-GCM.
      target_link_libraries(${TWV_PROX_TARGET} PUBLIC ws2_32 bcrypt)
    else()
      # RelayControlClient uses std::thread; EmbeddedRelayServer uses OpenSSL EVP
      # AES-256-GCM on POSIX for Option 2 server-offloaded TTS/STT framing.
      find_package(Threads REQUIRED)
      find_package(OpenSSL REQUIRED)
      target_link_libraries(${TWV_PROX_TARGET} PUBLIC Threads::Threads OpenSSL::Crypto)
    endif()
  endif()

  # Ship SQL migrations and docs alongside the module for operator review.
  install(FILES "${CMAKE_CURRENT_LIST_DIR}/README.md"
    DESTINATION "modules/mod-twow-proximity-voice")
  install(DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/sql/"
    DESTINATION "modules/mod-twow-proximity-voice/sql")
endif()
