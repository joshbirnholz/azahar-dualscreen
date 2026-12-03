// Copyright 2026 Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include "citra_libretro/dualscreen/dualscreen_azahar.h"
#include "citra_libretro/dualscreen/dualscreen_service.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "common/logging/log.h"
#include "common/settings.h"
#include "common/string_util.h"
#include "core/core.h"
#include "core/frontend/applets/swkbd.h"
#include "core/frontend/camera/factory.h"
#include "core/frontend/camera/interface.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/service/cam/cam.h"
#include "core/hle/service/cfg/cfg.h"
#include "core/hle/service/nfc/nfc.h"
#include "core/hle/service/sm/sm.h"

namespace DualscreenAzahar {
namespace {

// ---- amiibo -------------------------------------------------------------

std::mutex amiibo_mutex;
// What the frontend asked for and the next retro_run() is to do: load this
// file ("" for nothing), or take away whatever is held.
std::optional<std::string> amiibo_wanted;
bool amiibo_remove_wanted = false;
std::atomic<int> amiibo_state_now{DUALSCREEN_AZAHAR_AMIIBO_NOT_LOOKING};
std::atomic<uint32_t> amiibo_write_count{0};
// The file held, and when it was last written, to tell when the game writes it.
std::string amiibo_held;
std::optional<std::filesystem::file_time_type> amiibo_held_written;
int amiibo_check_countdown = 0;
// Frames since the game last had the figure held, while one is.
int amiibo_idle_frames = 0;

std::optional<std::filesystem::file_time_type> WrittenAt(const std::string& path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(std::filesystem::u8path(path), error);
    if (error) {
        return std::nullopt;
    }
    return time;
}

std::shared_ptr<Service::NFC::Module::Interface> Nfc() {
    Core::System& system = Core::System::GetInstance();
    if (!system.IsPoweredOn()) {
        return nullptr;
    }
    return system.ServiceManager().GetService<Service::NFC::Module::Interface>("nfc:u");
}

int AmiiboState() {
    return amiibo_state_now.load();
}

int LoadAmiibo(const char* path) {
    if (path == nullptr || *path == '\0') {
        return 0;
    }
    std::error_code error;
    const auto size = std::filesystem::file_size(std::filesystem::u8path(path), error);
    // An NTAG215 dump: 540 bytes, or 572 from some dumpers. Azahar reads the
    // first 540, so a shorter one -- 532, without the password pages -- is
    // not one it can hold.
    if (error || size < 540 || size > 4096) {
        LOG_WARNING(Service_NFC, "Dualscreen: {} is not an amiibo", path);
        return 0;
    }
    std::scoped_lock lock{amiibo_mutex};
    amiibo_wanted = std::string(path);
    amiibo_remove_wanted = false;
    return 1;
}

void RemoveAmiibo() {
    std::scoped_lock lock{amiibo_mutex};
    amiibo_wanted.reset();
    amiibo_remove_wanted = true;
}

uint32_t AmiiboWrites() {
    return amiibo_write_count.load();
}

void ServiceAmiibo() {
    auto nfc = Nfc();
    if (!nfc) {
        amiibo_state_now = DUALSCREEN_AZAHAR_AMIIBO_NOT_LOOKING;
        return;
    }
    Core::System& system = Core::System::GetInstance();
    std::scoped_lock hle_lock{system.Kernel().GetHLELock()};
    std::optional<std::string> wanted;
    bool remove = false;
    {
        std::scoped_lock lock{amiibo_mutex};
        remove = amiibo_remove_wanted;
        amiibo_remove_wanted = false;
        wanted = amiibo_wanted;
    }
    if (remove || (wanted && nfc->IsTagActive() && *wanted != amiibo_held)) {
        if (nfc->IsTagActive()) {
            LOG_INFO(Service_NFC, "Dualscreen: the amiibo was taken away");
            nfc->RemoveAmiibo();
        }
        amiibo_held.clear();
        amiibo_held_written.reset();
    }
    // A figure is only held to the console once the game is looking for one,
    // as a player would hold it there.
    if (wanted && !nfc->IsTagActive() && nfc->IsSearchingForAmiibos()) {
        std::scoped_lock lock{amiibo_mutex};
        amiibo_wanted.reset();
        if (nfc->LoadAmiibo(*wanted)) {
            LOG_INFO(Service_NFC, "Dualscreen: {} was scanned", *wanted);
            amiibo_held = *wanted;
            amiibo_held_written = WrittenAt(amiibo_held);
        } else {
            LOG_WARNING(Service_NFC, "Dualscreen: {} could not be scanned", *wanted);
        }
    }
    const bool active = nfc->IsTagActive();
    // Held to the console as a figure is tapped, not left on it: once the
    // game has been done with it for ten seconds -- time enough to ask for it
    // again to write to it -- it is taken away, so the next time the game
    // looks it finds nothing until Dualscreen holds one again.
    if (active || amiibo_held.empty()) {
        amiibo_idle_frames = 0;
    } else if (++amiibo_idle_frames >= 600) {
        LOG_INFO(Service_NFC, "Dualscreen: the game is done with {}", amiibo_held);
        nfc->RemoveAmiibo();
        amiibo_held.clear();
        amiibo_held_written.reset();
        amiibo_idle_frames = 0;
    }
    amiibo_state_now = active                         ? DUALSCREEN_AZAHAR_AMIIBO_IN_USE
                       : nfc->IsSearchingForAmiibos() ? DUALSCREEN_AZAHAR_AMIIBO_LOOKING
                                                      : DUALSCREEN_AZAHAR_AMIIBO_NOT_LOOKING;
    // Whether the game wrote the figure, looked at a few times a second.
    if (!amiibo_held.empty() && --amiibo_check_countdown <= 0) {
        amiibo_check_countdown = 15;
        const auto written = WrittenAt(amiibo_held);
        if (written && written != amiibo_held_written) {
            amiibo_held_written = written;
            ++amiibo_write_count;
            LOG_INFO(Service_NFC, "Dualscreen: the game wrote to {}", amiibo_held);
        }
    }
}

// ---- the game's keyboard ------------------------------------------------

std::mutex keyboard_mutex;
dualscreen_azahar_keyboard_callback keyboard_callback = nullptr;
void* keyboard_user = nullptr;

class Keyboard;
std::weak_ptr<Keyboard> keyboard_instance;

class Keyboard final : public Frontend::SoftwareKeyboard {
public:
    explicit Keyboard(Core::System& system_) : system(system_) {}

