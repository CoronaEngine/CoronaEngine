# ==============================================================================
# Acoustics System
# ==============================================================================

corona_add_system(acoustics
    SOURCES acoustics_system.cpp
    DEPENDENCIES miniaudio_headers corona-gpu-runtime corona::resource::manager
)
