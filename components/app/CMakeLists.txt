mikrobi_component(NAME app
    SOURCES eyes_face.cpp face.cpp line.cpp link.cpp link_actions.cpp mood.cpp remote_voice.cpp
            voice_path.cpp
    DEPENDS audio_history audio_playout audio_stream contract diagnostics dsp hal opus session_limits
            ui_eyes wire wss)

if(MIKROBI_SANITIZER)
    # UBSan checks the dynamic type of Link and VoicePath in host code, which has RTTI.
    target_compile_options(app PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)
endif()
