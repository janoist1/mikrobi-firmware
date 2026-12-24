mikrobi_component(NAME app_core
    SOURCES eyes_face.cpp line.cpp link.cpp link_actions.cpp link_intents.cpp link_tools.cpp mood.cpp
            remote_voice.cpp voice_path.cpp
    DEPENDS audio_history audio_playout audio_stream contract cues_explicit diagnostics dsp hal opus session_limits
            tools_registry tools_tuning ui_eyes wake wire wss)