    void Execute(const Frontend::KeyboardConfig& config_) override {
        SoftwareKeyboard::Execute(config_);
        dualscreen_azahar_keyboard_callback callback;
        void* user;
        {
            std::scoped_lock lock{keyboard_mutex};
            callback = keyboard_callback;
            user = keyboard_user;
        }
        if (callback == nullptr) {
            AnswerWithUsername();
            return;
        }
        dualscreen_azahar_keyboard request{};
        {
            std::scoped_lock lock{mutex};
            open_serial = ++last_serial;
            if (open_serial == 0) {
                open_serial = ++last_serial;
            }
            hint = config.hint_text;
            buttons = ButtonNames();
            request.serial = open_serial;
            request.hint = hint.c_str();
            const bool digits = config.type == Frontend::KeyboardType::NumPad;
            request.max_length = digits ? config.max_digits : config.max_text_length;
            request.multiline = config.multiline_mode ? 1 : 0;
            request.digits_only = digits ? 1 : 0;
            request.button_count = static_cast<uint32_t>(buttons.size());
            for (std::size_t i = 0; i < buttons.size() && i < 3; ++i) {
                request.buttons[i] = buttons[i].c_str();
            }
            request.confirm_button = request.button_count - 1;
        }
        LOG_INFO(Applet_SWKBD, "Dualscreen: the game's keyboard is up ({} button(s))",
                 request.button_count);
        callback(&request, user);
    }

    void ShowError(const std::string& error) override {
        LOG_WARNING(Applet_SWKBD, "Dualscreen: the game turned the text down: {}", error);
    }

    // From the frontend's thread: whether the game will take it, and if so
    // the answer is kept for Apply().
    const char* Answer(uint32_t serial, const std::string& text, uint32_t button) {
        std::scoped_lock lock{mutex};
        if (serial == 0 || serial != open_serial) {
            return "That keyboard is no longer up.";
        }
        if (button > 0xFF ||
            ValidateButton(static_cast<u8>(button)) != Frontend::ValidationError::None) {
            return "The game has no such button.";
        }
        // Cancel and "I Forgot" give back nothing the game checks.
        const bool confirms = button + 1 == ButtonNames().size();
        if (confirms) {
            if (const char* why = Explain(ValidateFilters(text))) {
                return why;
            }
            if (const char* why = Explain(ValidateInput(text))) {
                return why;
            }
        }
        answer = std::make_pair(text, static_cast<u8>(button));
        open_serial = 0;
        return nullptr;
    }

