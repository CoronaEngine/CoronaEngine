#include <SDL3/SDL.h>
#include <imgui.h>
#include <kernel/core/kernel_context.h>
#include <shared_data_hub.h>
#include <systems/display/display_frame_commands.h>
#include <systems/ui/vulk/vulkan_backend.h>
#include <systems/ui/cef/browser_manager.h>
#include <systems/ui/cef/cef_client.h>
#include <systems/ui/cef/cef_runtime.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

#include "../horizon_baseline/timing/flush.h"

namespace {
namespace UI = Corona::Systems::UI;
namespace fs = std::filesystem;
using Backend = Corona::Systems::VulkanBackend;
using Window = std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)>;
using Pixel = std::array<uint16_t, 4>;
using Json = nlohmann::json;

void check(bool value, const char* reason) {
    if (!value) throw std::runtime_error(reason);
}

Window make_window(const char* title) {
    Window w(SDL_CreateWindow(title, 223, 103, SDL_WINDOW_VULKAN | SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE),
             SDL_DestroyWindow);
    check(bool(w), SDL_GetError());
    return w;
}

struct Panel {
    SDL_Window* window;
    void* surface;
    int tab;
    std::string name;
    int marker; // red or blue channel in the original CEF BGRA bytes
};

Panel create_panel(SDL_Window* window, bool blue) {
    auto* handle = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    check(handle, "No native SDL surface");
    auto& manager = UI::BrowserManager::instance();
    manager.set_main_window(window);
    const std::string page = std::string("data:text/html,<style>body{margin:0;background:transparent}"
        "div{position:absolute;top:4px;left:4px;width:32px;height:32px;background:")
        + (blue ? "blue" : "red") + "}b{position:absolute;left:46px;top:6px;"
        "font:bold 24px Arial;color:rgba(255,255,255,0.5)}</style><div></div><b>CEF OSR</b>";
    // Camera overlays preserve PET_VIEW alpha independently of the editor URL.
    const int id = manager.create_tab(page, "", UI::TabKind::CameraView, 223, 103);
    return {window, handle, id, blue ? "blue" : "red", blue ? 0 : 2};
}

std::vector<uint8_t> await_paint(const Panel& panel, int w, int h) {
    auto& manager = UI::BrowserManager::instance();
    auto* tab = manager.get_tab(panel.tab);
    check(tab && !tab->cef_creation_failed, "CEF tab creation failed");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        SDL_PumpEvents();
        UI::do_cef_message_loop_work();
        manager.update();
        {
            std::lock_guard lock(tab->mutex);
            const auto& pixels = tab->pixel_buffer;
            if (tab->buffer_dirty && tab->paint_width == w && tab->paint_height == h &&
                pixels.size() == size_t(w) * h * 4 && pixels[(8 * w + 8) * 4 + panel.marker] == 255)
                return pixels;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    throw std::runtime_error("Timed out waiting for a matching CEF paint for " + panel.name);
}

void draw_texture(Backend& backend, const Panel& panel, UI::UiTextureId texture,
                  int w, int h, int scale, bool label) {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(w), float(h));
    io.DisplayFramebufferScale = ImVec2(float(scale), float(scale));
    io.DeltaTime = 1.f / 60.f;
    ImGui::NewFrame();
    auto* list = ImGui::GetBackgroundDrawList();
    list->AddImage(ImTextureRef(texture), ImVec2(0, 0), io.DisplaySize);
    if (label) list->AddText(ImVec2(6, float(h - 22)), IM_COL32(255, 255, 255, 128), "ImGui 50%");
    ImGui::Render();
    backend.render_imgui(panel.surface, *ImGui::GetDrawData(), w * scale, h * scale);
    backend.present_surface(panel.surface);
}

void render(Backend& backend, const Panel& panel, int w, int h, int scale) {
    auto& manager = UI::BrowserManager::instance();
    manager.update_texture(panel.tab);
    const auto texture = manager.get_tab(panel.tab)->texture_id;
    const auto* image = manager.get_texture_image(texture);
    check(image && image->viewInfo().width == w && image->viewInfo().height == h &&
          manager.get_texture_upload_receipt(texture).serial, "Missing or stale CEF texture");
    draw_texture(backend, panel, texture, w, h, scale, true);
}

