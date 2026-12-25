"""Platform adoption must let the UI thread return before Display consumes its queue."""
from pathlib import Path
import shutil
import subprocess

import pytest


ROOT = Path(__file__).resolve().parents[3]


def test_platform_adoption_does_not_wait_for_display(tmp_path):
    compiler = shutil.which('g++') or shutil.which('clang++') or shutil.which('cl')
    if not compiler:
        pytest.skip('Standalone window registration regression requires a C++ compiler')
    source = (ROOT / 'src/host/ui/sdl/sdl_window_manager.cpp').read_text(encoding='utf-8')
    start = source.index('bool SdlWindowManager::adopt_platform_window(')
    end = source.index('\nSdlWindowGeometry SdlWindowManager::refresh_main_geometry', start)
    sdl = tmp_path / 'SDL3'
    sdl.mkdir()
    (sdl / 'SDL.h').write_text('''#pragma once
#include <cstdint>
using SDL_WindowID = std::uint32_t;
using SDL_MouseButtonFlags = std::uint32_t;
using SDL_Keymod = std::uint16_t;
struct SDL_Point { int x, y; };
struct SDL_FPoint { float x, y; };
struct SDL_FRect { float x, y, w, h; };
union SDL_Event;
struct SDL_Window { SDL_WindowID id; void* surface; };
inline SDL_WindowID SDL_GetWindowID(SDL_Window* window) { return window->id; }
''', encoding='utf-8')
    harness = tmp_path / 'registration.cpp'
    harness.write_text('''
#include <host/ui/sdl/sdl_window_manager.h>
#include <systems/common/image/presentation_events.h>
#include <iostream>
#define CFW_LOG_ERROR(...) ((void)0)
namespace Corona {
void set_default_surface(void*) {}
}
namespace Corona::Systems::UI {
SdlWindowGeometry SdlWindowManager::refresh_main_geometry() { return {}; }
void* native_surface_from_sdl_window(SDL_Window* window) {
    return window ? window->surface : nullptr;
}
''' + source[start:end] + '''
}
int main() {
    using namespace Corona;
    Systems::UI::SdlWindowManager manager;
    auto& commands = PresentationEvents::instance();
    commands.open();
    SDL_Window missing{1, nullptr};
    if (manager.adopt_platform_window(nullptr) || manager.adopt_platform_window(&missing)) return 1;
    if (!commands.drain().empty()) return 2;
    SDL_Window window{2, reinterpret_cast<void*>(42)};
    // No Display consumer is running: native surface creation can itself need
    // the UI thread to process messages. Adoption must only enqueue and return.
    if (!manager.adopt_platform_window(&window)) {
        std::cerr << "platform adoption rejected a pending Display registration";
        return 3;
    }
    auto pending = commands.drain();
    if (pending.size() != 1 || !std::holds_alternative<PresentationOpened>(pending[0]) ||
        std::get<PresentationOpened>(pending[0]).surface != window.surface) return 4;
    const auto* managed = manager.find_by_surface(window.surface);
    if (!managed || !managed->generation || managed->key() != std::get<PresentationOpened>(pending[0]).window ||
        managed->is_main || managed->removal) return 5;
    if (!manager.adopt_platform_window(&window) || !commands.drain().empty()) return 6;
    commands.close();
    SDL_Window late{3, reinterpret_cast<void*>(43)};
    if (manager.adopt_platform_window(&late) || manager.find_by_surface(late.surface)) return 7;
}
''', encoding='utf-8')
    # Link the real lookup and completion tickets too; only OS access is stubbed.
    lookup_start = source.index('const ManagedWindow* SdlWindowManager::find_by_surface(')
    lookup_end = source.index('\n}', lookup_start) + 2
    with harness.open('a', encoding='utf-8') as output:
        output.write('\nnamespace Corona::Systems::UI {\n' + source[lookup_start:lookup_end] + '\n}\n')
    executable = tmp_path / 'registration.exe'
    include_dirs = [tmp_path, ROOT / 'include', ROOT / 'src']
    sources = [str(harness), str(ROOT / 'src/systems/common/display_surface_lifecycle.cpp')]
    if Path(compiler).stem.lower() == 'cl':
        args = ['/nologo', '/std:c++20', '/utf-8', '/EHsc', *('/I' + str(p) for p in include_dirs),
                *sources, '/Fe:' + str(executable)]
    else:
        args = ['-std=c++20', *('-I' + str(p) for p in include_dirs), *sources, '-o', str(executable)]
    built = subprocess.run([compiler, *args], cwd=tmp_path, capture_output=True, text=True, errors='replace')
    assert built.returncode == 0, built.stdout + built.stderr
    result = subprocess.run([str(executable)], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stdout + result.stderr