    // At the start of retro_run(): hands the game what was answered.
    void Apply() {
        std::optional<std::pair<std::string, u8>> taken;
        {
            std::scoped_lock lock{mutex};
            taken.swap(answer);
        }
        if (!taken) {
            return;
        }
        const auto error = Finalize(taken->first, taken->second);
        if (error != Frontend::ValidationError::None) {
            LOG_WARNING(Applet_SWKBD, "Dualscreen: the answer was turned down ({})",
                        static_cast<int>(error));
            AnswerWithUsername();
        }
    }

private:
    std::vector<std::string> ButtonNames() const {
        std::vector<std::string> names;
        const auto named = [&](std::size_t index, const char* fallback) {
            if (index < config.button_text.size() && !config.button_text[index].empty()) {
                return config.button_text[index];
            }
            return std::string(fallback);
        };
        switch (config.button_config) {
        case Frontend::ButtonConfig::Triple:
            names = {named(0, Frontend::SWKBD_BUTTON_CANCEL),
                     named(1, Frontend::SWKBD_BUTTON_FORGOT),
                     named(2, Frontend::SWKBD_BUTTON_OKAY)};
            break;
        case Frontend::ButtonConfig::Dual:
            names = {named(0, Frontend::SWKBD_BUTTON_CANCEL),
                     named(1, Frontend::SWKBD_BUTTON_OKAY)};
            break;
        default:
            names = {named(0, Frontend::SWKBD_BUTTON_OKAY)};
            break;
        }
        return names;
    }

    static const char* Explain(Frontend::ValidationError error) {
        using Frontend::ValidationError;
        switch (error) {
        case ValidationError::None:
            return nullptr;
        case ValidationError::MaxDigitsExceeded:
            return "That has too many numbers in it.";
        case ValidationError::AtSignNotAllowed:
            return "The game doesn't allow @ here.";
        case ValidationError::PercentNotAllowed:
            return "The game doesn't allow % here.";
        case ValidationError::BackslashNotAllowed:
            return "The game doesn't allow \\ here.";
        case ValidationError::ProfanityNotAllowed:
            return "The game doesn't allow that word.";
        case ValidationError::FixedLengthRequired:
            return "That needs to be exactly the full length.";
        case ValidationError::MaxLengthExceeded:
            return "That's too long.";
        case ValidationError::BlankInputNotAllowed:
            return "That can't be only spaces.";
        case ValidationError::EmptyInputNotAllowed:
            return "That can't be empty.";
        default:
            return "The game won't take that.";
        }
    }

    void AnswerWithUsername() {
        auto cfg = Service::CFG::GetModule(system);
        const std::string username = cfg ? Common::UTF16ToUTF8(cfg->GetUsername()) : std::string();
        u8 button = 0;
        if (config.button_config == Frontend::ButtonConfig::Dual) {
            button = 1;
        } else if (config.button_config == Frontend::ButtonConfig::Triple) {
            button = 2;
        }
        Finalize(username, button);
    }

    Core::System& system;
    std::mutex mutex;
    uint32_t last_serial = 0;
    uint32_t open_serial = 0;
    std::string hint;
    std::vector<std::string> buttons;
    std::optional<std::pair<std::string, u8>> answer;
};

void SetKeyboardCallback(dualscreen_azahar_keyboard_callback callback, void* user) {
    std::scoped_lock lock{keyboard_mutex};
    keyboard_callback = callback;
    keyboard_user = user;
}

const char* AnswerKeyboard(uint32_t serial, const char* text, uint32_t button) {
    auto keyboard = keyboard_instance.lock();
    if (!keyboard) {
        return "That keyboard is no longer up.";
    }
    return keyboard->Answer(serial, text ? std::string(text) : std::string(), button);
}

// ---- the cameras --------------------------------------------------------

std::mutex camera_mutex;
// The picture from the frontend, RGBA, and its size.
std::vector<uint8_t> camera_pixels;
uint32_t camera_width = 0;
uint32_t camera_height = 0;
std::atomic<uint32_t> camera_capturing{0};

// ITU-R BT.601, the inverse of what the 3DS's Y2R unit does -- the same
// conversion Azahar's own Qt cameras make.
inline int ClampByte(int value) {
    return std::clamp(value, 0, 255);
}
inline int Y(int r, int g, int b) {
    return ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
}
inline int U(int r, int g, int b) {
    return ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
}
inline int V(int r, int g, int b) {
    return ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
}

class Camera final : public ::Camera::CameraInterface {
public:
    Camera(int index_, const Service::CAM::Flip& flip) : index(index_) {
        using Service::CAM::Flip;
        flip_horizontal = base_horizontal = flip == Flip::Horizontal || flip == Flip::Reverse;
        flip_vertical = base_vertical = flip == Flip::Vertical || flip == Flip::Reverse;
    }
    ~Camera() override {
        StopCapture();
    }