std::vector<Pixel> readback(const Corona::UIFrameCommand& frame, int w, int h) {
    check(frame.width == w && frame.height == h, "Unexpected UI output dimensions");
    auto publication = frame.published_image.acquire_write(Corona::SharedDataHub::instance());
    check(publication.has_value(), "UI publication expired");
    auto& image = *publication->images();
    check(image.image && image.submit_receipt.serial, "Missing UI image or producer receipt");
    auto staging = HardwareBuffer::readback(w * h * sizeof(Pixel));
    Corona::Gpu::Queue consumer;
    consumer.wait(image.submit_receipt);
    image.consumed_receipt = consumer.stream() << image.image.copyTo(staging) << Corona::Gpu::commit();
    Corona::Gpu::Queue::wait_completed(image.consumed_receipt);
    std::vector<Pixel> result(w * h);
    check(staging.copyToData(result), "UI readback failed");
    return result;
}

double unit_half(uint16_t bits) {
    check(bits <= 0x3c00, "Invalid RGBA16F channel");
    const int exp = bits >> 10;
    return std::ldexp(double((bits & 1023) + (exp ? 1024 : 0)), (exp ? exp : 1) - 25);
}

double decode(uint8_t encoded) {
    const double x = encoded / 255.;
    return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
}

void save(const fs::path& path, const auto& data) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(data.data()), data.size() * sizeof(data.front()));
    check(file.good(), "Could not save raw frame");
}

Json inspect(const fs::path& out, const Panel& panel, int w, int h, int scale,
             const std::vector<uint8_t>& bgra, const std::vector<Pixel>& gpu) {
    const auto name = panel.name + "-" + std::to_string(scale) + "x";
    save(out / (name + ".bgra8"), bgra);
    save(out / (name + ".rgba16f"), gpu);
    int cef_text = 0, imgui_text = 0;
    double error = 0;
    for (int y = 0; y < h * scale; ++y) {
        for (int x = 0; x < w * scale; ++x) {
            const auto& pixel = gpu[y * w * scale + x];
            const auto* source = &bgra[((y / scale) * w + (x / scale)) * 4];
            if (y / scale >= h - 26) {
                const double a = unit_half(pixel[3]);
                if (a > 0.05 && a < 0.52) ++imgui_text;
                continue;
            }
            if (x / scale >= 46 && source[3] > 20 && source[3] <= 132) ++cef_text;
            // Preserve the legacy BGRA8_SRGB sampling and source-alpha blend exactly.
            const double alpha = source[3] / 255.;
            for (int c = 0; c < 4; ++c) {
                const double expected = c == 3 ? alpha : decode(source[2 - c]) * alpha;
                error = std::max(error, std::abs(unit_half(pixel[c]) - expected));
            }
        }
    }
    const bool pass = error < 0.004 && cef_text > 100 && imgui_text > 20 &&
                      bgra[(56 * w + 2) * 4 + 3] == 0;
    return {{"name", name}, {"width", w}, {"height", h}, {"scale", scale},
            {"cef_text_pixels", cef_text}, {"imgui_text_pixels", imgui_text},
            {"max_abs", error}, {"passed", pass}};
}

