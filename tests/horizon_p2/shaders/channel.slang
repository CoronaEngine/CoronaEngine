#include "limits.slang"

uint quantizeUnorm(float value) {
    return uint(saturate(value) * float(CORONA_CHANNEL_MAX) + 0.5f);
}