    void StartCapture() override {
        if (index >= 0 && index < 32) {
            camera_capturing |= 1u << index;
        }
    }
    void StopCapture() override {
        if (index >= 0 && index < 32) {
            camera_capturing &= ~(1u << index);
        }
    }
    void SetResolution(const Service::CAM::Resolution& resolution) override {
        width = resolution.width;
        height = resolution.height;
    }
    void SetFlip(Service::CAM::Flip flip) override {
        using Service::CAM::Flip;
        flip_horizontal = base_horizontal ^ (flip == Flip::Horizontal || flip == Flip::Reverse);
        flip_vertical = base_vertical ^ (flip == Flip::Vertical || flip == Flip::Reverse);
    }
    void SetEffect(Service::CAM::Effect effect) override {
        this->effect = effect;
    }
    void SetFormat(Service::CAM::OutputFormat format) override {
        output_rgb = format == Service::CAM::OutputFormat::RGB565;
    }
    void SetFrameRate(Service::CAM::FrameRate) override {}
    bool IsPreviewAvailable() override {
        return true;
    }

    std::vector<u16> ReceiveFrame() override {
        const int w = width;
        const int h = height;
        std::vector<u16> out(static_cast<std::size_t>(std::max(w, 0)) * std::max(h, 0));
        if (out.empty()) {
            return out;
        }
        // The picture, cropped to fill the size asked for (as Qt's
        // KeepAspectRatioByExpanding does) and sampled to it.
        std::vector<uint8_t> rgb(out.size() * 3, 0);
        {
            std::scoped_lock lock{camera_mutex};
            if (camera_width > 0 && camera_height > 0) {
                const double scale = std::max(static_cast<double>(w) / camera_width,
                                              static_cast<double>(h) / camera_height);
                const double crop_x = (camera_width * scale - w) / 2.0;
                const double crop_y = (camera_height * scale - h) / 2.0;
                for (int y = 0; y < h; ++y) {
                    const int sy = std::clamp(static_cast<int>((y + crop_y + 0.5) / scale), 0,
                                              static_cast<int>(camera_height) - 1);
                    const int dy = flip_vertical ? h - 1 - y : y;
                    for (int x = 0; x < w; ++x) {
                        const int sx = std::clamp(static_cast<int>((x + crop_x + 0.5) / scale), 0,
                                                  static_cast<int>(camera_width) - 1);
                        const int dx = flip_horizontal ? w - 1 - x : x;
                        const uint8_t* p =
                            &camera_pixels[(static_cast<std::size_t>(sy) * camera_width + sx) * 4];
                        uint8_t* q = &rgb[(static_cast<std::size_t>(dy) * w + dx) * 3];
                        q[0] = p[0];
                        q[1] = p[1];
                        q[2] = p[2];
                    }
                }
            }
        }
        ApplyEffect(rgb);
        if (output_rgb) {
            for (std::size_t i = 0; i < out.size(); ++i) {
                const uint8_t* q = &rgb[i * 3];
                out[i] = static_cast<u16>(((q[0] >> 3) << 11) | ((q[1] >> 2) << 5) | (q[2] >> 3));
            }
            return out;
        }
        // YUV 4:2:2, two pixels to a pair of words: Y0 U, Y1 V.
        for (std::size_t i = 0; i + 1 < out.size(); i += 2) {
            const uint8_t* a = &rgb[i * 3];
            const uint8_t* b = &rgb[(i + 1) * 3];
            const int u = (U(a[0], a[1], a[2]) + U(b[0], b[1], b[2])) / 2;
            const int v = (V(a[0], a[1], a[2]) + V(b[0], b[1], b[2])) / 2;
            out[i] = static_cast<u16>(ClampByte(Y(a[0], a[1], a[2])) | (ClampByte(u) << 8));
            out[i + 1] = static_cast<u16>(ClampByte(Y(b[0], b[1], b[2])) | (ClampByte(v) << 8));
        }
        return out;
    }

private:
    void ApplyEffect(std::vector<uint8_t>& rgb) const {
        using Service::CAM::Effect;
        if (effect == Effect::NoEffect) {
            return;
        }
        for (std::size_t i = 0; i + 2 < rgb.size(); i += 3) {
            const int r = rgb[i], g = rgb[i + 1], b = rgb[i + 2];
            const int grey = (r * 77 + g * 150 + b * 29) >> 8;
            switch (effect) {
            case Effect::Mono:
                rgb[i] = rgb[i + 1] = rgb[i + 2] = static_cast<uint8_t>(grey);
                break;
            case Effect::Sepia:
            case Effect::Sepia01:
                rgb[i] = static_cast<uint8_t>(ClampByte(grey + 40));
                rgb[i + 1] = static_cast<uint8_t>(ClampByte(grey + 20));
                rgb[i + 2] = static_cast<uint8_t>(ClampByte(grey - 20));
                break;
            case Effect::Negative:
            case Effect::Negafilm:
                rgb[i] = static_cast<uint8_t>(255 - r);
                rgb[i + 1] = static_cast<uint8_t>(255 - g);
                rgb[i + 2] = static_cast<uint8_t>(255 - b);
                break;
            default:
                break;
            }
        }
    }