bool capture_popup(const fs::path& out, Backend& backend, SDL_Window* window) {
    constexpr int w = 223, h = 103;
    auto& manager = UI::BrowserManager::instance();
    manager.set_main_window(window);
    const int id = manager.create_tab(
        "data:text/html,<style>body{margin:0}div{width:20px;height:20px;background:red}"
        "select{position:absolute;left:42px;top:4px;width:132px;height:24px;font:14px Arial}"
        "</style><div></div><select><option>Red</option><option>Green</option><option>Blue</option></select>",
        "", UI::TabKind::CameraView, w, h);
    Panel panel{window, SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr), id, "popup", 2};
    auto base = await_paint(panel, w, h);
    auto* tab = manager.get_tab(id);
    const auto texture = tab->texture_id;
    const auto browser = tab->client->GetBrowser();
    check(browser && browser->GetHost(), "Missing CEF host for popup");
    const auto host = browser->GetHost();
    auto await_popup = [&](bool visible) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            SDL_PumpEvents();
            UI::do_cef_message_loop_work();
            manager.update();
            {
                std::lock_guard lock(tab->mutex);
                if (tab->buffer_dirty && tab->popup.visible() == visible &&
                    (!visible || !tab->popup.empty())) return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        throw std::runtime_error(visible ? "No CEF PET_POPUP paint after select click"
                                         : "CEF popup did not close on Escape");
    };
    Json cases = Json::array();
    auto serial = manager.get_texture_upload_receipt(texture).serial;
    auto snapshot = [&](const std::string& name, const std::vector<uint8_t>& expected, bool retired = false) {
        if (!retired) {
            manager.update_texture(id);
            const auto next = manager.get_texture_upload_receipt(texture).serial;
            check(manager.get_texture_image(texture) && next > serial, "No new CEF texture upload");
            serial = next;
        }
        draw_texture(backend, panel, texture, w, h, 1, false);
        auto frames = Corona::UIFrameCommandChannel::instance().commands().drain();
        check(frames.size() == 1 && frames.front().surface == panel.surface, "Missing popup publication");
        const auto gpu = readback(frames.front(), w, h);
        save(out / (name + ".bgra8"), expected);
        save(out / (name + ".rgba16f"), gpu);
        double error = 0;
        for (size_t i = 0; i < gpu.size(); ++i) {
            const auto* src = expected.data() + i * 4;
            const double alpha = src[3] / 255.;
            for (int c = 0; c < 4; ++c) {
                const double ref = c == 3 ? alpha : decode(src[2 - c]) * alpha;
                error = std::max(error, std::abs(unit_half(gpu[i][c]) - ref));
            }
        }
        cases.push_back({{"name", name}, {"upload_serial", retired ? 0 : serial}, {"max_abs", error},
                         {"passed", error < 0.004}});
    };
    snapshot("base", base);
    host->SetFocus(true);
    CefMouseEvent mouse{};
    mouse.x = 150;
    mouse.y = 16;
    host->SendMouseMoveEvent(mouse, false);
    mouse.modifiers = EVENTFLAG_LEFT_MOUSE_BUTTON;
    host->SendMouseClickEvent(mouse, MBT_LEFT, false, 1);
    mouse.modifiers = 0;
    host->SendMouseClickEvent(mouse, MBT_LEFT, true, 1);
    await_popup(true);

    // Compute the reference from the actual PET_POPUP bytes independently of
    // BrowserManager's compositor. The control itself can repaint on focus.
    UI::PopupOverlay popup;
    {
        std::lock_guard lock(tab->mutex);
        popup = tab->popup;
        base = tab->pixel_buffer;
    }
    auto shown = base;
    int changed = 0;
    for (int y = 0; y < popup.height(); ++y) {
        for (int x = 0; x < popup.width(); ++x) {
            const int dx = x + popup.x(), dy = y + popup.y();
            if (dx < 0 || dx >= w || dy < 0 || dy >= h) continue;
            const auto* src = popup.pixels().data() + (y * popup.width() + x) * 4;
            auto* dst = shown.data() + (dy * w + dx) * 4;
            if (!std::equal(src, src + 4, dst)) ++changed;
            std::copy_n(src, 4, dst);
        }
    }
    check(changed > 100, "Popup does not visibly cover the view");
    save(out / "popup-source.bgra8", popup.pixels());
    snapshot("shown", shown);
    CefKeyEvent key{};
    key.windows_key_code = 27; // Escape dismisses the list without changing the selection.
    key.type = KEYEVENT_RAWKEYDOWN;
    host->SendKeyEvent(key);
    key.type = KEYEVENT_KEYUP;
    host->SendKeyEvent(key);
    await_popup(false);
    {
        std::lock_guard lock(tab->mutex);
        base = tab->pixel_buffer;
    }
    check(base != shown, "Hidden popup still covers the view");
    snapshot("hidden", base);
    // The popup shares the view texture. Closing the tab retires that ID.
    manager.close_all_tabs();
    check(!manager.get_tab(id) && !manager.get_texture_image(texture) &&
          !manager.get_texture_upload_receipt(texture).serial, "CEF texture ID survived tab close");
    snapshot("retired", std::vector<uint8_t>(w * h * 4), true);
    const bool passed = std::ranges::all_of(cases, [](const Json& item) { return item.at("passed").get<bool>(); });
    const Json metrics{{"mode", "cef-select"}, {"passed", passed}, {"cases", cases}, {"changed_pixels", changed},
                       {"popup_rect", {popup.x(), popup.y(), popup.width(), popup.height()}}};
    std::ofstream report(out / "metrics.json");
    report << metrics.dump(2) << '\n';
    check(report.good(), "Popup metrics write failed");
    std::cout << metrics.dump(2) << std::endl;
    return passed;
}

