// Parked until a GPU-capable runner exists: EngineRuntime::initialize() never returns here.
// This file documents the intended coverage so the test is written once, not twice.
//
//   1. Engine::create(Geometry|Mechanics) -> ok, capabilities() non-zero, tick(), flush() == Ok
//   2. Engine::create(default)             -> ok with Optics and Acoustics included
//   3. Engine{}                            -> inert: tick() no-op, flush() == ShuttingDown
//   4. Engine::attach(EngineAttachment)    -> borrows an already initialized runtime
#include <corona/sdk/corona_sdk.h>

int main() {
    return 0;
}