    int index;
    int width = 0;
    int height = 0;
    bool output_rgb = false;
    bool base_horizontal = false, base_vertical = false;
    bool flip_horizontal = false, flip_vertical = false;
    Service::CAM::Effect effect = Service::CAM::Effect::NoEffect;
};

class CameraFactory final : public ::Camera::CameraFactory {
public:
    std::unique_ptr<::Camera::CameraInterface> Create(const std::string& config,
                                                      const Service::CAM::Flip& flip) override {
        // camera_config holds which camera this is -- see SetUp().
        int index = 0;
        if (!config.empty() && config[0] >= '0' && config[0] <= '2') {
            index = config[0] - '0';
        }
        return std::make_unique<Camera>(index, flip);
    }
};

uint32_t CameraWanted() {
    return camera_capturing.load();
}

void SetCameraFrame(const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t stride) {
    std::scoped_lock lock{camera_mutex};
    if (rgba == nullptr || width == 0 || height == 0 || width > 8192 || height > 8192 ||
        stride < width * 4) {
        camera_pixels.clear();
        camera_width = camera_height = 0;
        return;
    }
    camera_pixels.resize(static_cast<std::size_t>(width) * height * 4);
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(&camera_pixels[static_cast<std::size_t>(y) * width * 4],
                    rgba + static_cast<std::size_t>(y) * stride,
                    static_cast<std::size_t>(width) * 4);
    }
    camera_width = width;
    camera_height = height;
}

const dualscreen_azahar_api kApi = {
    DUALSCREEN_AZAHAR_API_VERSION,
    sizeof(dualscreen_azahar_api),
    AmiiboState,
    LoadAmiibo,
    RemoveAmiibo,
    AmiiboWrites,
    SetKeyboardCallback,
    AnswerKeyboard,
    CameraWanted,
    SetCameraFrame,
};

} // namespace

void RegisterFrontend(Core::System& system) {
    auto keyboard = std::make_shared<Keyboard>(system);
    keyboard_instance = keyboard;
    system.RegisterSoftwareKeyboard(keyboard);
    ::Camera::RegisterFactory("dualscreen", std::make_unique<CameraFactory>());
}

void ApplySettings() {
    for (std::size_t i = 0; i < Settings::values.camera_name.size(); ++i) {
        Settings::values.camera_name[i] = "dualscreen";
        Settings::values.camera_config[i] = std::to_string(i);
    }
}

void BeforeRun() {
    if (auto keyboard = keyboard_instance.lock()) {
        keyboard->Apply();
    }
    ServiceAmiibo();
}

void Reset() {
    {
        std::scoped_lock lock{amiibo_mutex};
        amiibo_wanted.reset();
        amiibo_remove_wanted = false;
    }
    amiibo_held.clear();
    amiibo_held_written.reset();
    amiibo_idle_frames = 0;
    amiibo_state_now = DUALSCREEN_AZAHAR_AMIIBO_NOT_LOOKING;
}

} // namespace DualscreenAzahar

extern "C" DUALSCREEN_AZAHAR_EXPORT const struct dualscreen_azahar_api* dualscreen_azahar_get_api(
    void) {
    return &DualscreenAzahar::kApi;
}