bool capture(const fs::path& out, bool popup) {
    auto main = make_window("CEF red");
    auto second = make_window("CEF blue");
    Backend backend(main.get());
    check(backend.initialize(), "Vulkan UI initialization failed");
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    auto& manager = UI::BrowserManager::instance();
    auto cleanup = [&](Backend* active) {
        active->shutdown_imgui_renderer();
        active->shutdown();
        manager.close_all_tabs();
        manager.set_main_window(nullptr);
        ImGui::DestroyContext();
    };
    std::unique_ptr<Backend, decltype(cleanup)> guard(&backend, cleanup);
    check(backend.initialize_imgui_renderer(), "ImGui renderer initialization failed");
    if (popup) return capture_popup(out, backend, main.get());
    const std::array panels{create_panel(main.get(), false), create_panel(second.get(), true)};
    check(backend.register_surface(panels[1].surface, second.get()), "Secondary registration failed");
    Json cases = Json::array();
    bool passed = true;
    for (int scale : {1, 2}) {
        const int w = scale == 1 ? 223 : 259, h = scale == 1 ? 103 : 117;
        std::array<std::vector<uint8_t>, 2> paints;
        for (size_t i = 0; i < panels.size(); ++i) {
            const auto& panel = panels[i];
            if (scale == 2) {
                check(SDL_SetWindowSize(panel.window, w * scale, h * scale), "SDL resize failed");
                manager.resize_tab(panel.tab, w, h);
            }
            paints[i] = await_paint(panel, w, h);
            render(backend, panel, w, h, scale);
        }
        const auto frames = Corona::UIFrameCommandChannel::instance().commands().drain();
        check(frames.size() == 2, "Expected two live surface publications");
        for (size_t i = 0; i < panels.size(); ++i) {
            const auto frame = std::ranges::find(frames, panels[i].surface, &Corona::UIFrameCommand::surface);
            check(frame != frames.end(), "Missing surface publication");
            auto result = inspect(out, panels[i], w, h, scale, paints[i], readback(*frame, w * scale, h * scale));
            passed &= result.at("passed").get<bool>();
            cases.push_back(std::move(result));
        }
    }
    const Json metrics{{"passed", passed}, {"cases", cases}};
    std::ofstream report(out / "metrics.json");
    report << metrics.dump(2) << '\n';
    check(report.good(), "Metrics write failed");
    std::cout << metrics.dump(2) << std::endl;
    return passed;
}
} // namespace

int main(int argc, char** argv) {
    if (const auto status = UI::execute_cef_subprocess_if_needed(argc, argv)) return *status;
    auto& kernel = Corona::Kernel::KernelContext::instance();
    int result = 1;
    bool initialized = false;
    try {
        const bool popup = argc == 3 && std::string_view(argv[2]) == "--popup";
        check(argc == 2 || popup, "Expected an output directory and optional --popup");
        const auto out = std::filesystem::absolute(argv[1]);
        std::filesystem::create_directories(out);
        _wputenv_s(L"CORONA_CEF_ROOT_CACHE", (out / "cef-cache").c_str());
        check(SDL_Init(SDL_INIT_VIDEO), "SDL initialization failed");
        initialized = kernel.initialize();
        check(initialized, "Kernel initialization failed");
        check(UI::initialize_cef(), "CEF initialization failed");
        result = capture(out, popup) ? 0 : 1;
        flush_gpu_timestamps();
    } catch (const std::exception& error) {
        std::cerr << "UI baseline failed: " << error.what() << '\n';
    }
    UI::shutdown_cef();
    if (initialized) kernel.shutdown();
    SDL_Quit();
    return result;
}
