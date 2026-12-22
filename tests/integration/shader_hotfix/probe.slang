#include "nrd_arithmetic.slang"
#include "offset.slang"

float applyOffset(float value) {
    return nrd_round_add(value, PROBE_OFFSET);
}
